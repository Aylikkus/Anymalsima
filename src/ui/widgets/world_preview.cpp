#include "world_preview.hpp"

#include <bx/math.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/save_catalog.hpp"
#include "world/trees/tree_generator.hpp"

namespace {

// Immutable inputs captured by the regional worker. The widget replaces the
// whole value when the generation stage or finished world changes, and the
// streamer joins its worker before the old value can be released.
struct RegionalInput {
    const World* world = nullptr;
    std::shared_ptr<const PreviewStage> stage;
    std::shared_ptr<const preview_symbols::Data> symbols;
    uint32_t featureSeed = 0;
};

void configureCellSource(preview_raster::Request& request,
                         const RegionalInput& input,
                         bool exactWaterFallback = true) {
    if (input.stage) {
        const PreviewStage* source = input.stage.get();
        const int mapW = source->width;
        const int mapH = source->height;
        const bool wrapsZ = source->wrapZ;
        request.cellAt = [source, mapW, mapH, wrapsZ](int x, int z) {
            const int cx = int(WorldWrap::mod(x, mapW));
            const int cz = wrapsZ ? int(WorldWrap::mod(z, mapH))
                                  : std::clamp(z, 0, mapH - 1);
            return source->cells[size_t(cz) * size_t(mapW) + size_t(cx)];
        };
        return;
    }
    if (!input.world) return;
    const World* source = input.world;
    const bool publishedWater =
        source->previewWater.size() == source->regions.size();
    request.cellAt = [source, publishedWater](int x, int z) {
        PreviewCell cell;
        const Region& region =
            source->regions[size_t(z) * size_t(source->width) + size_t(x)];
        cell.height = region.height;
        cell.humidity = region.humidity;
        cell.temperatureC = region.temperature_c;
        cell.landHeightSeaM = region.land_height_sea_m;
        cell.landHeightM = region.land_height_m;
        cell.features = uint32_t(region.features);
        cell.biome = int8_t(region.biome);
        cell.land = int8_t(region.land);
        cell.vegetation = int8_t(region.vegetation);
        cell.riverFlow = int8_t(region.river.flow);
        cell.riverStrength = region.river.strength;
        if (region.previewRiver) cell.flags |= PreviewCell::PreviewRiver;
        const bool wet =
            publishedWater
                ? source->previewWater[size_t(z) * size_t(source->width) +
                                       size_t(x)] != 0
                : region.land == LandType::DEEP_WATER ||
                      region.land == LandType::WATER ||
                      region.land == LandType::SHORE;
        if (wet) cell.flags |= PreviewCell::Wet;
        return cell;
    };

    if (!source->hydrology) return;
    const WorldWrap wrap = source->wrap();
    request.tileAt = [source, wrap, publishedWater, exactWaterFallback](
                         int64_t x, int64_t z) {
        preview_raster::TileSample sample;
        const int64_t regionX = x / WorldWrap::RegionSize;
        const int64_t regionZ = z / WorldWrap::RegionSize;
        const size_t index =
            size_t(regionZ) * size_t(source->width) + size_t(regionX);
        if (index >= source->regions.size()) return sample;
        const Region& region = source->regions[index];
        sample.groundY = region.land_height_m;
        WaterSurface water =
            source->hydrology->previewWaterAt(int(x), int(z), sample.groundY);
        // A published wet region can hide a shelf whose cheap footprint has
        // not been surveyed yet. Ask the exact query at those points; it
        // launches (and then caches) the survey instead of painting the whole
        // region as water.
        if (exactWaterFallback && !water.wet() && publishedWater &&
            source->previewWater[index])
            water = source->hydrology->waterAt(int(x), int(z), sample.groundY);
        sample.wet = water.wet();
        sample.waterSurfaceY = water.wet() ? water.surfaceY : -1;
        if (!sample.wet) return sample;

        // The exact water mask is per tile, but the region average height is
        // the only cheap seabed field. Interpolate those averages so the
        // depth palette forms smooth shelves instead of region-sized blocks.
        const auto heightAt = [source, wrap](int64_t rx, int64_t rz) {
            if (wrap.enabled())
                rx = wrap.wrapRegion(rx);
            else
                rx = std::clamp<int64_t>(rx, 0, source->width - 1);
            if (wrap.wrapsZ())
                rz = wrap.wrapRegionZ(rz);
            else
                rz = std::clamp<int64_t>(rz, 0, source->height - 1);
            return source
                ->regions[size_t(rz) * size_t(source->width) + size_t(rx)]
                .land_height_m;
        };
        const double gx = double(x) / double(WorldWrap::RegionSize) - 0.5;
        const double gz = double(z) / double(WorldWrap::RegionSize) - 0.5;
        const int64_t ix = int64_t(std::floor(gx));
        const int64_t iz = int64_t(std::floor(gz));
        const double fx = gx - double(ix);
        const double fz = gz - double(iz);
        const double top = double(heightAt(ix, iz)) * (1.0 - fx) +
                           double(heightAt(ix + 1, iz)) * fx;
        const double bottom = double(heightAt(ix, iz + 1)) * (1.0 - fx) +
                              double(heightAt(ix + 1, iz + 1)) * fx;
        sample.depthGroundY = int(std::lround(top * (1.0 - fz) + bottom * fz));
        return sample;
    };
}

bool buildRegionalTile(const RegionalInput& input,
                       const preview_regional::BuildRequest& build,
                       preview_raster::Image& out) {
    const preview_regional::Placement& placement = build.placement;
    if (placement.regionsW <= 0 || placement.regionsH <= 0 ||
        placement.pixelWidth <= 0 || placement.pixelHeight <= 0)
        return false;

    preview_raster::Request request;
    if (input.stage) {
        request.regionsX = input.stage->width;
        request.regionsZ = input.stage->height;
        request.wrap = input.stage->wrap();
    } else if (input.world) {
        request.regionsX = input.world->width;
        request.regionsZ = input.world->height;
        request.wrap = input.world->wrap();
    } else {
        return false;
    }
    if (request.regionsX <= 0 || request.regionsZ <= 0) return false;

    request.x0 = placement.regionX;
    request.z0 = placement.regionZ;
    request.x1 = placement.regionX + double(placement.regionsW);
    request.z1 = placement.regionZ + double(placement.regionsH);
    request.pixelWidth = placement.pixelWidth;
    request.pixelHeight = placement.pixelHeight;
    // The coastline should follow the panel, not the 128-tile region grid.
    // Two display pixels per probe keep a diagonal shore continuous while the
    // palette still interpolates between region-scale biome samples.
    const int pixelsPerRegion =
        std::max(1, (placement.pixelWidth + placement.regionsW - 1) /
                        std::max(1, placement.regionsW));
    request.samplesPerRegion = std::clamp((pixelsPerRegion + 1) / 2, 6, 96);
    request.maxRefinedPixels = 0;
    request.outline = true;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.minimumRiverPixels = 1.25;
    request.featureSeed = input.featureSeed;
    request.symbols = input.symbols.get();
    configureCellSource(request, input);
    if (!request.cellAt) return false;

    out = preview_raster::rasterize(request);
    return !out.empty();
}

bool buildSiteImage(const RegionalInput& input,
                    const preview_site::BuildRequest& build,
                    preview_raster::Image& out) {
    if (build.pixelWidth <= 0 || build.pixelHeight <= 0 ||
        !(build.x1 > build.x0) || !(build.z1 > build.z0))
        return false;

    preview_raster::Request request;
    if (input.stage) {
        request.regionsX = input.stage->width;
        request.regionsZ = input.stage->height;
        request.wrap = input.stage->wrap();
    } else if (input.world) {
        request.regionsX = input.world->width;
        request.regionsZ = input.world->height;
        request.wrap = input.world->wrap();
    } else {
        return false;
    }
    if (request.regionsX <= 0 || request.regionsZ <= 0) return false;

    request.x0 = build.x0;
    request.z0 = build.z0;
    request.x1 = build.x1;
    request.z1 = build.z1;
    request.pixelWidth = build.pixelWidth;
    request.pixelHeight = build.pixelHeight;
    request.samplesPerRegion = build.samplesPerRegion;
    request.maxRefinedPixels = 0;
    request.outline = true;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.individualTrees = true;
    request.minimumRiverPixels = 1.25;
    request.featureSeed = input.featureSeed;
    request.symbols = input.symbols.get();
    configureCellSource(request, input);
    if (!request.cellAt) return false;

    out = preview_raster::rasterize(request);
    return !out.empty();
}

}  // namespace

