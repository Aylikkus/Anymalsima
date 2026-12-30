#include <algorithm>
#include <climits>
#include <cmath>
#include <vector>

#include "flora_assets.hpp"
#include "selector_fixture.hpp"
#include "serialization/file_io.hpp"
#include "world/climate/local_temperature.hpp"
#include "world/climate/thermal_source_tracker.hpp"
#include "world/climate/thermal_sources.hpp"
#include "world/climate/world_clock.hpp"
#include "world/editing/world_editor.hpp"
#include "world/generation/features/load.hpp"
#include "world/generation/features/soil_effects.hpp"
#include "world/generation/landform_conflicts.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/layers_generator.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/lod/terrain_lod.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/save/world_map_codec.hpp"
#include "world/save/world_meta.hpp"
#include "world/trees/tree_generator.hpp"
#include "world_fixture.hpp"

namespace {
const features::Context* selector() {
    static const auto context = test::selectorContext();
    return context.get();
}

void bindSelector(World& world) {
    world.featureContext = test::selectorContext(
        world.shape, uint32_t(world.genSettings.feature_seed));
}

void checkDryLandmarkCell(const World& world,
                          const std::vector<uint16_t>& lakeCoverage, int x0,
                          int z0, int x1, int z1) {
    constexpr int Side = WorldWrap::RegionSize;
    constexpr int Clearance = 16;
    const auto wrap = world.wrap();
    for (int z = z0 - 1; z <= z1; ++z)
        for (int x = x0 - 1; x <= x1; ++x) {
            const int rx = int(wrap.wrapRegion(x));
            const int rz = int(wrap.wrapRegionZ(z));
            if (x >= x0 && x < x1 && z >= z0 && z < z1) {
                const int i = rz * world.width + rx;
                const auto& region = world.regions[i];
                CHECK(region.land_height_m >= SEA_LEVEL_Y);
                CHECK(region.river.flow == RiverFlowDirection::NO);
                CHECK(
                    !region.hasFeature(FeatureMask::LAKE | FeatureMask::OASIS |
                                       FeatureMask::SWAMP | FeatureMask::MARSH |
                                       FeatureMask::DELTA));
                CHECK(lakeCoverage[i] == 0);
                CHECK(!world.hydrology->regionHasOcean(i));
            }
            const int left =
                std::max(x * Side, x0 * Side - Clearance) + (rx - x) * Side;
            const int right = std::min((x + 1) * Side, x1 * Side + Clearance) +
                              (rx - x) * Side;
            const int top =
                std::max(z * Side, z0 * Side - Clearance) + (rz - z) * Side;
            const int bottom = std::min((z + 1) * Side, z1 * Side + Clearance) +
                               (rz - z) * Side;
            CHECK(world.hydrology->uniformWater(left, top, right, bottom, 0));
            CHECK(!world.hydrology->hasChannel(left, top, right, bottom));
            CHECK(!world.hydrology->hasLandmarkWater(left, top, right, bottom));
        }
}

World volcanoWorld(bool flagged, int width = 5, int height = 5,
                   uint32_t featureSeed = 5678) {
    World world{};
    world.width = width;
    world.height = height;
    world.genSettings.width = width;
    world.genSettings.height = height;
    world.genSettings.height_seed = 1234;
    world.genSettings.humidity_seed = 1235;
    world.genSettings.temperature_seed = 1236;
    world.genSettings.feature_seed = int(featureSeed);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.regions.resize(size_t(width) * size_t(height));
    for (int z = 0; z < height; ++z)
        for (int x = 0; x < width; ++x) {
            auto& region = world.regions[size_t(z) * width + size_t(x)];
            region = test::regionAt(SEA_LEVEL_Y + 76);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.vegetation = VegetationType::GRASS;
            region.humidity = .32f;
            region.temperature_c = 14;
            region.water_distance = 64;
            region.crust = CrustType::CONTINENTAL;
            region.river.flow = RiverFlowDirection::NO;
        }
    if (flagged)
        world.regions[size_t(2) * width + 2].addFeature(FeatureMask::VOLCANO);
    bindSelector(world);
    return world;
}

const std::vector<RegionLayer> Rocks = {
    {RegionLayerType::Rock, 1, 2048, 0, 0.f, 1}};

struct Peak {
    int y = INT_MIN;
    int x = 0;
    int z = 0;
};

Peak highest(const TerrainSampler& sampler, int x0, int z0, int x1, int z1) {
    Peak peak;
    for (int z = z0; z < z1; ++z)
        for (int x = x0; x < x1; ++x) {
            const int y = sampler.sample(x, z).surface_y;
            if (y > peak.y) peak = {y, x, z};
        }
    return peak;
}

int columnsAt(const ChunkColumnInputs& columns, int lx, int lz) {
    return columns.columns[lz * Chunk::SIZE_X + lx].surface_y;
}

World landmarkWorld(FeatureMask feature, int baseY = SEA_LEVEL_Y + 70,
                    int width = 5, int height = 5,
                    uint32_t featureSeed = 5678) {
    World world{};
    world.width = width;
    world.height = height;
    world.genSettings.width = width;
    world.genSettings.height = height;
    world.genSettings.height_seed = 1234;
    world.genSettings.humidity_seed = 1235;
    world.genSettings.temperature_seed = 1236;
    world.genSettings.feature_seed = int(featureSeed);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.regions.resize(size_t(width) * size_t(height));
    for (int z = 0; z < height; ++z)
        for (int x = 0; x < width; ++x) {
            auto& region = world.regions[size_t(z) * width + size_t(x)];
            region = test::regionAt(baseY);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.vegetation = VegetationType::GRASS;
            region.humidity = .55f;
            region.temperature_c = 15;
            region.water_distance = 64;
            region.crust = CrustType::CONTINENTAL;
            region.river.flow = RiverFlowDirection::NO;
        }
    if (feature != FeatureMask::None)
        world.regions[size_t(2) * width + 2].addFeature(feature);
    bindSelector(world);
    return world;
}

// Minimal owner for tests that need generated chunks and WorldEditor edits.
class LandmarkEditFixture {
   public:
    explicit LandmarkEditFixture(World& world)
        : world(world),
          chunks(generator, pool, nullptr, world, &assets),
          editor(chunks, nullptr, assets.getStorage<Block>()) {}

    void load(TilePos p) {
        const ChunkCoord c{unsigned(p.x / 16), unsigned(p.y / 16),
                           unsigned(p.z / 16)};
        if (!chunks.isRegistered(c)) {
            const auto rx = c.x / CHUNKS_PER_REGION;
            const auto rz = c.z / CHUNKS_PER_REGION;
            chunks.registerChunk(c, {rx * 8, 0, rz * 8},
                                 &world.regions[rz * world.width + rx]);
        }
        for (int i = 0; i < 12 && !chunks.request(c); ++i) {
            chunks.update();
            CHECK(pool.wait_for(std::chrono::seconds(5)));
        }
        CHECK(chunks.isReady(c));
    }

    const Tile& tile(TilePos p) {
        const auto* result = chunks.tileAt(p.x, p.y, p.z);
        CHECK(result);
        return *result;
    }

    World& world;
    test::Assets assets;
    LocationGenerator generator;
    ThreadPool pool{2};
    ChunkManager chunks;
    WorldEditor editor;
};

struct PocketHit {
    int x = 0;
    int z = 0;
    landforms::LandmarkSample sample;
};

PocketHit findPocket(const landforms::LandmarkField& field, int regionX,
                     int regionZ) {
    const int x0 = regionX * TerrainTuning::RegionX;
    const int z0 = regionZ * TerrainTuning::RegionZ;
    PocketHit best;
    int depth = 0;
    for (int z = z0; z < z0 + TerrainTuning::RegionZ; ++z)
        for (int x = x0; x < x0 + TerrainTuning::RegionX; ++x) {
            const auto sample = field.at(double(x), double(z));
            if (!sample.pocket || sample.waterY <= sample.bedY) continue;
            if (sample.waterY - sample.bedY <= depth) continue;
            depth = sample.waterY - sample.bedY;
            best = {x, z, sample};
        }
    return best;
}

void varyHills(World& world, int base) {
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x)
            world.regions[size_t(z) * world.width + x].land_height_m =
                base + ((x * 7 + z * 11) % 5) * 9;
}

double averageStep(const TerrainSampler& sampler, int x0, int z0, int x1,
                   int z1) {
    double total = 0;
    int count = 0;
    for (int z = z0; z < z1; ++z)
        for (int x = x0; x < x1; ++x) {
            total += std::abs(sampler.sample(x, z).surface_y -
                              sampler.sample(x + 1, z).surface_y);
            total += std::abs(sampler.sample(x, z).surface_y -
                              sampler.sample(x, z + 1).surface_y);
            count += 2;
        }
    return count ? total / count : 0;
}

double coreStep(const TerrainSampler& sampler,
                const landforms::LandmarkField& field, int x0, int z0, int x1,
                int z1) {
    double total = 0;
    int count = 0;
    for (int z = z0; z < z1; ++z)
        for (int x = x0; x < x1; ++x) {
            const auto sample = field.at(x, z);
            if (!sample.present || sample.distance >= sample.radius * .6)
                continue;
            total += std::abs(sampler.sample(x, z).surface_y -
                              sampler.sample(x + 1, z).surface_y);
            total += std::abs(sampler.sample(x, z).surface_y -
                              sampler.sample(x, z + 1).surface_y);
            count += 2;
        }
    return count ? total / count : 0;
}
}  // namespace

TEST(glacier_layout_and_selection) {
    using Shape = landforms::Glacier::Shape;
    const auto small = landforms::glacierAt(1, 1, 20, selector());
    CHECK(small.heightAt(192, 192) >= 5);
    CHECK(!small.heightAt(257, 192));

    const auto mound = landforms::glacierAt(1, 1, 35, selector());
    CHECK(mound.shape == Shape::Mound);
    // No hollow centre, even on the steep, broken variant.
    for (int z = -24; z <= 24; ++z)
        for (int x = -24; x <= 24; ++x)
            CHECK(mound.heightAt(192 + x, 192 + z) >= 5);
    const auto ridge = landforms::glacierAt(1, 1, 25, selector());
    CHECK(ridge.shape == Shape::Ridge);
    CHECK(ridge.heightAt(192, 192) >= 5);
    const auto sample = [&](double u, double v) {
        return ridge.heightAt(
            192 + ridge.extent * (u * ridge.dirX - v * ridge.dirZ),
            192 + ridge.extent * (u * ridge.dirZ + v * ridge.dirX));
    };
    // At both ends the crest bends away from the central tangent.
    for (double u : {-.68, .68}) {
        CHECK(sample(u, ridge.bend * u * u) >= 5);
        CHECK(!sample(u, 0));
    }
    for (const auto& shape : {mound, ridge}) {
        CHECK(!shape.heightAt(384, 192));
        CHECK(!shape.heightAt(192, 0));
        CHECK(!shape.heightAt(384, 384));
    }

    for (bool sphere : {false, true}) {
        auto world = volcanoWorld(false, 3, 3, 978);
        if (sphere) world.setShape(WorldShape::SphereOctahedral);
        auto& owner = world.regions[4];
        landforms::selectGlaciers(world);
        CHECK(!owner.hasFeature(FeatureMask::GLACIER));
        owner.temperature_c = -10;
        world.regions[0].addFeature(FeatureMask::CRATER);
        landforms::selectGlaciers(world);
        CHECK(!owner.hasFeature(FeatureMask::GLACIER));
        world.regions[0].removeFeature(FeatureMask::CRATER);
        landforms::selectGlaciers(world);
        CHECK(owner.hasFeature(FeatureMask::GLACIER));
        CHECK(!permanentIceDepth(owner));
    }
}

TEST(glacier_spacing_and_coastal_preference) {
    const auto sites = [](bool coast) {
        auto world = volcanoWorld(false, 96, 96, 90);
        for (auto& r : world.regions) {
            r.temperature_c = -18;
            if (!coast || r.coord.x % 4 < 2) {
                r.land = LandType::DEEP_WATER;
                r.land_height_m = SEA_LEVEL_Y - 96;
                r.addFeature(FeatureMask::ICE_SHEET);
            }
        }
        landforms::selectGlaciers(world);
        int count = 0;
        for (int z = 0; z < world.height; ++z)
            for (int x = 0; x < world.width; ++x) {
                if (!world.regions[z * world.width + x].hasFeature(
                        FeatureMask::GLACIER))
                    continue;
                ++count;
                for (int dz = -3; dz <= 3; ++dz)
                    for (int dx = -3; dx <= 3; ++dx) {
                        if ((!dx && !dz) || x + dx < 0 || z + dz < 0 ||
                            x + dx >= world.width || z + dz >= world.height)
                            continue;
                        CHECK(!world.regions[(z + dz) * world.width + x + dx]
                                   .hasFeature(FeatureMask::GLACIER));
                    }
            }
        return count;
    };
    const int sea = sites(false);
    const int coast = sites(true);
    CHECK(sea > 0 && sea < 50);
    CHECK(coast > 3 * sea && coast < 200);
}

TEST(glacier_natural_seed_sites) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    assets.loadContent<Block>("blocks/weather.json");
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = settings.height = 64;
    const auto world =
        WorldGenerator{}.generate(settings, &assets, [] { return false; });
    const auto& blocks = assets.getStorage<Block>();
    const auto ice = blocks.items.at(blocks.indexByName.at("blocks.ice")).id;
    int land = 0, sea = 0;
    for (const auto& region : world.regions) {
        if (!region.hasFeature(FeatureMask::GLACIER)) continue;
        CHECK(region.temperature_c < -5);
        const auto wall = landforms::glacierAt(
            region.coord.x, region.coord.y, settings.feature_seed, selector());
        const int x = int(wall.centerX);
        const int z = int(wall.centerZ);
        const auto data = TerrainNeighborhood::capture(
            world, {unsigned(x / 128), unsigned(z / 128)}, assets);
        TerrainSampler sampler(data);
        const auto sample = sampler.sample(x, z);
        const auto soil = sampler.soil(x, z, sample);
        CHECK(soil.count == 1 && soil.layers[0].block_id == ice);
        const int bed = sample.surface_y - soil.depth_m;
        const bool ocean = bed < SEA_LEVEL_Y && !data.depressionAt(x, z);
        const int rise = sample.surface_y - (ocean ? SEA_LEVEL_Y : bed);
        CHECK(rise >= 5 && rise <= 30);
        if (ocean && !world.hydrology->regionHasOcean(
                         int(data.center.y) * world.width + int(data.center.x)))
            continue;
        if ((ocean ? sea : land)++ == 0)
            std::cout << (ocean ? "Sea" : "Land") << " glacier, region "
                      << region.coord.x << "," << region.coord.y << " tile "
                      << x << "," << sample.surface_y << "," << z << "\n";
    }
    CHECK(land > 0);
    CHECK(sea > 0);
}

TEST(glacier_columns_and_snow) {
    test::Assets assets;
    auto blocks = assets.getStorage<Block>().items;
    blocks[1].name = "blocks.ice";
    assets.setData(std::move(blocks));
    for (bool sea : {true, false}) {
        // Broad shoulders at sea and pointed ice on land.
        auto world = volcanoWorld(false, 3, 3, sea ? 22 : 35);
        for (auto& r : world.regions) {
            r.temperature_c = -10;
            if (sea) {
                r.land = LandType::WATER;
                r.land_height_m = SEA_LEVEL_Y - 40;
                r.addFeature(FeatureMask::SEA_ICE);
            }
        }
        const auto bareData =
            TerrainNeighborhood::capture(world, {1, 1}, assets);
        TerrainSampler bare(bareData);
        world.regions[4].addFeature(FeatureMask::GLACIER);
        const auto data = TerrainNeighborhood::capture(world, {1, 1}, assets);
        const auto next = TerrainNeighborhood::capture(world, {2, 1}, assets);
        TerrainSampler sampler(data), neighbor(next);
        SurfaceSampler distant(world, assets);
        constexpr unsigned z = 192;

        for (unsigned x : {192u, 255u, 256u}) {
            const auto columns = neighbor.columns(x / 16, z / 16);
            const auto& column = columns.columns[x % 16];
            const int bed = bare.tileSurface(x, z);
            const int top = column.surface_y;
            const int rise = top - std::max(SEA_LEVEL_Y, bed);
            CHECK(rise >= 5 && rise <= 30);
            CHECK(!column.water.wet() && !column.groundShape.code());
            EQUAL(top, sampler.tileSurface(x, z),
                  "same wall from both regions");
            EQUAL(top, distant.height(x, z), "LOD height");
            CHECK(distant
                      .initialSurface(x, z,
                                      SurfaceSampler::PreviewSurface::Geometry)
                      .glacier);
            const auto lod = distant.column(x, z);
            EQUAL(lod.material, 9, "ice top");
            EQUAL(lod.rockMaterial, 9, "ice sides");
            const auto pack = snow::polar::Baselines::run(column, 2.);
            CHECK(bool(pack) == sea);
            if (pack) {
                EQUAL(pack->volume(), snow::UnitsPerCubicMetre, "shallow cap");
                auto snow = std::make_shared<snow::polar::SurfaceSnapshot>();
                snow->block = 1;
                snow->iceBlock = 2;
                snow->initialPacks = false;
                auto tops = std::make_shared<snow::PackTops>();
                (*tops)[{int(x), int(z)}] = pack->top;
                snow->edits[{x / 16, z / 16}] = tops;
                distant.setSnow(snow);
                const auto [cap, side] = distant.surfaceMaterials(x, z);
                EQUAL(cap, 7, "snow on flat crest");
                EQUAL(side, 9, "bare ice under snow");
                distant.setSnow(nullptr);
            }
            for (unsigned slab = bed / 16; slab <= unsigned(top + 1) / 16;
                 ++slab) {
                Chunk chunk;
                LocationGenerator{}.generateChunk(
                    chunk, {x / 16, slab, z / 16}, {},
                    world.regions[3 + x / 128], Rocks, {}, &columns, 2, 3);
                for (int i = 0; i < 16; ++i) {
                    const int y = int(slab) * 16 + i;
                    const auto& tile = chunk.tiles[0][i][x % 16];
                    CHECK(tile.liquid == LiquidType::None);
                    EQUAL(int(tile.block_id),
                          y <= bed   ? 1
                          : y <= top ? 2
                                     : 0,
                          "ice from bed to crest");
                }
            }
        }

        EQUAL(sampler.tileSurface(32, 32), bare.tileSurface(32, 32),
              "outside wall");
        if (sea) CHECK(sampler.featureIceDepth(32, 32) == 1);
        world.generatorVersion = WorldMeta::GlacierLandformVersion - 1;
        const auto old = TerrainNeighborhood::capture(world, {1, 1}, assets);
        EQUAL(TerrainSampler(old).tileSurface(192, z), bare.tileSurface(192, z),
              "legacy map has no raised ice");
    }
}

