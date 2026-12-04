#include "world_preview.hpp"

#include <algorithm>
#include <cmath>

#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/save_catalog.hpp"
#include "world/save/world_meta.hpp"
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

// Immutable inputs owned by the atlas worker for one generation. `world` and
// the stage stay alive because the creation state keeps the preview world and
// the atlas joins before either is replaced.
struct AtlasInput {
    const World* world = nullptr;
    std::shared_ptr<const PreviewStage> stage;
    IAssets* assets = nullptr;
    uint32_t featureSeed = 0;
    std::shared_ptr<anym::measure::Trace> trace;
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
            return source->cellAt(cx, cz);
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
        WaterSurface water = source->hydrology->previewWaterAt(
            int(x), int(z), sample.groundY,
            exactWaterFallback &&
                source->generatorVersion >= WorldMeta::WideRiverVersion &&
                std::max(source->width, source->height) > 512);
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
    request.spatialSymbols = true;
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
    request.spatialSymbols = true;
    configureCellSource(request, input);
    if (!request.cellAt) return false;

    out = preview_raster::rasterize(request);
    return !out.empty();
}

preview_atlas::Output buildAtlasFrame(const AtlasInput& input,
                                      const preview_atlas::Input& build,
                                      const std::function<bool()>& cancelled) {
    preview_atlas::Output output;
    if (!input.stage && !input.world) return output;

    const int regionsX = input.stage ? input.stage->width : input.world->width;
    const int regionsZ =
        input.stage ? input.stage->height : input.world->height;
    if (regionsX <= 0 || regionsZ <= 0) return output;

    preview_raster::Request request;
    request.regionsX = regionsX;
    request.regionsZ = regionsZ;
    request.wrap = input.stage ? input.stage->wrap() : input.world->wrap();
    request.x0 = 0.0;
    request.z0 = 0.0;
    request.x1 = double(regionsX);
    request.z1 = double(regionsZ);
    request.pixelWidth = build.pixelWidth;
    request.pixelHeight = build.pixelHeight;
    const preview_raster::AtlasDetail detail =
        preview_raster::atlasDetail(regionsX, regionsZ, build.pixelWidth,
                                    build.pixelHeight, input.stage != nullptr);
    request.smoothSurface = detail.smoothSurface;
    request.refineBoundaries = detail.refineBoundaries;
    request.maxRefinedPixels = detail.maxRefinedPixels;
    request.refineSamplesPerAxis = 3;
    request.drawSymbols = true;
    request.featureSeed = input.featureSeed;
    request.cancelled = cancelled;

    RegionalInput cellSource;
    cellSource.world = input.world;
    cellSource.stage = input.stage;
    cellSource.featureSeed = input.featureSeed;

    if (input.world && input.assets) {
        anym::measure::ScopedPhase atlasPhase(
            "Preview atlas/build", size_t(std::max(build.pixelWidth, 0)) *
                                       size_t(std::max(build.pixelHeight, 0)));
        if (build.symbols) {
            output.symbols = build.symbols;
            output.landmarks = build.landmarks;
        } else {
            anym::measure::ScopedPhase symbolsPhase(
                "Preview atlas/world symbols");
            auto data = std::make_shared<preview_symbols::Data>();
            auto table =
                std::make_shared<const TreeSpeciesTable>(*input.assets);
            auto landmarks = std::make_shared<std::vector<TreeLandmark>>();

            if (!table->empty() && input.world->hydrology) {
                anym::measure::ScopedPhase landmarkPhase(
                    "Preview atlas/landmark placement");
                *landmarks = placeTreeLandmarks(
                    *table, *input.world, treeGenerationSeed(*input.world));
                anym::measure::count("preview landmark trees",
                                     landmarks->size());
                for (const auto& site : *landmarks) {
                    const TreeSpeciesRule* rule = table->find(site.species);
                    if (!rule) continue;
                    data->landmarkTrees.push_back({double(site.x),
                                                   double(site.z),
                                                   rule->species.extent()});
                }
            }
            if (cancelled()) return output;

            if (input.world->hydrology) {
                anym::measure::ScopedPhase stitchPhase(
                    "Preview atlas/river stitching");
                preview_symbols::StitchStats stitch;
                const GeneratedHydrology* hydrology =
                    input.world->hydrology.get();
                const preview_symbols::RiverSegmentSource source =
                    [hydrology](const preview_symbols::RiverSegmentSink& sink) {
                        hydrology->forEachPreviewRiverSegment(
                            [&](const auto& span) {
                                sink({span.fromX, span.fromZ, span.toX,
                                      span.toZ, span.radius0, span.radius1,
                                      span.reach});
                            });
                    };
                data->rivers = preview_symbols::stitchRiverPathsFrom(
                    source, input.world->wrap(), &stitch, cancelled);
                anym::measure::count("preview river spans", stitch.spans);
                anym::measure::count("preview river paths",
                                     data->rivers.size());
                if (cancelled()) return output;
                {
                    anym::measure::ScopedPhase indexPhase(
                        "Preview atlas/river index");
                    data->buildSpatialIndex(input.world->wrap(), cancelled);
                }
                if (cancelled()) return output;
                anym::measure::noteScalar("preview river index bytes",
                                          double(data->riverIndex.bytes() +
                                                 data->landmarkIndex.bytes()));
            }
            output.symbols = std::move(data);
            output.landmarks = std::move(landmarks);
            anym::measure::count("preview symbol sets built");
        }
        cellSource.symbols = output.symbols;
        request.symbols = output.symbols.get();
    }

    configureCellSource(request, cellSource, false);
    if (!request.cellAt) return output;

    anym::measure::ScopedPhase rasterPhase(
        "Preview atlas/rasterize",
        size_t(build.pixelWidth) * size_t(build.pixelHeight));
    auto image = std::make_shared<preview_raster::Image>(
        preview_raster::rasterize(request));
    if (cancelled() || image->empty()) return output;
    if (input.trace)
        input.trace->mark(input.stage ? "stage atlas raster finished"
                                      : "final atlas raster finished");
    output.image = std::move(image);
    output.success = true;
    return output;
}
}  // namespace

