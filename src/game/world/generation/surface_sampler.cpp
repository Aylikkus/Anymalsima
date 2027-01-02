#include "world/generation/surface_sampler.hpp"

#include <limits>

#include "items/ground_cover.hpp"
#include "world/flora/grass.hpp"
#include "world/generation/caves/floor_shapes.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/generation/ground_cover_climate.hpp"
#include "world/generation/location_generator.hpp"
#include "world/hydrology/fluid_cell.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/topology/surface_topology.hpp"

void SurfaceSampler::canonicalColumn(int& x, int& z) const {
    if (world.isSphere()) {
        const auto image = world.topology().canonicalTile(x, z);
        x = image.canonical.x;
        z = image.canonical.z;
    } else {
        x = wrapX(x);
        z = wrapZ(z);
    }
}

const SurfaceSampler::RegionInput& SurfaceSampler::input(int x, int z) {
    const uint64_t key = regionKey(x, z);
    if (auto it = regions.find(key); it != regions.end()) return *it->second;
    // A root patch spans 16x16 regions and is traversed more than once
    // (surface, ground cover and the material map). Keep a whole patch's
    // regions so the later passes reuse the captured inputs; samples and
    // results never retain references into this cache.
    if (regions.size() >= 512) {
        samplers.clear();
        regions.clear();
    }
    canonicalColumn(x, z);
    const unsigned rx = x / TerrainTuning::RegionX;
    const unsigned rz = z / TerrainTuning::RegionZ;
    const auto make = [&] {
        return RegionInput{
            shared ? shared->neighborhood(world, {rx, rz}, assets)
                   : TerrainNeighborhood::capture(world, {rx, rz}, assets),
            layers.get(world.regions[rz * world.width + rx])};
    };
    auto value = shared ? shared->get(key, make)
                        : std::make_shared<const RegionInput>(make());
    return *regions.emplace(key, std::move(value)).first->second;
}

uint64_t SurfaceSampler::regionKey(int x, int z) const {
    canonicalColumn(x, z);
    const unsigned rx = x / TerrainTuning::RegionX;
    const unsigned rz = z / TerrainTuning::RegionZ;
    return (uint64_t(rx) << 32) | rz;
}

TerrainSampler& SurfaceSampler::samplerFor(int x, int z) {
    const uint64_t key = regionKey(x, z);
    if (auto it = samplers.find(key); it != samplers.end()) return *it->second;
    const auto& data = input(x, z);
    auto value = std::make_unique<TerrainSampler>(data.terrain, true);
    return *samplers.emplace(key, std::move(value)).first->second;
}

bool SurfaceSampler::hollow(int x, int y, int z) {
    if (!world.caverns || y < 0 || y >= WORLD_HEIGHT_Y) return false;
    canonicalColumn(x, z);
    if (const auto* edit = editAt(x, z);
        edit && edit->suppresses(x % 16, y, z % 16))
        return true;
    return world.caverns->column(x, z).containsAir(y);
}
bool SurfaceSampler::mouthGrid(int x, int z) const {
    return mouthGrids.contains(
        {x - int(WorldWrap::mod(x, 32)), z - int(WorldWrap::mod(z, 32))});
}
void SurfaceSampler::prepareMouths(int x0, int z0, int x1, int z1) {
    if (!world.caverns) return;
    // Only the entrance path can open a roof. Bound its endpoint,
    // switchbacks and tube radius before requesting any 3D fields.
    const auto& plan = world.caverns->planner();
    const auto& topology = plan.topology();
    constexpr int side = WorldWrap::RegionSize;
    constexpr double reach = caves::tuning::EntranceInwardMax + 44 + 4;
    std::vector<PointImage> starts;
    for (int rz = z0 / side - 1; rz <= (z1 - 1) / side + 1; ++rz)
        for (int rx = x0 / side - 1; rx <= (x1 - 1) / side + 1; ++rx) {
            const auto r = topology.canonicalRegion(rx, rz);
            for (const auto& n :
                 plan.regionPlan(r.canonicalX, r.canonicalZ).nodes)
                if (n.kind == caves::CaveNodeKind::Entrance)
                    starts.push_back(topology.nearestPointImage(
                        n.x, n.z, (x0 + x1) / 2, (z0 + z1) / 2));
        }
    if (starts.empty()) return;
    for (int z = z0 - 16; z < z1 + 16; z += 16)
        for (int x = x0 - 16; x < x1 + 16; x += 16) {
            if (std::ranges::none_of(starts, [&](const PointImage& p) {
                    return std::hypot(p.x - x - 8, p.z - z - 8) < reach + 12;
                }))
                continue;
            const auto c = topology.canonicalChunk(x / 16, 0, z / 16).canonical;
            const auto field = world.caverns->chunk(c.x, c.z);
            if (field->empty()) continue;
            for (int dz = 0; dz < 16; dz++)
                for (int dx = 0; dx < 16; dx++) {
                    int wx = x + dx, wz = z + dz;
                    canonicalColumn(wx, wz);
                    const auto& air = field->column(wx, wz);
                    if (air.empty() ||
                        !air.containsAir(
                            samplerFor(wx, wz).tileSurface(wx, wz)))
                        continue;
                    const auto key = uint64_t(wx) << 32 | unsigned(wz);
                    mouths[key] = air.intervals[air.count - 1].minY - 1;
                    heights.erase(key);
                    columns.erase(key);
                    for (int i : {-2, 2})
                        for (int j : {-2, 2}) {
                            const int a = x + dx + i, b = z + dz + j;
                            mouthGrids.emplace(a - int(WorldWrap::mod(a, 32)),
                                               b - int(WorldWrap::mod(b, 32)));
                        }
                }
        }
}

int SurfaceSampler::height(int x, int z) {
    canonicalColumn(x, z);
    const uint64_t key = (uint64_t(x) << 32) | unsigned(z);
    if (auto it = heights.find(key); it != heights.end()) return it->second;
    // A root patch samples up to 257x257 columns while it refines water.
    if (heights.size() > (size_t(1) << 17)) heights.clear();
    const auto* edit = editAt(x, z);
    const int value = edit ? edit->groundY[ColumnEdit::index(x % Chunk::SIZE_X,
                                                             z % Chunk::SIZE_Z)]
                      : mouths.contains(key)
                          ? mouths.at(key)
                          : samplerFor(x, z).tileSurface(x, z);
    heights[key] = value;
    return value;
}

void SurfaceSampler::setSnow(
    std::shared_ptr<const snow::polar::SurfaceSnapshot> value) {
    snow = std::move(value);
    packHeights.clear();
    regionalIceTops.clear();
}

bool SurfaceSampler::iceFeatureAt(int x, int z, bool sea) const {
    if (!snow || !snow->iceFeature ||
        snow->iceFeature->size() != world.regions.size())
        return false;
    canonicalColumn(x, z);
    return surface_ice::regionalFeatureDepth(world, *snow->iceFeature, x, z,
                                             sea) > 0;
}