TEST(glacier_snow_and_lod_edges) {
    test::Assets assets;
    auto blocks = assets.getStorage<Block>().items;
    blocks[1].name = "blocks.ice";
    assets.setData(std::move(blocks));
    auto world = volcanoWorld(false, 3, 3, 20);
    for (auto& region : world.regions) region.temperature_c = -40;
    const auto plain = TerrainNeighborhood::capture(world, {1, 1}, assets);
    world.regions[4].addFeature(FeatureMask::GLACIER);
    const auto raised = TerrainNeighborhood::capture(world, {1, 1}, assets);
    TerrainSampler bare(plain), ice(raised);
    const snow::polar::Baselines polar(world);
    int edges = 0, steps = 0;
    for (int cx = 8; cx < 16; ++cx) {
        const auto before = bare.columns(cx, 12);
        const auto after = ice.columns(cx, 12);
        for (int i = 0; i < 256; ++i) {
            const int x = cx * 16 + i % 16, z = 192 + i / 16;
            const auto& column = after.columns[i];
            if (ice.glacierAt(x, z)) {
                const auto pack = snow::polar::Baselines::run(column, 12.);
                CHECK(pack);
                EQUAL(pack->volume(), snow::UnitsPerCubicMetre,
                      "filled terrace");
                CHECK(polar.at(x, z, column));
                EQUAL(snow::polar::capacity(column), snow::UnitsPerCubicMetre,
                      "later accumulation");
                if (column.slope >= 1) ++steps;
            } else if (ice.glacierAt(x + 1, z) || ice.glacierAt(x - 1, z)) {
                EQUAL(column.slope, before.columns[i].slope, "ground slope");
                EQUAL(column.snowSlope, before.columns[i].snowSlope,
                      "snow retention beside ice");
                if (snow::polar::Baselines::run(column, 12.)) ++edges;
            }
        }
    }
    CHECK(edges > 0 && steps > 0);

    SurfaceSampler distant(world, assets);
    auto snapshot = std::make_shared<snow::polar::SurfaceSnapshot>();
    snapshot->block = 1;
    snapshot->iceBlock = 2;
    snapshot->initialPacks = true;
    distant.setSnow(snapshot);
    CHECK(distant.column(192, 192).snowTop > 0);
    std::atomic_bool running{false};
    const auto mesh = TerrainLod::build({128, 128, 4}, distant, running, 8);
    int walls = 0;
    // Trace each vertical triangle to the four-tile cell behind it.
    for (size_t i = 0; i < mesh.indices.size(); i += 3) {
        const auto& a = mesh.vertices[mesh.indices[i]];
        if (a.ny != 0) continue;
        const auto& b = mesh.vertices[mesh.indices[i + 1]];
        const auto& c = mesh.vertices[mesh.indices[i + 2]];
        const int x = int((a.x + b.x + c.x) / 3 - a.nx) / 4 * 4 + 2;
        const int z = int((a.z + b.z + c.z) / 3 - a.nz) / 4 * 4 + 2;
        if (!ice.glacierAt(x, z)) continue;
        EQUAL(a.layer, 9, "explicit ice wall beneath snow");
        ++walls;
    }
    CHECK(walls > 0);
}

TEST(volcano_avoids_wide_relief) {
    // Seed 2682589187560919013 had a crater immediately west of a vent.
    // Its rim lowered the bed by 116 tiles while lava stayed at summit level.
    constexpr int side = 12;
    for (const bool sphere : {false, true}) {
        auto world = volcanoWorld(false, side, side, uint32_t(-587773772));
        if (sphere) world.setShape(WorldShape::SphereOctahedral);
        auto at = [&](int x, int z) -> Region& {
            return world.regions[z * side + x];
        };
        at(4, 5).addFeature(FeatureMask::CRATER);
        at(5, 5).addFeature(FeatureMask::VOLCANO);
        at(8, 5).addFeature(FeatureMask::VOLCANO);

        // The west edge wraps on a torus and reflects on a sphere.
        at(0, 1).addFeature(FeatureMask::VOLCANO);
        const auto across = world.topology().canonicalRegion(-1, 1);
        auto& bench = at(across.canonicalX, across.canonicalZ);
        bench.addFeature(FeatureMask::PLATEAU);

        landforms::excludeVolcanoesOnRelief(world);
        CHECK(at(4, 5).hasFeature(FeatureMask::CRATER));
        CHECK(!at(5, 5).hasFeature(FeatureMask::VOLCANO));
        CHECK(at(8, 5).hasFeature(FeatureMask::VOLCANO));
        CHECK(bench.hasFeature(FeatureMask::PLATEAU));
        CHECK(!at(0, 1).hasFeature(FeatureMask::VOLCANO));
    }
}

TEST(volcano_shape_and_control) {
    test::Assets assets;
    const auto flagged = volcanoWorld(true, 5, 5, 5681);
    const auto control = volcanoWorld(false, 5, 5, 5681);
    const auto hot = TerrainNeighborhood::capture(flagged, {2, 2}, assets);
    const auto cold = TerrainNeighborhood::capture(control, {2, 2}, assets);
    TerrainSampler volcano(hot), plain(cold);

    const int regionX = 2 * TerrainTuning::RegionX;
    const int regionZ = 2 * TerrainTuning::RegionZ;
    const Peak peak =
        highest(volcano, regionX, regionZ, regionX + TerrainTuning::RegionX,
                regionZ + TerrainTuning::RegionZ);
    CHECK(peak.y > SEA_LEVEL_Y + 180);
    // A mountain-sized but wide edifice; it is not a narrow spike.
    CHECK(peak.y < SEA_LEVEL_Y + 420);
    CHECK(peak.y <= HeightProfile::PeakY);

    const int cx = regionX + TerrainTuning::RegionX / 2;
    const int cz = regionZ + TerrainTuning::RegionZ / 2;
    const int floor = volcano.sample(cx, cz).surface_y;
    int rim = INT_MIN;
    for (int dz = -18; dz <= 18; ++dz)
        for (int dx = -18; dx <= 18; ++dx) {
            const int d = std::max(std::abs(dx), std::abs(dz));
            if (d < 11 || d > 16) continue;
            rim = std::max(rim, volcano.sample(cx + dx, cz + dz).surface_y);
        }
    CHECK(rim > floor + 15);
    CHECK(volcano.sample(cx + 70, cz).surface_y < rim);
    CHECK(plain.sample(cx, cz).surface_y < floor - 80);

    // Point and batched sampling share one height field, including the
    // wrapped edge owners.
    const auto forward = volcano.columns(18, 19);
    const auto reverse = TerrainSampler(hot).columns(18, 19);
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const int wx = 18 * Chunk::SIZE_X + x;
            const int wz = 19 * Chunk::SIZE_Z + z;
            EQUAL(columnsAt(forward, x, z), volcano.sample(wx, wz).surface_y,
                  "batched point sample");
            EQUAL(columnsAt(forward, x, z), columnsAt(reverse, x, z),
                  "reverse owner order");
        }

    // Two adjacent chunk owners, evaluated in reverse order and with cold
    // caches, still agree cell for cell.
    {
        TerrainSampler forwardOwner(hot), reverseOwner(hot);
        const auto firstA = forwardOwner.columns(18, 19);
        const auto secondA = forwardOwner.columns(19, 19);
        const auto secondB = reverseOwner.columns(19, 19);
        const auto firstB = reverseOwner.columns(18, 19);
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                EQUAL(columnsAt(firstA, x, z), columnsAt(firstB, x, z),
                      "first owner in reverse order");
                EQUAL(columnsAt(secondA, x, z), columnsAt(secondB, x, z),
                      "second owner in reverse order");
            }
    }

    // The edifice reaches the surrounding ring: a neighbouring region with
    // no VOLCANO flag still gets a raised ceiling and higher ground.
    const auto& ringRegion = flagged.regions[size_t(2) * flagged.width + 3];
    CHECK(landforms::regionCeiling(flagged, 3, 2, true) >
          landforms::regionCeiling(ringRegion, flagged.genSettings.feature_seed,
                                   false));
    const auto ringData = TerrainNeighborhood::capture(flagged, {3, 2}, assets);
    TerrainSampler ring(ringData);
    CHECK(ring.sample(400, 320).surface_y >
          plain.sample(400, 320).surface_y + 10);
    // The broad foot and the region border must not form a vertical rock
    // step; adjacent columns stay within a gentle walkable rise.
    for (int x = 370; x <= 400; ++x)
        CHECK(std::abs(ring.sample(x, 320).surface_y -
                       ring.sample(x + 1, 320).surface_y) <= 4);
    int maxStep = 0, previous = volcano.sample(cx + 10, cz).surface_y;
    for (int d = 11; d <= 195; ++d) {
        const int current = volcano.sample(cx + d, cz).surface_y;
        maxStep = std::max(maxStep, std::abs(current - previous));
        previous = current;
    }
    CHECK(maxStep <= 6);

    // The summit also survives the distant sampler used for the silhouette.
    SurfaceSampler distant(flagged, assets);
    EQUAL(distant.height(cx, cz), volcano.sample(cx, cz).surface_y,
          "distant height");
    CHECK(distant.height(peak.x, peak.z) > SEA_LEVEL_Y + 120);
    const auto flank = distant.column(cx + 18, cz);
    CHECK(flank.soil.rockExposed);
    EQUAL(flank.material, flank.rockMaterial,
          "LOD flank uses the basalt edifice");
    const auto [surface, rock] = distant.surfaceMaterials(cx + 18, cz);
    EQUAL(surface, rock, "LOD material map uses one basalt layer");
    // The wider lower apron keeps ordinary soil so vegetation can climb the
    // flank; only the upper cone is bare.
    CHECK(!distant.column(cx + 130, cz).soil.rockExposed);
}

TEST(volcano_height_classes_and_cluster_core) {
    uint32_t clustered = 0;
    for (uint32_t seed = 1; seed < 200000 && !clustered; ++seed)
        if (landforms::volcanoProvinceActive(2, 2, seed, selector()))
            clustered = seed;
    CHECK(clustered != 0);

    int high = 0, medium = 0, low = 0;
    for (int z = 0; z < 6; ++z)
        for (int x = 0; x < 6; ++x) {
            const auto size =
                landforms::volcanoSizeAt(x, z, clustered, selector());
            const bool core = (x == 2 || x == 3) && (z == 2 || z == 3);
            const bool ring = x >= 1 && x <= 4 && z >= 1 && z <= 4;
            if (core)
                EQUAL(int(size), int(landforms::VolcanoSize::High),
                      "cluster centre is high");
            else if (ring)
                EQUAL(int(size), int(landforms::VolcanoSize::Medium),
                      "cluster ring is medium");
            else
                EQUAL(int(size), int(landforms::VolcanoSize::Low),
                      "cluster edge is low");
            high += core;
            medium += ring && !core;
            low += !ring;
        }
    EQUAL(high, 4, "four high core regions");
    EQUAL(medium, 12, "twelve medium ring regions");
    EQUAL(low, 20, "twenty low edge regions");

    // A standalone province uses all three classes at random.
    uint32_t randomSeed = 1;
    while (landforms::volcanoProvinceActive(0, 0, randomSeed, selector()))
        ++randomSeed;
    int counts[3] = {};
    for (int z = 0; z < 60; ++z)
        for (int x = 0; x < 60; ++x)
            ++counts[int(
                landforms::volcanoSizeAt(x, z, randomSeed, selector()))];
    CHECK(counts[0] > 0 && counts[1] > 0 && counts[2] > 0);

    // The actual peak order follows the class for a synthetic cluster.
    test::Assets assets;
    auto world = volcanoWorld(true);
    world.regions[size_t(2) * world.width + 1].addFeature(FeatureMask::VOLCANO);
    world.regions[size_t(2) * world.width + 0].addFeature(FeatureMask::VOLCANO);
    const auto peak = [&](int x, int z) {
        return landforms::regionCeiling(
            world.regions[size_t(z) * world.width + x], clustered, true,
            selector());
    };
    CHECK(peak(2, 2) > peak(1, 2));
    CHECK(peak(1, 2) > peak(0, 2));
}

TEST(volcano_lower_flank_keeps_real_soil) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    assets.loadContent<Block>("blocks/weather.json");
    const auto world = volcanoWorld(true);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    TerrainSampler sampler(data);
    const int cx = 320, cz = 320;
    const auto lowerTerrain = sampler.sample(cx + 130, cz);
    const auto lower = sampler.soil(cx + 130, cz, lowerTerrain);
    CHECK(!lower.rockExposed);
    CHECK(lower.count > 0);
    CHECK(lower.cover > 0);
    const auto upperTerrain = sampler.sample(cx + 18, cz);
    const auto upper = sampler.soil(cx + 18, cz, upperTerrain);
    CHECK(upper.rockExposed);
    EQUAL(int(upper.cover), 0, "bare basalt summit");
}

TEST(volcano_natural_seed_sites) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    assets.loadContent<Block>("blocks/weather.json");
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 6;
    settings.height = 6;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    int flagged = 0, active = 0;
    int sampleX = -1, sampleZ = -1;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const auto& region = world.regions[size_t(z) * world.width + x];
            if (!region.hasFeature(FeatureMask::VOLCANO)) continue;
            ++flagged;
            if (!landforms::siteEligible(region)) continue;
            ++active;
            if (sampleX < 0) sampleX = x, sampleZ = z;
        }
    std::cout << "seed 90: flagged=" << flagged << " active=" << active
              << " region=" << sampleX << "," << sampleZ
              << " version=" << WorldMeta::GeneratorVersion << "\n";
    CHECK(flagged >= 1);
    CHECK(active >= 1);
    CHECK(flagged >= active);
}

TEST(volcano_wrapped_columns_match) {
    test::Assets assets;
    const auto world = volcanoWorld(false);
    const int W = world.wrap().tiles;
    const int D = world.wrap().depth;
    EQUAL(W, 5 * 128, "world X period");
    EQUAL(D, 5 * 128, "world Z period");

    const auto east = TerrainNeighborhood::capture(world, {4, 2}, assets);
    const auto west = TerrainNeighborhood::capture(world, {0, 2}, assets);
    for (unsigned cz : {0u, 3u, 9u}) {
        const auto a = TerrainSampler(east).columns(W / Chunk::SIZE_X, cz);
        const auto b = TerrainSampler(west).columns(0, cz);
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x)
                EQUAL(columnsAt(a, x, z), columnsAt(b, x, z), "X seam columns");
    }

    const auto south = TerrainNeighborhood::capture(world, {2, 4}, assets);
    const auto north = TerrainNeighborhood::capture(world, {2, 0}, assets);
    for (unsigned cx : {0u, 5u, 12u}) {
        const auto a = TerrainSampler(south).columns(cx, D / Chunk::SIZE_Z);
        const auto b = TerrainSampler(north).columns(cx, 0);
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x)
                EQUAL(columnsAt(a, x, z), columnsAt(b, x, z), "Z seam columns");
    }
}

TEST(volcano_version_gate_keeps_legacy_surface) {
    test::Assets assets;
    auto legacy = volcanoWorld(true);
    legacy.generatorVersion = WorldMeta::VolcanoVersion - 1;
    const auto control = volcanoWorld(false);
    const auto oldData = TerrainNeighborhood::capture(legacy, {2, 2}, assets);
    const auto plainData =
        TerrainNeighborhood::capture(control, {2, 2}, assets);
    TerrainSampler oldSurface(oldData), plain(plainData);
    for (int z = 300; z < 340; z += 3)
        for (int x = 300; x < 340; x += 3)
            EQUAL(oldSurface.sample(x, z).surface_y,
                  plain.sample(x, z).surface_y,
                  "legacy generator ignores flag");
    const auto& region = legacy.regions[size_t(2) * legacy.width + 2];
    const int enabled =
        landforms::regionCeiling(region, legacy.genSettings.feature_seed, true);
    const int disabled = landforms::regionCeiling(
        region, legacy.genSettings.feature_seed, false);
    CHECK(enabled > disabled);
    EQUAL(disabled, TerrainTuning::surfaceCeiling(region.land_height_m),
          "legacy ceiling stays the macro cap");
}

