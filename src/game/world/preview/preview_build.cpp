#include "world/preview/preview_build.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

#include "world/generation/features/catalog.hpp"
#include "world/generation/features/context.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/trees/tree_generator.hpp"

namespace preview_build {

void MapSource::capture(const World* source,
                        std::shared_ptr<const PreviewStage> frame) {
    stage = std::move(frame);
    world = stage ? nullptr : source;
    if (stage) {
        featureContext = stage->featureContext;
        featureSeed = stage->featureSeed;
    } else if (world) {
        featureContext = world->featureContext;
        featureSeed = uint32_t(world->genSettings.feature_seed);
    } else {
        featureContext.reset();
        featureSeed = 0;
    }
    if (featureContext) featureSeed = featureContext->seed;
}

static WorldWrap previewWrap(const World* world) {
    return previewMapWrap(world && world->isSphere(),
                          world ? world->wrap() : WorldWrap{});
}

static WorldWrap previewWrap(const PreviewStage* stage) {
    return previewMapWrap(stage && stage->isSphere(),
                          stage ? stage->wrap() : WorldWrap{});
}

static WorldWrap previewWrap(const RegionalInput& input) {
    return input.stage ? previewWrap(input.stage.get())
                       : previewWrap(input.world);
}

static bool previewSphere(const RegionalInput& input) {
    return input.stage ? input.stage->isSphere()
                       : (input.world && input.world->isSphere());
}

const features::Catalog* presentationCatalog(
    const IAssets* assets,
    const std::shared_ptr<const features::Context>& featureContext) {
    if (assets) {
        if (auto catalog = assets->findCatalog<features::Catalog>())
            if (catalog->presentationRevision != 0) return catalog.get();
    }
    if (featureContext) return featureContext->catalog.get();
    if (assets)
        if (auto catalog = assets->findCatalog<features::Catalog>())
            return catalog.get();
    return nullptr;
}

uint64_t presentationRevision(
    const IAssets* assets,
    const std::shared_ptr<const features::Context>& featureContext) {
    const auto* catalog = presentationCatalog(assets, featureContext);
    return catalog ? catalog->presentationRevision : 0;
}

static void configureCellSource(preview_raster::Request& request,
                                const RegionalInput& input) {
    if (input.stage) {
        const PreviewStage* source = input.stage.get();
        const int mapW = source->width;
        const int mapH = source->height;
        const WorldWrap wrap = request.wrap;
        request.cellAt = [source, mapW, mapH, wrap](int x, int z) {
            const int cx = wrap.enabled() ? int(WorldWrap::mod(x, mapW))
                                          : std::clamp(x, 0, mapW - 1);
            const int cz = wrap.wrapsZ() ? int(WorldWrap::mod(z, mapH))
                                         : std::clamp(z, 0, mapH - 1);
            // Provisional stages keep the temperature-driven snow fallback,
            // matching Torus while a sphere is still generating.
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
        cell.features = region.features;
        cell.biome = int8_t(region.biome);
        cell.land = int8_t(region.land);
        cell.vegetation = int8_t(region.vegetation);
        cell.riverFlow = int8_t(region.river.flow);
        cell.riverStrength = region.river.strength;
        if (source->isSphere()) cell.snowDepth = 0.f;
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

bool buildRegionalBackdrop(const RegionalInput& input,
                           const preview_regional::BuildRequest& build,
                           preview_raster::Image& out) {
    if (!input.stage && !input.world) return false;
    const auto& tile = build.placement;
    const double padding = 1.0 / tile.id.scale;
    preview_raster::Request request;
    request.regionsX = input.stage ? input.stage->width : input.world->width;
    request.regionsZ = input.stage ? input.stage->height : input.world->height;
    request.wrap = previewWrap(input);
    request.x0 = tile.sourceRegionX - padding;
    request.z0 = tile.sourceRegionZ - padding;
    request.x1 = tile.sourceRegionX + tile.regionsW + padding;
    request.z1 = tile.sourceRegionZ + tile.regionsH + padding;
    request.pixelWidth = tile.pixelWidth + 2;
    request.pixelHeight = tile.pixelHeight + 2;
    request.outline = false;
    request.drawSymbols = false;
    request.smoothSurface = true;
    request.illustratedAtlas = true;
    request.regionalView = true;
    request.cancelled = build.cancelled;
    request.presentation =
        presentationCatalog(input.assets, input.featureContext);
    configureCellSource(request, input);
    out = preview_raster::rasterize(request);
    return !out.empty();
}

static bool rasterizeDetail(RegionalInput& input,
                            preview_raster::Request& request, bool site,
                            preview_raster::Image& out) {
    configureCellSource(request, input);
    if (!request.cellAt) return false;
    // Construct the samplers on the worker. Each worker retains the overlapping
    // surface probes and tree marks it already sampled on neighbouring tiles.
    if (input.assets && !input.surface) {
        input.surface = std::make_unique<preview_surface::Sampler>(
            *input.world, *input.assets, input.surfaceInputs,
            site ? SurfaceSampler::PreviewSurface::Full
                 : SurfaceSampler::PreviewSurface::Geometry);
        if (input.symbols)
            input.trees = std::make_unique<preview_trees::Sampler>(
                *input.world, *input.assets, input.landmarks,
                input.surfaceInputs);
    }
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
        request.wrap = previewWrap(input.stage.get());
    } else if (input.world) {
        request.regionsX = input.world->width;
        request.regionsZ = input.world->height;
        request.wrap = previewWrap(input.world);
    } else {
        return false;
    }
    if (request.regionsX <= 0 || request.regionsZ <= 0) return false;
    request.sphere = previewSphere(input);

    request.x0 = placement.sourceRegionX;
    request.z0 = placement.sourceRegionZ;
    request.x1 = placement.sourceRegionX + double(placement.regionsW);
    request.z1 = placement.sourceRegionZ + double(placement.regionsH);
    request.pixelWidth = placement.pixelWidth;
    request.pixelHeight = placement.pixelHeight;
    // Progressive passes feed a coarser world-space grid first. Mixed wet/dry
    // cells get finer shoreline probes in the surface rasterizer at every UI
    // scale. The final pass keeps the tuned eight samples per region.
    request.samplesPerRegion = build.samplesPerRegion;
    request.regionalView = true;
    request.cancelled = build.cancelled;
    request.maxRefinedPixels = 0;
    request.outline = true;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.minimumRiverPixels = 1.25;
    request.featureSeed = input.featureSeed;
    request.featureContext = input.featureContext;
    request.symbols = input.symbols.get();
    request.spatialSymbols = true;
    request.presentation =
        presentationCatalog(input.assets, input.featureContext);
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
        request.wrap = previewWrap(input.stage.get());
    } else if (input.world) {
        request.regionsX = input.world->width;
        request.regionsZ = input.world->height;
        request.wrap = previewWrap(input.world);
    } else {
        return false;
    }
    if (request.regionsX <= 0 || request.regionsZ <= 0) return false;
    request.sphere = previewSphere(input);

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
    request.featureContext = input.featureContext;
    request.symbols = input.symbols.get();
    request.spatialSymbols = true;
    request.presentation =
        presentationCatalog(input.assets, input.featureContext);
    return rasterizeDetail(input, request, true, out);
}

preview_atlas::Output buildAtlasFrame(AtlasInput& input,
                                      const preview_atlas::Input& build,
                                      const std::function<bool()>& cancelled) {
    preview_atlas::Output output;
    if (!input.stage && !input.world) return output;

    const int regionsX = input.stage ? input.stage->width : input.world->width;
    const int regionsZ =
        input.stage ? input.stage->height : input.world->height;
    if (regionsX <= 0 || regionsZ <= 0) return output;
    const bool sphere = input.stage ? input.stage->isSphere()
                                    : (input.world && input.world->isSphere());

    preview_raster::Request request;
    request.regionsX = regionsX;
    request.regionsZ = regionsZ;
    request.wrap =
        input.stage ? previewWrap(input.stage.get()) : previewWrap(input.world);
    request.sphere = sphere;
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
    request.featureContext = input.featureContext;
    request.presentation =
        presentationCatalog(input.assets, input.featureContext);
    request.cancelled = cancelled;
    // A sphere atlas square is not a periodic texture. Its opposite edges are
    // different points of the sphere, so do not repeat a stamp that crosses
    // the frame edge onto the other side.
    request.periodicAtlas = !sphere;
    if (input.world) request.terrainRgba = &output.terrainRgba;
    if (input.planet) {
        request.planetRgba = &output.planetRgba;
        request.planetReliefRgba = &output.planetReliefRgba;
        request.refineSamplesPerAxis = 2;
        request.smoothSurface = true;
    }

    RegionalInput cellSource;
    cellSource.world = input.world;
    cellSource.stage = input.stage;

    if (input.world && input.assets) {
        anym::measure::ScopedPhase atlasPhase(
            "Preview atlas/build", size_t(std::max(build.pixelWidth, 0)) *
                                       size_t(std::max(build.pixelHeight, 0)));
        if (!input.symbols) {
            const auto& stop =
                build.sourceCancelled ? build.sourceCancelled : cancelled;
            anym::measure::ScopedPhase symbolsPhase(
                "Preview atlas/world symbols");
            auto data = std::make_shared<preview_symbols::Data>();
            auto landmarks = std::make_shared<std::vector<TreeLandmark>>();

            {
                const TreeSpeciesTable table(*input.assets);
                if (!table.empty()) {
                    anym::measure::ScopedPhase landmarkPhase(
                        "Preview atlas/landmark placement");
                    *landmarks = placeTreeLandmarks(
                        table, *input.world, treeGenerationSeed(*input.world),
                        stop);
                    anym::measure::count("preview landmark trees",
                                         landmarks->size());
                }
                if (stop()) return output;
                anym::measure::ScopedPhase shapePhase(
                    "Preview atlas/landmark silhouettes");
                const auto drawable = preview_trees::drawableLandmarks(
                    table, *input.world, *input.assets, *landmarks, stop);
                preview_trees::buildLandmarkSymbols(table, drawable, *data,
                                                    stop);
            }
            if (stop()) return output;
            preview_trees::Sampler trees(
                *input.world, *input.assets, landmarks,
                std::make_shared<SurfaceInputCache>(96));
            data->trees = trees.atlas(stop);
            if (stop()) return output;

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
                // A sphere atlas is folded, not periodic: do not stitch a
                // canonical span ending on one outer edge to its mirrored
                // partner on the opposite edge.
                const WorldWrap riverWrap = previewMapWrap(
                    input.world->isSphere(), input.world->wrap());
                data->rivers = preview_symbols::stitchRiverPathsFrom(
                    source, riverWrap, &stitch, stop);
                anym::measure::count("preview river spans", stitch.spans);
                anym::measure::count("preview river paths",
                                     data->rivers.size());
                if (stop()) return output;
            }
            if (const auto* presentation =
                    presentationCatalog(input.assets, input.featureContext)) {
                data->featureSymbols = preview_symbols::collectFeatureSymbols(
                    *input.world, presentation, stop);
                data->featureSymbolMaxExtentPx =
                    preview_symbols::symbolMaxExtentPx(*presentation);
                if (stop()) return output;
            }
            {
                anym::measure::ScopedPhase indexPhase(
                    "Preview atlas/symbol index");
                data->buildSpatialIndex(previewMapWrap(input.world->isSphere(),
                                                       input.world->wrap()),
                                        stop);
            }
            anym::measure::noteScalar(
                "preview symbol index bytes",
                double(data->riverIndex.bytes() + data->landmarkIndex.bytes()));
            if (stop()) return output;
            input.treeSprites = trees.bakeAtlasSprites(data->trees);
            input.symbols = std::move(data);
            input.landmarks = std::move(landmarks);
            anym::measure::count("preview symbol sets built");
        }
        if (cancelled()) return output;
        output.symbols = input.symbols;
        output.landmarks = input.landmarks;
        request.symbols = output.symbols.get();
        request.trees = output.symbols->trees;
        request.treeSprite =
            [&](uint8_t species) -> const preview_trees::Sprite* {
            const auto it = input.treeSprites.find(species);
            return it != input.treeSprites.end() && it->second.visible
                       ? &it->second
                       : nullptr;
        };
    }
    configureCellSource(request, cellSource);
    if (sphere && !input.stage && input.world && input.assets) {
        // The overview represents whole regions. Use their relief for snow
        // retention and their published water mask for ice. A detailed column
        // here would construct a terrain neighbourhood and potentially survey
        // a water body for every cold region, even at one pixel per region.
        const World& world = *input.world;
        const auto topology = world.topology();
        const auto regionAt = [topology, &world](int rx,
                                                 int rz) -> const Region& {
            const auto image = topology.canonicalRegion(rx, rz);
            return world.regions[size_t(image.canonicalZ) * world.width +
                                 image.canonicalX];
        };
        struct Cover {
            float snowDepth = -1.f;
            TerrainOp ice = TerrainOp::None;
        };
        auto samples =
            std::make_shared<std::vector<Cover>>(size_t(regionsX) * regionsZ);
        const auto field = SurfaceField::fromWorld(world);
        auto baseline = std::make_shared<snow::polar::Baselines>(world);
        const int day = snow::polar::seasonDay(snow::polar::StartingDay);
        request.cellAt = [cellAt = std::move(request.cellAt), samples, field,
                          baseline, day, regionAt, &world](int rx, int rz) {
            auto cell = cellAt(rx, rz);
            auto& cover = (*samples)[size_t(rz) * world.width + rx];
            if (cover.snowDepth < 0.f) {
                constexpr int size = WorldWrap::RegionSize;
                const int x = rx * size + size / 2;
                const int z = rz * size + size / 2;
                cover.snowDepth = 0.f;
                if (!cell.wet()) {
                    const double stock = baseline->depth(x, z, day);
                    if (stock > 0.) {
                        ColumnGenerationInput ground;
                        ground.slope =
                            std::hypot(regionAt(rx + 1, rz).land_height_m -
                                           regionAt(rx - 1, rz).land_height_m,
                                       regionAt(rx, rz + 1).land_height_m -
                                           regionAt(rx, rz - 1).land_height_m) /
                            (2. * size);
                        cover.snowDepth =
                            float(stock * snow::polar::retention(ground));
                    }
                } else {
                    const bool sea = !cell.hasOperation(TerrainOp::Basin) &&
                                     cell.landHeightM < SEA_LEVEL_Y;
                    const int feature = iceFeatureForWater(
                        iceFeatureDepth(rx, rz, regionAt), sea);
                    if (feature >= 16 ||
                        sphereColdWaterIce(field, world.generatorVersion, x, z,
                                           world.featureContext.get()))
                        cover.ice = TerrainOp::Sheet;
                    else if (feature ||
                             surface_ice::regionalThickness(
                                 {WaterSurface::SeaBoundary,
                                  sea ? GeneratedHydrology::Sea : 0u},
                                 surface_ice::seasonalTargetAt(
                                     world, snow::polar::StartingDay, x, z)) >
                                 0)
                        cover.ice = TerrainOp::ThinIce;
                }
            }
            cell.snowDepth = cover.snowDepth;
            if (cell.wet()) {
                cell.features.operations.remove(TerrainOp::Sheet |
                                                TerrainOp::ThinIce);
                cell.features.operations.add(cover.ice);
            }
            return cell;
        };
    }
    if (input.world && input.world->hydrology && detail.refineBoundaries) {
        // Smooth paint visits every cell before probes start, so the
        // memoized cover above is read-only throughout the shoreline pass.
        request.parallelShoreline = true;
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
    if (sphere && !output.terrainRgba.empty()) {
        // The regional view unfolds the atlas into reflected blocks, so the
        // low-resolution backdrop must agree along the folded outer edges.
        preview_raster::symmetrizeSphereAtlasEdges(output.terrainRgba,
                                                   image->width, image->height);
    }
    const auto appendMips = sphere ? preview_raster::appendClampedMipmaps
                                   : preview_raster::appendPeriodicMipmaps;
    if (input.planet && (!appendMips(output.planetRgba, image->width,
                                     image->height, cancelled) ||
                         !appendMips(output.planetReliefRgba, image->width,
                                     image->height, cancelled)))
        return output;
    if (sphere) {
        // The globe sews each atlas square edge onto itself, so the two halves
        // of every outer edge (and all four South Pole corners) must carry the
        // same texels at every mip level or the seam is visible.
        preview_raster::symmetrizeSphereAtlasEdges(output.planetRgba,
                                                   image->width, image->height);
        preview_raster::symmetrizeSphereAtlasEdges(output.planetReliefRgba,
                                                   image->width, image->height);
    }
    if (input.trace)
        input.trace->mark(input.stage ? "stage atlas raster finished"
                                      : "final atlas raster finished");
    output.image = std::move(image);
    output.success = true;
    return output;
}
}  // namespace preview_build