void WorldPreview::setWorld(const World* w) {
    resetRegional();
    resetSite();
    world = w;
    stage.reset();
    symbolData.reset();
    landmarkSites.reset();
    hoveredRegion = nullptr;
    hoveredX = -1;
    hoveredY = -1;
    terrain_verts.clear();
    river_verts.clear();
    builtRevision = 0;
    cacheDirty = true;
    ++rasterSourceId;
    rasterBuilt = false;
    if (!world) {
        navigation.reset(0, 0, WorldWrap{});
        onSelectionChanged.emit();
        return;
    }

    navigation.reset(world->width, world->height, world->wrap());
    u_min_temp_c.setFloat(world->min_temp_c);
    u_max_temp_c.setFloat(world->max_temp_c);
    u_world_width.setFloat(world->width);
    onSelectionChanged.emit();
}

void WorldPreview::setStage(std::shared_ptr<const PreviewStage> next) {
    if (next && (!next->hasCells() && !next->isWaterFrame())) return;
    resetRegional();
    resetSite();
    world = nullptr;
    stage = std::move(next);
    symbolData.reset();
    landmarkSites.reset();
    hoveredRegion = nullptr;
    hoveredX = -1;
    hoveredY = -1;
    terrain_verts.clear();
    river_verts.clear();
    builtRevision = 0;
    cacheDirty = true;
    ++rasterSourceId;
    rasterBuilt = false;
    if (!stage) {
        navigation.reset(0, 0, WorldWrap{});
        onSelectionChanged.emit();
        return;
    }

    navigation.reset(stage->width, stage->height, stage->wrap());
    u_min_temp_c.setFloat(stage->minTempC);
    u_max_temp_c.setFloat(stage->maxTempC);
    u_world_width.setFloat(stage->width);
    onSelectionChanged.emit();
}

int WorldPreview::mapWidth() const {
    if (stage) return stage->width;
    return world ? world->width : 0;
}

int WorldPreview::mapHeight() const {
    if (stage) return stage->height;
    return world ? world->height : 0;
}

WorldWrap WorldPreview::mapWrap() const {
    if (stage) return stage->wrap();
    return world ? world->wrap() : WorldWrap{};
}

float WorldPreview::mapMinTemp() const {
    if (stage) return stage->minTempC;
    return world ? world->min_temp_c : 0.0f;
}

float WorldPreview::mapMaxTemp() const {
    if (stage) return stage->maxTempC;
    return world ? world->max_temp_c : 0.0f;
}

void WorldPreview::resetSelection() {
    navigation.clearSelection();
    hoveredRegion = nullptr;
    hoveredX = -1;
    hoveredY = -1;
    cacheDirty = true;
    onSelectionChanged.emit();
}

void WorldPreview::setInteractive(bool value) {
    navigation.setInteractive(value);
    if (!value) {
        hoveredRegion = nullptr;
        hoveredX = -1;
        hoveredY = -1;
    }
    onSelectionChanged.emit();
}

bool WorldPreview::canChoose() const {
    return world && navigation.hasPin() && navigation.interactive();
}

PreviewView WorldPreview::view() const { return navigation.view(); }

bool WorldPreview::back() {
    if (!navigation.back()) return false;
    hoveredRegion = nullptr;
    hoveredX = -1;
    hoveredY = -1;
    cacheDirty = true;
    onSelectionChanged.emit();
    return true;
}

void WorldPreview::draw(RenderTarget& target, const UIContext& context) {
    if (!visible || !enabled) return;
    if (!world && !stage) return;

    navigation.setViewport(computedRect, context.scale());
    target.drawRect(computedRect, background);

    if (stage && stage->isWaterFrame()) {
        target.drawRect(navigation.mapRect(), {24, 57, 92, 255});
        return;
    }

    // The overview is one cached raster quad. Closer views keep the existing
    // mesh path until their streamed rasters land (steps 6 and 7).
    if (navigation.view() == PreviewView::World) {
        ensureRaster(context);
        if (bgfx::isValid(rasterTexture) && !rasterImage.empty()) {
            target.pushClip(navigation.mapRect());
            target.drawTexture(
                navigation.mapRect(),
                {0, 0, float(rasterTextureSize.x), float(rasterTextureSize.y)},
                rasterTexture, rasterTextureSize);
            if (debugHighlight && hoveredRegion) {
                const PreviewTransform overview = navigation.regionTransform();
                drawRegionHighlight(target, overview, hoveredX, hoveredY,
                                    {255, 0, 0, 80});
            }
            target.popClip();
            return;
        }
    }

    if (navigation.view() == PreviewView::Regional) {
        drawRegional(target, context);
        return;
    }

    if (navigation.view() == PreviewView::Site) {
        drawSite(target, context);
        return;
    }

    const PreviewTransform region = navigation.regionTransform();
    if (!region.valid()) return;

    const uint64_t ms = context.platform->getTimeMs();
    if (cacheDirty || navigation.revision() != builtRevision ||
        computedRect != builtViewport) {
        if (cacheDirty || ms - lastRebuildTime > 7) {
            buildCache(target);
            cacheDirty = false;
            builtRevision = navigation.revision();
            builtViewport = computedRect;
            lastRebuildTime = ms;
        }
    }

    // The map rectangle is the clip for both drawing and hit testing. The
    // overview leaves its frame margins outside; the closer views fill the
    // panel.
    target.pushClip(navigation.mapRect());

    const float scale = float(region.pixelsPerUnit());
    const float originX = float(region.originX());
    const float originY = float(region.originZ());

    u_time.setFloat(ms / 1000.0f);
    u_zoom.setFloat(scale);

    std::array<float, 16> transform;
    bx::mtxIdentity(transform.data());
    transform[0] = scale;
    transform[5] = scale;
    transform[12] = originX;
    transform[13] = originY;

    if (!terrain_verts.empty()) {
        std::vector<ShaderProperty*> uniforms{&u_time, &u_zoom, &u_min_temp_c,
                                              &u_max_temp_c, &u_world_width};
        target.drawVertexBuffer(terrainMesh.get(), &preview_shader,
                                std::move(uniforms), false,
                                std::move(transform));
    }

    std::array<float, 16> transformRiver;
    bx::mtxIdentity(transformRiver.data());
    transformRiver[0] = scale;
    transformRiver[5] = scale;
    transformRiver[12] = originX;
    transformRiver[13] = originY;

    if (!river_verts.empty()) {
        std::vector<ShaderProperty*> uniforms{&u_time, &u_zoom};
        target.drawVertexBuffer(riverMesh.get(), &river_shader,
                                std::move(uniforms), false,
                                std::move(transformRiver));
    }

    if (debugHighlight) {
        if (navigation.view() == PreviewView::Site) {
            if (navigation.hoverTileValid()) {
                const Vec2i tile = navigation.hoverTile();
                drawSiteTile(target, tile.x, tile.y, {255, 0, 0, 90}, 1.0f);
            }
            if (navigation.hasPin()) {
                const Vec2i pin = navigation.pinTile();
                drawSiteTile(target, pin.x, pin.y, {0, 255, 0, 230},
                             float(3.0f * context.scale()));
            }
        } else if (hoveredRegion) {
            drawRegionHighlight(target, region, hoveredX, hoveredY,
                                {255, 0, 0, 80});
        }
    }

    target.popClip();
}