SurfaceSampler::RegionalIce SurfaceSampler::regionalIceAt(int x, int z) {
    if (!snow || !snow->iceBlock || !snow->iceFeature) return {};
    canonicalColumn(x, z);
    const uint64_t key = (uint64_t(x) << 32) | unsigned(z);
    if (const auto it = regionalIceTops.find(key); it != regionalIceTops.end())
        return it->second;

    RegionalIce ice;
    if (iceFeatureAt(x, z, true)) {
        const auto* edit = editAt(x, z);
        const auto* hydro = world.hydrology.get();
        if (!edit && hydro && hydro->certifiedSeaAt(x, z).wet()) {
            ice = {float(WaterSurface::SeaBoundary), true};
        } else {
            // A dry feature region has no surface ice to project.
            const bool needsHeight = !hydro || hydro->riverAt(x, z);
            const auto water =
                generatedWater(x, z, needsHeight ? groundBed(x, z) : -1);
            const bool sea =
                !water.reach && water.body <= GeneratedHydrology::Sea;
            ice.feature = water.wet() && (sea || iceFeatureAt(x, z, false));
            if (ice.feature && water.topTile() > height(x, z) &&
                (!edit || !edit->suppresses(x % Chunk::SIZE_X, water.topTile(),
                                            z % Chunk::SIZE_Z)))
                ice.top = float(water.topTile() + 1);
        }
    }
    if (regionalIceTops.size() >= (size_t(1) << 17)) regionalIceTops.clear();
    regionalIceTops.emplace(key, ice);
    return ice;
}

float SurfaceSampler::iceTop(int x, int z) {
    if (!snow || !snow->iceBlock) return 0;
    canonicalColumn(x, z);
    const auto top = snow->iceTop(x, z);
    float result = top ? float(double(*top) / snow::UnitsPerCubicMetre)
                       : regionalIceAt(x, z).top;
    // The Ice Grave freezes every occupied water cell to the bed, so distant
    // water is covered even when no runtime feature or ledger record names it.
    const float polarWeight = features::polarFreezeWeight(world, x, z);
    if (polarWeight > 0.f) {
        const auto& terrain = samplerFor(x, z);
        const int bed = terrain.floorSurface(x, z);
        const auto water = generatedWater(x, z, bed);
        if (water.wet()) {
            int top = water.topTile();
            const int ordinary =
                polarWeight == 1.f
                    ? 0
                    : terrain.featureIceDepth(
                          x, z,
                          !water.reach &&
                              water.body <= GeneratedHydrology::Sea);
            const int thickness = int(
                std::lround(ordinary + (top - bed - ordinary) * polarWeight));
            const int bottom = top - thickness + 1;
            if (const auto* edit = editAt(x, z))
                while (top >= bottom && edit->suppresses(x % Chunk::SIZE_X, top,
                                                         z % Chunk::SIZE_Z))
                    --top;
            if (top >= bottom) result = std::max(result, float(top + 1));
        }
    }
    return result;
}

bool SurfaceSampler::weatherAffectsWater(int x0, int z0, int x1, int z1,
                                         bool includeSnow) const {
    if (!snow) return false;
    const WorldWrap wrap = world.wrap();
    if (!snow->ice.empty()) {
        for (int x = std::max(0, x0) / Chunk::SIZE_X; x <= x1 / Chunk::SIZE_X;
             ++x) {
            const auto found = snow->ice.lower_bound(
                {unsigned(x), unsigned(std::max(0, z0) / Chunk::SIZE_Z)});
            if (found != snow->ice.end() && found->first.first == unsigned(x) &&
                found->first.second <=
                    unsigned(std::max(0, z1) / Chunk::SIZE_Z))
                return true;
        }
        if (x0 < 0 || x1 >= width() ||
            (wrap.wrapsZ() && (z0 < 0 || z1 >= wrap.depth)))
            return true;
    }
    constexpr int size = WorldWrap::RegionSize;
    // The surrounding region centres contribute to the interpolated stock.
    const auto first = [](int tile) {
        return int(std::floor(tile / double(size) - .5));
    };
    const int firstZ = wrap.wrapsZ() ? first(z0) : std::max(0, first(z0));
    const int lastZ = wrap.wrapsZ() ? first(z1) + 1
                                    : std::min(world.height - 1, first(z1) + 1);
    for (int z = firstZ; z <= lastZ; ++z)
        for (int rx = first(x0); rx <= first(x1) + 1; ++rx) {
            const int rz = world.isSphere() ? z : int(wrap.wrapRegionZ(z));
            size_t i;
            if (world.isSphere()) {
                // Resolve the signed region through the atlas topology; an
                // independent X/Z wrap would read the opposite seam corner.
                const auto image = world.topology().canonicalRegion(rx, z);
                i = size_t(image.canonicalZ) * world.width + image.canonicalX;
            } else {
                i = size_t(rz) * world.width + wrap.wrapRegion(rx);
            }
            if (snow->iceBlock &&
                ((snow->iceFeature && i < snow->iceFeature->size() &&
                  (*snow->iceFeature)[i]) ||
                 (features::polarCap(world).freeze_to_bed &&
                  i < world.regions.size() &&
                  world.regions[i].hasOperation(TerrainOp::PolarCap))))
                return true;
            if (includeSnow && snow->initialPacks &&
                (features::polarWeight(world, (rx + .5) * size,
                                       (rz + .5) * size) > 0 ||
                 polar.depth(rx * size + size / 2, rz * size + size / 2,
                             snow->day) > 0))
                return true;
        }
    return false;
}

float SurfaceSampler::packTop(int x, int z) {
    if (!snow || !snow->block) return 0;
    canonicalColumn(x, z);
    double top = 0;
    if (const auto pinned = snow->editedTop(x, z))
        top = double(*pinned) / snow::UnitsPerCubicMetre;
    else if (snow->initialPacks)
        top = seasonalTop(x, z);
    if (const auto loose = snow->looseTop(x, z))
        top = std::max(top, double(*loose) / snow::UnitsPerCubicMetre);
    if (const auto ice = snow->iceTop(x, z))
        top = std::max(top, double(*ice) / snow::UnitsPerCubicMetre);
    else if (const auto regional = regionalIceAt(x, z); regional.top > 0) {
        const auto* edit = editAt(x, z);
        const bool cap =
            regional.feature &&
            (!edit || !edit->suppresses(x % Chunk::SIZE_X, int(regional.top),
                                        z % Chunk::SIZE_Z));
        top = std::max(top, double(regional.top) + (cap ? 1. : 0.));
    }
    return top > 0 ? float(top) : iceTop(x, z);
}

