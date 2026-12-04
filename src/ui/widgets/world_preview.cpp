#include "world_preview.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

#include "world/hydrology/generated_hydrology.hpp"
#include "world/preview/preview_surface.hpp"
#include "world/preview/preview_trees.hpp"
#include "world/save/world_meta.hpp"
#include "world/trees/tree_generator.hpp"

namespace {

// The regional and site workers each own their sampler. The streamer joins
// before the widget releases the world those samplers read.
struct RegionalInput {
    const World* world = nullptr;
    std::shared_ptr<const PreviewStage> stage;
    std::shared_ptr<const preview_symbols::Data> symbols;
    uint32_t featureSeed = 0;
    std::unique_ptr<preview_surface::Sampler> surface;
    std::unique_ptr<preview_trees::Sampler> trees;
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
                         const RegionalInput& input) {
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
}

bool rasterizeDetail(RegionalInput& input, preview_raster::Request& request,
                     bool site, preview_raster::Image& out) {
    configureCellSource(request, input);
    if (!request.cellAt) return false;
    const auto surface =
        input.surface ? input.surface->source() : preview_surface::Source{};
    if (input.surface) request.surface = &surface;
    std::vector<preview_symbols::TreeMark> trees;
    if (input.trees) {
        constexpr double size = WorldWrap::RegionSize;
        trees = input.trees->view(request.x0 * size, request.z0 * size,
                                  request.x1 * size, request.z1 * size, site,
                                  request.cancelled);
        request.trees = trees;
        request.treeSprite = [&](uint8_t species) {
            return input.trees->sprite(species);
        };
    }
    out = preview_raster::rasterize(request);
    return !out.empty();
}

bool buildRegionalTile(RegionalInput& input,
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
    request.samplesPerRegion = std::clamp(placement.id.scale, 8, 64);
    request.regionalView = true;
    request.cancelled = build.cancelled;
    request.maxRefinedPixels = 0;
    request.outline = true;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.minimumRiverPixels = 1.25;
    request.featureSeed = input.featureSeed;
    request.symbols = input.symbols.get();
    request.spatialSymbols = true;
    return rasterizeDetail(input, request, false, out);
}

bool buildSiteImage(RegionalInput& input,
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
    request.samplesPerRegion =
        int(std::bit_ceil(unsigned(build.samplesPerRegion)));
    request.cancelled = build.cancelled;
    request.maxRefinedPixels = 0;
    request.outline = true;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.individualTrees = true;
    request.minimumRiverPixels = 1.25;
    request.featureSeed = input.featureSeed;
    request.symbols = input.symbols.get();
    request.spatialSymbols = true;
    return rasterizeDetail(input, request, true, out);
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
    request.illustratedAtlas = true;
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
                    data->landmarkTrees.push_back(
                        {double(site.x), double(site.z), rule->species.extent(),
                         site.species, rule->species.size.height_m.max});
                }
            }
            if (cancelled()) return output;
            preview_trees::Sampler trees(
                *input.world, *input.assets, landmarks,
                std::make_shared<SurfaceInputCache>(96));
            data->trees = trees.atlas(cancelled);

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

    std::unique_ptr<preview_trees::Sampler> atlasTrees;
    if (input.world && input.assets && output.symbols) {
        atlasTrees = std::make_unique<preview_trees::Sampler>(
            *input.world, *input.assets, output.landmarks, nullptr);
        request.trees = output.symbols->trees;
        request.treeSprite = [&](uint8_t species) {
            return atlasTrees->sprite(species);
        };
    }
    configureCellSource(request, cellSource);
    if (input.world && input.world->hydrology && detail.refineBoundaries) {
        request.tileAt = [world = input.world](int64_t x, int64_t z) {
            return preview_raster::atlasTileSample(*world, int(x), int(z));
        };
    }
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
    previewSurfaceInputs.reset();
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
    previewSurfaceInputs.reset();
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
    onSelectionChanged.emit();
}