bool WorldPreview::handleInput(const InputEvent& e, const UIContext& context) {
    if (!enabled || !visible || !world) return false;

    navigation.setViewport(computedRect, context.scale());

    PreviewAction action = PreviewAction::None;
    bool consumed = false;
    switch (e.type) {
        case InputEvent::MouseClick:
            if (e.pressed) {
                consumed = navigation.pointerDown(float(e.x), float(e.y),
                                                  e.button, &action);
            } else {
                consumed = navigation.pointerUp(float(e.x), float(e.y),
                                                e.button, &action);
            }
            break;
        case InputEvent::MouseMove:
            consumed = navigation.pointerMove(float(e.x), float(e.y), &action);
            updateHover(e.x, e.y);
            break;
        case InputEvent::MouseWheel:
            consumed = navigation.wheel(float(e.x), float(e.y), &action);
            break;
        default:
            break;
    }

    if (action != PreviewAction::None) {
        cacheDirty = true;
        if (action == PreviewAction::ReturnedToWorld ||
            action == PreviewAction::ReturnedToRegional) {
            hoveredRegion = nullptr;
            hoveredX = -1;
            hoveredY = -1;
        }
        updateHover(e.x, e.y);
        onSelectionChanged.emit();
        if (action == PreviewAction::PlacedPin) {
            if (const auto region = navigation.pinRegion()) {
                if (region->x >= 0 && region->x < world->width &&
                    region->y >= 0 && region->y < world->height) {
                    onRegionSelected.emit(
                        world->regions[size_t(region->y) * world->width +
                                       size_t(region->x)]);
                }
            }
        }
    }

    return consumed;
}

void WorldPreview::updateHover(int mx, int my) {
    if (!world) {
        hoveredRegion = nullptr;
        hoveredX = -1;
        hoveredY = -1;
        return;
    }

    // Keeps the site-tile highlight in step with the same pointer position.
    navigation.updateHover(float(mx), float(my));

    const auto region = navigation.regionAt(float(mx), float(my));
    if (!region || region->x < 0 || region->x >= world->width ||
        region->y < 0 || region->y >= world->height) {
        hoveredRegion = nullptr;
        hoveredX = -1;
        hoveredY = -1;
        return;
    }

    const Region& current =
        world->regions[size_t(region->y) * world->width + size_t(region->x)];
    if (&current != hoveredRegion) {
        hoveredRegion = &current;
        hoveredX = region->x;
        hoveredY = region->y;
        onRegionHovered.emit(current);
    }
}

void WorldPreview::drawRegionHighlight(RenderTarget& target,
                                       const PreviewTransform& transform,
                                       int regionX, int regionZ,
                                       const Color& color) {
    if (!world && !stage) return;
    if (!transform.valid()) return;
    if (mapWidth() <= 0 || mapHeight() <= 0) return;

    const Rect view = navigation.mapRect();
    const double scale = transform.pixelsPerUnit();
    const double viewL = (double(view.x) - transform.originX()) / scale;
    const double viewR = viewL + double(view.width) / scale;
    const double viewT = (double(view.y) - transform.originZ()) / scale;
    const double viewB = viewT + double(view.height) / scale;

    const int width = mapWidth();
    const int height = mapHeight();
    const bool wrapsZ = mapWrap().wrapsZ();

    const int minKX = int(std::floor(viewL / width)) - 1;
    const int maxKX = int(std::floor(viewR / width)) + 1;
    const int minKZ = wrapsZ ? int(std::floor(viewT / height)) - 1 : 0;
    const int maxKZ = wrapsZ ? int(std::floor(viewB / height)) + 1 : 0;

    for (int kz = minKZ; kz <= maxKZ; ++kz) {
        for (int kx = minKX; kx <= maxKX; ++kx) {
            target.drawRect(transform.toScreenRect(regionX + kx * width,
                                                   regionZ + kz * height),
                            color);
        }
    }
}

void WorldPreview::drawSiteTile(RenderTarget& target, int tileX, int tileZ,
                                const Color& color, float minimumSize) {
    if ((!world && !stage) || navigation.view() != PreviewView::Site) return;
    const PreviewTransform region = navigation.regionTransform();
    if (!region.valid()) return;

    const WorldWrap wrap = mapWrap();
    const double centerX = navigation.siteCenterTileX();
    const double centerZ = navigation.siteCenterTileZ();
    const double imageX =
        wrap.enabled() ? centerX + wrap.deltaX(tileX, centerX) : tileX;
    const double imageZ =
        wrap.wrapsZ() ? centerZ + wrap.deltaZ(tileZ, centerZ) : tileZ;

    const double perTile =
        region.pixelsPerUnit() / double(WorldWrap::RegionSize);
    const Vec2 centre =
        region.toScreen((imageX + 0.5) / double(WorldWrap::RegionSize),
                        (imageZ + 0.5) / double(WorldWrap::RegionSize));
    const float size = std::max(minimumSize, float(perTile));
    target.drawRect(
        {centre.x - size * 0.5f, centre.y - size * 0.5f, size, size}, color);
}

void WorldPreview::resetRegional() {
    regional.clear();
    regionalBuilderSource = ~uint64_t(0);
    releaseRegionalTextures();
}

void WorldPreview::releaseRegionalTextures() {
    for (auto& [id, texture] : regionalTextures) {
        (void)id;
        if (bgfx::isValid(texture.handle)) bgfx::destroy(texture.handle);
    }
    regionalTextures.clear();
    for (auto handle : regionalTextureGarbage)
        if (bgfx::isValid(handle)) bgfx::destroy(handle);
    regionalTextureGarbage.clear();
    if (bgfx::isValid(regionalBaseTexture)) bgfx::destroy(regionalBaseTexture);
    regionalBaseTexture = BGFX_INVALID_HANDLE;
    regionalBaseTextureSize = {};
    regionalBaseImage = {};
    regionalBaseSource = ~uint64_t(0);
    regionalBaseScale = 0;
    regionalBaseWidth = 0;
    regionalBaseHeight = 0;
}

void WorldPreview::ensureRegional(const UIContext& context) {
    if (!world && !stage) return;
    const int regionsX = mapWidth();
    const int regionsZ = mapHeight();
    if (regionsX <= 0 || regionsZ <= 0) return;

    const Rect map = navigation.mapRect();
    if (!(map.width >= 1.0f) || !(map.height >= 1.0f)) return;

    if (regionalBuilderSource != rasterSourceId) {
        regional.clear();
        auto input = std::make_shared<RegionalInput>();
        input->world = world;
        input->stage = stage;
        if (stage) {
            input->featureSeed = stage->featureSeed;
        } else if (world) {
            input->featureSeed = world->genSettings.feature_seed;
            if (worldSymbols(context)) input->symbols = symbolData;
        }

        preview_regional::Config config;
        config.async = true;
        config.regionsPerTile = 8;
        config.samplesPerRegion = 4;
        config.logicalPixelsPerRegion =
            int(PreviewNavigation::RegionalPixelsPerRegion);
        config.maxCacheBytes = 96u << 20;
        config.prefetchRing = 1;
        regional.configure(config);
        regional.setBuilder([input](const preview_regional::BuildRequest& build,
                                    preview_raster::Image& image) {
            return buildRegionalTile(*input, build, image);
        });
        regional.setSource({regionsX, regionsZ, mapWrap(), rasterSourceId});
        regionalBuilderSource = rasterSourceId;
    }

    regional.requestView({navigation.regionalCenterX(),
                          navigation.regionalCenterZ(),
                          int(std::lround(map.width)),
                          int(std::lround(map.height)), context.scale()});
}