float SurfaceSampler::seasonalTop(int x, int z) {
    if (snow->fixture)
        if (const auto fixture =
                snow::polar::fixturePack(world, *snow->fixture, x, z))
            return float(double(fixture->top) / snow::UnitsPerCubicMetre);
    if (!snow::polar::supported(world)) return 0;

    const uint64_t key = (uint64_t(x) << 32) | unsigned(z);
    if (const auto cached = packHeights.find(key); cached != packHeights.end())
        return cached->second;
    const float polarWeight = features::polarWeight(world, x, z);
    const double ordinary =
        polarWeight == 1.f ? 0. : polar.depth(x, z, snow->day);
    const double depth =
        ordinary + (features::polarCap(world).snow_m - ordinary) * polarWeight;
    std::optional<snow::PackRun> pack;
    if (polarWeight == 1.f) {
        // The core adds a fixed depth to the generated land or waterline.
        // Height-only LOD vertices need no slope, shape or soil sampling.
        const int ground = groundBed(x, z);
        const auto water = generatedWater(x, z, ground);
        if (!water.wet() || features::polarCap(world).freeze_to_bed)
            pack = snow::polar::Baselines::runAbove(
                (water.wet() ? water.topTile() : ground) + 1, depth);
    } else if (depth > 0) {
        auto& sampler = samplerFor(x, z);
        const auto ground = sampler.sample(x, z);
        // Match the detailed pack's dry/wet decision. The raw footprint can
        // include a full shore cube that leaves no room for water.
        const bool provisional = provisionalWater();
        auto water = provisional
                         ? generatedWater(x, z, sampler.floorSurface(x, z))
                         : sampler.water(x, z, ground.surface_y);
        if (provisional && water.wet() &&
            water.height() <= ground.surface_y + 1)
            water = sampler.water(x, z, ground.surface_y);
        if (water.wet()) {
            if (polarWeight > 0.f && features::polarCap(world).freeze_to_bed)
                pack = snow::polar::Baselines::runAbove(
                    water.topTile() + 1,
                    double(features::polarCap(world).snow_m) * polarWeight);
        } else {
            const auto shape = sampler.surfaceShape(x, z);
            if (ground.glacier != GlacierSurface::None || shape.code() ||
                ground.slope < 1 || polarWeight > 0.f) {
                ColumnGenerationInput stock;
                stock.surface_y = ground.surface_y;
                stock.glacier = ground.glacier;
                stock.slope = ground.slope;
                if (ground.slope < 1) stock.snowSlope = sampler.snowSlope(x, z);
                stock.groundShape = shape;
                pack = snow::polar::Baselines::run(stock, depth, polarWeight);
            }
        }
    }
    if (packHeights.size() >= 65536) packHeights.clear();
    return packHeights
        .emplace(key, pack ? float(double(snow::projectedPackTop(*pack)) /
                                   snow::UnitsPerCubicMetre)
                           : 0.f)
        .first->second;
}

float SurfaceSampler::exteriorHeight(int x, int z) {
    return std::max(float(height(x, z) + 1), packTop(x, z));
}

TileShape SurfaceSampler::groundShape(int x, int z) {
    return column(x, z).groundShape;
}

const ColumnEdit* SurfaceSampler::editAt(int x, int z) {
    if (!edits || edits->empty()) return nullptr;
    canonicalColumn(x, z);
    const uint64_t key =
        editKey(unsigned(x / Chunk::SIZE_X), unsigned(z / Chunk::SIZE_Z));
    if (key != lastEditKey) {
        const auto it = edits->find(key);
        lastEditKey = key;
        lastEdit = it == edits->end() ? nullptr : it->second.get();
    }
    return lastEdit;
}

namespace {
// Once a regrowth event expires, distant terrain still needs the target
// for the current block. The generated cover belongs to the old surface.
Tile ratedCover(const World& world, const IAssets& assets,
                const FloraSpeciesTable& rules, TilePos p, uint8_t block,
                int quality, double slope, bool submerged) {
    Tile tile{};
    tile.block_id = block;
    const auto soil = rules.soilOfBlock(block).first;
    if (!soil || !quality) return tile;
    const auto& region =
        world.regions[size_t(p.z / WorldWrap::RegionSize) * world.width +
                      p.x / WorldWrap::RegionSize];
    const auto profile = GroundCoverGenerator::select(
        region, soil, assets, world.genSettings.feature_seed, submerged,
        world.featureContext.get(), true);
    const auto density =
        GroundCoverGenerator::densityFromQuality(profile, quality, slope);
    const int target = std::clamp(
        int(std::lround(density *
                        world.coverFactor(world.vegetationAt(p.x, p.z)))),
        0, 15);
    if (target) tile.setCover(profile.cover_id, uint8_t(target));
    return tile;
}

int naturalQuality(const World& world, TilePos p,
                   const SurfaceColumn& generated) {
    const bool floor = generated.roofUnderY >= 0 && p.y < generated.roofUnderY;
    return world.naturalSoilQuality(
        p, floor ? generated.floorY : generated.surfaceY, floor ? 1 : 0);
}
}  // namespace

float SurfaceSampler::grassHeight(int x, int z) {
    canonicalColumn(x, z);
    if (!grassRules) grassRules = std::make_shared<FloraSpeciesTable>(assets);
    if (grassRules->grass().empty()) return 0;
    const auto c = column(x, z);
    if (c.surfaceY < 0 || c.snowTop || c.glacier || c.water.wet() ||
        c.roofUnderY >= 0)
        return 0;
    const TilePos p{x, c.surfaceY, z};
    const auto assigned = edits ? edits->soilAt(p) : std::nullopt;
    const auto* event = edits ? edits->grassAt(p) : nullptr;
    if (event && event->state == grass::State::Cleared) return 0;
    Tile tile{};
    if (c.soil.count) tile.block_id = c.soil.layers[0].block_id;
    tile.setCover(c.soil.cover, c.soil.coverDensity);
    if (auto* edit = editAt(x, z)) {
        int i = ColumnEdit::index(x % 16, z % 16);
        if (!event && !assigned &&
            (tile.block_id != edit->groundBlock[i] ||
             generatedColumn(x, z).surfaceY != c.surfaceY ||
             generatedColumn(x, z).groundShape != c.groundShape))
            return 0;
        tile.block_id = edit->groundBlock[i];
        for (const auto& [slab, blob] : edit->structure) {
            if ((slab + 1) * 16 <= c.surfaceY + 1 || !blob) continue;
            if (localGeometry.size() >= 16) localGeometry.clear();
            auto& chunk = localGeometry[blob.get()];
            if (!chunk) {
                chunk = std::make_unique<Chunk>();
                chunk_codec::decode(*blob, *chunk);
            }
            for (int y = std::max(0, c.surfaceY + 1 - slab * 16); y < 16; ++y)
                if (chunk->tiles[z % 16][y][x % 16].isSolid()) return 0;
        }
    }
    const int quality =
        assigned ? *assigned : naturalQuality(world, p, generatedColumn(x, z));
    if (assigned && !event)
        tile = ratedCover(world, assets, *grassRules, p, tile.block_id, quality,
                          samplerFor(x, z).sample(x, z).slope, false);
    if (event && event->block == tile.block_id) {
        uint8_t density = event->density;
        if (event->state == grass::State::Regrowing) {
            double duration = grass::DefaultMaturityDays;
            for (const auto& r : grassRules->grass())
                if (r.site.id == event->species) {
                    duration = r.recipe.maturity;
                    break;
                }
            const double growth = std::clamp(
                (edits->grassDay - event->day) *
                    soil_quality::growthRate(quality) / std::max(duration, .01),
                0., 1.);
            if (growth < 0.05) return 0;
            density =
                uint8_t(std::clamp(int(std::lround(event->density * growth)), 1,
                                   int(event->density)));
        }
        tile.setCover(event->cover, density);
    }
    auto patch = grass::at(*grassRules, world, x, c.surfaceY, z, tile, event,
                           edits ? edits->grassDay : 0, quality);
    if (!patch.rule ||
        !floraSupportHeight(patch.rule->site, {tile, c.groundShape}, .5f, .5f))
        return 0;
    return patch.height * patch.coverage;
}