TEST(volcano_lava_pool_and_vent_column) {
    test::Assets assets;
    const auto world = volcanoWorld(true);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    TerrainSampler sampler(data);
    const auto& blocks = assets.getStorage<Block>();
    const uint8_t basalt = blocks.get("blocks.basalt").id;
    const uint8_t vent = blocks.get("blocks.volcanic_vent").id;

    int lavaColumns = 0;
    int ventColumns = 0;
    int basaltColumns = 0;
    int lavaTop = -1;
    int ventY = -1;
    unsigned ventCX = 0, ventCZ = 0;
    int ventLX = 0, ventLZ = 0;
    for (unsigned cz = 16; cz < 24; ++cz)
        for (unsigned cx = 16; cx < 24; ++cx) {
            const auto columns = sampler.columns(cx, cz);
            for (int z = 0; z < Chunk::SIZE_Z; ++z)
                for (int x = 0; x < Chunk::SIZE_X; ++x) {
                    const auto& column = columns.columns[z * Chunk::SIZE_X + x];
                    if (column.soil.count &&
                        column.soil.layers[0].block_id == basalt)
                        ++basaltColumns;
                    if (column.lavaTopY >= 0) {
                        ++lavaColumns;
                        lavaTop = std::max(lavaTop, column.lavaTopY);
                    }
                    if (column.ventBlockId) {
                        ++ventColumns;
                        EQUAL(int(column.ventBlockId), int(vent), "vent id");
                        EQUAL(int(column.soil.cover), 0, "bare vent bed");
                        ventY = column.surface_y;
                        ventCX = cx;
                        ventCZ = cz;
                        ventLX = x;
                        ventLZ = z;
                    }
                }
        }
    CHECK(lavaColumns > 10);
    CHECK(lavaColumns < 260);
    CHECK(basaltColumns > lavaColumns);
    EQUAL(ventColumns, 1, "one vent block per volcano");
    CHECK(lavaTop > ventY);

    // The vent column's generated slabs carry the block and lava above it,
    // and every slab survives the codec unchanged.
    const auto columns = sampler.columns(ventCX, ventCZ);
    const unsigned firstSlab = unsigned(ventY / Chunk::SIZE_Y);
    const unsigned lastSlab = unsigned(lavaTop / Chunk::SIZE_Y);
    std::vector<Chunk> generated;
    for (unsigned slab = firstSlab; slab <= lastSlab; ++slab) {
        generated.emplace_back();
        LocationGenerator{}.generateChunk(
            generated.back(), {ventCX, slab, ventCZ}, {}, world.regions[12],
            Rocks, {}, &columns);
    }
    const auto tileAt = [&](int worldY) -> const Tile& {
        const unsigned slab = unsigned(worldY / Chunk::SIZE_Y);
        return generated[slab - firstSlab]
            .tiles[ventLZ][worldY % Chunk::SIZE_Y][ventLX];
    };
    EQUAL(int(tileAt(ventY).block_id), int(vent), "generated vent block");
    for (int y = ventY + 1; y <= lavaTop; ++y)
        EQUAL(int(tileAt(y).liquid), int(LiquidType::Lava),
              "lava above the bed");
    for (size_t i = 0; i < generated.size(); ++i) {
        Chunk decoded;
        chunk_codec::decode(chunk_codec::encode(generated[i]), decoded);
        const int base = int(firstSlab + i) * Chunk::SIZE_Y;
        if (ventY / Chunk::SIZE_Y == int(firstSlab + i))
            EQUAL(int(decoded.tiles[ventLZ][ventY - base][ventLX].block_id),
                  int(vent), "vent persists");
        for (int y = ventY + 1; y <= lavaTop; ++y) {
            if (y / Chunk::SIZE_Y != int(firstSlab + i)) continue;
            EQUAL(int(decoded.tiles[ventLZ][y % Chunk::SIZE_Y][ventLX].liquid),
                  int(LiquidType::Lava), "lava persists");
        }
    }
    CHECK(basalt != 0);
}

TEST(volcano_molten_lod_tracks_volume_and_cooling) {
    test::Assets assets;
    const std::atomic_bool running{false};
    for (bool sphere : {false, true}) {
        auto world = volcanoWorld(true);
        if (sphere) {
            world.setShape(WorldShape::SphereOctahedral);
            world.genSettings.setShape(WorldShape::SphereOctahedral);
        } else
            world.generatorVersion = WorldMeta::TorusGeneratorVersion;
        SurfaceSampler surface(world, assets);
        const auto vent = surface.moltenAt(320, 320);
        CHECK(vent.top > vent.bottom);
        CHECK(!surface.waterAt(320, 320).wet());
        int shore = 0;
        for (int z = 309; z <= 331; ++z)
            for (int x = 309; x <= 331; ++x) {
                const auto pool = surface.moltenAt(x, z);
                if (!pool.top) continue;
                for (auto d :
                     std::array<Vec2i, 4>{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}}) {
                    if (surface.moltenAt(x + d.x, z + d.y).top) continue;
                    CHECK(surface.exteriorHeight(x + d.x, z + d.y) >= pool.top);
                    ++shore;
                }
            }
        CHECK(shore > 0);
        const auto generated =
            TerrainLod::build({256, 256, 4}, surface, running, 8);
        CHECK(generated.lakeSurface.mixed);
        CHECK(std::ranges::any_of(generated.water.vertices, [&](const auto& v) {
            return v.layer == LiquidLayer::Lava && v.ny > 0 && v.y == vent.top;
        }));
        const auto view = std::make_shared<LavaFlow::Surface>();
        auto& crater = view->craters[(uint64_t(2) << 32) | 2];
        const int bed = int(vent.bottom);
        crater.area[bed] = 1;
        crater.remaining = 73;
        const int y = surface.height(298, 299) + 1;
        view->tops[{298, 299}] = {y, y, 17, TilePos{297, y, 299}};
        surface.setLava(view);
        CHECK(std::abs(surface.moltenAt(320, 320).top - (bed + 73 / 255.f)) <
              .0001f);
        const auto coarse =
            TerrainLod::build({256, 256, 4}, surface, running, 8);
        CHECK(std::ranges::any_of(coarse.water.vertices, [&](const auto& v) {
            return v.layer == LiquidLayer::LavaFlow && v.u == 1 && v.ny > 0 &&
                   std::abs(v.y - (y + 17 / 255.f)) < .0001f;
        }));
        const auto bands = TerrainLod::sampleBands(298 / 16, 299 / 16, surface);
        CHECK(bands.water && bands.water->maxY >= y / 16);
        CHECK(!surface.waterAt(298, 299).wet());
        auto cooled = std::make_shared<LavaFlow::Surface>(*view);
        cooled->tops.clear();
        cooled->craters.begin()->second.remaining = 0;
        surface.setLava(cooled);
        const auto dry = TerrainLod::build({256, 256, 4}, surface, running, 8);
        CHECK(std::ranges::none_of(dry.water.vertices, [](const auto& v) {
            return v.layer <= LiquidLayer::Lava;
        }));
    }
}

TEST(volcano_lava_mesh_exposes_top_and_sides) {
    test::Assets assets;
    ChunkMesher mesher(assets);
    Chunk chunk{};
    chunk.tiles[5][1][5].liquid = LiquidType::Lava;
    chunk.tiles[5][1][5].liquidLevel = 102;
    static const Tile air{};
    const auto mesh = mesher.build(chunk, {0, 0, 0}, [](int, int, int) {
        return ChunkMesher::Neighbour{&air};
    });
    int lava = 0, top = 0, sides = 0;
    for (const auto& v : mesh.water.vertices) {
        if (v.layer > -4.5f) continue;
        ++lava;
        if (v.ny > .5f) {
            ++top;
            CHECK(std::abs(v.y - 1.4f) < 1e-5f);
        } else if (std::abs(v.ny) < .5f) {
            ++sides;
        }
    }
    EQUAL(top, 4, "one exposed lava top quad");
    EQUAL(sides, 16, "four exposed lava side quads");
    CHECK(lava >= 20);
    CHECK(mesh.lakeSurface.body == 0);
    CHECK(mesh.waterTops.empty());
}

TEST(volcano_vent_heat_is_local) {
    test::Assets assets;
    const auto world = volcanoWorld(true);
    const auto& vent = assets.getStorage<Block>().get("blocks.volcanic_vent");
    CHECK(vent.thermal.has_value());
    const TilePos tile{320, 788, 320};
    ThermalSourceRegistry warm;
    warm.setBlockThermal(tile, vent.id, *vent.thermal);
    ThermalSourceRegistry cold;
    thermal::Query hot(world, warm), plain(world, cold);
    const std::array<double, 3> near{320.5, 790.5, 320.5};
    const std::array<double, 3> far{325.5, 790.5, 320.5};
    const auto warmNear = hot.at(near, 120);
    const auto coldNear = plain.at(near, 120);
    CHECK(warmNear.temperatureC > coldNear.temperatureC + 5);
    EQUAL(warmNear.detailedSources, size_t(1), "vent source present");
    const auto warmFar = hot.at(far, 120);
    CHECK(warmFar.temperatureC < warmNear.temperatureC);
}

TEST(volcano_vent_registers_and_removes_thermal_source) {
    test::SunlightFixture f;
    Chunk& chunk = f.load({0, 0, 0});
    const uint8_t vent =
        f.assets.getStorage<Block>().get("blocks.volcanic_vent").id;
    chunk.tiles[4][5][6].block_id = vent;

    ThermalSourceRegistry registry;
    ThermalSourceTracker tracker{f.chunks, f.assets.getStorage<Block>(),
                                 registry};
    EQUAL(registry.size(), size_t(1), "streamed vent registers once");

    // Re-scanning the same ready chunk must not duplicate the source.
    {
        ThermalSourceTracker second{f.chunks, f.assets.getStorage<Block>(),
                                    registry};
        EQUAL(registry.size(), size_t(1), "one source after a second scan");
    }

    WorldEditor editor{f.chunks, &f.sunlight, f.assets.getStorage<Block>()};
    tracker.watch(editor);
    editor.removeBlock({6, 5 + test::SunlightFixture::BASE_Y, 4});
    EQUAL(registry.size(), size_t(0), "edited vent removes its source");
}

TEST(landform_oasis_pocket_water_bank_and_ledger) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto world = landmarkWorld(FeatureMask::OASIS, SEA_LEVEL_Y + 80);
    auto& dune = world.regions[size_t(2) * world.width + 2];
    dune.addFeature(FeatureMask::DESERT_DUNES);
    dune.vegetation = VegetationType::NONE;
    dune.humidity = .1f;
    dune.temperature_c = 25;
    world.hydrology = GeneratedHydrology::build(world);
    CHECK(world.hydrology != nullptr);

    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    landforms::LandmarkField field;
    field.build(data);
    auto hit = findPocket(field, 2, 2);
    CHECK(hit.sample.pocket);
    CHECK(hit.sample.waterY > hit.sample.bedY);

    TerrainSampler sampler(data);
    // The first pocket tile is its shallow edge; find the deepest bed for a
    // meaningful control comparison.
    int deepest = INT_MAX;
    for (int z = 2 * TerrainTuning::RegionZ; z < 3 * TerrainTuning::RegionZ;
         ++z)
        for (int x = 2 * TerrainTuning::RegionX; x < 3 * TerrainTuning::RegionX;
             ++x) {
            if (!field.at(x, z).pocket) continue;
            const int y = sampler.sample(x, z).surface_y;
            if (y < deepest) deepest = y, hit.x = x, hit.z = z;
        }
    const auto ground = sampler.sample(hit.x, hit.z);
    const auto water = sampler.water(hit.x, hit.z, ground.surface_y);
    CHECK(water.wet());
    CHECK(water.body >= landforms::LandmarkBodyBase);
    CHECK(ground.surface_y < water.surfaceY);
    // Beyond the pocket and its moist bank the dune stays dry.
    int dryPoints = 0;
    for (int z = 2 * TerrainTuning::RegionZ; z < 3 * TerrainTuning::RegionZ;
         ++z)
        for (int x = 2 * TerrainTuning::RegionX; x < 3 * TerrainTuning::RegionX;
             ++x) {
            if (field.at(x, z).pocket) continue;
            const auto groundY = sampler.sample(x, z).surface_y;
            dryPoints += !sampler.water(x, z, groundY).wet() ? 1 : 0;
        }
    CHECK(dryPoints > 10000);

    const auto curve = world.hydrology->storageCurve(water.body);
    CHECK(curve.capacity() > 0);
    CHECK(world.hydrology->connectedAt(water.body, hit.x, hit.z,
                                       water.surfaceY - 1));
    CHECK(!world.hydrology->connectedAt(water.body, hit.x + 40, hit.z,
                                        water.surfaceY - 1));

    int bankX = hit.x, bankZ = hit.z;
    bool foundBank = false;
    for (int dz = -20; dz <= 20 && !foundBank; ++dz)
        for (int dx = -20; dx <= 20 && !foundBank; ++dx)
            if (field.at(double(hit.x + dx), double(hit.z + dz)).bank) {
                bankX = hit.x + dx;
                bankZ = hit.z + dz;
                foundBank = true;
            }
    CHECK(foundBank);
    const auto bankTerrain = sampler.sample(bankX, bankZ);
    const auto bankSoil = sampler.soil(bankX, bankZ, bankTerrain);
    CHECK(bankSoil.count > 0);
    CHECK(bankSoil.layers[0].topsoil);
    CHECK(landforms::oasisBankAt(world, bankX, bankZ));

    // The reservoir ledger can lower the pocket; unloaded and detailed
    // queries then agree on the new waterline, and a reload preserves it.
    auto ledger = std::make_shared<Reservoirs>(world.hydrology);
    world.reservoirs = ledger;
    const auto before = ledger->volume(water.body);
    CHECK(before > 0);
    ledger->transfer(water.body, -(before / 2), ReservoirExchange::Disposal);
    const auto snapshot = ledger->snapshot();
    WaterSurface baseline{water.surfaceY, water.body};
    const auto lowered = snapshot->project(world.hydrology.get(), hit.x, hit.z,
                                           ground.surface_y, baseline);
    CHECK(!lowered.wet() || lowered.surfaceY < baseline.surfaceY);
    Reservoirs restored(world.hydrology);
    restored.restore(ledger->encode());
    const auto restoredWater = restored.snapshot()->project(
        world.hydrology.get(), hit.x, hit.z, ground.surface_y, baseline);
    EQUAL(restoredWater.surfaceY, lowered.surfaceY,
          "lowered pocket level reloads");
    SurfaceSampler distant(world, assets);
    EQUAL(distant.waterAt(hit.x, hit.z).surfaceY, lowered.surfaceY,
          "distant and detailed lowered waterline agree");
}

TEST(landform_swamp_and_marsh_have_open_water) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    for (const auto feature : {FeatureMask::SWAMP, FeatureMask::MARSH}) {
        auto world = landmarkWorld(feature, SEA_LEVEL_Y + 60);
        world.hydrology = GeneratedHydrology::build(world);
        CHECK(world.hydrology != nullptr);
        const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
        landforms::LandmarkField field;
        field.build(data);
        TerrainSampler sampler(data);
        int wetPocket = 0, dryPocket = 0, maxDepth = 0;
        const int design = feature == FeatureMask::SWAMP ? 5 : 1;
        const int x0 = 2 * TerrainTuning::RegionX;
        const int z0 = 2 * TerrainTuning::RegionZ;
        for (int z = z0; z < z0 + TerrainTuning::RegionZ; ++z)
            for (int x = x0; x < x0 + TerrainTuning::RegionX; ++x) {
                const auto sample = field.at(x, z);
                if (!sample.pocket) continue;
                const int ground = sampler.sample(x, z).surface_y;
                const auto water = sampler.water(x, z, ground);
                if (!water.wet() || water.reach) {
                    ++dryPocket;
                    continue;
                }
                ++wetPocket;
                // Each pool follows its own ground; the depth is at most the
                // designed scrape and shallower toward a cluster fringe.
                const int depth = water.surfaceY - ground - 1;
                CHECK(depth >= 1);
                CHECK(depth <= design);
                // Plain tile water, not a reservoir body. It rests below its
                // tile edge like a lake; only a falling reach fills to the
                // brim.
                EQUAL(int(water.body), 0, "wetland water is independent");
                EQUAL(int(water.topFill), int(WaterSurface::RestingFill),
                      "wetland top fill");
                maxDepth = std::max(maxDepth, depth);
            }
        // A wetland is a flooded mosaic, not a round pond: open water and
        // hummocks both occur, and the pools follow the local ground.
        CHECK(wetPocket > 100);
        CHECK(dryPocket > 100);
        CHECK(wetPocket > 100);
        CHECK(dryPocket > 100);
        CHECK(maxDepth >= 1);
        // The generator never raises the ground into a rim around the pan.
        int raised = 0;
        for (int z = z0; z < z0 + TerrainTuning::RegionZ; ++z)
            for (int x = x0; x < x0 + TerrainTuning::RegionX; ++x) {
                if (!field.at(x, z).present) continue;
                const int ground = sampler.sample(x, z).surface_y;
                raised += field.shape(x, z, double(ground)) > ground + .001;
            }
        EQUAL(raised, 0, "no raised wetland rim");
        // The wet hollow does not continue outside the owner footprint.
        int dryRing = 0;
        for (int dz = -2; dz <= 2; ++dz)
            for (int dx = -2; dx <= 2; ++dx)
                if (dx || dz) {
                    const auto at =
                        field.at(x0 + 64 + dx * 44, z0 + 64 + dz * 44);
                    dryRing += !at.pocket;
                }
        CHECK(dryRing > 0);
    }
}