void WorldPreview::setRunTrace(std::shared_ptr<anym::measure::Trace> trace) {
    runTrace = std::move(trace);
    firstRegionalFrameMarked = false;
    firstSiteFrameMarked = false;
}

void WorldPreview::setWorld(const World* w) {
    resetRegional();
    resetSite();
    ++rasterSourceId;
    // Join the old atlas before its world pointer can be replaced.
    atlas.invalidate(rasterSourceId);
    atlasSourceId = ~uint64_t(0);
    atlasUploadedSerial = 0;
    world = w;
    stage.reset();
    symbolData.reset();
    landmarkSites.reset();
    hoveredRegion = nullptr;
    hoveredX = -1;
    hoveredY = -1;
    if (!world) {
        navigation.reset(0, 0, WorldWrap{});
        onSelectionChanged.emit();
        return;
    }

    navigation.reset(world->width, world->height, world->wrap());
    onSelectionChanged.emit();
}

void WorldPreview::setStage(std::shared_ptr<const PreviewStage> next) {
    if (next && (!next->hasCells() && !next->isWaterFrame())) return;
    if (next)
        anym::measure::noteScalar("stage UI bytes", double(next->byteSize()));
    resetRegional();
    resetSite();
    ++rasterSourceId;
    // Join the old atlas before its stage/world inputs are released.
    atlas.invalidate(rasterSourceId);
    atlasSourceId = ~uint64_t(0);
    atlasUploadedSerial = 0;
    world = nullptr;
    stage = std::move(next);
    symbolData.reset();
    landmarkSites.reset();
    hoveredRegion = nullptr;
    hoveredX = -1;
    hoveredY = -1;
    if (!stage) {
        navigation.reset(0, 0, WorldWrap{});
        onSelectionChanged.emit();
        return;
    }

    navigation.reset(stage->width, stage->height, stage->wrap());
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

void WorldPreview::resetSelection() {
    navigation.clearSelection();
    hoveredRegion = nullptr;
    hoveredX = -1;
    hoveredY = -1;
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
    onSelectionChanged.emit();
    return true;
}

void WorldPreview::draw(RenderTarget& target, const UIContext& context) {
    if (!visible || !enabled) return;
    if (!world && !stage) return;
    anym::measure::ScopedPhase drawPhase("Preview/presentation");

    navigation.setViewport(computedRect, context.scale());
    target.drawRect(computedRect, background);

    if (stage && stage->isWaterFrame()) {
        target.drawRect(navigation.mapRect(), {24, 57, 92, 255});
        return;
    }

    // Every view draws a cached CPU raster now: one fitted quad for the
    // overview and streamed tiles for the two closer views.
    if (navigation.view() == PreviewView::World) {
        ensureRaster(context);
        if (bgfx::isValid(rasterTexture)) {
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
        }
        return;
    }

    if (navigation.view() == PreviewView::Regional) {
        drawRegional(target, context);
        return;
    }

    if (navigation.view() == PreviewView::Site) {
        drawSite(target, context);
        return;
    }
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
        if (action == PreviewAction::ReturnedToWorld ||
            action == PreviewAction::ReturnedToRegional) {
            hoveredRegion = nullptr;
            hoveredX = -1;
            hoveredY = -1;
        }
        if (runTrace) {
            if (action == PreviewAction::EnteredRegional) {
                firstRegionalFrameMarked = false;
                runTrace->mark("regional drill-down accepted");
            } else if (action == PreviewAction::EnteredSite) {
                firstSiteFrameMarked = false;
                runTrace->mark("site drill-down accepted");
            } else if (action == PreviewAction::Panned) {
                runTrace->mark("regional pan input");
            }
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
    regionalBuilderSymbols = ~uint64_t(0);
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

    // The final atlas also publishes the symbol geometry used by both closer
    // views. Keep its worker running even if the player drills down before the
    // first world frame arrives.
    if (world && !stage) ensureRaster(context);

    const preview_symbols::Data* symbols =
        world ? worldSymbols(context) : nullptr;
    const uint64_t symbolKey =
        symbols ? uint64_t(reinterpret_cast<uintptr_t>(symbols)) : 0;
    if (regionalBuilderSource != rasterSourceId ||
        regionalBuilderSymbols != symbolKey) {
        regional.clear();
        auto input = std::make_shared<RegionalInput>();
        input->world = world;
        input->stage = stage;
        input->symbols = symbols ? symbolData : nullptr;
        if (stage) {
            input->featureSeed = stage->featureSeed;
        } else if (world) {
            input->featureSeed = world->genSettings.feature_seed;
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
        regionalBuilderSymbols = symbolKey;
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
    anym::measure::ScopedPhase phase("Regional/draw");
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
    bool drewVisibleTile = false;
    for (const auto& placement : plan.visible) {
        const auto it = regionalTextures.find(placement.id);
        if (it == regionalTextures.end() || !bgfx::isValid(it->second.handle))
            continue;
        drewVisibleTile = true;
        const Rect rect = region.toScreenRect(
            placement.regionX, placement.regionZ, double(placement.regionsW),
            double(placement.regionsH));
        target.drawTexture(
            rect, {0, 0, float(it->second.size.x), float(it->second.size.y)},
            it->second.handle, it->second.size);
    }
    if (runTrace && drewVisibleTile && !firstRegionalFrameMarked) {
        firstRegionalFrameMarked = true;
        runTrace->mark("first regional frame");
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
    const preview_symbols::Data* source = worldSymbols(context);
    if (!source) return nullptr;

    const double centerX = navigation.siteCenterTileX();
    const double centerZ = navigation.siteCenterTileZ();
    const int footprint = navigation.siteFootprintTiles();
    const uint64_t symbolKey = uint64_t(reinterpret_cast<uintptr_t>(source));
    if (siteSymbolData && siteSymbolSource == symbolKey &&
        siteSymbolCenterX == centerX && siteSymbolCenterZ == centerZ &&
        siteSymbolFootprint == footprint)
        return siteSymbolData.get();

    siteSymbolSource = symbolKey;
    siteSymbolCenterX = centerX;
    siteSymbolCenterZ = centerZ;
    siteSymbolFootprint = footprint;

    if (!context.assets || !world->hydrology) {
        siteSymbolData = symbolData;
        return siteSymbolData.get();
    }
    if (!treeTable && context.assets)
        treeTable = std::make_shared<const TreeSpeciesTable>(*context.assets);
    if (!treeTable || treeTable->empty()) {
        siteSymbolData = symbolData;
        return siteSymbolData.get();
    }

    auto data = std::make_shared<preview_symbols::Data>();
    const WorldWrap wrap = mapWrap();
    const auto imageX = [&](double x) {
        return wrap.enabled() ? centerX + wrap.deltaX(x, centerX) : x;
    };
    const auto imageZ = [&](double z) {
        return wrap.wrapsZ() ? centerZ + wrap.deltaZ(z, centerZ) : z;
    };

    // Query only this site's window plus a region of overhang for strokes and
    // crowns rooted outside it. The shared world collection is never copied.
    const double half = double(footprint) * 0.5;
    const double margin = double(WorldWrap::RegionSize);
    const double queryX0 = centerX - half - margin;
    const double queryX1 = centerX + half + margin;
    const double queryZ0 = centerZ - half - margin;
    const double queryZ1 = centerZ + half + margin;

    std::vector<preview_symbols::RiverSpanRef> spans;
    if (source->riverIndex.valid()) {
        source->queryRivers(queryX0, queryZ0, queryX1, queryZ1, margin, spans);
    } else {
        for (uint32_t pathIndex = 0; pathIndex < source->rivers.size();
             ++pathIndex) {
            const auto& path = source->rivers[pathIndex];
            for (uint32_t segment = 0;
                 segment + 1 < uint32_t(path.points.size()); ++segment)
                spans.push_back({pathIndex, segment});
        }
    }
    for (const auto& span : spans) {
        if (span.path >= source->rivers.size()) continue;
        const preview_symbols::RiverPath& path = source->rivers[span.path];
        if (size_t(span.segment) + 1 >= path.points.size()) continue;
        const auto& a = path.points[span.segment];
        const auto& b = path.points[span.segment + 1];
        const double midX = 0.5 * (double(a.x) + double(b.x));
        const double midZ = 0.5 * (double(a.z) + double(b.z));
        const double shiftX = double(imageX(midX)) - midX;
        const double shiftZ = double(imageZ(midZ)) - midZ;
        preview_symbols::RiverPath local;
        local.reach = path.reach;
        local.points.push_back({float(double(a.x) + shiftX),
                                float(double(a.z) + shiftZ), a.width});
        local.points.push_back({float(double(b.x) + shiftX),
                                float(double(b.z) + shiftZ), b.width});
        data->rivers.push_back(std::move(local));
    }

    std::vector<uint32_t> markIndices;
    if (source->landmarkIndex.valid()) {
        source->landmarkIndex.query(queryX0, queryZ0, queryX1, queryZ1,
                                    markIndices);
    } else {
        for (uint32_t index = 0; index < source->landmarkTrees.size(); ++index)
            markIndices.push_back(index);
    }
    for (uint32_t index : markIndices) {
        if (index >= source->landmarkTrees.size()) continue;
        const preview_symbols::LandmarkTree& mark =
            source->landmarkTrees[index];
        const double x = imageX(mark.x);
        const double z = imageZ(mark.z);
        const double radius = double(mark.radius);
        if (x + radius < queryX0 || x - radius > queryX1 ||
            z + radius < queryZ0 || z - radius > queryZ1)
            continue;
        data->landmarkTrees.push_back({x, z, mark.radius});
    }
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

    if (world) {
        // A drill-down can precede the first atlas frame; keep the worker that
        // publishes the shared symbols running.
        ensureRaster(context);
        siteSymbols(context);
    }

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
    anym::measure::ScopedPhase phase("Site/draw");
    ensureSite(context);
    buildSiteTexture(context);

    const Rect map = navigation.mapRect();
    if (!(map.width >= 1.0f) || !(map.height >= 1.0f)) return;

    target.pushClip(map);
    if (bgfx::isValid(siteTexture)) {
        target.drawTexture(
            map, {0, 0, float(siteTextureSize.x), float(siteTextureSize.y)},
            siteTexture, siteTextureSize);
        if (runTrace && !firstSiteFrameMarked) {
            firstSiteFrameMarked = true;
            runTrace->mark("first site frame");
        }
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

    ensureAtlas(context, width, height);
    uploadRaster(context);
}

void WorldPreview::ensureAtlas(const UIContext& context, int width,
                               int height) {
    if (!world && !stage) return;
    if (!atlasConfigured) {
        preview_atlas::Config config;
        config.async = true;
        config.maxPendingBytes = 128u << 20;
        atlas.configure(config);
        atlasConfigured = true;
    }
    if (atlasSourceId != rasterSourceId) {
        auto input = std::make_shared<AtlasInput>();
        input->world = world;
        input->stage = stage;
        input->assets = context.assets;
        input->trace = runTrace;
        if (stage) {
            input->featureSeed = stage->featureSeed;
        } else if (world) {
            input->featureSeed = world->genSettings.feature_seed;
        }
        atlas.setBuilder([input](const preview_atlas::Input& build,
                                 const std::function<bool()>& cancelled) {
            return buildAtlasFrame(*input, build, cancelled);
        });
        atlasSourceId = rasterSourceId;
    }
    atlas.request(rasterSourceId, width, height);
}

void WorldPreview::uploadRaster(const UIContext& context) {
    (void)context;
    uint64_t serial = 0;
    const auto result = atlas.result(&serial);
    if (!result || result->generation != rasterSourceId || !result->image ||
        result->image->empty())
        return;
    if (result->symbols) {
        symbolData = result->symbols;
        landmarkSites = result->landmarks;
    }

    const int width = result->width;
    const int height = result->height;
    if (serial == atlasUploadedSerial && bgfx::isValid(rasterTexture) &&
        rasterTextureSize.x == uint32_t(width) &&
        rasterTextureSize.y == uint32_t(height))
        return;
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
    if (!bgfx::isValid(rasterTexture)) return;

    const auto& image = *result->image;
    const uint32_t byteCount = uint32_t(image.rgba.size());
    bgfx::updateTexture2D(rasterTexture, 0, 0, 0, 0, uint16_t(width),
                          uint16_t(height),
                          bgfx::copy(image.rgba.data(), byteCount));
    atlasUploadedSerial = serial;
    if (runTrace)
        runTrace->mark(world ? "final atlas uploaded" : "stage atlas uploaded");
    anym::measure::count("atlas uploads");
    anym::measure::noteScalar("atlas upload bytes", byteCount);
    anym::measure::noteScalar(
        "atlas raster bytes",
        double(image.rgba.capacity() + image.wet.capacity() +
               image.families.capacity()));
}

const preview_symbols::Data* WorldPreview::worldSymbols(
    const UIContext& context) {
    (void)context;
    if (!world) return nullptr;
    const auto result = atlas.result();
    if (!result || result->generation != rasterSourceId || !result->symbols)
        return nullptr;
    if (symbolData != result->symbols) {
        symbolData = result->symbols;
        landmarkSites = result->landmarks;
    }
    return symbolData.get();
}

WorldPreview::~WorldPreview() {
    atlas.clear();
    resetRegional();
    resetSite();
    releaseRasterTexture();
}

WorldPreview::WorldPreview(const UIContext& context) { (void)context; }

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