CoverTexel SurfaceSampler::cover(int x, int z) {
    // Any settled snow hides the ground cover, including a centimetre layer
    // that the LOD draws at the ground top rather than as a raised block.
    if (packTop(x, z) > height(x, z) + .005f) return {};
    const auto column = generatedColumn(x, z);
    if (edits && !edits->fields.empty()) {
        int wx = x, wz = z;
        canonicalColumn(wx, wz);
        const TilePos p{wx, height(x, z), wz};
        if (auto* e = edits->grassAt(p)) {
            if (e->state == grass::State::Cleared) return {};
            auto soil = column.soil;
            soil.cover = e->cover;
            soil.coverDensity = e->density;
            if (e->state == grass::State::Regrowing) {
                if (!grassRules)
                    grassRules = std::make_shared<FloraSpeciesTable>(assets);
                double duration = grass::DefaultMaturityDays;
                for (const auto& r : grassRules->grass())
                    if (r.site.id == e->species) {
                        duration = r.recipe.maturity;
                        break;
                    }
                const auto assigned = edits->soilAt(p);
                const int quality =
                    assigned ? *assigned : naturalQuality(world, p, column);
                const double growth =
                    std::clamp((edits->grassDay - e->day) *
                                   soil_quality::growthRate(quality) /
                                   std::max(duration, .01),
                               0., 1.);
                if (growth < 0.05) return {};
                soil.coverDensity = uint8_t(std::clamp(
                    int(std::lround(e->density * growth)), 1, int(e->density)));
            }
            return generatedCover(x, z, soil);
        }
    }
    if (edits && (!edits->soils.empty() || !edits->empty())) {
        int wx = x, wz = z;
        canonicalColumn(wx, wz);
        const auto* edit = editAt(wx, wz);
        const int i = ColumnEdit::index(wx % Chunk::SIZE_X, wz % Chunk::SIZE_Z);
        const TilePos p{wx, edit ? edit->groundY[i] : column.surfaceY, wz};
        if (auto q = edits->soilAt(p)) {
            if (!grassRules)
                grassRules = std::make_shared<FloraSpeciesTable>(assets);
            auto soil = column.soil;
            const uint8_t block = edit         ? edit->groundBlock[i]
                                  : soil.count ? soil.layers[0].block_id
                                               : 0;
            const auto tile = ratedCover(
                world, assets, *grassRules, p, block, *q,
                samplerFor(wx, wz).sample(wx, wz).slope, column.water.wet());
            soil.cover = tile.cover;
            soil.coverDensity = tile.coverDensity();
            return generatedCover(x, z, soil);
        }
        if (edit && (p.y != column.surfaceY ||
                     edit->groundShape[i] != column.groundShape))
            return {};
    }
    return generatedCover(x, z, column.soil);
}

CoverTexel SurfaceSampler::generatedCover(int x, int z,
                                          const SoilColumn& soil) const {
    if (!soil.cover || !assets.hasStorage<GroundCover>()) return {};
    const auto& definition = assets.getStorage<GroundCover>().get(soil.cover);
    const auto layer =
        assets.getMaterialAlbedoLayer(definition.overlay_material);
    if (layer >= 255) return {};
    int cx = x, cz = z;
    if (world.isSphere())
        canonicalColumn(cx, cz);
    else
        cx = wrapX(x);
    const auto [humidity, temperature] =
        ground_cover_climate::at(world, cx + 0.5, cz + 0.5);
    return {uint8_t(layer + 1), uint8_t(soil.coverDensity * 17),
            ground_cover_climate::packRgb565(
                definition.tint_gradient.at(humidity, temperature))};
}

int SurfaceSampler::structureTop(int x, int z) {
    const auto* edit = editAt(x, z);
    return edit ? edit->structureTopY() : -1;
}

void SurfaceSampler::setReservoirs(
    std::shared_ptr<const ReservoirSnapshot> value) {
    reservoirs = std::move(value);
    waterSamples.clear();
    generatedSamples.clear();
    regionalIceTops.clear();
}

void SurfaceSampler::setEdits(std::shared_ptr<const EditMap> value) {
    edits = std::move(value);
    lastEditKey = UINT64_MAX;
    lastEdit = nullptr;
    localGeometry.clear();
    // Generated columns stay valid; heights include edits.
    heights.clear();
    waterSamples.clear();
    regionalIceTops.clear();
}

namespace {
bool landmarkCliffs(const World& world) {
    if (world.isSphere())
        return world.generatorVersion >= WorldMeta::SphereLandmarksVersion;
    return world.generatorVersion >= WorldMeta::CliffLandmarkVersion;
}

// Smooth triangles spanning an ice wall sample soil beyond its footprint.
// Include a four-tile collar so the wall and its neighbour share a grid.
bool glacierIntersects(const World& world, int x, int z, int side) {
    if (world.generatorVersion < WorldMeta::GlacierLandformVersion)
        return false;
    const int rx = x / WorldWrap::RegionSize, rz = z / WorldWrap::RegionSize;
    for (int row = std::max(0, rz - 1);
         row <= std::min(world.height - 1, rz + 1); ++row)
        for (int col = std::max(0, rx - 1);
             col <= std::min(world.width - 1, rx + 1); ++col) {
            const auto& owner = world.regions[size_t(row) * world.width + col];
            if (!owner.hasOperation(TerrainOp::IceMass)) continue;
            const auto ice =
                landforms::glacierAt(col, row, world.genSettings.feature_seed,
                                     world.featureContext.get());
            const double dx = ice.centerX - std::clamp(ice.centerX, double(x),
                                                       double(x + side));
            const double dz = ice.centerZ - std::clamp(ice.centerZ, double(z),
                                                       double(z + side));
            if (std::hypot(dx, dz) <= ice.extent + 4) return true;
        }
    return false;
}
}  // namespace

bool SurfaceSampler::hasCliffCell(int x, int z) const {
    if (!landmarkCliffs(world)) return false;
    constexpr int size = TerrainTuning::CliffCellRegions;
    canonicalColumn(x, z);
    const int rx = x / TerrainTuning::RegionX;
    const int rz = z / TerrainTuning::RegionZ;
    const auto cell = landforms::cliffCellAt(rx / size * size, rz / size * size,
                                             world.width, world.height);
    return cell.valid() &&
           world.regions[size_t(cell.centerZ) * world.width + cell.centerX]
               .hasOperation(TerrainOp::Ridge);
}

bool SurfaceSampler::hasCliffRoof(int x, int z) {
    if (world.generatorVersion < WorldMeta::CliffVersion ||
        (landmarkCliffs(world) && !hasCliffCell(x, z)))
        return false;
    canonicalColumn(x, z);
    const auto cliff = samplerFor(x, z).cliff(x, z);
    if (!cliff.present) return false;
    const auto* edit = editAt(x, z);
    if (!edit) return true;
    const int i = ColumnEdit::index(x % Chunk::SIZE_X, z % Chunk::SIZE_Z);
    return edit->groundY[i] == cliff.roofTopY;
}