TEST(landform_salt_crust_rejects_ordinary_trees) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto world = landmarkWorld(FeatureMask::SALT_FLATS, SEA_LEVEL_Y + 70);
    world.hydrology = GeneratedHydrology::build(world);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    landforms::LandmarkField field;
    field.build(data);
    TerrainSampler sampler(data);
    const int x0 = 2 * TerrainTuning::RegionX;
    const int z0 = 2 * TerrainTuning::RegionZ;
    int sx = -1, sz = -1;
    for (int z = z0; z < z0 + TerrainTuning::RegionZ && sx < 0; ++z)
        for (int x = x0; x < x0 + TerrainTuning::RegionX && sx < 0; ++x)
            if (field.at(x, z).salt) {
                const auto terrain = sampler.sample(x, z);
                if (sampler.soil(x, z, terrain).count > 0) sx = x, sz = z;
            }
    CHECK(sx >= 0);
    const auto terrain = sampler.sample(sx, sz);
    const auto soil = sampler.soil(sx, sz, terrain);
    auto& region = world.regions[size_t(2) * world.width + 2];
    FloraSite site;
    site.surfaceY = terrain.surface_y;
    site.slope = terrain.slope;
    site.soil = soil.layers[0].data_id;
    site.topsoil = soil.layers[0].topsoil;
    site.region = &region;
    site.generatorVersion = world.generatorVersion;
    const TreeSpeciesTable table(assets);
    int ordinary = 0;
    for (const auto& rule : table.species()) {
        site.saltFlat = false;
        if (!floraSuits(table.sites(), rule.site, site)) continue;
        ++ordinary;
        site.saltFlat = true;
        CHECK(!floraSuits(table.sites(), rule.site, site));
    }
    CHECK(ordinary > 0);

    // No generated tree anchors on exposed salt crust.
    const auto trees =
        generateRegionTrees({&table, &data, {2, 2}, 31, nullptr});
    for (const auto& tree : trees)
        CHECK(!field.at(tree->anchor.x, tree->anchor.z).salt);
}

TEST(landform_wetland_edges_keep_soil) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    for (const auto feature : {FeatureMask::MARSH, FeatureMask::SWAMP}) {
        auto world = landmarkWorld(feature, SEA_LEVEL_Y + 60);
        world.hydrology = GeneratedHydrology::build(world);
        const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
        landforms::LandmarkField field;
        field.build(data);
        TerrainSampler sampler(data);
        int wet = 0, rim = 0, bare = 0, shallowRim = 0;
        for (int z = 2 * TerrainTuning::RegionZ; z < 3 * TerrainTuning::RegionZ;
             ++z)
            for (int x = 2 * TerrainTuning::RegionX;
                 x < 3 * TerrainTuning::RegionX; ++x) {
                const auto terrain = sampler.sample(x, z);
                const auto water = sampler.water(x, z, terrain.surface_y);
                if (!water.wet() || water.reach) continue;
                ++wet;
                if (sampler.soil(x, z, terrain, water).count == 0) ++bare;
                const int waterDepth = water.surfaceY - terrain.surface_y - 1;
                for (const auto [dx, dz] :
                     std::array<Vec2i, 4>{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}}) {
                    const int nx = x + dx, nz = z + dz;
                    if (!field.at(double(nx), double(nz)).present) continue;
                    const auto neighbor = sampler.sample(nx, nz);
                    if (neighbor.surface_y != water.topTile()) continue;
                    if (sampler.water(nx, nz, neighbor.surface_y).wet())
                        continue;
                    ++rim;
                    const auto soil = sampler.soil(nx, nz, neighbor);
                    if (soil.count == 0) ++bare;
                    if (soil.depth_m < waterDepth) ++shallowRim;
                }
            }
        CHECK(wet > 100);
        CHECK(rim > 0);
        EQUAL(bare, 0, "wetland pool and rim keep soil");
        EQUAL(shallowRim, 0, "wetland rim soil covers the pool wall");
    }
}

TEST(landform_wetland_break_adopts_local_water) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto world = landmarkWorld(FeatureMask::MARSH, SEA_LEVEL_Y + 60);
    world.hydrology = GeneratedHydrology::build(world);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    TerrainSampler sampler(data);
    const int x0 = 2 * TerrainTuning::RegionX;
    const int z0 = 2 * TerrainTuning::RegionZ;
    TilePos water{}, bank{};
    bool found = false;
    for (int z = z0; z < z0 + TerrainTuning::RegionZ && !found; ++z)
        for (int x = x0; x < x0 + TerrainTuning::RegionX && !found; ++x) {
            const int ground = sampler.sample(x, z).surface_y;
            const auto surface = sampler.water(x, z, ground);
            if (!surface.wet() || surface.reach) continue;
            const int y = surface.topTile();
            for (const auto [dx, dz] :
                 std::array<Vec2i, 4>{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}}) {
                const int nx = x + dx, nz = z + dz;
                if (sampler.sample(nx, nz).surface_y != y) continue;
                if (sampler.water(nx, nz, y).wet()) continue;
                water = {x, y, z};
                bank = {nx, y, nz};
                found = true;
                break;
            }
        }
    CHECK(found);
    LandmarkEditFixture fixture(world);
    fixture.load(water);
    fixture.load(bank);
    const auto& source = fixture.tile(water);
    CHECK(source.liquid == LiquidType::Water);
    CHECK(source.waterOrigin == WaterOrigin::Independent);
    CHECK(fixture.editor.removeBlock(bank) == EditStatus::Applied);
    const auto adopted = world.reservoirs->snapshot();
    CHECK(adopted->cells.size() > 0);
    CHECK(adopted->levels.empty());
    const auto before = adopted->cells.fill(water);
    CHECK(before > 0);
    CHECK(fixture.tile(water).waterOrigin == WaterOrigin::Local);
    fixture.chunks.flowWater(512);
    const auto after = world.reservoirs->snapshot();
    CHECK(after->cells.fill(water) < before || after->cells.fill(bank) > 0);
    // Once the adopted water is gone it must not return from the generated
    // baseline on the next reconcile.
    std::vector<TilePos> adoptedCells;
    after->cells.forEach(
        [&](TilePos p, uint8_t) { adoptedCells.push_back(p); });
    for (const auto p : adoptedCells) world.reservoirs->clearLocal(p);
    CHECK(fixture.tile(water).isAir());
    fixture.chunks.commitWaterEdits();
    CHECK(fixture.tile(water).isAir());
}

TEST(landform_wetland_ice_adopts_a_local_cell) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto world = landmarkWorld(FeatureMask::MARSH, SEA_LEVEL_Y + 60);
    world.hydrology = GeneratedHydrology::build(world);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    TerrainSampler sampler(data);
    TilePos cell{};
    int surfaceY = -1;
    for (int z = 2 * TerrainTuning::RegionZ;
         z < 3 * TerrainTuning::RegionZ && surfaceY < 0; ++z)
        for (int x = 2 * TerrainTuning::RegionX;
             x < 3 * TerrainTuning::RegionX && surfaceY < 0; ++x) {
            const int ground = sampler.sample(x, z).surface_y;
            const auto water = sampler.water(x, z, ground);
            if (!water.wet() || water.reach) continue;
            cell = {x, water.topTile(), z};
            surfaceY = water.surfaceY;
        }
    CHECK(surfaceY > 0);
    LandmarkEditFixture fixture(world);
    fixture.load(cell);
    CHECK(world.reservoirs->snapshot()->cells.empty());
    CHECK(fixture.chunks.adoptWetlandWater(cell, false));
    const auto adopted = world.reservoirs->snapshot()->cells.fill(cell);
    CHECK(adopted > 0);
    SurfaceIceInput input;
    input.cellY = int16_t(cell.y);
    input.waterline = float(surfaceY);
    input.thickness = .05f;
    input.stage = 1;
    const auto amount = surface_ice::waterUnitsForMetres(.05);
    const auto frozen =
        world.reservoirs->freezeSurface({cell.x, cell.z}, amount, input, 10.0);
    CHECK(frozen > 0);
    CHECK(world.reservoirs->surfaceIceAt(cell.x, cell.z) != nullptr);
    CHECK(world.reservoirs->snapshot()->cells.fill(cell) < adopted);
    input.progress = 0;
    input.stage = 0;
    CHECK(world.reservoirs->thawSurface({cell.x, cell.z}, frozen, input, 11.0) >
          0);
    CHECK(world.reservoirs->snapshot()->cells.fill(cell) == adopted);
}

TEST(landform_wetland_mosaic_and_adjacent_regions) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto make = [&](FeatureMask feature) {
        auto world = landmarkWorld(feature, SEA_LEVEL_Y + 60);
        // Two adjacent flagged regions: their patterns must join.
        world.regions[size_t(2) * world.width + 3].addFeature(feature);
        world.hydrology = GeneratedHydrology::build(world);
        return world;
    };
    auto swamp = make(FeatureMask::SWAMP);
    auto marsh = make(FeatureMask::MARSH);
    const auto analyze = [&](World& world) {
        const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
        landforms::LandmarkField field;
        field.build(data);
        TerrainSampler sampler(data);
        const int x0 = 2 * TerrainTuning::RegionX;
        const int z0 = 2 * TerrainTuning::RegionZ;
        const int w = 2 * TerrainTuning::RegionX;
        std::vector<uint8_t> wet(size_t(w) * TerrainTuning::RegionZ);
        int wetCells = 0, dryCells = 0, maxDepth = 0;
        for (int z = 0; z < TerrainTuning::RegionZ; ++z)
            for (int x = 0; x < w; ++x) {
                const int wx = x0 + x, wz = z0 + z;
                if (!field.at(wx, wz).pocket) continue;
                const int ground = sampler.sample(wx, wz).surface_y;
                const auto water = sampler.water(wx, wz, ground);
                if (!water.wet()) {
                    ++dryCells;
                    continue;
                }
                ++wetCells;
                maxDepth = std::max(maxDepth, water.surfaceY - ground - 1);
                wet[size_t(z) * w + x] = 1;
            }
        // Count disconnected pools.
        int pools = 0;
        std::vector<uint8_t> seen(wet.size());
        for (size_t start = 0; start < wet.size(); ++start) {
            if (!wet[start] || seen[start]) continue;
            ++pools;
            std::vector<size_t> work{start};
            seen[start] = 1;
            while (!work.empty()) {
                const size_t i = work.back();
                work.pop_back();
                const int x = int(i % w), z = int(i / w);
                for (const auto [dx, dz] :
                     std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
                    const int nx = x + dx, nz = z + dz;
                    if (nx < 0 || nx >= w || nz < 0 ||
                        nz >= TerrainTuning::RegionZ)
                        continue;
                    const size_t next = size_t(nz) * w + nx;
                    if (!wet[next] || seen[next]) continue;
                    seen[next] = 1;
                    work.push_back(next);
                }
            }
        }
        // The shared region border still carries water on both sides. Each
        // region keeps its own local table, so two neighbouring sites whose
        // low ground differs by a metre may step by the two-metre table
        // quantisation instead of draining the higher one.
        int joined = 0;
        for (int z = 0; z < TerrainTuning::RegionZ; ++z) {
            const int wz = z0 + z;
            const int left = x0 + TerrainTuning::RegionX - 1;
            const int right = x0 + TerrainTuning::RegionX;
            const auto la = field.at(left, wz);
            const auto ra = field.at(right, wz);
            if (!la.pocket || !ra.pocket) continue;
            CHECK(std::abs(la.waterY - ra.waterY) <= 2);
            ++joined;
        }
        return std::array<int, 5>{wetCells, dryCells, maxDepth, pools, joined};
    };
    const auto s = analyze(swamp);
    const auto m = analyze(marsh);
    // Global (unloaded) and halo (chunk) owners must agree across the two
    // adjacent regions, including the shared water table.
    {
        landforms::LandmarkField global;
        global.buildWater(swamp);
        const auto data = TerrainNeighborhood::capture(swamp, {2, 2}, assets);
        landforms::LandmarkField halo;
        halo.build(data);
        for (int z = 2 * TerrainTuning::RegionZ; z < 3 * TerrainTuning::RegionZ;
             z += 8)
            for (int x = 2 * TerrainTuning::RegionX;
                 x < 4 * TerrainTuning::RegionX; x += 8) {
                const auto h = halo.at(x, z);
                const auto g = global.at(x, z);
                EQUAL(h.waterY, g.waterY, "global wetland water table");
                CHECK(int(h.kind) == int(g.kind));
            }
    }
    // Hundreds of wet and dry cells, several separate pools, and a border
    // that is not a wall between the two regions.
    CHECK(s[0] > 100 && s[1] > 100);
    CHECK(m[0] > 100 && m[1] > 100);
    // A one-metre mosaic breaks into many separate puddles, not one basin.
    CHECK(s[3] > 40 && m[3] > 40);
    CHECK(s[4] > 100);
    // Swamp water occupies more of the area and goes deeper than marsh.
    CHECK(s[0] > m[0]);
    CHECK(m[2] <= 1);
    CHECK(s[2] > m[2]);
    CHECK(s[2] <= 5);
}

TEST(landform_wetland_pools_yield_to_the_river) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto world = landmarkWorld(FeatureMask::MARSH, SEA_LEVEL_Y + 60);
    // This isolated fixture has no receiving body.
    world.generatorVersion = WorldMeta::RiverOutletVersion - 1;
    auto& river = world.rivers.emplace_back();
    river.path = {{{2, 0}, 8}, {{2, 1}, 8}, {{2, 2}, 8}, {{2, 3}, 8}};
    world.hydrology = GeneratedHydrology::build(world);
    CHECK(world.hydrology != nullptr);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    landforms::LandmarkField field;
    field.build(data);
    TerrainSampler sampler(data);
    int riverCells = 0, wetlandOnRiver = 0;
    const int x0 = 2 * TerrainTuning::RegionX;
    const int z0 = 2 * TerrainTuning::RegionZ;
    for (int z = z0; z < z0 + TerrainTuning::RegionZ; ++z)
        for (int x = x0; x < x0 + TerrainTuning::RegionX; ++x) {
            const auto channel = world.hydrology->riverAt(x, z);
            if (!channel ||
                channel->distance >
                    channel->radius + GeneratedHydrology::RiverBankWidth)
                continue;
            ++riverCells;
            const auto sample = field.at(x, z);
            const int ground = sampler.sample(x, z).surface_y;
            const auto water = sampler.water(x, z, ground);
            if (water.wet() && !water.reach && water.body == sample.body)
                ++wetlandOnRiver;
        }
    CHECK(riverCells > 0);
    EQUAL(wetlandOnRiver, 0, "wetland pools yield to the reach");
}

TEST(landform_wetland_version_gate_keeps_legacy_water) {
    test::FloraAssets assets;
    test::loadAllContent(assets);

    const auto makeMarsh = [&](int version) {
        auto world = landmarkWorld(FeatureMask::MARSH, SEA_LEVEL_Y + 60);
        world.generatorVersion = version;
        world.hydrology = GeneratedHydrology::build(world);
        return world;
    };
    auto legacy = makeMarsh(WorldMeta::LandformWetlandVersion - 1);
    auto current = makeMarsh(WorldMeta::GeneratorVersion);
    const auto legacyData =
        TerrainNeighborhood::capture(legacy, {2, 2}, assets);
    const auto currentData =
        TerrainNeighborhood::capture(current, {2, 2}, assets);
    landforms::LandmarkField oldField, newField;
    oldField.build(legacyData);
    newField.build(currentData);
    const auto oldHit = findPocket(oldField, 2, 2);
    const auto newHit = findPocket(newField, 2, 2);
    CHECK(oldHit.sample.pocket && newHit.sample.pocket);
    EQUAL(oldHit.sample.waterY, std::max(SEA_LEVEL_Y + 1, SEA_LEVEL_Y + 60 - 1),
          "legacy macro pond level");

    // Salt flats existed before 36; their ordinary trees stay until a world
    // is regenerated with the wetland baseline.
    auto salt = landmarkWorld(FeatureMask::SALT_FLATS, SEA_LEVEL_Y + 70);
    salt.hydrology = GeneratedHydrology::build(salt);
    auto& region = salt.regions[size_t(2) * salt.width + 2];
    FloraSite site;
    site.surfaceY = SEA_LEVEL_Y + 70;
    site.soil = 1;
    site.topsoil = true;
    site.region = &region;
    const TreeSpeciesTable table(assets);
    int ordinary = 0;
    for (const auto& rule : table.species()) {
        site.generatorVersion = WorldMeta::LandformWetlandVersion - 1;
        site.saltFlat = false;
        if (!floraSuits(table.sites(), rule.site, site)) continue;
        ++ordinary;
        site.saltFlat = true;
        CHECK(floraSuits(table.sites(), rule.site, site));
        site.generatorVersion = WorldMeta::GeneratorVersion;
        CHECK(!floraSuits(table.sites(), rule.site, site));
    }
    CHECK(ordinary > 0);
}