void WorldPreview::setInteractive(bool value) {
    navigation.setInteractive(value);
    if (!value) {
        hoveredRegion = nullptr;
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
            drawHoverPoint(target, context.scale());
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
        return;
    }

    // Keeps the site-tile highlight in step with the same pointer position.
    navigation.updateHover(float(mx), float(my));

    const auto region = navigation.regionAt(float(mx), float(my));
    if (!region || region->x < 0 || region->x >= world->width ||
        region->y < 0 || region->y >= world->height) {
        hoveredRegion = nullptr;
        return;
    }

    hoverPoint = {float(mx), float(my)};
    const Region& current =
        world->regions[size_t(region->y) * world->width + size_t(region->x)];
    if (&current != hoveredRegion) {
        hoveredRegion = &current;
        onRegionHovered.emit(current);
    }
}

void WorldPreview::drawHoverPoint(RenderTarget& target, float scale) {
    if (!debugHighlight || !hoveredRegion) return;
    const float radius = std::max(1.f, scale * 1.6f);
    target.drawRect({hoverPoint.x - radius - 1, hoverPoint.y - radius - 1,
                     radius * 2 + 2, radius * 2 + 2},
                    {26, 36, 42, 190});
    target.drawRect(
        {hoverPoint.x - radius, hoverPoint.y - radius, radius * 2, radius * 2},
        {238, 236, 221, 225});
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
            if (context.assets) {
                if (!previewSurfaceInputs)
                    previewSurfaceInputs =
                        std::make_shared<SurfaceInputCache>(256);
                input->surface = std::make_unique<preview_surface::Sampler>(
                    *world, *context.assets, previewSurfaceInputs);
                if (symbols)
                    input->trees = std::make_unique<preview_trees::Sampler>(
                        *world, *context.assets, landmarkSites,
                        previewSurfaceInputs);
            }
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
    request.smoothSurface = true;
    request.illustratedAtlas = true;
    request.regionalView = true;
    RegionalInput input;
    input.world = world;
    input.stage = stage;
    configureCellSource(request, input);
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

    drawHoverPoint(target, context.scale());
    target.popClip();
}

void WorldPreview::resetSite() {
    site.clear();
    siteBuilderSource = ~uint64_t(0);
    siteBuilderSymbols = ~uint64_t(0);
    releaseSiteTexture();
}

void WorldPreview::releaseSiteTexture() {
    if (bgfx::isValid(siteTexture)) bgfx::destroy(siteTexture);
    siteTexture = BGFX_INVALID_HANDLE;
    siteTextureSize = {};
    siteTextureSerial = 0;
}

void WorldPreview::ensureSite(const UIContext& context) {
    if (!world && !stage) return;
    const int regionsX = mapWidth();
    const int regionsZ = mapHeight();
    if (regionsX <= 0 || regionsZ <= 0) return;
    if (navigation.siteFootprintTiles() <= 0) return;

    if (world) ensureRaster(context);
    const auto* symbols = worldSymbols(context);
    const auto symbolKey = uint64_t(reinterpret_cast<uintptr_t>(symbols));

    if (siteBuilderSource != rasterSourceId ||
        siteBuilderSymbols != symbolKey) {
        site.clear();
        auto input = std::make_shared<RegionalInput>();
        input->world = world;
        input->stage = stage;
        if (stage) {
            input->featureSeed = stage->featureSeed;
        } else if (world) {
            input->featureSeed = world->genSettings.feature_seed;
            if (context.assets) {
                if (!previewSurfaceInputs)
                    previewSurfaceInputs =
                        std::make_shared<SurfaceInputCache>(256);
                input->surface = std::make_unique<preview_surface::Sampler>(
                    *world, *context.assets, previewSurfaceInputs);
                if (symbols)
                    input->trees = std::make_unique<preview_trees::Sampler>(
                        *world, *context.assets, landmarkSites,
                        previewSurfaceInputs);
            }
            input->symbols = symbols ? symbolData : nullptr;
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
        siteBuilderSymbols = symbolKey;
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
        drawHoverPoint(target, context.scale());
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
    const int regions = std::max(mapWidth(), mapHeight());
    const int minimum = regions <= 512 ? std::max(64, regions) : 64;
    int target = std::clamp(int(std::lround(longest)), minimum, 1024);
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
    previewSurfaceInputs.reset();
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