bool SurfaceSampler::needsSteppedGeometry(int x0, int z0, int x1, int z1) {
    if (!mouthGrids.empty())
        for (int z = z0 - int(WorldWrap::mod(z0, 32)); z < z1; z += 32)
            for (int x = x0 - int(WorldWrap::mod(x0, 32)); x < x1; x += 32)
                if (mouthGrid(x, z)) return true;
    if (!landmarkCliffs(world)) return false;
    constexpr int side = 32;
    const int firstX = x0 - WorldWrap::mod(x0, side);
    const int firstZ = z0 - WorldWrap::mod(z0, side);
    for (int z = firstZ; z < z1; z += side)
        for (int x = firstX; x < x1; x += side) {
            int wx = x, wz = z;
            canonicalColumn(wx, wz);
            const uint64_t key = (uint64_t(wx) << 32) | unsigned(wz);
            const auto [it, inserted] = steppedGeometry.try_emplace(key);
            if (inserted) {
                it->second = glacierIntersects(world, wx, wz, side) ||
                             (hasCliffCell(wx, wz) &&
                              samplerFor(wx, wz).cliffIntersects(wx, wz, side));
            }
            if (it->second) return true;
        }
    return false;
}

RockColumn SurfaceSampler::rockColumnAt(const RegionInput& data, int x,
                                        int z) const {
    int cx = x, cz = z;
    canonicalColumn(cx, cz);
    const uint64_t key = (uint64_t(uint32_t(cx)) << 32) | uint32_t(cz);
    if (const auto it = rockSamples.find(key); it != rockSamples.end())
        return it->second;
    if (rockSamples.size() >= (size_t(1) << 15)) rockSamples.clear();
    RockColumn value = data.terrain.rockAt(cx, cz);
    rockSamples.emplace(key, value);
    return value;
}

uint16_t SurfaceSampler::material(const RegionInput& data,
                                  const SurfaceColumn& column, int x, int y,
                                  int z) const {
    const auto& center =
        data.terrain.at(data.terrain.center.x, data.terrain.center.y);
    const auto& region = center.region;
    const auto rock = rockColumnAt(data, x, z);
    const int ceiling = rock.layers ? rock.ceiling : region.land_height_m;
    const auto* selected = LocationGenerator::layerAtDepth(
        rock.layers ? *rock.layers : data.rocks, std::max(0, ceiling - y));
    const int soilDepth = column.surfaceY - y;
    for (int i = 0; i < column.soil.count; ++i) {
        const auto& layer = column.soil.layers[i];
        if (soilDepth >= layer.depth_from_surface_m &&
            soilDepth < layer.depth_from_surface_m + layer.thickness_m) {
            selected = &layer;
            break;
        }
    }
    // A volcano is built above the region's natural strata. Its exposed rock
    // is the landmark substrate, not the deepest regional layer that happens
    // to fall at that height.
    if (column.soil.rockExposed && column.soil.count > 0 &&
        column.soil.layers[0].block_id != center.ice_block_id &&
        y > region.land_height_m)
        selected = &column.soil.layers[0];
    return assets.getMaterialAlbedoLayer(
        assets.getStorage<Block>().get(selected->block_id).material);
}

SurfaceColumn SurfaceSampler::column(int x, int z) {
    const auto turn = world.isSphere()
                          ? world.topology().canonicalTile(x, z).turn
                          : SurfaceTurn::Identity;
    auto result = generatedColumn(x, z);
    const auto* edit = editAt(x, z);
    result.water = waterAt(x, z);
    if (edit) {
        canonicalColumn(x, z);
        const int i = ColumnEdit::index(x % Chunk::SIZE_X, z % Chunk::SIZE_Z);
        const bool heightChanged = edit->groundY[i] != result.surfaceY;
        result.surfaceY = edit->groundY[i];
        result.groundShape = edit->groundShape[i];
        if (heightChanged) {
            result.roofUnderY = -1;
            result.floorY = result.surfaceY;
        }
        if (const auto block = edit->groundBlock[i]) {
            result.material = assets.getMaterialAlbedoLayer(
                assets.getStorage<Block>().get(block).material);
            if (heightChanged) result.rockMaterial = result.material;
        }
    }
    const float top = packTop(x, z);
    if (top > result.surfaceY + 1) result.snowTop = top;
    // A fully excavated column has surfaceY == -1. Zero pack height
    // still means no snow, even when it exceeds that sentinel.
    if (top > 0 && top > result.surfaceY + .005f) {
        // Snow on a glacier caps its crest. Keep the exposed ice on walls.
        result.material = frozenMaterial(x, z, top);
        if (result.roofUnderY < 0 && !result.glacier)
            result.rockMaterial = result.material;
    }
    if (turn == SurfaceTurn::Rotate180)
        result.groundShape = result.groundShape.rotated(2);
    return result;
}

uint16_t SurfaceSampler::frozenMaterial(int x, int z, float top) {
    const float lid = iceTop(x, z);
    const auto block =
        lid > 0 && lid >= top - .001f ? snow->iceBlock : snow->block;
    return assets.getMaterialAlbedoLayer(
        assets.getStorage<Block>().get(block).material);
}

std::pair<uint16_t, uint16_t> SurfaceSampler::surfaceMaterials(int x, int z) {
    // Skip substrate sampling under snow except near glacier walls.
    const float top = packTop(x, z);
    if (top > 0 && top > height(x, z) + .005f) {
        if (samplerFor(x, z).glacierAt(x, z)) {
            const auto surface = column(x, z);
            return {surface.material, surface.rockMaterial};
        }
        const auto material = frozenMaterial(x, z, top);
        return {material, material};
    }
    const auto surface = column(x, z);
    return {surface.material, surface.rockMaterial};
}

SurfaceColumn SurfaceSampler::generatedColumn(int x, int z) {
    canonicalColumn(x, z);
    const uint64_t key = (uint64_t(x) << 32) | unsigned(z);
    if (auto it = columns.find(key); it != columns.end()) return it->second;
    if (columns.size() > (size_t(1) << 15)) columns.clear();
    auto& sampler = samplerFor(x, z);
    const auto& data = input(x, z);
    const auto terrain = sampler.sample(x, z);
    SurfaceColumn result;
    result.surfaceY = terrain.surface_y;
    result.glacier = terrain.glacier != GlacierSurface::None;
    const auto cliff = sampler.cliff(x, z);
    result.roofUnderY = cliff.present ? cliff.roofUnderY : -1;
    result.floorY = cliff.present ? cliff.floorY : result.surfaceY;
    const int bed = groundBed(x, z);
    result.water = generatedWater(x, z, bed);
    result.groundShape = sampler.surfaceShape(x, z);
    if (world.generatorVersion >= WorldMeta::LandformWetlandVersion &&
        result.water.wet() && result.water.surfaceY <= bed + 1 &&
        !result.groundShape.code())
        result.water = {};
    result.soil = sampler.soil(x, z, terrain, result.water);
    if (auto it = mouths.find(key); it != mouths.end()) {
        result.surfaceY = result.floorY = it->second;
        result.soil = {};
        result.groundShape =
            caves::FloorShapes(*world.caverns).at(x, result.surfaceY + 1, z);
    }
    result.material = material(data, result, x, result.surfaceY, z);
    // The smooth LOD uses one side material per column. Use the sediment
    // below the surface here; stepped LODs sample the actual layers by Y.
    if (result.soil.riverSediment) {
        result.rockMaterial = material(
            data, result, x, result.surfaceY - result.soil.depth_m + 1, z);
    } else if (result.soil.rockExposed) {
        // Steep volcano faces must read as basalt from a distance too.
        result.rockMaterial = result.material;
    } else {
        auto rockOnly = result;
        rockOnly.soil = {};
        result.rockMaterial = material(data, rockOnly, x, result.surfaceY, z);
    }
    columns[key] = result;
    return result;
}