TEST(landform_surface_profiles_and_materials) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto& blocks = assets.getStorage<Block>();
    const uint8_t salt = blocks.get("blocks.salt_crust").id;
    const uint8_t permafrost = blocks.get("blocks.permafrost").id;
    const int x0 = 2 * TerrainTuning::RegionX;
    const int z0 = 2 * TerrainTuning::RegionZ;
    const int x1 = x0 + TerrainTuning::RegionX;
    const int z1 = z0 + TerrainTuning::RegionZ;

    {
        auto flagged = landmarkWorld(FeatureMask::PLATEAU, SEA_LEVEL_Y + 80);
        auto control = landmarkWorld(FeatureMask::None, SEA_LEVEL_Y + 80);
        varyHills(flagged, SEA_LEVEL_Y + 80);
        varyHills(control, SEA_LEVEL_Y + 80);
        const auto hot = TerrainNeighborhood::capture(flagged, {2, 2}, assets);
        const auto cold = TerrainNeighborhood::capture(control, {2, 2}, assets);
        landforms::LandmarkField field;
        field.build(hot);
        int interiorX0 = x1, interiorX1 = x0, interiorZ0 = z1, interiorZ1 = z0;
        for (int z = z0; z < z1; ++z)
            for (int x = x0; x < x1; ++x) {
                const auto sample = field.at(x, z);
                if (sample.present && sample.distance < sample.radius * .60) {
                    interiorX0 = std::min(interiorX0, x);
                    interiorX1 = std::max(interiorX1, x);
                    interiorZ0 = std::min(interiorZ0, z);
                    interiorZ1 = std::max(interiorZ1, z);
                }
            }
        CHECK(interiorX1 > interiorX0 && interiorZ1 > interiorZ0);
        TerrainSampler plateau(hot), plain(cold);
        const double stepped = coreStep(plateau, field, x0, z0, x1, z1);
        const double reference = coreStep(plain, field, x0, z0, x1, z1);
        CHECK(stepped < reference);
    }
    {
        const auto flagged =
            landmarkWorld(FeatureMask::CRATER, SEA_LEVEL_Y + 90);
        const auto control = landmarkWorld(FeatureMask::None, SEA_LEVEL_Y + 90);
        const auto hot = TerrainNeighborhood::capture(flagged, {2, 2}, assets);
        const auto cold = TerrainNeighborhood::capture(control, {2, 2}, assets);
        TerrainSampler crater(hot), plain(cold);
        int floorX = x0, floorZ = z0, floorY = INT_MAX;
        for (int z = z0 + 8; z < z1 - 8; ++z)
            for (int x = x0 + 8; x < x1 - 8; ++x) {
                const int y = crater.sample(x, z).surface_y;
                if (y < floorY) floorY = y, floorX = x, floorZ = z;
            }
        CHECK(floorY < plain.sample(floorX, floorZ).surface_y);
        int left = INT_MIN, right = INT_MIN;
        for (int x = x0; x <= floorX; ++x)
            left = std::max(left, crater.sample(x, floorZ).surface_y);
        for (int x = floorX; x < x1; ++x)
            right = std::max(right, crater.sample(x, floorZ).surface_y);
        CHECK(left > floorY + 6);
        CHECK(right > floorY + 6);
    }
    {
        const auto flagged =
            landmarkWorld(FeatureMask::BADLANDS, SEA_LEVEL_Y + 95);
        const auto control = landmarkWorld(FeatureMask::None, SEA_LEVEL_Y + 95);
        const auto hot = TerrainNeighborhood::capture(flagged, {2, 2}, assets);
        const auto cold = TerrainNeighborhood::capture(control, {2, 2}, assets);
        TerrainSampler gullies(hot), plain(cold);
        const double stepped =
            averageStep(gullies, x0 + 16, z0 + 16, x1 - 16, z1 - 16);
        const double reference =
            averageStep(plain, x0 + 16, z0 + 16, x1 - 16, z1 - 16);
        CHECK(stepped > reference);
    }
    {
        const auto flagged =
            landmarkWorld(FeatureMask::SALT_FLATS, SEA_LEVEL_Y + 70);
        const auto control = landmarkWorld(FeatureMask::None, SEA_LEVEL_Y + 70);
        const auto hot = TerrainNeighborhood::capture(flagged, {2, 2}, assets);
        const auto cold = TerrainNeighborhood::capture(control, {2, 2}, assets);
        landforms::LandmarkField field;
        field.build(hot);
        TerrainSampler flats(hot), plain(cold);
        int minHot = INT_MAX, maxHot = INT_MIN, minCold = INT_MAX,
            maxCold = INT_MIN, minSurround = INT_MAX;
        int sampleX = x0, sampleZ = z0;
        bool foundSalt = false;
        for (int z = z0 + 16; z < z1 - 16; ++z)
            for (int x = x0 + 16; x < x1 - 16; ++x) {
                const int a = flats.sample(x, z).surface_y;
                const int b = plain.sample(x, z).surface_y;
                if (!field.at(x, z).salt) {
                    minSurround = std::min(minSurround, b);
                    continue;
                }
                minHot = std::min(minHot, a);
                maxHot = std::max(maxHot, a);
                minCold = std::min(minCold, b);
                maxCold = std::max(maxCold, b);
                if (!foundSalt) {
                    const auto terrain = flats.sample(x, z);
                    if (flats.soil(x, z, terrain).count > 0) {
                        sampleX = x;
                        sampleZ = z;
                        foundSalt = true;
                    }
                }
            }
        CHECK(foundSalt);
        // The salt pan is level and never lifted into a plateau: its own
        // relief does not exceed the same ground without the flag, and it
        // does not sit above its surroundings.
        CHECK(maxHot >= minHot);
        CHECK(maxHot - minHot <= maxCold - minCold + 1);
        CHECK(maxHot <= minSurround + 1);
        const auto terrain = flats.sample(sampleX, sampleZ);
        const auto soil = flats.soil(sampleX, sampleZ, terrain);
        CHECK(soil.count > 0);
        EQUAL(int(soil.layers[0].block_id), int(salt), "salt crust material");
    }
    {
        const auto flagged =
            landmarkWorld(FeatureMask::PERMAFROST, SEA_LEVEL_Y + 45);
        const auto control = landmarkWorld(FeatureMask::None, SEA_LEVEL_Y + 45);
        const auto hot = TerrainNeighborhood::capture(flagged, {2, 2}, assets);
        const auto cold = TerrainNeighborhood::capture(control, {2, 2}, assets);
        landforms::LandmarkField field;
        field.build(hot);
        TerrainSampler frozen(hot), plain(cold);
        int sampleX = x0, sampleZ = z0;
        bool found = false;
        for (int z = z0; z < z1 && !found; ++z)
            for (int x = x0; x < x1 && !found; ++x)
                if (field.at(x, z).frozen) {
                    sampleX = x;
                    sampleZ = z;
                    found = true;
                }
        CHECK(found);
        const auto terrain = frozen.sample(sampleX, sampleZ);
        const auto soil = frozen.soil(sampleX, sampleZ, terrain);
        CHECK(soil.count > 1);
        EQUAL(int(soil.layers[1].block_id), int(permafrost),
              "persistent frozen horizon");
        const auto normal =
            plain.soil(sampleX, sampleZ, plain.sample(sampleX, sampleZ));
        CHECK(normal.count < 2 || normal.layers[1].block_id != permafrost);
    }
}

TEST(landform_version_gate_keeps_legacy_surface) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto legacy = landmarkWorld(FeatureMask::PLATEAU, SEA_LEVEL_Y + 80);
    legacy.generatorVersion = WorldMeta::LandformsVersion - 1;
    const auto control = landmarkWorld(FeatureMask::None, SEA_LEVEL_Y + 80);
    const auto oldData = TerrainNeighborhood::capture(legacy, {2, 2}, assets);
    const auto plainData =
        TerrainNeighborhood::capture(control, {2, 2}, assets);
    landforms::LandmarkField field;
    field.build(oldData);
    CHECK(!field.any());
    TerrainSampler oldSurface(oldData), plain(plainData);
    for (int z = 300; z < 340; z += 5)
        for (int x = 300; x < 340; x += 5)
            EQUAL(oldSurface.sample(x, z).surface_y,
                  plain.sample(x, z).surface_y,
                  "legacy generator ignores the flag");
}

TEST(landform_generated_ramp_shares_cell_with_water) {
    auto region = test::regionAt(SEA_LEVEL_Y + 10);
    ChunkColumnInputs columns;
    for (auto& column : columns.columns) {
        column.surface_y = SEA_LEVEL_Y + 10;
        column.water = WaterSurface{SEA_LEVEL_Y + 12};
        column.groundShape = TileShape::make(TileShapeProfile::Ramp);
    }
    Chunk chunk;
    const unsigned cy = (SEA_LEVEL_Y + 10) / Chunk::SIZE_Y;
    LocationGenerator{}.generateChunk(chunk, {0, cy, 0}, {}, region, Rocks, {},
                                      &columns);
    const int localY = (SEA_LEVEL_Y + 10) % Chunk::SIZE_Y;
    const auto& surface = chunk.tiles[0][localY][0];
    CHECK(surface.block_id != 0);
    CHECK(surface.liquid == LiquidType::Water);
    CHECK(surface.liquidLevel == 255);
    CHECK(chunk.shapeAt(Chunk::cell(0, localY, 0)).code() != 0);
    // The cell above the ramp is ordinary full water.
    CHECK(chunk.tiles[0][localY + 1][0].liquid == LiquidType::Water);
    CHECK(chunk.tiles[0][localY + 1][0].liquidLevel == 255);

    // A cube surface owns no liquid inside its solid cell.
    for (auto& column : columns.columns) column.groundShape = {};
    Chunk cube;
    LocationGenerator{}.generateChunk(cube, {0, cy, 0}, {}, region, Rocks, {},
                                      &columns);
    CHECK(cube.tiles[0][localY][0].block_id != 0);
    CHECK(cube.tiles[0][localY][0].liquid == LiquidType::None);
}

TEST(landform_dry_lowlands_clear_coral) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = settings.height = 24;
    WorldGenerator generator;
    const auto world =
        generator.generate(settings, &assets, [] { return false; });
    const auto lakeCoverage = world.hydrology->refinedLakeCoverage();
    const Region* warmDepression = nullptr;
    int saltPans = 0;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const auto& region = world.regions[i];
        if (region.land != LandType::DEPRESSION) continue;
        CHECK(region.vegetation == VegetationType::NONE);
        if (region.hasFeature(FeatureMask::SALT_FLATS)) {
            ++saltPans;
            CHECK(region.landform_level_m > 0);
            CHECK(!world.hydrology->regionHasRiverWater(int(i)));
        }
        CHECK(region.land_height_m < SEA_LEVEL_Y);
        CHECK(!region.hasFeature(FeatureMask::CORAL_REEF));
        CHECK(!world.previewWater[i]);
        CHECK(lakeCoverage[i] == 0);
        CHECK(!world.hydrology->regionHasOcean(int(i)));
        if (region.temperature_c > 20) warmDepression = &region;
    }
    CHECK(saltPans > 0);
    CHECK(warmDepression != nullptr);
    CHECK(!LayersGenerator(settings, &assets).get(*warmDepression, 20).empty());
}

TEST(landform_lowland_rivers_keep_depression_label) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(2296655828246361127ULL);
    settings.width = settings.height = 128;
    const auto world =
        WorldGenerator{}.generate(settings, &assets, [] { return false; });
    CHECK(world.hydrology != nullptr);
    const auto& hydro = *world.hydrology;
    const auto lakeCoverage = hydro.refinedLakeCoverage();
    int riverLowlands = 0;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const auto& region = world.regions[i];
        if (region.land_height_m >= SEA_LEVEL_Y || lakeCoverage[i] != 0 ||
            hydro.regionHasOcean(int(i)) || !hydro.regionHasRiverWater(int(i)))
            continue;
        CHECK(region.land == LandType::DEPRESSION);
        CHECK(!world.previewWater[i]);
        ++riverLowlands;
    }
    CHECK(riverLowlands > 0);
}

TEST(landform_depression_salt_pan_replays_as_bare_crust) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto world = volcanoWorld(false);
    const int i = 2 * world.width + 2;
    auto& region = world.regions[i];
    region.land = LandType::DEPRESSION;
    region.height = .42f;
    region.land_height_m = HeightProfile::heightToY(region.height);
    region.landform_level_m = region.land_height_m - 20;
    region.addFeature(FeatureMask::SALT_FLATS);

    const auto data = TerrainNeighborhood::capture(world, region.coord, assets);
    TerrainSampler terrain(data);
    const auto footprint = landforms::landmarkFootprint(
        landforms::LandmarkKind::SaltFlats, 2, 2,
        world.genSettings.feature_seed, world.generatorVersion,
        world.featureContext.get());
    const int x = int(footprint.centerX), z = int(footprint.centerZ);
    const auto floor = terrain.sample(x, z);
    EQUAL(floor.surface_y, region.landform_level_m, "flat depression floor");
    const auto crust = terrain.soil(x, z, floor);
    EQUAL(int(crust.depth_m), 1, "one layer of salt on bare rock");
    EQUAL(int(crust.layers[0].block_id),
          int(assets.getStorage<Block>().get("blocks.salt_crust").id),
          "salt crust block");
    CHECK(!terrain.water(x, z, floor.surface_y).wet());

    auto legacy = world;
    legacy.generatorVersion = WorldMeta::DepressionShoulderVersion - 1;
    const auto legacyHalo =
        TerrainNeighborhood::capture(legacy, region.coord, assets);
    const TerrainSampler legacyTerrain(legacyHalo);
    CHECK(legacyTerrain.soil(2 * TerrainTuning::RegionX, z, floor).count == 0);

    auto saved = world_map_codec::decode(world_map_codec::encode(world));
    saved.generatorVersion = world.generatorVersion;
    const auto replay = GeneratedHydrology::build(saved);
    EQUAL(replay->sampleColumn(x, z).first, floor.surface_y,
          "hydrology replays the saved depression pan level");
}

TEST(landform_depression_shoulders_mix_soil_and_rock) {
    test::FloraAssets assets;
    test::loadMeadow(assets);
    constexpr int side = WorldWrap::RegionSize;
    constexpr int boundary = 2 * side;
    for (const auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto world = landmarkWorld(FeatureMask::None);
        world.setShape(shape);
        for (int z = 0; z < world.height; ++z)
            for (int x = 0; x < 2; ++x)
                world.regions[z * world.width + x].land = LandType::DEPRESSION;

        const auto left = TerrainNeighborhood::capture(world, {1, 2}, assets);
        const auto right = TerrainNeighborhood::capture(world, {2, 2}, assets);
        const TerrainSampler bare(left), vegetated(right);
        const TerrainSample sheltered{SEA_LEVEL_Y + 70};
        const auto hasSoil = [&](int x, int z) {
            const auto& sampler = x < boundary ? bare : vegetated;
            return sampler.soil(x, z, sheltered, {}).count > 0;
        };
        int soilInside = 0, rockOutside = 0, ordinarySoil = 0;
        for (int z = 2 * side + 12; z < 3 * side - 12; ++z) {
            CHECK(!hasSoil(boundary - side / 2, z));
            ordinarySoil += hasSoil(boundary + side / 2, z);
            for (int offset = 1; offset <= 12; ++offset) {
                soilInside += hasSoil(boundary - offset, z);
                rockOutside += !hasSoil(boundary + offset - 1, z);
            }
        }
        CHECK(ordinarySoil > side / 2);
        CHECK(soilInside > 0);
        CHECK(rockOutside > 0);

        for (int z = side; z < 2 * side; z += 4) {
            const auto image = world.topology().canonicalTile(-1, z);
            const auto p = image.canonical;
            const auto halo = TerrainNeighborhood::capture(
                world, {unsigned(p.x / side), unsigned(p.z / side)}, assets);
            const TerrainSampler sampler(halo);
            EQUAL(sampler.soil(-1, z, sheltered, {}).depth_m,
                  sampler.soil(p.x, p.z, sheltered, {}).depth_m,
                  "the shoulder agrees across the topology seam");
        }
    }
}

TEST(landform_cliff_natural_seed_probe) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(7);
    settings.width = settings.height = 128;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    const auto lakeCoverage = world.hydrology->refinedLakeCoverage();
    int cliffs = 0;
    std::optional<Vec2u> first;
    for (const auto& region : world.regions)
        if (region.hasFeature(FeatureMask::CLIFF)) {
            const auto cell =
                landforms::cliffCellAt(int(region.coord.x), int(region.coord.y),
                                       world.width, world.height);
            checkDryLandmarkCell(world, lakeCoverage, cell.startX, cell.startZ,
                                 cell.endX, cell.endZ);
            ++cliffs;
            if (!first) first = region.coord;
        }
    std::cout << "cliff seed 7: regions=" << cliffs << "\n";
    CHECK(cliffs > 0);
    CHECK(first.has_value());
    if (first) {
        const auto cell = landforms::cliffCellAt(int(first->x), int(first->y),
                                                 world.width, world.height);
        int overhangs = 0, shaped = 0;
        for (int rz = cell.startZ; rz < cell.endZ; ++rz)
            for (int rx = cell.startX; rx < cell.endX; ++rx) {
                const auto data = TerrainNeighborhood::capture(
                    world, {unsigned(rx), unsigned(rz)}, assets);
                TerrainSampler sampler(data);
                for (int z = rz * TerrainTuning::RegionZ;
                     z < (rz + 1) * TerrainTuning::RegionZ; ++z)
                    for (int x = rx * TerrainTuning::RegionX;
                         x < (rx + 1) * TerrainTuning::RegionX; ++x) {
                        const auto cliff = sampler.cliff(x, z);
                        shaped += cliff.shaped;
                        overhangs += cliff.present;
                    }
            }
        std::cout << "cliff seed 7: first region=" << first->x << ","
                  << first->y << " shaped columns=" << shaped
                  << " overhang columns=" << overhangs << "\n";
        CHECK(shaped > 0);
        CHECK(overhangs > 0);
    }
}