void WorldPreview::ensureRegionalBase(const UIContext& context) {
    if (!world && !stage) return;
    const PreviewTransform& regionTransform = navigation.regionTransform();
    if (!regionTransform.valid()) return;

    const Rect map = navigation.mapRect();
    const int scale = std::max(
        1, int(std::lround(double(PreviewNavigation::RegionalPixelsPerRegion) *
                           double(std::max(context.scale(), 0.01f)))));
    const double centerX = navigation.regionalCenterX();
    const double centerZ = navigation.regionalCenterZ();
    const int width = std::clamp(int(std::lround(map.width * 0.30f)), 32, 320);
    const int height =
        std::max(1, int(std::lround(double(width) * double(map.height) /
                                    double(std::max(map.width, 1.0f)))));

    const double quantX = std::round(centerX * 4.0) * 0.25;
    const double quantZ = std::round(centerZ * 4.0) * 0.25;
    if (regionalBaseSource == rasterSourceId && regionalBaseScale == scale &&
        regionalBaseWidth == width && regionalBaseHeight == height &&
        regionalBaseCenterX == quantX && regionalBaseCenterZ == quantZ &&
        bgfx::isValid(regionalBaseTexture))
        return;

    const double viewScale = regionTransform.pixelsPerUnit();
    const double viewLeft =
        (double(map.x) - regionTransform.originX()) / viewScale;
    const double viewTop =
        (double(map.y) - regionTransform.originZ()) / viewScale;
    const double viewRight =
        (double(map.x + map.width) - regionTransform.originX()) / viewScale;
    const double viewBottom =
        (double(map.y + map.height) - regionTransform.originZ()) / viewScale;
    preview_raster::Request request;
    request.regionsX = mapWidth();
    request.regionsZ = mapHeight();
    request.wrap = mapWrap();
    // One extra region of coarse coverage keeps drag frames filled while the
    // quantized centre catches up and the first readable tiles arrive.
    request.x0 = viewLeft - 1.0;
    request.z0 = viewTop - 1.0;
    request.x1 = viewRight + 1.0;
    request.z1 = viewBottom + 1.0;
    request.pixelWidth = width;
    request.pixelHeight = height;
    request.outline = false;
    request.drawSymbols = false;
    request.samplesPerRegion = 2;
    RegionalInput input;
    input.world = world;
    input.stage = stage;
    configureCellSource(request, input, false);
    if (!request.cellAt) return;

    regionalBaseImage = preview_raster::rasterize(request);
    regionalBaseSource = rasterSourceId;
    regionalBaseScale = scale;
    regionalBaseWidth = width;
    regionalBaseHeight = height;
    regionalBaseCenterX = quantX;
    regionalBaseCenterZ = quantZ;
    regionalBaseX0 = request.x0;
    regionalBaseZ0 = request.z0;
    regionalBaseX1 = request.x1;
    regionalBaseZ1 = request.z1;
    if (regionalBaseImage.empty()) return;

    if (bgfx::isValid(regionalBaseTexture) &&
        (regionalBaseTextureSize.x != uint32_t(width) ||
         regionalBaseTextureSize.y != uint32_t(height))) {
        bgfx::destroy(regionalBaseTexture);
        regionalBaseTexture = BGFX_INVALID_HANDLE;
    }
    if (!bgfx::isValid(regionalBaseTexture)) {
        regionalBaseTexture =
            bgfx::createTexture2D(uint16_t(width), uint16_t(height), false, 1,
                                  bgfx::TextureFormat::RGBA8,
                                  BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
        regionalBaseTextureSize = {uint32_t(width), uint32_t(height)};
    }
    if (!bgfx::isValid(regionalBaseTexture)) return;
    bgfx::updateTexture2D(regionalBaseTexture, 0, 0, 0, 0, uint16_t(width),
                          uint16_t(height),
                          bgfx::copy(regionalBaseImage.rgba.data(),
                                     uint32_t(regionalBaseImage.rgba.size())));
}

void WorldPreview::buildRegionalTextures(const UIContext& context) {
    (void)context;
    // Handles queued for removal were already drawn in an earlier frame; the
    // renderer has submitted those commands by now.
    for (auto handle : regionalTextureGarbage)
        if (bgfx::isValid(handle)) bgfx::destroy(handle);
    regionalTextureGarbage.clear();

    const preview_regional::Plan& plan = regional.plan();
    const auto upload = [&](const preview_regional::Placement& placement) {
        uint64_t serial = 0;
        const auto image = regional.tile(placement.id, &serial);
        if (!image || image->empty()) return;
        RegionalTexture& slot = regionalTextures[placement.id];
        const Vec2u size{uint32_t(image->width), uint32_t(image->height)};
        if (bgfx::isValid(slot.handle) && slot.serial == serial &&
            slot.size == size)
            return;
        if (bgfx::isValid(slot.handle)) bgfx::destroy(slot.handle);
        slot.handle =
            bgfx::createTexture2D(uint16_t(size.x), uint16_t(size.y), false, 1,
                                  bgfx::TextureFormat::RGBA8,
                                  BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
        slot.size = size;
        slot.serial = serial;
        if (!bgfx::isValid(slot.handle)) return;
        bgfx::updateTexture2D(
            slot.handle, 0, 0, 0, 0, uint16_t(size.x), uint16_t(size.y),
            bgfx::copy(image->rgba.data(), uint32_t(image->rgba.size())));
    };

    for (const auto& placement : plan.visible) upload(placement);
    for (const auto& placement : plan.prefetch) upload(placement);

    // Evicted images release their GPU copies at the next frame.
    for (auto it = regionalTextures.begin(); it != regionalTextures.end();) {
        if (regional.hasTile(it->first)) {
            ++it;
            continue;
        }
        if (bgfx::isValid(it->second.handle))
            regionalTextureGarbage.push_back(it->second.handle);
        it = regionalTextures.erase(it);
    }
}

void WorldPreview::drawRegional(RenderTarget& target,
                                const UIContext& context) {
    ensureRegional(context);
    ensureRegionalBase(context);
    buildRegionalTextures(context);

    const Rect map = navigation.mapRect();
    const PreviewTransform& region = navigation.regionTransform();
    if (!region.valid()) return;

    target.pushClip(map);
    if (bgfx::isValid(regionalBaseTexture) && !regionalBaseImage.empty()) {
        const Rect rect = region.toScreenRect(regionalBaseX0, regionalBaseZ0,
                                              regionalBaseX1 - regionalBaseX0,
                                              regionalBaseZ1 - regionalBaseZ0);
        target.drawTexture(rect,
                           {0, 0, float(regionalBaseTextureSize.x),
                            float(regionalBaseTextureSize.y)},
                           regionalBaseTexture, regionalBaseTextureSize);
    }

    const preview_regional::Plan& plan = regional.plan();
    for (const auto& placement : plan.visible) {
        const auto it = regionalTextures.find(placement.id);
        if (it == regionalTextures.end() || !bgfx::isValid(it->second.handle))
            continue;
        const Rect rect = region.toScreenRect(
            placement.regionX, placement.regionZ, double(placement.regionsW),
            double(placement.regionsH));
        target.drawTexture(
            rect, {0, 0, float(it->second.size.x), float(it->second.size.y)},
            it->second.handle, it->second.size);
    }

    if (debugHighlight && hoveredRegion) {
        drawRegionHighlight(target, region, hoveredX, hoveredY,
                            {255, 0, 0, 80});
    }
    target.popClip();
}

void WorldPreview::resetSite() {
    site.clear();
    siteBuilderSource = ~uint64_t(0);
    siteBuilderSymbols = ~uint64_t(0);
    releaseSiteTexture();
    siteSymbolData.reset();
    siteSymbolSource = ~uint64_t(0);
    siteSymbolCenterX = 0.0;
    siteSymbolCenterZ = 0.0;
    siteSymbolFootprint = 0;
}

void WorldPreview::releaseSiteTexture() {
    if (bgfx::isValid(siteTexture)) bgfx::destroy(siteTexture);
    siteTexture = BGFX_INVALID_HANDLE;
    siteTextureSize = {};
    siteTextureSerial = 0;
}

const preview_symbols::Data* WorldPreview::siteSymbols(
    const UIContext& context) {
    if (!world) return nullptr;
    if (!worldSymbols(context)) return nullptr;

    const double centerX = navigation.siteCenterTileX();
    const double centerZ = navigation.siteCenterTileZ();
    const int footprint = navigation.siteFootprintTiles();
    if (siteSymbolData && siteSymbolSource == rasterSourceId &&
        siteSymbolCenterX == centerX && siteSymbolCenterZ == centerZ &&
        siteSymbolFootprint == footprint)
        return siteSymbolData.get();

    siteSymbolSource = rasterSourceId;
    siteSymbolCenterX = centerX;
    siteSymbolCenterZ = centerZ;
    siteSymbolFootprint = footprint;

    if (!context.assets || !treeTable || treeTable->empty() ||
        !world->hydrology) {
        siteSymbolData = symbolData;
        return siteSymbolData.get();
    }

    auto data = std::make_shared<preview_symbols::Data>(*symbolData);
    const WorldWrap wrap = mapWrap();
    const auto imageX = [&](double x) {
        return wrap.enabled() ? centerX + wrap.deltaX(x, centerX) : x;
    };
    const auto imageZ = [&](double z) {
        return wrap.wrapsZ() ? centerZ + wrap.deltaZ(z, centerZ) : z;
    };

    // Re-anchor shared river paths and landmark crowns to the copy nearest
    // this site, so a visit across a seam shows the same geography as the
    // regional map did.
    for (auto& path : data->rivers) {
        if (path.points.empty()) continue;
        const double shiftX = imageX(double(path.points.front().x)) -
                              double(path.points.front().x);
        const double shiftZ = imageZ(double(path.points.front().z)) -
                              double(path.points.front().z);
        for (auto& point : path.points) {
            point.x = float(double(point.x) + shiftX);
            point.z = float(double(point.z) + shiftZ);
        }
    }
    for (auto& mark : data->landmarkTrees) {
        mark.x = imageX(mark.x);
        mark.z = imageZ(mark.z);
    }

    // The site footprint plus one region of overhang for crowns that reach
    // in from outside. Canonical regions are visited once even when a tiny
    // wrapped world repeats inside this window.
    const double half = double(footprint) * 0.5;
    const double margin = double(WorldWrap::RegionSize);
    const int64_t firstX = int64_t(
        std::floor((centerX - half - margin) / double(WorldWrap::RegionSize)));
    const int64_t lastX = int64_t(
        std::ceil((centerX + half + margin) / double(WorldWrap::RegionSize)));
    const int64_t firstZ = int64_t(
        std::floor((centerZ - half - margin) / double(WorldWrap::RegionSize)));
    const int64_t lastZ = int64_t(
        std::ceil((centerZ + half + margin) / double(WorldWrap::RegionSize)));

    std::vector<Vec2u> regions;
    for (int64_t rz = firstZ; rz <= lastZ; ++rz) {
        if (!wrap.wrapsZ() && (rz < 0 || rz >= world->height)) continue;
        for (int64_t rx = firstX; rx <= lastX; ++rx) {
            if (!wrap.enabled() && (rx < 0 || rx >= world->width)) continue;
            const int cx = int(wrap.enabled() ? wrap.wrapRegion(rx) : rx);
            const int cz = int(wrap.wrapsZ() ? wrap.wrapRegionZ(rz) : rz);
            const bool seen = std::any_of(
                regions.begin(), regions.end(),
                [&](Vec2u v) { return int(v.x) == cx && int(v.y) == cz; });
            if (!seen) regions.push_back({uint32_t(cx), uint32_t(cz)});
        }
    }

    const uint32_t seed = treeGenerationSeed(*world);
    for (const Vec2u region : regions) {
        const TerrainNeighborhood terrain =
            TerrainNeighborhood::capture(*world, region, *context.assets);
        std::vector<TreeLandmark> near;
        if (landmarkSites) {
            for (const auto& site : *landmarkSites) {
                const int64_t siteRegionX = site.x / WorldWrap::RegionSize;
                const int64_t siteRegionZ = site.z / WorldWrap::RegionSize;
                const int64_t dx = wrap.enabled()
                                       ? wrap.deltaRegion(siteRegionX, region.x)
                                       : siteRegionX - int64_t(region.x);
                const int64_t dz =
                    wrap.wrapsZ() ? wrap.deltaRegionZ(siteRegionZ, region.y)
                                  : siteRegionZ - int64_t(region.y);
                if (std::abs(dx) <= 2 && std::abs(dz) <= 2)
                    near.push_back(site);
            }
        }

        RegionTreesInput input{treeTable.get(), &terrain, region, seed, &near};
        const auto billboards = regionBillboards(input);
        const Region& cell =
            world->regions[size_t(region.y) * size_t(world->width) +
                           size_t(region.x)];
        const bool conifer = cell.biome == BiomeType::POLAR ||
                             cell.biome == BiomeType::TUNDRA ||
                             cell.temperature_c < 5.0f || cell.height > 0.68f;
        for (const auto& tree : billboards) {
            const double age =
                (save_catalog::NewWorldStartDay - double(tree.birthDay)) *
                soil_quality::growthRate(tree.soilQuality);
            if (age <= 0.0 || age >= double(tree.lifespan)) continue;
            const double progress = std::clamp(
                age / std::max(1.0, double(tree.maturity)), 0.0, 1.0);
            const float growth =
                float(1.0 - std::pow(1.0 - progress, double(tree.curve)));
            if (growth < 0.2f) continue;
            const float radius = tree.crown * growth;
            if (!(radius > 0.0f)) continue;
            data->trees.push_back({imageX(double(tree.x)),
                                   imageZ(double(tree.z)), radius, conifer});
        }
    }

    siteSymbolData = std::move(data);
    return siteSymbolData.get();
}

void WorldPreview::ensureSite(const UIContext& context) {
    if (!world && !stage) return;
    const int regionsX = mapWidth();
    const int regionsZ = mapHeight();
    if (regionsX <= 0 || regionsZ <= 0) return;
    if (navigation.siteFootprintTiles() <= 0) return;

    if (world) siteSymbols(context);

    if (siteBuilderSource != rasterSourceId ||
        siteBuilderSymbols != siteSymbolSource) {
        site.clear();
        auto input = std::make_shared<RegionalInput>();
        input->world = world;
        input->stage = stage;
        if (stage) {
            input->featureSeed = stage->featureSeed;
        } else if (world) {
            input->featureSeed = world->genSettings.feature_seed;
            input->symbols = siteSymbolData;
        }

        preview_site::Config config;
        config.async = true;
        config.initialSamplesPerRegion = 16;
        config.maxSamplesPerRegion = WorldWrap::RegionSize;
        config.maxImageSide = 2048;
        site.configure(config);
        site.setBuilder([input](const preview_site::BuildRequest& build,
                                preview_raster::Image& image) {
            return buildSiteImage(*input, build, image);
        });
        site.setSource({regionsX, regionsZ, mapWrap(), rasterSourceId});
        siteBuilderSource = rasterSourceId;
        siteBuilderSymbols = siteSymbolSource;
    }

    const Rect area = navigation.viewport();
    site.requestView(
        {navigation.siteCenterTileX(), navigation.siteCenterTileZ(),
         navigation.siteFootprintTiles(), int(std::lround(area.width)),
         int(std::lround(area.height)), context.scale()});
}

void WorldPreview::buildSiteTexture(const UIContext& context) {
    (void)context;
    uint64_t serial = 0;
    const auto image = site.image(&serial);
    if (!image || image->empty()) return;
    const Vec2u size{uint32_t(image->width), uint32_t(image->height)};
    if (bgfx::isValid(siteTexture) && siteTextureSerial == serial &&
        siteTextureSize == size)
        return;

    if (bgfx::isValid(siteTexture) && siteTextureSize != size) {
        bgfx::destroy(siteTexture);
        siteTexture = BGFX_INVALID_HANDLE;
    }
    if (!bgfx::isValid(siteTexture)) {
        siteTexture =
            bgfx::createTexture2D(uint16_t(size.x), uint16_t(size.y), false, 1,
                                  bgfx::TextureFormat::RGBA8,
                                  BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
        siteTextureSize = size;
    }
    if (!bgfx::isValid(siteTexture)) return;
    bgfx::updateTexture2D(
        siteTexture, 0, 0, 0, 0, uint16_t(size.x), uint16_t(size.y),
        bgfx::copy(image->rgba.data(), uint32_t(image->rgba.size())));
    siteTextureSerial = serial;
}

void WorldPreview::drawSite(RenderTarget& target, const UIContext& context) {
    ensureSite(context);
    buildSiteTexture(context);

    const Rect map = navigation.mapRect();
    if (!(map.width >= 1.0f) || !(map.height >= 1.0f)) return;

    target.pushClip(map);
    if (bgfx::isValid(siteTexture)) {
        target.drawTexture(
            map, {0, 0, float(siteTextureSize.x), float(siteTextureSize.y)},
            siteTexture, siteTextureSize);
    }

    if (debugHighlight) {
        if (navigation.hoverTileValid()) {
            const Vec2i tile = navigation.hoverTile();
            drawSiteTile(target, tile.x, tile.y, {255, 0, 0, 90}, 1.0f);
        }
        if (navigation.hasPin()) {
            const Vec2i pin = navigation.pinTile();
            drawSiteTile(target, pin.x, pin.y, {0, 255, 0, 230},
                         float(3.0f * context.scale()));
        }
    }
    target.popClip();
}

void WorldPreview::releaseRasterTexture() {
    if (bgfx::isValid(rasterTexture)) bgfx::destroy(rasterTexture);
    rasterTexture = BGFX_INVALID_HANDLE;
    rasterTextureSize = {};
}

void WorldPreview::ensureRaster(const UIContext& context) {
    if (!world && !stage) return;
    if (stage && stage->isWaterFrame()) return;

    const Rect rect = navigation.mapRect();
    if (!(rect.width >= 1.0f) || !(rect.height >= 1.0f)) return;

    // Keep the cached image stable across small resizes. The long side is
    // quantized to 32 pixels so dragging a window does not resample terrain
    // on every frame.
    const float uiScale = std::max(1.0f, context.scale());
    const float longest = std::max(rect.width, rect.height) * uiScale;
    int target = std::clamp(int(std::lround(longest)), 64, 1024);
    target = ((target + 31) / 32) * 32;
    const float aspect = rect.width / std::max(rect.width, rect.height);
    const float inverseAspect = rect.height / std::max(rect.width, rect.height);
    const int width = std::max(1, int(std::lround(target * aspect)));
    const int height = std::max(1, int(std::lround(target * inverseAspect)));

    if (!rasterBuilt || rasterBuiltSource != rasterSourceId ||
        width != rasterWidth || height != rasterHeight) {
        buildRaster(width, height, context);
    }
}

const preview_symbols::Data* WorldPreview::worldSymbols(
    const UIContext& context) {
    if (!world) return nullptr;
    if (symbolSourceId == rasterSourceId) return symbolData.get();
    if (!context.assets) return nullptr;
    symbolSourceId = rasterSourceId;

    auto data = std::make_shared<preview_symbols::Data>();
    if (!treeTable)
        treeTable = std::make_shared<const TreeSpeciesTable>(*context.assets);

    // Massive trees have no billboards; the atlas gives them one generic
    // world-anchored silhouette sized from the species' ground footprint.
    landmarkSites.reset();
    if (treeTable && !treeTable->empty() && world->hydrology) {
        auto sites =
            placeTreeLandmarks(*treeTable, *world, treeGenerationSeed(*world));
        landmarkSites =
            std::make_shared<const std::vector<TreeLandmark>>(std::move(sites));
        for (const auto& site : *landmarkSites) {
            const TreeSpeciesRule* rule = treeTable->find(site.species);
            if (!rule) continue;
            data->landmarkTrees.push_back(
                {double(site.x), double(site.z), rule->species.extent()});
        }
    }

    if (world->hydrology) {
        const auto spans = world->hydrology->previewRiverSegments();
        std::vector<preview_symbols::RiverSegmentInput> segments;
        segments.reserve(spans.size());
        for (const auto& span : spans)
            segments.push_back({span.fromX, span.fromZ, span.toX, span.toZ,
                                span.radius0, span.radius1, span.reach});
        data->rivers =
            preview_symbols::stitchRiverPaths(segments, world->wrap());
    }

    symbolData = std::move(data);
    return symbolData.get();
}

bool WorldPreview::buildRaster(int width, int height,
                               const UIContext& context) {
    if (width <= 0 || height <= 0) return false;
    const int regionsX = mapWidth();
    const int regionsZ = mapHeight();
    if (regionsX <= 0 || regionsZ <= 0) return false;

    preview_raster::Request request;
    request.regionsX = regionsX;
    request.regionsZ = regionsZ;
    request.wrap = mapWrap();
    request.x0 = 0.0;
    request.z0 = 0.0;
    request.x1 = double(regionsX);
    request.z1 = double(regionsZ);
    request.pixelWidth = width;
    request.pixelHeight = height;
    request.maxRefinedPixels = world ? 4096 : 0;
    request.refineSamplesPerAxis = 3;
    request.drawSymbols = true;
    if (stage) {
        request.featureSeed = stage->featureSeed;
    } else if (world) {
        request.featureSeed = world->genSettings.feature_seed;
        request.symbols = worldSymbols(context);
    }

    if (stage) {
        if (!stage->hasCells() ||
            stage->cells.size() != size_t(stage->width) * size_t(stage->height))
            return false;
        const PreviewStage* source = stage.get();
        const int mapW = stage->width;
        const int mapH = stage->height;
        const bool wrapsZ = stage->wrapZ;
        request.cellAt = [source, mapW, mapH, wrapsZ](int x, int z) {
            const int cx = int(WorldWrap::mod(x, mapW));
            const int cz = wrapsZ ? int(WorldWrap::mod(z, mapH))
                                  : std::clamp(z, 0, mapH - 1);
            return source->cells[size_t(cz) * size_t(mapW) + size_t(cx)];
        };
    } else {
        if (!world || world->regions.size() !=
                          size_t(world->width) * size_t(world->height))
            return false;
        const World* source = world;
        const bool publishedWater =
            world->previewWater.size() == world->regions.size();
        request.cellAt = [source, publishedWater](int x, int z) {
            PreviewCell cell;
            const Region& region =
                source->regions[size_t(z) * size_t(source->width) + size_t(x)];
            cell.height = region.height;
            cell.humidity = region.humidity;
            cell.temperatureC = region.temperature_c;
            cell.landHeightSeaM = region.land_height_sea_m;
            cell.landHeightM = region.land_height_m;
            cell.features = uint32_t(region.features);
            cell.biome = int8_t(region.biome);
            cell.land = int8_t(region.land);
            cell.vegetation = int8_t(region.vegetation);
            cell.riverFlow = int8_t(region.river.flow);
            cell.riverStrength = region.river.strength;
            if (region.previewRiver) cell.flags |= PreviewCell::PreviewRiver;
            const bool wet =
                publishedWater
                    ? source->previewWater[size_t(z) * size_t(source->width) +
                                           size_t(x)] != 0
                    : region.land == LandType::DEEP_WATER ||
                          region.land == LandType::WATER ||
                          region.land == LandType::SHORE;
            if (wet) cell.flags |= PreviewCell::Wet;
            return cell;
        };

        // Exact shoreline probes use the generated region surface and the
        // connected water masks the hydrology pass already published. This is
        // cheap enough for the fitted atlas: no 5x5 terrain capture per probe.
        if (world->hydrology) {
            const World* source = world;
            request.tileAt = [source](int64_t x, int64_t z) {
                preview_raster::TileSample sample;
                const int64_t regionX = x / WorldWrap::RegionSize;
                const int64_t regionZ = z / WorldWrap::RegionSize;
                const size_t index =
                    size_t(regionZ) * size_t(source->width) + size_t(regionX);
                if (index >= source->regions.size()) return sample;
                const Region& region = source->regions[index];
                sample.groundY = region.land_height_m;
                const auto water = source->hydrology->previewWaterAt(
                    int(x), int(z), sample.groundY);
                sample.wet = water.wet();
                sample.waterSurfaceY = water.wet() ? water.surfaceY : -1;
                return sample;
            };
        }
    }

    preview_raster::Image image = preview_raster::rasterize(request);
    rasterBuiltSource = rasterSourceId;
    rasterWidth = width;
    rasterHeight = height;
    rasterBuilt = true;
    rasterImage = std::move(image);
    if (rasterImage.empty()) return false;

    if (!bgfx::isValid(rasterTexture) ||
        rasterTextureSize.x != uint32_t(width) ||
        rasterTextureSize.y != uint32_t(height)) {
        releaseRasterTexture();
        rasterTexture =
            bgfx::createTexture2D(uint16_t(width), uint16_t(height), false, 1,
                                  bgfx::TextureFormat::RGBA8,
                                  BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
        rasterTextureSize = {uint32_t(width), uint32_t(height)};
    }
    if (!bgfx::isValid(rasterTexture)) return false;

    const uint32_t byteCount = uint32_t(rasterImage.rgba.size());
    bgfx::updateTexture2D(rasterTexture, 0, 0, 0, 0, uint16_t(width),
                          uint16_t(height),
                          bgfx::copy(rasterImage.rgba.data(), byteCount));
    return true;
}

void WorldPreview::buildCache(RenderTarget& target) {
    const int w = mapWidth();
    const int h = mapHeight();
    if (w <= 0 || h <= 0) return;
    if (stage) {
        if (!stage->hasCells() || stage->cells.size() != size_t(w) * size_t(h))
            return;
    } else if (!world || world->previewWater.size() != world->regions.size()) {
        return;
    }

    const PreviewTransform p = navigation.regionTransform();
    if (!p.valid()) return;
    const float scale = float(p.pixelsPerUnit());
    const float zoom = scale;

    terrain_verts.resize(0);
    terrain_indices.resize(0);

    const Rect view = navigation.mapRect();
    const float margin = 2.0f;
    const float viewL =
        float((double(view.x) - p.originX()) / p.pixelsPerUnit()) - margin;
    const float viewT =
        float((double(view.y) - p.originZ()) / p.pixelsPerUnit()) - margin;
    const float viewR =
        viewL + float(double(view.width) / p.pixelsPerUnit()) + margin * 2.0f;
    const float viewB =
        viewT + float(double(view.height) / p.pixelsPerUnit()) + margin * 2.0f;

    const int step = zoom > 15.f   ? 1
                     : zoom > 10.f ? 2
                     : zoom > 5.f  ? 3
                     : zoom > 3.5f ? 4
                     : zoom > 2.f  ? 5
                     : zoom > 1.f  ? 6
                                   : 7;
    const int cols = (w + step - 1) / step;
    const int rows = (h + step - 1) / step;

    struct CellView {
        float height;
        float humidity;
        float temperatureC;
        uint32_t features;
        int8_t land;
        bool wet;
    };
    const auto cellAt = [&](int x, int z) -> CellView {
        const int cx = WorldWrap::mod(x, w);
        const int cz = std::clamp(z, 0, h - 1);
        const size_t i = size_t(cz) * size_t(w) + size_t(cx);
        if (stage) {
            const PreviewCell& cell = stage->cells[i];
            return {cell.height,   cell.humidity, cell.temperatureC,
                    cell.features, cell.land,     cell.wet()};
        }
        const Region& region = world->regions[i];
        return {region.height,        region.humidity,
                region.temperature_c, uint32_t(region.features),
                int8_t(region.land),  world->previewWater[i] != 0};
    };
    const auto isWater = [&](int x, int z) {
        const int x0 = (x % cols) * step;
        const int z0 = std::min(z, rows - 1) * step;
        int wet = 0;
        const int x1 = std::min(x0 + step, w), z1 = std::min(z0 + step, h);
        for (int row = z0; row < z1; ++row)
            for (int col = x0; col < x1; ++col)
                wet += cellAt(col, row).wet ? 1 : 0;
        return wet * 2 >= (x1 - x0) * (z1 - z0);
    };
    const float minTemp = mapMinTemp();
    const float maxTemp = mapMaxTemp();
    const float tempRange = std::max(maxTemp - minTemp, 1e-6f);
    const auto polygon = [&](std::span<const Vec2> points, float imageX,
                             bool water) {
        const auto base = uint32_t(terrain_verts.size());
        for (const auto& point : points) {
            const int x = int(std::floor(point.x)),
                      z = int(std::floor(point.y));
            const CellView cell = cellAt(x, z);
            const float fx = point.x - x, fz = point.y - z;
            const float diagonal = cellAt(x + 1, z + 1).height;
            const float height =
                fx > fz
                    ? (1 - fx) * cell.height +
                          (fx - fz) * cellAt(x + 1, z).height + fz * diagonal
                    : (1 - fz) * cell.height +
                          (fz - fx) * cellAt(x, z + 1).height + fx * diagonal;
            const int biome =
                cell.land == int8_t(LandType::DEPRESSION)                 ? -255
                : (cell.features & uint32_t(FeatureMask::ICE_SHEET)) != 0 ? 250
                : (cell.features & uint32_t(FeatureMask::SEA_ICE)) != 0   ? 220
                : (cell.features & uint32_t(FeatureMask::DESERT_DUNES)) != 0
                    ? 100
                    : 0;
            const float temperature =
                std::clamp((cell.temperatureC - minTemp) / tempRange, 0.f, 1.f);
            const float worldX = point.x + imageX;
            terrain_verts.emplace_back(
                worldX, point.y, 0, worldX, point.y, biome / 255.f,
                uint8_t(cell.humidity * 255.f) / 255.f,
                uint8_t(temperature * 255.f) / 255.f,
                water ? std::min(height, .499f) : std::max(height, .5f));
        }
        for (uint32_t i = 1; i + 1 < points.size(); ++i)
            terrain_indices.insert(terrain_indices.end(),
                                   {base, base + i, base + i + 1});
    };

    // March only cells intersecting the viewport, independently for each
    // visible image of the cylindrical map. Match vertices at the X seam
    // even when the selected grid step doesn't divide the world width.
    const int firstZ = std::max(0, int(std::floor(viewT / step)));
    const int endZ = std::min(rows, int(std::ceil(viewB / step)));
    for (int image = int(std::floor(viewL / w));
         image <= int(std::floor(viewR / w)); ++image) {
        const float imageX = float(image) * w;
        const int firstX =
            std::max(0, int(std::floor((viewL - imageX) / step)));
        const int endX =
            std::min(cols, int(std::ceil((viewR - imageX) / step)));
        if (endX <= firstX || endZ <= firstZ) continue;
        const int pitch = endX - firstX + 1;
        std::vector<uint8_t> water((endZ - firstZ + 1) * pitch);
        for (int z = firstZ; z <= endZ; ++z)
            for (int x = firstX; x <= endX; ++x)
                water[(z - firstZ) * pitch + x - firstX] = isWater(x, z);

        for (int z = firstZ; z < endZ; ++z)
            for (int x = firstX; x < endX; ++x) {
                const int i = (z - firstZ) * pitch + x - firstX;
                const std::array<bool, 4> wet{
                    bool(water[i]), bool(water[i + 1]),
                    bool(water[i + pitch + 1]), bool(water[i + pitch])};
                const float x0 = float(x * step), z0 = float(z * step);
                const float x1 = float(std::min((x + 1) * step, w));
                const float z1 = float(std::min((z + 1) * step, h));
                const std::array<Vec2, 4> corners{
                    {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}}};
                const std::array<Vec2, 4> mids{{{(x0 + x1) / 2, z0},
                                                {x1, (z0 + z1) / 2},
                                                {(x0 + x1) / 2, z1},
                                                {x0, (z0 + z1) / 2}}};
                for (const bool fillWater : {true, false}) {
                    const bool saddle = wet[0] == wet[2] && wet[1] == wet[3] &&
                                        wet[0] != wet[1];
                    std::array<Vec2, 6> points;
                    size_t count = 0;
                    for (int k = 0; k < 4; ++k) {
                        if (fillWater && saddle) {
                            if (wet[k]) {
                                const std::array triangle{corners[k], mids[k],
                                                          mids[(k + 3) % 4]};
                                polygon(triangle, imageX, true);
                            }
                        } else {
                            if (wet[k] == fillWater)
                                points[count++] = corners[k];
                            if (wet[k] != wet[(k + 1) % 4])
                                points[count++] = mids[k];
                        }
                    }
                    if (count >= 3)
                        polygon(std::span(points).first(count), imageX,
                                fillWater);
                }
            }
    }

    river_verts.clear();
    river_indices.clear();
    const RiverMesh* rivers =
        stage ? stage->rivers.get() : (world ? &world->riverMesh : nullptr);
    if (zoom > 4.0f && rivers && !rivers->chunks.empty()) {
        const RiverMesh& rm = *rivers;

        int minCX = int(std::floor(viewL / rm.chunk_size.x)) - 1;
        int maxCX = int(std::floor(viewR / rm.chunk_size.x)) + 1;

        int minCY = int(std::floor(viewT / rm.chunk_size.y)) - 1;
        int maxCY = int(std::floor(viewB / rm.chunk_size.y)) + 1;

        minCY = std::max(0, minCY);
        maxCY = std::min(rm.chunks_y - 1, maxCY);

        auto wrapChunkX = [&](int cx) {
            int m = cx % rm.chunks_x;
            if (m < 0) m += rm.chunks_x;
            return m;
        };

        auto chunkWorldRect = [&](int cx, int cy) {
            int tileIndex = int(std::floor(float(cx) / float(rm.chunks_x)));
            float worldOffsetX = float(tileIndex) * w;
            int wrappedCX = ((cx % rm.chunks_x) + rm.chunks_x) % rm.chunks_x;

            return Rect{float(wrappedCX * rm.chunk_size.x) + worldOffsetX,
                        float(cy * rm.chunk_size.y), float(rm.chunk_size.x),
                        float(rm.chunk_size.y)};
        };

        size_t approxChunkCount = (maxCX - minCX + 1) * (maxCY - minCY + 1);
        river_verts.reserve(approxChunkCount * 256);
        river_indices.reserve(approxChunkCount * 384);

        for (int cy = minCY; cy <= maxCY; ++cy) {
            for (int cx = minCX; cx <= maxCX; ++cx) {
                int wrappedCX = wrapChunkX(cx);

                const RiverChunk& chunk = rm.getChunk(wrappedCX, cy);

                if (chunk.vertices.empty()) {
                    continue;
                }

                int tileIndex = int(std::floor(float(cx) / float(rm.chunks_x)));
                float offsetXWorld = float(tileIndex) * w;

                // chunk-level culling (важно)
                Rect cb = chunkWorldRect(cx, cy);
                if (cb.x > viewR || cb.x + cb.width < viewL || cb.y > viewB ||
                    cb.y + cb.height < viewT)
                    continue;
                for (size_t t = 0; t + 2 < chunk.vertices.size(); t += 3) {
                    const auto& a = chunk.vertices[t + 0];
                    const auto& b = chunk.vertices[t + 1];
                    const auto& c = chunk.vertices[t + 2];

                    float ax = a.x + offsetXWorld;
                    float bx = b.x + offsetXWorld;
                    float cx = c.x + offsetXWorld;

                    float txMin = std::min(std::min(ax, bx), cx);
                    float txMax = std::max(std::max(ax, bx), cx);
                    float tyMin = std::min(std::min(a.y, b.y), c.y);
                    float tyMax = std::max(std::max(a.y, b.y), c.y);

                    if (txMax < viewL || txMin > viewR || tyMax < viewT ||
                        tyMin > viewB)
                        continue;

                    uint32_t baseIndex = (uint32_t)river_verts.size();

                    river_verts.push_back({ax, a.y, a.z, ax, a.y, a.placeholder,
                                           a.flow, a.side, a.height});

                    river_verts.push_back({bx, b.y, b.z, bx, b.y, b.placeholder,
                                           b.flow, b.side, b.height});

                    river_verts.push_back({cx, c.y, c.z, cx, c.y, c.placeholder,
                                           c.flow, c.side, c.height});

                    river_indices.push_back(baseIndex + 0);
                    river_indices.push_back(baseIndex + 1);
                    river_indices.push_back(baseIndex + 2);
                }
            }
        }
    }

    if (!terrain_verts.empty()) {
        terrainMesh.update(terrain_verts.data(), terrain_verts.size(),
                           terrain_indices.data(), terrain_indices.size());
    }
    if (!river_verts.empty()) {
        riverMesh.update(river_verts.data(), river_verts.size(),
                         river_indices.data(), river_indices.size());
    }
}

WorldPreview::~WorldPreview() {
    resetRegional();
    resetSite();
    releaseRasterTexture();
}

WorldPreview::WorldPreview(const UIContext& context) {
    terrainMesh.initDynamic<TerrainVertex>(context.renderer, 2048, 2048 * 3);
    riverMesh.initDynamic<RiverVertex>(context.renderer, 1024, 1024 * 3);
    u_zoom.initFloat("u_zoom", 1.0f);
    u_time.initFloat("u_time", context.platform->getTimeMs() / 1000.0f);
    u_min_temp_c.initFloat("u_min_temp_c", 0);
    u_max_temp_c.initFloat("u_max_temp_c", 0);
    u_world_width.initFloat("u_world_width", 0);

    terrain_verts.reserve(10000);
    terrain_indices.reserve(15000);

    river_verts.reserve(1000);
    river_indices.reserve(500);
}

std::optional<const Region*> WorldPreview::getSelectedRegion() {
    if (!world) return std::nullopt;
    const auto region = navigation.pinRegion();
    if (!region) return std::nullopt;
    if (region->x < 0 || region->x >= world->width || region->y < 0 ||
        region->y >= world->height)
        return std::nullopt;
    return &world
                ->regions[size_t(region->y) * world->width + size_t(region->x)];
}

std::optional<Vec2u> WorldPreview::getSelectedTile() const {
    if (!world || !navigation.hasPin()) return std::nullopt;
    Vec2i tile = navigation.pinTile();
    const WorldWrap wrap = mapWrap();
    if (wrap.enabled()) tile.x = int(wrap.wrapTile(tile.x));
    if (wrap.wrapsZ()) tile.y = int(wrap.wrapTileZ(tile.y));
    if (tile.x < 0 || tile.y < 0) return std::nullopt;
    return Vec2u{uint32_t(tile.x), uint32_t(tile.y)};
}