GeneratedSurfaceSample SurfaceSampler::initialSurface(int x, int z,
                                                      PreviewSurface detail) {
    canonicalColumn(x, z);
    const auto& terrain = samplerFor(x, z);
    const double height = terrain.continuousGround(x, z);
    const int surfaceY = int(std::floor(height));
    const bool sphere = world.isSphere();
    const int bed = sphere ? terrain.floorSurface(x, z) : surfaceY;
    const auto water = terrain.water(x, z, bed);
    const auto volcano = terrain.volcanoAt(x, z);
    GeneratedSurfaceSample sample;
    sample.height = float(height);
    sample.glacier = terrain.glacierAt(x, z);
    sample.lava = volcano.lavaTopY > surfaceY;
    if (water.wet() && water.surfaceY > bed) {
        sample.waterDepth = std::max(.01f, water.height() - sample.height);
        const bool sea =
            sphere ? !water.reach && water.body <= GeneratedHydrology::Sea
                   : water.body == GeneratedHydrology::Sea;
        const auto ice = terrain.featureIce(x, z, sea);
        const int feature = ice.depth;
        sample.ice = feature > 0 ||
                     features::polarFreezeWeight(world, x, z) > 0.f ||
                     surface_ice::regionalThickness(
                         water, surface_ice::seasonalTargetAt(
                                    world, snow::polar::StartingDay, x, z)) > 0;
        sample.iceSheet = ice.sheet;
        if (sphere && feature > 0 && water.topTile() > surfaceY)
            sample.snowDepth = 1.f;
    }

    const bool paintSurface = detail != PreviewSurface::Geometry;
    if (!paintSurface && !sphere && !sample.glacier) return sample;
    const int day = snow::polar::seasonDay(snow::polar::StartingDay);
    const double stock =
        sample.lava || (sphere && water.wet()) || !snow::polar::supported(world)
            ? 0
            : polar.stock(x, z, day);
    if (!paintSurface && stock <= 0) return sample;
    const auto ground = terrain.sample(x, z);
    if (paintSurface) {
        SurfaceColumn substrate;
        substrate.surfaceY = surfaceY;
        substrate.soil = terrain.soil(x, z, ground, water);
        sample.material = material(input(x, z), substrate, x, surfaceY, z);
        sample.cover = generatedCover(x, z, substrate.soil);
        sample.coverType = substrate.soil.cover;
        if (volcano.ventCenter && volcano.ventBlock && !sample.lava)
            sample.material = assets.getMaterialAlbedoLayer(
                assets.getStorage<Block>().get(volcano.ventBlock).material);
    }
    if (stock > 0) {
        ColumnGenerationInput support;
        support.glacier = ground.glacier;
        if (!sphere && !sample.glacier && detail == PreviewSurface::RiverClip &&
            !water.wet()) {
            // A close overhead clip resolves the gameplay ramp pattern into
            // bright dashes. Use continuous relief at the scale of the clip
            // to retain the snowline without sampling those individual ramps.
            constexpr int radius = 4;
            const double dx = terrain.continuousGround(x + radius, z) -
                              terrain.continuousGround(x - radius, z);
            const double dz = terrain.continuousGround(x, z + radius) -
                              terrain.continuousGround(x, z - radius);
            support.slope = std::hypot(dx, dz) / (2 * radius);
            sample.snowDepth =
                float(std::lerp(stock * snow::polar::retention(support), stock,
                                double(features::polarWeight(world, x, z))));
            return sample;
        }
        support.surface_y = ground.surface_y;
        support.slope = ground.slope;
        support.water = water;
        support.generatedWet = water.wet();
        if (!support.generatedWet) {
            support.groundShape = terrain.surfaceShape(x, z);
            if (ground.slope < 1) support.snowSlope = terrain.snowSlope(x, z);
        }
        if (const auto pack = polar.at(x, z, support, day))
            sample.snowDepth =
                float(double(pack->volume()) / snow::UnitsPerCubicMetre);
    }
    return sample;
}

bool SurfaceSampler::fineSurfaceIntersects(int x, int z, int size) {
    canonicalColumn(x, z);
    return samplerFor(x, z).fineSurfaceIntersects(x, z, size) ||
           hasChannel(x, z, x + size, z + size);
}

bool SurfaceSampler::hasEdits(int x0, int z0, int x1, int z1) {
    if (!edits || edits->empty()) return false;
    for (int z = z0 / Chunk::SIZE_Z; z <= (z1 - 1) / Chunk::SIZE_Z; ++z)
        for (int x = x0 / Chunk::SIZE_X; x <= (x1 - 1) / Chunk::SIZE_X; ++x)
            if (editAt(x * Chunk::SIZE_X, z * Chunk::SIZE_Z)) return true;
    return false;
}

int SurfaceSampler::channelFloorLevel(int x, int z, int radius) const {
    return world.hydrology ? world.hydrology->channelFloorLevel(x, z, radius)
                           : -1;
}

bool SurfaceSampler::hasChannel(int x0, int z0, int x1, int z1) const {
    if (reservoirs && reservoirs->poolIntersects(x0, z0, x1, z1, width()))
        return true;
    return world.hydrology && world.hydrology->hasChannel(x0, z0, x1, z1);
}

bool SurfaceSampler::hasUnrefinedWater(int x0, int z0, int x1, int z1) const {
    return provisionalWater() &&
           world.hydrology->needsRefinement(x0, z0, x1, z1);
}

bool SurfaceSampler::submerged(int x, int z, float y, bool preview) {
    if (!editAt(x, z) && (!reservoirs || (reservoirs->cells.empty() &&
                                          reservoirs->pools.empty()))) {
        const int ceiling = world.hydrology
                                ? world.hydrology->waterCeilingAt(x, z)
                                : WaterSurface::SeaBoundary;
        if (y >= ceiling) return false;
    }
    const auto water = projectedWater(x, z, preview);
    return water.wet() && water.submerged(y, groundBed(x, z));
}