TEST(landform_ravine_natural_seed_probe) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 48;
    settings.height = 48;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    int regions = 0;
    std::optional<Vec2u> first;
    for (const auto& region : world.regions)
        if (region.hasFeature(FeatureMask::RAVINE)) {
            ++regions;
            if (!first) first = region.coord;
        }
    std::cout << "ravine seed 90: regions=" << regions << "\n";
    CHECK(regions > 0);
    if (first) {
        const auto& anchor =
            world.regions[size_t(first->y) * world.width + first->x];
        const auto strip = landforms::ravineStripForRegion(
            first->x, first->y, uint32_t(world.genSettings.feature_seed),
            world.width, world.height, anchor.ravine,
            world.featureContext.get());
        CHECK(strip.active);
        if (strip.active) {
            const auto& start =
                world.regions[size_t(strip.startRegionZ) * world.width +
                              strip.startRegionX];
            const auto& end =
                world.regions[size_t(strip.endRegionZ) * world.width +
                              strip.endRegionX];
            CHECK(start.land == LandType::HILLS ||
                  start.land == LandType::MOUNTAINS ||
                  start.land == LandType::PEAK);
            CHECK(end.land == LandType::PLAINS);
            CHECK(start.land_height_m > end.land_height_m);
            int members = 0;
            for (int z = std::min(strip.startRegionZ, strip.endRegionZ);
                 z <= std::max(strip.startRegionZ, strip.endRegionZ); ++z)
                for (int x = std::min(strip.startRegionX, strip.endRegionX);
                     x <= std::max(strip.startRegionX, strip.endRegionX); ++x) {
                    ++members;
                    const auto& region =
                        world.regions[size_t(z) * world.width + x];
                    CHECK(region.hasFeature(FeatureMask::RAVINE));
                    EQUAL(region.ravine, strip.selector, "ravine selector");
                    CHECK(region.river.flow == RiverFlowDirection::NO);
                    CHECK(region.land != LandType::WATER &&
                          region.land != LandType::DEEP_WATER &&
                          region.land != LandType::SHORE);
                }
            EQUAL(members, strip.regionCount, "ravine member count");
            std::cout << "ravine seed 90: first=" << first->x << "," << first->y
                      << " count=" << strip.regionCount
                      << " start=" << strip.startRegionX << ","
                      << strip.startRegionZ << " end=" << strip.endRegionX
                      << "," << strip.endRegionZ << "\n";

            // The sampled line is lower than the same world without the
            // flags, and the surrounding ground is untouched.
            World control = world;
            for (auto& region : control.regions)
                region.removeFeature(FeatureMask::RAVINE);
            const double midX = strip.startX + strip.dirX * strip.length * .5;
            const double midZ = strip.startZ + strip.dirZ * strip.length * .5;
            const unsigned rx = unsigned(midX) / TerrainTuning::RegionX;
            const unsigned rz = unsigned(midZ) / TerrainTuning::RegionZ;
            const auto data =
                TerrainNeighborhood::capture(world, {rx, rz}, assets);
            const auto controlData =
                TerrainNeighborhood::capture(control, {rx, rz}, assets);
            TerrainSampler shaped(data), flat(controlData);
            const auto [bed, water] = world.hydrology->sampleColumn(
                int(std::lround(midX)), int(std::lround(midZ)));
            EQUAL(bed,
                  shaped.floorSurface(int(std::lround(midX)),
                                      int(std::lround(midZ))),
                  "hydrology sees the carved ravine floor");
            CHECK(!water.reach);
            const double perpX = -strip.dirZ, perpZ = strip.dirX;
            double deepest = 0, outside = 0;
            for (int v = -40; v <= 40; ++v) {
                const double depth =
                    flat.surface(midX + perpX * v, midZ + perpZ * v) -
                    shaped.surface(midX + perpX * v, midZ + perpZ * v);
                deepest = std::max(deepest, depth);
                if (std::abs(v) > strip.rimHalfWidth + 16)
                    outside = std::max(outside, std::abs(depth));
            }
            CHECK(deepest > 15);
            CHECK(outside < .01);
        }
    }
}

TEST(landform_natural_seed_probe) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 24;
    settings.height = 24;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    int oasis = 0, swamp = 0, marsh = 0, plateau = 0, crater = 0, badlands = 0,
        salt = 0, permafrost = 0;
    int dune = 0, lake = 0, duneLake = 0, duneOasis = 0, desert = 0,
        desertLake = 0;
    Vec2u marshRegion{};
    bool haveMarsh = false;
    for (const auto& region : world.regions) {
        if (region.hasFeature(FeatureMask::MARSH) && !haveMarsh) {
            marshRegion = region.coord;
            haveMarsh = true;
        }
        const bool dry =
            region.temperature_c >= 18.f && region.humidity < .3f &&
            region.land != LandType::DEEP_WATER &&
            region.land != LandType::WATER && region.land != LandType::SHORE;
        desert += dry;
        dune += region.hasFeature(FeatureMask::DESERT_DUNES);
        lake += region.hasFeature(FeatureMask::LAKE);
        duneLake += region.hasFeature(FeatureMask::DESERT_DUNES) &&
                    region.hasFeature(FeatureMask::LAKE);
        desertLake += dry && region.hasFeature(FeatureMask::LAKE);
        duneOasis += region.hasFeature(FeatureMask::DESERT_DUNES) &&
                     region.hasFeature(FeatureMask::OASIS);
        oasis += region.hasFeature(FeatureMask::OASIS);
        swamp += region.hasFeature(FeatureMask::SWAMP);
        marsh += region.hasFeature(FeatureMask::MARSH);
        plateau += region.hasFeature(FeatureMask::PLATEAU);
        crater += region.hasFeature(FeatureMask::CRATER);
        badlands += region.hasFeature(FeatureMask::BADLANDS);
        salt += region.hasFeature(FeatureMask::SALT_FLATS);
        permafrost += region.hasFeature(FeatureMask::PERMAFROST);
    }
    std::cout << "landform seed 90: oasis=" << oasis << " swamp=" << swamp
              << " marsh=" << marsh << " plateau=" << plateau
              << " crater=" << crater << " badlands=" << badlands
              << " salt=" << salt << " permafrost=" << permafrost
              << " dune=" << dune << " lake=" << lake
              << " duneLake=" << duneLake << " duneOasis=" << duneOasis
              << " desert=" << desert << " desertLake=" << desertLake
              << " marsh region=" << marshRegion.x << "," << marshRegion.y
              << "\n";
    CHECK(world.hydrology != nullptr);
    CHECK(marsh > 0);
    CHECK(permafrost > 0);
    // Saturated dunes no longer become oases en masse, and a desert lake is
    // a landmark rather than a routine feature.
    CHECK(dune == 0 || oasis * 4 <= dune);
    CHECK(duneLake <= 1);
    if (haveMarsh) {
        const auto data =
            TerrainNeighborhood::capture(world, marshRegion, assets);
        landforms::LandmarkField field;
        field.build(data);
        TerrainSampler sampler(data);
        int wet = 0, dry = 0, maxDepth = 0;
        for (int z = int(marshRegion.y) * TerrainTuning::RegionZ;
             z < int(marshRegion.y + 1) * TerrainTuning::RegionZ; ++z)
            for (int x = int(marshRegion.x) * TerrainTuning::RegionX;
                 x < int(marshRegion.x + 1) * TerrainTuning::RegionX; ++x) {
                const auto sample = field.at(x, z);
                if (!sample.pocket) continue;
                const int ground = sampler.sample(x, z).surface_y;
                const auto water = sampler.water(x, z, ground);
                if (!water.wet() || water.reach || water.body != sample.body) {
                    ++dry;
                    continue;
                }
                ++wet;
                maxDepth = std::max(maxDepth, water.surfaceY - ground - 1);
            }
        // The natural marsh is a flooded mosaic that follows its own ground,
        // not a raised round pond.
        CHECK(wet > 0);
        CHECK(dry > 100);
        EQUAL(maxDepth, 1, "natural marsh pool depth");
    }
}

TEST(landform_wetland_pools_stay_shallow_on_relief) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 24;
    settings.height = 24;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    int checked = 0, wetRegions = 0, worstCut = 0, worstRaise = 0;
    for (const auto& region : world.regions) {
        if (!region.hasFeature(FeatureMask::SWAMP) &&
            !region.hasFeature(FeatureMask::MARSH))
            continue;
        if (checked >= 8) break;
        ++checked;
        const auto data =
            TerrainNeighborhood::capture(world, region.coord, assets);
        landforms::LandmarkField field;
        field.build(data);
        TerrainSampler sampler(data);
        bool wet = false;
        for (int z = int(region.coord.y) * TerrainTuning::RegionZ;
             z < int(region.coord.y + 1) * TerrainTuning::RegionZ; ++z)
            for (int x = int(region.coord.x) * TerrainTuning::RegionX;
                 x < int(region.coord.x + 1) * TerrainTuning::RegionX; ++x) {
                const auto sample = field.at(x, z);
                if (!sample.pocket) continue;
                const int base = int(std::floor(sampler.baseHeight(x, z)));
                const int ground = sampler.sample(x, z).surface_y;
                worstCut = std::max(worstCut, base - ground);
                worstRaise = std::max(worstRaise, ground - base);
                const auto water = sampler.water(x, z, ground);
                if (!water.wet() || water.reach || water.body != sample.body)
                    continue;
                wet = true;
                // A pool and its rim are full cubes, never partial ramps.
                CHECK(sampler.surfaceShape(x, z).code() == 0);
                const int top = water.surfaceY - 1;
                for (const auto [dx, dz] :
                     std::array<Vec2i, 4>{Vec2i{1, 0}, Vec2i{-1, 0},
                                          Vec2i{0, 1}, Vec2i{0, -1}}) {
                    const int nx = x + dx, nz = z + dz;
                    CHECK(sampler.surfaceShape(nx, nz).code() == 0);
                    const int neighborGround = sampler.sample(nx, nz).surface_y;
                    const auto neighbor = sampler.water(nx, nz, neighborGround);
                    const int allowed =
                        neighbor.wet() ? neighbor.surfaceY - 1 : neighborGround;
                    CHECK(top <= allowed);
                }
            }
        wetRegions += wet;
    }
    CHECK(checked > 0);
    // Nearly every sampled wetland carries water in its own pools; a coastal
    // site may instead be flooded by the sea. Generator 37 could leave a
    // higher region entirely above a lower neighbour's table.
    CHECK(wetRegions > 0);
    // Pools cut only through their own bank. Generator 37 lerped every wet
    // mask column down to a region-wide floor and lost hills by 100+ metres.
    CHECK(worstCut <= 8);
    // And pools never lift their ground: the old fill under a region table
    // built water pedestals more than ten metres above a lower neighbour.
    CHECK(worstRaise <= 1);
}

TEST(landform_lod_natural_seed_halo) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 24;
    settings.height = 24;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    std::atomic_bool cancelled{false};
    for (const auto [rx, rz] :
         std::array<Vec2i, 5>{{{0, 0}, {1, 0}, {0, 23}, {23, 23}, {12, 12}}}) {
        SurfaceSampler sampler(world, assets);
        TerrainLod::build(
            {rx * TerrainTuning::RegionX, 0, TerrainLod::RootSpacing}, sampler,
            cancelled);
    }
}

TEST(landform_wet_ground_generates_ramps_with_water) {
    test::Assets assets;
    World world{};
    world.width = world.height = 5;
    world.genSettings.width = world.genSettings.height = 5;
    world.genSettings.height_seed = 1234;
    world.genSettings.feature_seed = 5678;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.regions.resize(25);
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 5; ++x) {
            auto& region = world.regions[z * 5 + x];
            region = test::regionAt(SEA_LEVEL_Y - 10 + ((x + z) % 2));
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::WATER;
            region.crust = CrustType::OCEANIC;
            region.vegetation = VegetationType::NONE;
        }
    bindSelector(world);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    TerrainSampler sampler(data);
    int wetRamps = 0;
    for (unsigned cz = 8; cz < 24; ++cz)
        for (unsigned cx = 8; cx < 24; ++cx) {
            const auto columns = sampler.columns(cx, cz);
            for (const auto& column : columns.columns)
                if (column.water.wet() && column.groundShape.code() &&
                    column.water.surfaceY > column.surface_y)
                    ++wetRamps;
        }
    CHECK(wetRamps > 0);
}

TEST(landform_oasis_bank_supports_palms) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto world = landmarkWorld(FeatureMask::OASIS, SEA_LEVEL_Y + 80);
    auto& dune = world.regions[size_t(2) * world.width + 2];
    dune.addFeature(FeatureMask::DESERT_DUNES);
    dune.vegetation = VegetationType::NONE;
    dune.humidity = .1f;
    dune.temperature_c = 25;
    dune.biome = BiomeType::SUBTROPICAL;
    world.hydrology = GeneratedHydrology::build(world);
    const auto terrain = TerrainNeighborhood::capture(world, {2, 2}, assets);
    const TreeSpeciesTable table(assets);
    const auto trees =
        generateRegionTrees({&table, &terrain, {2, 2}, 31, nullptr});
    const uint8_t palm = assets.getStorage<Tree>().get("trees.palm").id;
    int palms = 0;
    for (const auto& tree : trees)
        if (tree->species == palm) ++palms;
    std::cout << "oasis palms: " << palms << "\n";
    CHECK(palms > 0);
}

TEST(landform_global_water_lookup_matches_halo) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto world = landmarkWorld(FeatureMask::MARSH, SEA_LEVEL_Y + 60);
    world.hydrology = GeneratedHydrology::build(world);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    landforms::LandmarkField halo;
    halo.build(data);
    landforms::LandmarkField global;
    global.buildWater(world);
    int checked = 0;
    for (int z = 2 * TerrainTuning::RegionZ; z < 3 * TerrainTuning::RegionZ;
         z += 3)
        for (int x = 2 * TerrainTuning::RegionX; x < 3 * TerrainTuning::RegionX;
             x += 3) {
            const auto sample = halo.at(x, z);
            if (!sample.pocket) continue;
            const auto local = halo.waterAt(x, z, sample.bedY);
            const auto all = global.waterAt(x, z, sample.bedY);
            EQUAL(all.surfaceY, local.surfaceY, "global pocket level");
            EQUAL(all.body, local.body, "global pocket body");
            ++checked;
        }
    CHECK(checked > 0);
}

TEST(volcano_overlapping_cones_merge_by_max) {
    test::Assets assets;
    auto both = volcanoWorld(false, 5, 5, 5681);
    both.regions[size_t(2) * both.width + 2].addFeature(FeatureMask::VOLCANO);
    both.regions[size_t(2) * both.width + 3].addFeature(FeatureMask::VOLCANO);
    // The eastern cone sits on a much higher datum; a nearest-owner switch
    // used to replace one cone with the other across a vertical seam.
    both.regions[size_t(2) * both.width + 3].land_height_m += 90;
    auto left = both;
    left.regions[size_t(2) * left.width + 3].removeFeature(
        FeatureMask::VOLCANO);
    auto right = both;
    right.regions[size_t(2) * right.width + 2].removeFeature(
        FeatureMask::VOLCANO);
    const auto data = TerrainNeighborhood::capture(both, {2, 2}, assets);
    const auto leftData = TerrainNeighborhood::capture(left, {2, 2}, assets);
    const auto rightData = TerrainNeighborhood::capture(right, {2, 2}, assets);
    TerrainSampler merged(data), west(leftData), east(rightData);
    for (int x = 300; x <= 420; x += 5) {
        const int a = merged.sample(x, 320).surface_y;
        const int b = std::max(west.sample(x, 320).surface_y,
                               east.sample(x, 320).surface_y);
        CHECK(std::abs(a - b) <= 2);
    }
}

TEST(landform_dune_lake_is_an_oasis_bank) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto world = landmarkWorld(FeatureMask::OASIS, SEA_LEVEL_Y + 80);
    auto& dune = world.regions[size_t(2) * world.width + 2];
    dune.addFeature(FeatureMask::DESERT_DUNES);
    dune.addFeature(FeatureMask::LAKE);
    dune.vegetation = VegetationType::NONE;
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    landforms::LandmarkField field;
    field.build(data);
    const int cx = 2 * TerrainTuning::RegionX + TerrainTuning::RegionX / 2;
    const int cz = 2 * TerrainTuning::RegionZ + TerrainTuning::RegionZ / 2;
    const auto sample = field.at(double(cx), double(cz));
    CHECK(sample.present);
    EQUAL(int(sample.kind), int(landforms::LandmarkKind::Oasis), "oasis owner");
    CHECK(!sample.pocket);
    CHECK(sample.bank);
    CHECK(landforms::oasisBankAt(world, double(cx), double(cz)));
}

namespace {
landforms::LandformCluster findCluster(landforms::ClusterFamily family,
                                       int extent, uint32_t featureSeed) {
    for (int rz = 0; rz < extent; ++rz)
        for (int rx = 0; rx < extent; ++rx) {
            const auto cluster =
                landforms::clusterAt(family, rx, rz, featureSeed, selector());
            if (cluster.active && cluster.fitsWorld(extent, extent))
                return cluster;
        }
    return {};
}

void stampCluster(World& world, const landforms::LandformCluster& cluster,
                  FeatureMask feature, LandType land) {
    for (auto& region : world.regions) {
        const auto candidate = landforms::clusterAt(
            cluster.family, region.coord.x, region.coord.y,
            world.genSettings.feature_seed, world.featureContext.get());
        if (!candidate.active ||
            candidate.referenceRegionX != cluster.referenceRegionX ||
            candidate.referenceRegionZ != cluster.referenceRegionZ)
            continue;
        if (!candidate.coversRegionCenter(region.coord.x, region.coord.y))
            continue;
        region.land = land;
        region.addFeature(feature);
    }
}
}  // namespace