bool SurfaceSampler::uniformWater(int x0, int z0, int x1, int z1,
                                  WaterSurface sample) {
    if (hasChannel(x0, z0, x1, z1) || hasEdits(x0, z0, x1, z1)) return false;
    if (reservoirs) {
        if (reservoirs->cells.intersects(x0, z0, x1, z1)) return false;
        if (world.hydrology)
            for (const auto& [body, level] : reservoirs->levels)
                if (world.hydrology->mayContainBody(body, x0, z0, x1, z1)) {
                    if (body == GeneratedHydrology::Sea &&
                        sample.body == body &&
                        world.hydrology->uniformLoweredSea(x0, z0, x1, z1,
                                                           level))
                        continue;
                    return false;
                }
    }
    auto baseline = sample;
    if (weatherAffectsWater(x0, z0, x1, z1, false)) {
        baseline = projectedWater((x0 + x1) / 2, (z0 + z1) / 2, false);
        for (int x : {x0, (x0 + x1) / 2, x1 - 1})
            for (int z : {z0, (z0 + z1) / 2, z1 - 1})
                if (waterAt(x, z).height() != sample.height()) return false;
    }
    if (world.hydrology && waterDetail != WaterDetail::Preview)
        return world.hydrology->uniformWater(x0, z0, x1, z1, baseline.body,
                                             provisionalWater());
    for (int x : {x0, (x0 + x1) / 2, x1 - 1})
        for (int z : {z0, (z0 + z1) / 2, z1 - 1})
            if (waterAt(x, z).height() != sample.height()) return false;
    return true;
}

// Patches are canonical. The pool lies within the central 24 tiles of
// its region, even with summit jitter. Check deposits independently so a
// one-cell breach survives even the coarsest terrain sampling interval.
bool SurfaceSampler::hasMolten(int x0, int z0, int x1, int z1) const {
    if (lava) {
        for (auto it = lava->tops.lower_bound({x0, 0});
             it != lava->tops.end() && it->first.first < x1; ++it)
            if (it->first.second >= z0 && it->first.second < z1) return true;
    }
    constexpr int side = TerrainTuning::RegionX;
    for (int rz = std::max(0, z0 / side); rz < world.height && rz * side < z1;
         ++rz)
        for (int rx = std::max(0, x0 / side);
             rx < world.width && rx * side < x1; ++rx) {
            int x = rx * side + side / 2, z = rz * side + side / 2;
            if (x + 12 >= x0 && x - 12 < x1 && z + 12 >= z0 && z - 12 < z1 &&
                world.regions[rz * world.width + rx].hasOperation(
                    TerrainOp::Cone))
                return true;
        }
    return false;
}

SurfaceSampler::MoltenColumn SurfaceSampler::moltenAt(int x, int z) {
    canonicalColumn(x, z);
    if (!hasMolten(x, z, x + 1, z + 1)) return {};
    MoltenColumn result;
    const auto vent = samplerFor(x, z).volcanoAt(x, z);
    if (vent.lavaTopY >= 0) {
        // Digging below the original vent does not create new crater volume.
        const int bed =
            std::max(height(x, z), samplerFor(x, z).tileSurface(x, z));
        const LavaFlow::Crater* body = nullptr;
        if (lava) {
            auto it = lava->craters.find(vent.owner);
            if (it != lava->craters.end()) body = &it->second;
        }
        for (int y = vent.lavaTopY; y > bed; --y) {
            const int fill = body ? body->fill({x, y, z}) : 255;
            if (!fill) continue;
            result = {float(bed + 1), y + fill / 255.f, false};
            break;
        }
    }
    if (lava) {
        const auto it = lava->tops.find({x, z});
        if (it != lava->tops.end()) {
            const auto [base, y, volume, feeder] = it->second;
            float bottom = float(y);
            if (y == height(x, z)) {
                tile_geometry::CellGeometry ground;
                ground.tryAdd({1, 1, groundShape(x, z)});
                bottom += ground.supportHeight({0, 0}, {1, 1}).value_or(1);
            }
            const float top = std::min(float(y + 1), bottom + volume / 255.f);
            if (y >= height(x, z) && top > bottom && top > result.top) {
                result = {base < y ? float(base) : bottom, top,
                          base < y || (feeder && feeder->y > y)};
                if (feeder && feeder->y == y) {
                    const auto from = world.topology()
                                          .nearestTileImage(*feeder, x, z)
                                          .unwrapped;
                    result.flow = {float(x - from.x), float(z - from.z)};
                }
            }
        }
    }
    return result;
}

WaterSurface SurfaceSampler::waterAt(int x, int z) {
    auto water = sampleWater(x, z, false);
    if (water.reach && world.isSphere() &&
        world.topology().canonicalTile(x, z).turn == SurfaceTurn::Rotate180)
        water.flow = {-water.flow.x, -water.flow.y};
    return water;
}

WaterSurface SurfaceSampler::sampleWater(int x, int z, bool preview) {
    auto water = projectedWater(x, z, preview);
    if (!water.wet() || !snow || !snow->iceBlock) return water;
    const float top = iceTop(x, z);
    return top > 0 && top + .01 >= water.height() ? WaterSurface{} : water;
}