TEST(landform_badlands_clusters_raise_and_join) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const uint32_t seed = 5678;
    auto world =
        landmarkWorld(FeatureMask::None, SEA_LEVEL_Y + 70, 200, 200, seed);
    const auto cluster =
        findCluster(landforms::ClusterFamily::Badlands, 200, seed);
    CHECK(cluster.active);
    CHECK(cluster.radiusX <= 10.0 * WorldWrap::RegionSize);
    CHECK(cluster.radiusZ <= 10.0 * WorldWrap::RegionSize);
    CHECK(cluster.maxLift >= 20.0);
    CHECK(cluster.maxLift <= 30.0);
    stampCluster(world, cluster, FeatureMask::BADLANDS, LandType::HILLS);
    // A stale competing family inside the province must not punch a hole.
    world
        .regions[size_t(cluster.referenceRegionZ) * world.width +
                 cluster.referenceRegionX]
        .addFeature(FeatureMask::SWAMP);

    const auto data =
        TerrainNeighborhood::capture(world,
                                     {unsigned(cluster.referenceRegionX),
                                      unsigned(cluster.referenceRegionZ)},
                                     assets);
    landforms::LandmarkField field;
    field.build(data);
    const auto centreSample = field.at(cluster.centerX, cluster.centerZ);
    EQUAL(int(centreSample.kind), int(landforms::LandmarkKind::Badlands),
          "clustered badlands own a stale wetland");
    const double base = SEA_LEVEL_Y + 70;
    const double centre = field.shape(cluster.centerX, cluster.centerZ, base);
    CHECK(centre > base + cluster.maxLift * .5);
    const double edge = field.shape(cluster.centerX + cluster.radiusX * 1.03,
                                    cluster.centerZ, base);
    EQUAL(int(std::floor(edge)), int(std::floor(base)), "cluster edge datum");

    // The profile is one continuous surface, not a per-region mosaic.
    const int boundaryX =
        int(cluster.referenceRegionX + 1) * TerrainTuning::RegionX;
    const int z = int(cluster.centerZ);
    const double west = field.shape(boundaryX - 1, z, base);
    const double east = field.shape(boundaryX, z, base);
    CHECK(std::abs(west - east) < 4.0);
}

TEST(landform_salt_clusters_share_one_pan_level) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const uint32_t seed = 5678;
    auto world =
        landmarkWorld(FeatureMask::None, SEA_LEVEL_Y + 70, 30, 30, seed);
    const auto cluster =
        findCluster(landforms::ClusterFamily::SaltFlats, 30, seed);
    CHECK(cluster.active);
    EQUAL(cluster.radiusX, 2.5 * WorldWrap::RegionSize, "salt cluster width");
    EQUAL(cluster.radiusZ, 2.5 * WorldWrap::RegionSize, "salt cluster depth");
    CHECK(cluster.maxLift == 0.0);
    stampCluster(world, cluster, FeatureMask::SALT_FLATS, LandType::PLAINS);

    const auto data =
        TerrainNeighborhood::capture(world,
                                     {unsigned(cluster.referenceRegionX),
                                      unsigned(cluster.referenceRegionZ)},
                                     assets);
    landforms::LandmarkField field;
    field.build(data);
    const double base = SEA_LEVEL_Y + 70;
    const int boundaryX =
        int(cluster.referenceRegionX + 1) * TerrainTuning::RegionX;
    const int z = int(cluster.centerZ);
    const double centre = field.shape(cluster.centerX, cluster.centerZ, base);
    const double west = field.shape(boundaryX - 1, z, base);
    const double east = field.shape(boundaryX, z, base);
    CHECK(centre < base);
    CHECK(std::abs(centre - west) < .01);
    CHECK(std::abs(west - east) < .01);
    const auto westSample = field.at(boundaryX - 1, z);
    const auto eastSample = field.at(boundaryX, z);
    CHECK(westSample.salt);
    CHECK(eastSample.salt);
    CHECK(westSample.present && eastSample.present);
    CHECK(landforms::saltFlatAt(world, boundaryX - 1, z));
    CHECK(landforms::saltFlatAt(world, boundaryX, z));
    const double outer = field.shape(cluster.centerX + cluster.radiusX * 1.03,
                                     cluster.centerZ, base);
    EQUAL(int(std::floor(outer)), int(std::floor(base)), "salt edge datum");
}

TEST(landform_badlands_cluster_meets_its_shore_smoothly) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(8);
    settings.width = 128;
    settings.height = 128;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    int checked = 0, large = 0, maxStep = 0;
    for (const auto& region : world.regions) {
        if (!region.hasFeature(FeatureMask::BADLANDS)) continue;
        const Vec2u east{(region.coord.x + 1) % unsigned(world.width),
                         region.coord.y};
        const auto& neighbour =
            world.regions[size_t(east.y) * world.width + east.x];
        if (neighbour.hasFeature(FeatureMask::BADLANDS)) continue;
        const auto data =
            TerrainNeighborhood::capture(world, region.coord, assets);
        TerrainSampler sampler(data);
        const int boundaryX =
            int((region.coord.x + 1) * TerrainTuning::RegionX);
        for (int dz = 8; dz < TerrainTuning::RegionZ; dz += 8) {
            const int z = int(region.coord.y * TerrainTuning::RegionZ) + dz;
            const int step =
                std::abs(sampler.sample(boundaryX - 1, z).surface_y -
                         sampler.sample(boundaryX, z).surface_y);
            maxStep = std::max(maxStep, step);
            large += step > 8;
            ++checked;
        }
    }
    std::cout << "badlands shore edges checked=" << checked
              << " large=" << large << " maxStep=" << maxStep << "\n";
    CHECK(checked > 0);
    EQUAL(large, 0, "badlands ends in a region wall");
}

TEST(landform_salt_clusters_form_a_flat_dent) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(39);
    settings.width = settings.height = 96;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    const auto lakeCoverage = world.hydrology->refinedLakeCoverage();
    bool checked = false;
    for (const auto& region : world.regions) {
        if (!region.hasFeature(FeatureMask::SALT_FLATS) ||
            region.land == LandType::DEPRESSION)
            continue;
        const auto cluster = landforms::clusterAt(
            landforms::ClusterFamily::SaltFlats, region.coord.x, region.coord.y,
            uint32_t(settings.feature_seed), world.featureContext.get());
        if (!cluster.active) continue;
        checkDryLandmarkCell(
            world, lakeCoverage, cluster.cellStartX, cluster.cellStartZ,
            std::min(cluster.cellStartX + cluster.cellSize, world.width),
            std::min(cluster.cellStartZ + cluster.cellSize, world.height));
        const int level = region.landform_level_m;
        CHECK(level != INT_MIN);
        int internal = 0, edge = 0, edgeMin = INT_MAX;
        for (int z = cluster.cellStartZ;
             z < cluster.cellStartZ + cluster.cellSize; ++z)
            for (int x = cluster.cellStartX;
                 x < cluster.cellStartX + cluster.cellSize; ++x) {
                if (x < 0 || z < 0 || x >= world.width || z >= world.height)
                    continue;
                const auto& member = world.regions[size_t(z) * world.width + x];
                if (!member.hasFeature(FeatureMask::SALT_FLATS)) continue;
                EQUAL(member.landform_level_m, level, "shared salt level");
                const double tx0 = double(x) * WorldWrap::RegionSize;
                const double tz0 = double(z) * WorldWrap::RegionSize;
                const double tx1 = tx0 + WorldWrap::RegionSize;
                const double tz1 = tz0 + WorldWrap::RegionSize;
                const bool inside = cluster.distanceAt(tx0, tz0, 0, 0) <= .98 &&
                                    cluster.distanceAt(tx1, tz0, 0, 0) <= .98 &&
                                    cluster.distanceAt(tx0, tz1, 0, 0) <= .98 &&
                                    cluster.distanceAt(tx1, tz1, 0, 0) <= .98;
                if (inside) {
                    ++internal;
                    EQUAL(member.land_height_m, level,
                          "internal salt region height");
                } else {
                    ++edge;
                    edgeMin = std::min(edgeMin, member.land_height_m);
                }
                // The cell is dry and river-free, so the flat disc is whole.
                CHECK(member.river.flow == RiverFlowDirection::NO);
                CHECK(member.land != LandType::DEEP_WATER &&
                      member.land != LandType::WATER &&
                      member.land != LandType::SHORE);
            }
        CHECK(internal > 0);
        CHECK(edge > 0);
        CHECK(level <= edgeMin);
        checked = true;
        break;
    }
    CHECK(checked);
}

TEST(landform_wide_relief_profiles) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const int baseY = SEA_LEVEL_Y + 90;
    constexpr uint32_t seed = 5678;

    const auto plateau = landforms::landmarkFootprint(
        landforms::LandmarkKind::Plateau, 2, 2, seed,
        WorldMeta::GeneratorVersion, selector());
    const auto crater = landforms::landmarkFootprint(
        landforms::LandmarkKind::Crater, 2, 2, seed,
        WorldMeta::GeneratorVersion, selector());
    CHECK(plateau.radius >= TerrainTuning::RegionX * .6);
    CHECK(plateau.radius <= TerrainTuning::RegionX * 1.5 + .01);
    CHECK(crater.radius >= TerrainTuning::RegionX * .09);
    CHECK(crater.radius <= TerrainTuning::RegionX * 1.5 + .01);

    // The plateau outline is warped, so its half-width varies with direction
    // instead of tracing a circle.
    auto plateauWorld = landmarkWorld(FeatureMask::PLATEAU, baseY);
    const auto plateauData =
        TerrainNeighborhood::capture(plateauWorld, {2, 2}, assets);
    landforms::LandmarkField plateauField;
    plateauField.build(plateauData);
    double narrowest = 1e9, widest = 0;
    for (int i = 0; i < 24; ++i) {
        const double angle = i * 3.1415926535897932 / 12.0;
        double edge = 0;
        for (double d = plateau.radius * .3; d <= plateau.radius; d += .5) {
            const double x = plateau.centerX + std::cos(angle) * d;
            const double z = plateau.centerZ + std::sin(angle) * d;
            if (plateauField.at(x, z).weight > .2) edge = d;
        }
        narrowest = std::min(narrowest, edge);
        widest = std::max(widest, edge);
    }
    CHECK(widest - narrowest > 4.0);

    // A crater rim stands about four metres above the generated ground.
    auto craterWorld = landmarkWorld(FeatureMask::CRATER, baseY);
    const auto craterData =
        TerrainNeighborhood::capture(craterWorld, {2, 2}, assets);
    landforms::LandmarkField craterField;
    craterField.build(craterData);
    const double rim = craterField.shape(crater.centerX + crater.radius * .65,
                                         crater.centerZ, 0.0);
    CHECK(rim >= baseY + 3.0);
    CHECK(rim <= baseY + 5.0);
}

TEST(landform_wide_relief_sites_do_not_overlap) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(4);
    settings.width = 32;
    settings.height = 32;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    struct Site {
        landforms::LandmarkKind kind;
        int64_t x, z;
        landforms::LandmarkFootprint footprint;
    };
    std::vector<Site> sites;
    int plateaus = 0, craters = 0;
    const auto riverNear = [&](int64_t x, int64_t z) {
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                const auto nx = (x + dx + world.width) % world.width;
                const auto nz = (z + dz + world.height) % world.height;
                if (world.regions[size_t(nz) * world.width + nx].river.flow !=
                    RiverFlowDirection::NO)
                    return true;
            }
        return false;
    };
    for (const auto& region : world.regions) {
        const bool plateau = region.hasFeature(FeatureMask::PLATEAU);
        const bool crater = region.hasFeature(FeatureMask::CRATER);
        CHECK(!(plateau && crater));
        if (!plateau && !crater) continue;
        const auto kind = plateau ? landforms::LandmarkKind::Plateau
                                  : landforms::LandmarkKind::Crater;
        Site site{kind, region.coord.x, region.coord.y,
                  landforms::landmarkFootprint(
                      kind, region.coord.x, region.coord.y,
                      world.genSettings.feature_seed, world.generatorVersion,
                      world.featureContext.get())};
        CHECK(!riverNear(site.x, site.z));
        if (kind == landforms::LandmarkKind::Plateau)
            ++plateaus;
        else
            ++craters;
        sites.push_back(site);
    }
    CHECK(plateaus > 0);
    CHECK(craters > 0);
    const double periodX = double(world.width) * WorldWrap::RegionSize;
    const double periodZ = double(world.height) * WorldWrap::RegionSize;
    for (size_t i = 0; i < sites.size(); ++i)
        for (size_t j = i + 1; j < sites.size(); ++j) {
            const double dx =
                WorldWrap::deltaf(sites[i].footprint.centerX,
                                  sites[j].footprint.centerX, periodX);
            const double dz =
                WorldWrap::deltaf(sites[i].footprint.centerZ,
                                  sites[j].footprint.centerZ, periodZ);
            CHECK(std::hypot(dx, dz) >=
                  sites[i].footprint.radius + sites[j].footprint.radius - .01);
        }
}

TEST(landform_delta_spreads_distributaries) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const int width = 6, height = 5;
    const auto make = [&](int version, bool delta, int shift = 0) {
        World world{};
        world.genSettings.width = world.width = width;
        world.genSettings.height = world.height = height;
        const auto coord = [&](int x, int z) {
            return Vec2i{(x + shift) % width, z};
        };
        const auto regionAt = [&](int x, int z) -> Region& {
            const auto p = coord(x, z);
            return world.regions[size_t(p.y) * world.width + p.x];
        };
        world.genSettings.height_seed = 1234;
        world.genSettings.humidity_seed = 1235;
        world.genSettings.temperature_seed = 1236;
        world.genSettings.feature_seed = 5678;
        world.generatorVersion = version;
        world.regions.resize(size_t(width) * size_t(height));
        for (int z = 0; z < height; ++z)
            for (int x = 0; x < width; ++x) {
                auto& region = regionAt(x, z);
                const bool sea = x == width - 1;
                region =
                    test::regionAt(sea ? SEA_LEVEL_Y - 5 : SEA_LEVEL_Y + 55);
                const auto p = coord(x, z);
                region.coord = {unsigned(p.x), unsigned(p.y)};
                region.land = sea ? LandType::DEEP_WATER : LandType::PLAINS;
                region.vegetation = VegetationType::GRASS;
                region.humidity = .55f;
                region.temperature_c = 15;
                region.water_distance = sea ? 0 : 3 - x;
                region.river.flow = z == 2 && x < width - 1
                                        ? RiverFlowDirection::E
                                        : RiverFlowDirection::NO;
            }
        // The last land region is the coast that owns the delta mouth.
        auto& mouth = regionAt(width - 2, 2);
        if (delta) mouth.addFeature(FeatureMask::DELTA);
        auto& river = world.rivers.emplace_back();
        for (int x = 1; x < width; ++x) {
            const auto p = coord(x, 2);
            river.path.push_back({{float(p.x), float(p.y)}, 8});
        }
        world.hydrology = GeneratedHydrology::build(world);
        return world;
    };

    auto current = make(WorldMeta::DeltaVersion, true);
    CHECK(current.hydrology != nullptr);
    if (!current.hydrology) return;
    CHECK(!current.hydrology->deltaFans().empty());
    // The fan owns a low alluvial plain at the coast: its centre is lower
    // than the same column in an unflagged world.
    const auto& fan = current.hydrology->deltaFans().front();
    const double plainX = fan.x + fan.dirX * fan.length * .7;
    const double plainZ = fan.z + fan.dirZ * fan.length * .7;
    CHECK(current.hydrology->inDeltaPlain(plainX, plainZ));
    const double ground = current.hydrology->carve(
        int(std::floor(plainX)), int(std::floor(plainZ)), fan.stage + 30.0);
    CHECK(ground <= fan.stage + 2.0);
    // The fan surface meets sea level at the shoreline instead of ending in
    // a vertical wall of elevated water.
    const int shoreX = int(std::lround(fan.x + fan.dirX * fan.length));
    const int shoreZ = int(std::lround(fan.z + fan.dirZ * fan.length));
    const auto shoreWater =
        current.hydrology->sampleColumn(shoreX, shoreZ).second;
    CHECK(shoreWater.wet());
    EQUAL(shoreWater.surfaceY, SEA_LEVEL_Y, "delta mouth reaches the sea");
    // A little further offshore the trunk must stay at sea level too; a
    // fixed few-tile clamp used to end here and leave a vertical water wall.
    const int offX = int(std::lround(fan.x + fan.dirX * (fan.length + 8)));
    const int offZ = int(std::lround(fan.z + fan.dirZ * (fan.length + 8)));
    if (const auto channel = current.hydrology->riverAt(offX, offZ))
        CHECK(channel->water.surfaceY <= SEA_LEVEL_Y);
    // Distributaries surface separately near the shore, not as one channel.
    int wetColumns = 0, dryGaps = 0, deepest = 0;
    bool inWet = false, seenWet = false;
    for (int offset = -24; offset <= 24; offset += 2) {
        const int x = int(std::floor(plainX));
        const int z = int(std::floor(plainZ)) + offset;
        const auto [ground, water] = current.hydrology->sampleColumn(x, z);
        if (water.wet() && water.reach)
            deepest = std::max(deepest, water.surfaceY - ground);
        if (water.wet()) {
            if (!inWet && seenWet) ++dryGaps;
            inWet = seenWet = true;
            ++wetColumns;
        } else {
            inWet = false;
        }
    }
    // A delta is several separate wet strips, not one widened channel, and
    // its channels are shallow: a deep trunk slot here reads as a standing
    // water column beside the low plain.
    CHECK(wetColumns > 6);
    CHECK(dryGaps > 0);
    CHECK(deepest <= 2);

    // The distributaries and fan are part of the saved river profile cache,
    // so a reload rebuilds the same delta without regenerating reaches.
    const auto profiles =
        current.hydrology->encodeRiverProfiles(WorldMeta::DeltaVersion);
    const auto restored =
        GeneratedHydrology::build(current, {}, true, false, false, false, false,
                                  false, false, nullptr, profiles);
    CHECK(restored != nullptr);
    if (restored) {
        EQUAL(restored->deltaFans().size(),
              current.hydrology->deltaFans().size(), "cached delta fans");
        for (int z = int(fan.z) - 24; z <= int(fan.z) + 24; z += 4)
            for (int x = int(fan.x); x <= int(fan.x + fan.length); x += 4)
                EQUAL(restored->riverAt(x, z).has_value(),
                      current.hydrology->riverAt(x, z).has_value(),
                      "cached delta channels");
    }

    const auto replayProfiles = [](World& world) {
        const auto cached =
            world.hydrology->encodeRiverProfiles(world.generatorVersion);
        world.rivers.clear();
        const auto replay =
            GeneratedHydrology::build(world, {}, true, false, false, false,
                                      false, false, false, nullptr, cached);
        CHECK(replay->encodeRiverProfiles(world.generatorVersion) == cached);
        return replay;
    };

    auto wrapped = make(WorldMeta::DeltaVersion, true, 1);
    CHECK(!wrapped.hydrology->deltaFans().empty());
    constexpr int Side = WorldWrap::RegionSize;
    // The branches cross the X seam just past the shore. In the middle of
    // the map, only the inland river should be present.
    int branches = 0;
    for (int z = 2 * Side + 30; z < 3 * Side - 30; ++z) {
        const auto sea = wrapped.hydrology->riverAt(3, z);
        if (sea && sea->distance <= sea->radius) ++branches;
        const auto inland = wrapped.hydrology->riverAt(3 * Side, z);
        CHECK(!inland || inland->water.surfaceY > SEA_LEVEL_Y);
    }
    CHECK(branches > 2);
    replayProfiles(wrapped);

    auto north = landmarkWorld(FeatureMask::None);
    // Replay a pre-certification wrap fixture with a dry endpoint.
    north.generatorVersion = WorldMeta::RiverOutletVersion - 1;
    north.rivers.emplace_back().path = {{{2, 4}, 8}, {{2, 0}, 8}, {{2, 1}, 8}};
    north.hydrology = GeneratedHydrology::build(north);
    const int midX = 2 * Side + Side / 2;
    const auto northReplay = replayProfiles(north);
    for (int z : {-1, 0, 1}) {
        const auto channel = northReplay->riverAt(midX, z);
        CHECK(channel && channel->distance <= channel->radius);
        CHECK(channel->water.flow.y > .9f);
    }
    CHECK(!northReplay->riverAt(midX, 2 * Side));

    // Legacy worlds keep the old single mouth and profile cache.
    auto legacy = make(WorldMeta::DeltaVersion - 1, true);
    CHECK(legacy.hydrology != nullptr);
    if (legacy.hydrology) CHECK(legacy.hydrology->deltaFans().empty());
}

TEST(volcano_release_through_world_edit_and_reload) {
    test::Assets assets;
    auto world = volcanoWorld(true);
    world.hydrology = GeneratedHydrology::build(world);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    LocationGenerator generator;
    ThreadPool pool{2};
    ChunkManager chunks(generator, pool, nullptr, world, &assets);
    WorldEditor editor(chunks, nullptr, assets.getStorage<Block>());
    const Vec2u region{2, 2};
    const TerrainSampler sampler(
        TerrainNeighborhood::capture(world, region, assets));
    const int mid = 2 * WorldWrap::RegionSize + WorldWrap::RegionSize / 2;
    TilePos cut;
    for (int z = mid - 3; z <= mid + 3; ++z)
        for (int x = mid - 3; x <= mid + 3; ++x)
            if (sampler.volcanoAt(x, z).ventCenter)
                cut = {x, sampler.sample(x, z).surface_y, z};
    CHECK(cut.y > 0);
    const TilePos source{cut.x, cut.y + 1, cut.z};
    const auto slabOf = [](TilePos p) {
        return ChunkCoord{unsigned(p.x / 16), unsigned(p.y / 16),
                          unsigned(p.z / 16)};
    };
    const auto load = [&](TilePos p, ChunkBlob blob = {}) {
        const auto slab = slabOf(p);
        if (chunks.isReady(slab)) return;
        chunks.registerChunk(
            slab,
            {region.x * CHUNKS_PER_REGION, 0, region.y * CHUNKS_PER_REGION},
            &world.regions[region.y * world.width + region.x], std::move(blob));
        for (int i = 0; i < 12 && !chunks.request(slab); ++i) {
            chunks.update(&editor);
            CHECK(pool.wait_for(std::chrono::seconds(5)));
        }
        CHECK(chunks.isReady(slab));
    };
    load(cut);
    load(source);
    const auto owner = sampler.volcanoAt(source.x, source.z).owner;
    auto& lava = world.reservoirs->lava;
    chunks.advanceLava(3, editor);
    CHECK(!lava.crater(owner));
    CHECK(chunks.tileAt(source.x, source.y, source.z)->liquid ==
          LiquidType::Lava);
    CHECK(editor.removeBlock(cut) == EditStatus::Applied);
    CHECK(lava.crater(owner));
    const int full = lava.crater(owner)->remaining;
    chunks.advanceLava(4, editor);
    const int transferred = lava.local(cut);
    CHECK(transferred > 0 && transferred <= LavaFlow::UnitsPerSecond);
    EQUAL(lava.crater(owner)->remaining + transferred, full,
          "the newly opened vent debits exactly what the trench receives");
    const auto* wet = chunks.tileAt(cut.x, cut.y, cut.z);
    CHECK(wet->liquid == LiquidType::Lava);
    EQUAL(int(wet->liquidLevel), transferred, "partial lava height");

    Reservoirs restored(world.hydrology);
    restored.restore(world.reservoirs->encode());
    EQUAL(restored.lava.local(cut), transferred, "saved hot deposit");
    EQUAL(restored.lava.crater(owner)->remaining, full - transferred,
          "saved crater level");
    CHECK(restored.lava.encode() == lava.encode());

    const auto cutSlab = slabOf(cut);
    const auto cutBlob = std::make_shared<const Bytes>(
        chunk_codec::encode(*chunks.getChunk(cutSlab)));
    Chunk decoded;
    chunk_codec::decode(*cutBlob, decoded);
    CHECK(decoded.tiles[cut.z % 16][cut.y % 16][cut.x % 16].isAir());
    chunks.unregister(cutSlab);
    world.reservoirs->restore(restored.encode());
    load(cut, cutBlob);
    const auto* reprojected = chunks.tileAt(cut.x, cut.y, cut.z);
    CHECK(reprojected && reprojected->liquid == LiquidType::Lava);
    EQUAL(int(reprojected->liquidLevel), transferred,
          "the loaded slab projects the saved deposit");

    const auto basalt = assets.getStorage<Block>().get("blocks.basalt").id;
    CHECK(editor.placeBlock(cut, basalt) == EditStatus::Applied);
    chunks.advanceLava(500, editor);
    EQUAL(lava.crater(owner)->remaining, full - transferred, "plug stops feed");
    CHECK(editor.removeBlock(cut) == EditStatus::Applied);
    chunks.advanceLava(501, editor);
    CHECK(lava.crater(owner)->remaining < full - transferred);

    const TilePos pocket{cut.x, cut.y - 1, cut.z};
    load(pocket);
    CHECK(editor.removeBlock(pocket) == EditStatus::Applied);
    for (uint64_t time = 502; time <= 507; ++time)
        chunks.advanceLava(time, editor);
    const int trapped = lava.local(pocket);
    CHECK(trapped > 0 && trapped < 255);
    CHECK(editor.placeBlock(cut, basalt) == EditStatus::Applied);
    for (uint64_t time = 508; time <= 1600; ++time)
        chunks.advanceLava(time, editor);
    CHECK(!lava.local(pocket));
    const auto rock = chunks.solidCellAt(pocket);
    CHECK(rock && rock->cell.base.tile.block_id == basalt);
    const auto geometry = rock->cell.geometry();
    CHECK(std::abs(1 - geometry.freeVolumeBelow(1) - trapped / 255.f) < 1e-5);
    EQUAL(lava.cooledVolume(), uint64_t(trapped),
          "solidification consumes exactly the trapped amount");

    // Reopen the inlet and jump the gameplay clock while the well is live.
    CHECK(editor.removeBlock(cut) == EditStatus::Applied);
    const auto beforeJump = lava.crater(owner)->remaining;
    chunks.advanceLava(1600 + 3 * 86400, editor);
    CHECK(beforeJump - lava.crater(owner)->remaining >= LavaFlow::Full);
}

TEST(volcano_finite_lava_sill_cooling_and_water_contact) {
    const auto run = [](int cutY) {
        LavaFlow lava;
        lava.define(1, {{1, 1}, {2, 1}, {3, 1}});
        const TilePos source{0, cutY, 0}, mouth{1, cutY, 0};
        int rock = 0;
        LavaFlow::Access access{
            .canonical = [](TilePos p) { return p; },
            .capacity = [&](TilePos p) -> std::optional<int> {
                if (p == source) return 255;
                if (p.x == 1 && p.y >= 0 && p.y <= cutY && !p.z) return 255;
                return 0;
            },
            .water = [](TilePos) { return false; },
            .craterCell = [&](TilePos p) { return p == source; },
            .opening = [](TilePos,
                          TilePos) { return LavaFlow::Passage{0, 255}; },
            .solidify =
                [&](TilePos, uint8_t amount) {
                    rock += amount;
                    return true;
                },
            .changed = [](TilePos, bool) {},
            .craterChanged = [](uint64_t) {}};
        lava.connect(1, source, mouth, 0);
        for (int i = 0; i < 12; ++i) lava.advance(10'000, 128, access);
        EQUAL(lava.crater(1)->remaining + rock, 3 * 255, "finite volume");
        CHECK(!lava.local(mouth));
        return rock;
    };
    CHECK(run(2) > run(3));

    LavaFlow lava;
    const TilePos source{0, 3, 0}, wet{1, 3, 0};
    lava.define(7, {{3, 1}});
    lava.connect(7, source, wet, 0);
    uint8_t basalt = 0;
    LavaFlow::Access access{
        .canonical = [](TilePos p) { return p; },
        .capacity = [](TilePos) -> std::optional<int> { return 255; },
        .water = [&](TilePos p) { return p == wet; },
        .craterCell = [&](TilePos p) { return p == source; },
        .opening = [](TilePos, TilePos) { return LavaFlow::Passage{0, 255}; },
        .solidify =
            [&](TilePos p, uint8_t amount) {
                CHECK(p == source);
                basalt = amount;
                return true;
            },
        .changed = [](TilePos, bool) {},
        .craterChanged = [](uint64_t) {}};
    lava.advance(10, 8, access);
    EQUAL(int(basalt), 255, "interface lava forms equal-volume rock");
    EQUAL(lava.cooledVolume(), 255u, "converted volume recorded once");
    EQUAL(lava.crater(7)->remaining, 0, "quench consumes the molten store");
    CHECK(!lava.local(wet));
}

TEST(volcano_lava_catches_up_after_clock_jumps) {
    constexpr TilePos source{0, 3, 0}, basin{1, 3, 0};
    constexpr size_t budget = 32;  // one gameplay update
    const auto run = [&](uint64_t targetStep, bool realtime) {
        LavaFlow lava;
        constexpr int Area = 200;
        lava.define(1, {{source.y, Area}});
        lava.connect(1, source, basin, 0);
        int basalt = 0;
        LavaFlow::Access access{
            .canonical = [](TilePos p) { return p; },
            .capacity = [&](TilePos p) -> std::optional<int> {
                return p == source || (p == basin && !basalt) ? LavaFlow::Full
                                                              : 0;
            },
            .water = [](TilePos) { return false; },
            .craterCell = [&](TilePos p) { return p == source; },
            .opening =
                [](TilePos, TilePos) {
                    return LavaFlow::Passage{0, LavaFlow::Full};
                },
            .solidify =
                [&](TilePos p, uint8_t amount) {
                    CHECK(p == basin);
                    CHECK(!basalt);
                    basalt = amount;
                    return true;
                },
            .changed = [](TilePos, bool) {},
            .craterChanged = [](uint64_t) {}};
        if (realtime)
            for (uint64_t step = 1; step <= targetStep; ++step)
                lava.advance(step, budget, access);
        else
            lava.advance(targetStep, budget, access);
        EQUAL(lava.crater(1)->remaining + basalt + lava.local(basin),
              Area * LavaFlow::Full, "clock advances conserve lava");
        CHECK(!lava.local(basin));
        return basalt;
    };

    WorldClock clock;
    clock.setOfflineSpeed(7200);
    clock.advance(1.0 / 60.0);
    const auto acceleratedFrame = uint64_t(clock.days() * 86400);
    const int settled = run(acceleratedFrame, true);
    CHECK(settled >= 250);
    EQUAL(run(acceleratedFrame, false), settled,
          "one frame at x7200 settles and cools the same verified basin");
    EQUAL(run(3 * 86400, false), settled,
          "a day jump catches up without replaying one event per second");
}

TEST(feature_permafrost_columns) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    const auto catalog = assets.getCatalog<features::Catalog>();
    const auto key = std::ranges::find(catalog->keys, "base:permafrost");
    CHECK(key != catalog->keys.end());
    const auto& effects = catalog->soilEffects.at(key - catalog->keys.begin());
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto world = landmarkWorld(FeatureMask::PERMAFROST, SEA_LEVEL_Y + 45);
        world.setShape(shape);
        world.genSettings.setShape(shape);
        world.featureContext = features::bindContext(
            catalog, shape, uint32_t(world.genSettings.feature_seed));
        const auto halo = TerrainNeighborhood::capture(world, {2, 2}, assets);
        auto unbound = halo;
        for (auto& region : unbound.regions) region.permafrost_block_id = 0;
        TerrainSampler original(halo), before(unbound);
        int replaced = 0, unchanged = 0;
        constexpr int side = TerrainTuning::RegionX;
        for (int z = 2 * side; z < 3 * side; z += side / 16)
            for (int x = 2 * side; x < 3 * side; x += side / 16) {
                const auto terrain = original.sample(x, z);
                const auto expected = original.soil(x, z, terrain);
                auto actual = before.soil(x, z, terrain);
                const auto landmark = original.landmarkAt(x, z);
                features::applySoilEffects(effects, shape, landmark.weight,
                                           false, actual);
                EQUAL(actual.count, expected.count, "horizon count");
                EQUAL(actual.depth_m, expected.depth_m, "soil depth");
                EQUAL(actual.cover, expected.cover, "cover");
                EQUAL(actual.coverDensity, expected.coverDensity, "density");
                for (int i = 0; i < actual.count; ++i) {
                    const auto& a = actual.layers[i];
                    const auto& b = expected.layers[i];
                    CHECK(a.type == b.type);
                    EQUAL(a.block_id, b.block_id, "material");
                    EQUAL(a.data_id, b.data_id, "soil id");
                    EQUAL(a.thickness_m, b.thickness_m, "thickness");
                    EQUAL(a.depth_from_surface_m, b.depth_from_surface_m,
                          "depth");
                    EQUAL(a.aquifer_saturation, b.aquifer_saturation,
                          "aquifer");
                    EQUAL(a.topsoil, b.topsoil, "topsoil");
                }
                if (expected.count == 2 &&
                    expected.layers[1].block_id == effects.at(0).blockId)
                    ++replaced;
                else
                    ++unchanged;
            }
        // Generator 92 retains membership on sphere but excludes this
        // landmark family in sphereLandmarkFamilyEnabled.
        if (shape == WorldShape::Torus)
            CHECK(replaced > 0);
        else
            EQUAL(unchanged, 256, "no sphere substrate");
        CHECK(unchanged > 0);
    }
}

TEST(landform_global_exclusion_removes_later_footprints) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const uint32_t coreLandforms = uint32_t(
        FeatureMask::BADLANDS | FeatureMask::SALT_FLATS | FeatureMask::PLATEAU |
        FeatureMask::CRATER | FeatureMask::VOLCANO | FeatureMask::RAVINE |
        FeatureMask::CLIFF | FeatureMask::GLACIER);
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto world =
            landmarkWorld(FeatureMask::SALT_FLATS, SEA_LEVEL_Y + 70, 12, 12);
        world.setShape(shape);
        world.genSettings.setShape(shape);
        bindSelector(world);
        auto& salt = world.regions[size_t(2) * 12 + 2];
        salt.addFeature(FeatureMask::SALT_FLATS);
        salt.addFeature(FeatureMask::VOLCANO);
        salt.addFeature(FeatureMask::OASIS | FeatureMask::SWAMP |
                        FeatureMask::MARSH);
        auto& cliff = world.regions[size_t(1) * 12 + 1];
        cliff.addFeature(FeatureMask::CLIFF);
        auto& glacier = world.regions[size_t(2) * 12 + 2];
        glacier.addFeature(FeatureMask::GLACIER);

        landforms::enforceLandformExclusion(world);
        CHECK(salt.hasFeature(FeatureMask::SALT_FLATS));
        CHECK(!salt.hasFeature(FeatureMask::VOLCANO));
        CHECK(!salt.hasFeature(FeatureMask::OASIS | FeatureMask::SWAMP |
                               FeatureMask::MARSH));
        CHECK(!cliff.hasFeature(FeatureMask::CLIFF));
        CHECK(!glacier.hasFeature(FeatureMask::GLACIER));
        for (const auto& region : world.regions) {
            const uint32_t count =
                std::popcount(uint32_t(region.features) & coreLandforms);
            CHECK(count <= 1);
        }
    }
}

TEST(landform_global_exclusion_generated_worlds) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const uint32_t coreLandforms = uint32_t(
        FeatureMask::BADLANDS | FeatureMask::SALT_FLATS | FeatureMask::PLATEAU |
        FeatureMask::CRATER | FeatureMask::VOLCANO | FeatureMask::RAVINE |
        FeatureMask::CLIFF | FeatureMask::GLACIER);
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto settings = WorldGenSettings::fromSeed(90);
        settings.width = settings.height = 24;
        settings.setShape(shape);
        const World world =
            WorldGenerator{}.generate(settings, &assets, [] { return false; });
        CHECK(world.hydrology != nullptr);
        int landforms = 0;
        for (const auto& region : world.regions) {
            const uint32_t count =
                std::popcount(uint32_t(region.features) & coreLandforms);
            CHECK(count <= 1);
            landforms += count;
        }
        CHECK(landforms > 0);
    }
}