WaterSurface SurfaceSampler::projectedWater(int x, int z, bool preview) {
    canonicalColumn(x, z);
    const uint64_t key = (uint64_t(x) << 32) | unsigned(z);
    if (!preview)
        if (auto it = waterSamples.find(key); it != waterSamples.end())
            return it->second;
    // River stages and generator 38's local wetland pools need the column
    // ground. Without it their distant surface would fall back to a flat body
    // level and hover above the terrain as a water plateau.
    const bool needsHeight = !world.hydrology ||
                             world.hydrology->riverAt(x, z) ||
                             world.hydrology->needsLocalGround(x, z);
    const int baseGround = needsHeight ? groundBed(x, z) : -1;
    auto result = preview && world.hydrology
                      ? world.hydrology->previewWaterAt(x, z, baseGround)
                      : generatedWater(x, z, baseGround);
    // Keep a distant local pool from hanging above an open downhill cell.
    // The detailed sampler applies the same spill clamp.
    if (world.hydrology && result.wet() && !result.body && !result.reach &&
        world.hydrology->needsLocalGround(x, z)) {
        // A pool whose shape was not carved owns no water; the detailed
        // sampler applies the same gate.
        const int localGround = groundBed(x, z);
        if (localGround >= int(std::floor(samplerFor(x, z).baseHeight(x, z))))
            result = {};
        if (result.wet()) {
            int allowed = std::numeric_limits<int>::max();
            for (const auto [dx, dz] : std::array<Vec2i, 4>{
                     Vec2i{-1, 0}, Vec2i{1, 0}, Vec2i{0, -1}, Vec2i{0, 1}}) {
                const int nx = x + dx, nz = z + dz;
                const int ground = groundBed(nx, nz);
                const auto neighbor = world.hydrology->waterAt(nx, nz, ground);
                allowed = std::min(
                    allowed, neighbor.wet() ? neighbor.surfaceY : ground + 1);
            }
            if (result.surfaceY > allowed) {
                if (allowed <= localGround + 1)
                    result = {};
                else
                    result.surfaceY = allowed;
            }
        }
    }
    // The map preview uses generated water to colour frozen coastal
    // artwork. Gameplay projection exposes only the mobile surface.
    const bool frozenCore = !preview && waterDetail != WaterDetail::Preview &&
                            features::polarFreezeWeight(world, x, z) >= 1.f;
    if (frozenCore) result = {};
    if (reservoirs &&
        (reservoirs->levels.contains(result.body) ||
         reservoirs->riverStages.contains(result.reach) ||
         reservoirs->poolIntersects(x, z, x + 1, z + 1, width()))) {
        const int ground = groundBed(x, z);
        // A provisional coastal sample does not prove membership as the
        // ocean recedes. Resolve the actual baseline before applying a level.
        if (!preview && provisionalWater() &&
            reservoirs->levels.contains(result.body))
            result = world.hydrology->waterAt(x, z, ground);
        const auto body = result.body;
        // A lowered standing body may need a new connectivity survey.
        // Wait for the resident voxel's answer before applying that effect.
        if (preview && body && !result.reach &&
            reservoirs->level(body, result.surfaceY) < result.surfaceY)
            result = {};
        else
            result = reservoirs->projectStanding(
                preview ? nullptr : world.hydrology.get(), x, z, ground, result,
                true,
                generatedColumn(x, z).groundShape.code() != 0 &&
                    world.generatorVersion >=
                        WorldMeta::LandformWetlandVersion);
        if (!preview && !result.wet())
            result = reservoirs->projectLakeInflow(world.hydrology.get(), x, z,
                                                   ground, body);
    }
    if (const auto* edit = editAt(x, z); edit && !frozenCore) {
        const int i = ColumnEdit::index(x % Chunk::SIZE_X, z % Chunk::SIZE_Z);
        result = edit->waterAt(i, result);
    }
    // Edits can cap the generated reservoir, not the exact water projected
    // by the live ledger into the newly dug opening.
    if (reservoirs &&
        (reservoirs->poolIntersects(x, z, x + 1, z + 1, width()) ||
         reservoirs->localTop(x, z) >= 0 ||
         reservoirs->streams.contains(key))) {
        const int ground = groundBed(x, z);
        std::optional<uint8_t> localFill;
        const int local = reservoirs->localTop(x, z) - 1;
        if (local >= ground &&
            (!world.reservoirs || world.reservoirs->partialCellWater()))
            if (const auto* edit = editAt(x, z)) {
                const auto* blob = edit->slab(local / Chunk::SIZE_Y);
                const int lx = x % Chunk::SIZE_X, lz = z % Chunk::SIZE_Z;
                const int index = ColumnEdit::index(lx, lz);
                tile_geometry::CellGeometry geometry;
                if (blob && *blob) {
                    if (localGeometry.size() >= 16) localGeometry.clear();
                    auto& slab = localGeometry[blob->get()];
                    if (!slab) {
                        slab = std::make_unique<Chunk>();
                        chunk_codec::decode(**blob, *slab);
                    }
                    geometry =
                        slab->solidCellAt(
                                Chunk::cell(lx, local % Chunk::SIZE_Y, lz))
                            .geometry();
                }
                if (geometry.empty() && local == ground &&
                    edit->groundShape[index].code())
                    geometry.tryAdd({1, edit->groundBlock[index],
                                     edit->groundShape[index]});
                if (!geometry.empty()) {
                    const auto profile = fluid::Profile::make(geometry);
                    const auto units = reservoirs->cells.fill({x, local, z});
                    localFill = uint8_t(
                        std::lround(255 * profile.levelForUnits(units)));
                }
            }
        result =
            reservoirs->projectLocal(x, z, ground, result, nullptr, localFill);
    }
    if (!preview) {
        if (waterSamples.size() >= (size_t(1) << 17)) waterSamples.clear();
        waterSamples.emplace(key, result);
    }
    return result;
}

int SurfaceSampler::groundBed(int x, int z) {
    canonicalColumn(x, z);
    const auto& terrain = samplerFor(x, z);
    if (const auto* edit = editAt(x, z)) {
        const int i = ColumnEdit::index(x % Chunk::SIZE_X, z % Chunk::SIZE_Z);
        if (edit->groundY[i] >= 0 &&
            edit->groundY[i] != terrain.tileSurface(x, z))
            return edit->groundY[i];
    }
    return terrain.floorSurface(x, z);
}

WaterSurface SurfaceSampler::generatedWater(int x, int z, int groundY) {
    // Generated water is a pure function of the column and the sampled
    // ground, and every pass over a patch asks about the same tiles: the
    // surface pass, the ice projection and the material map. Cache it like
    // the edited/ledger projection above.
    canonicalColumn(x, z);
    const uint64_t key = (uint64_t(uint32_t(x)) << 32) | uint32_t(uint32_t(z));
    if (const auto it = generatedSamples.find(key);
        it != generatedSamples.end() && it->second.first == groundY)
        return it->second.second;
    const auto value = generatedWaterUncached(x, z, groundY);
    if (generatedSamples.size() >= (size_t(1) << 17)) generatedSamples.clear();
    generatedSamples.emplace(key, std::pair<int, WaterSurface>{groundY, value});
    return value;
}

WaterSurface SurfaceSampler::generatedWaterUncached(int x, int z,
                                                    int groundY) const {
    // Volcano summit blocks own their water; the distant and unloaded query
    // must agree with detailed generation.
    if (landforms::dryAt(world, x, z)) return {};
    if (!world.hydrology) {
        canonicalColumn(x, z);
        const int rx = x / TerrainTuning::RegionX;
        const int rz = z / TerrainTuning::RegionZ;
        if (world.generatorVersion >= WorldMeta::DepressionTerrainVersion &&
            world.regions[size_t(rz) * world.width + rx].land ==
                LandType::DEPRESSION)
            return {};
        return WaterSurface::sea(groundY);
    }
    if (!provisionalWater()) return world.hydrology->waterAt(x, z, groundY);
    if (waterDetail == WaterDetail::Preview)
        return world.hydrology->previewWaterAt(x, z, groundY);
    // Include the exact interface with a standing body at river mouths,
    // even while the wider shoreline of a fallback patch is pending.
    if (const auto channel = world.hydrology->riverAt(x, z);
        channel && channel->distance <= channel->radius)
        return world.hydrology->waterAt(x, z, groundY);
    return world.hydrology->certifiedSeaAt(x, z);
}

uint16_t SurfaceSampler::materialAt(int x, int y, int z) {
    return materialAt(x, y, z, nullptr);
}

uint16_t SurfaceSampler::materialAt(int x, int y, int z,
                                    CoverTexel* floorCover) {
    if (floorCover) *floorCover = {};
    auto value = generatedColumn(x, z);
    if (value.roofUnderY >= 0) {
        if (y <= value.floorY) {
            canonicalColumn(x, z);
            value.soil = samplerFor(x, z).floorSoil(x, z, value.water);
            value.surfaceY = value.floorY;
            if (floorCover && y == value.floorY)
                *floorCover = generatedCover(x, z, value.soil);
        } else if (y < value.surfaceY) {
            value.soil = {};
        }
    }
    return material(input(x, z), value, x, y, z);
}
