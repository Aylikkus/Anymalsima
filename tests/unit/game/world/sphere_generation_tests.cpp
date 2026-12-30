#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <tuple>
#include <vector>

#include "feature_atlas.hpp"
#include "flora_assets.hpp"
#include "selector_fixture.hpp"
#include "sphere_fingerprint.hpp"
#include "test.hpp"
#include "test_assets.hpp"
#include "world/climate/world_climate.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/ice_grave.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/landmark_topology.hpp"
#include "world/generation/layers_generator.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_stage.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/save/save_catalog.hpp"
#include "world/save/world_map_codec.hpp"
#include "world/save/world_meta.hpp"
#include "world/sky/day_night.hpp"
#include "world/topology/surface_field.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/weather/polar_snow.hpp"
#include "world/weather/world_weather.hpp"

// Topology-aware sphere generation, climate and terrain sampling
// (docs/handoff/world/sphere-world.md step 3). CPU-only.
namespace {

World generateSphere(uint64_t seed, int regions) {
    auto settings = WorldGenSettings::fromSeed(seed);
    settings.width = regions;
    settings.height = regions;
    settings.setShape(WorldShape::SphereOctahedral);
    return WorldGenerator{}.generate(settings, nullptr, [] { return false; });
}

bool nearly(double a, double b, double tolerance) {
    return std::abs(a - b) <= tolerance;
}

// A synthetic square sphere atlas with one relief owner flagged at `anchor`.
// It exercises the landmark field without paying for a full generation pass.
World syntheticSphereRelief(uint32_t featureSeed, int regions,
                            FeatureMask feature, unsigned anchorX,
                            unsigned anchorZ) {
    World world{};
    world.width = regions;
    world.height = regions;
    world.setShape(WorldShape::SphereOctahedral);
    world.genSettings = WorldGenSettings::fromSeed(featureSeed);
    world.genSettings.width = regions;
    world.genSettings.height = regions;
    world.genSettings.setShape(WorldShape::SphereOctahedral);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.min_temp_c = -40;
    world.max_temp_c = 50;
    world.regions.resize(size_t(regions) * size_t(regions));
    for (int z = 0; z < regions; ++z)
        for (int x = 0; x < regions; ++x) {
            auto& region = world.regions[size_t(z) * regions + size_t(x)];
            region = test::regionAt(SEA_LEVEL_Y + 80);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::HILLS;
            region.height = .65f;
            region.vegetation = VegetationType::GRASS;
            region.humidity = .42f;
            region.temperature_c = 12;
            region.water_distance = 8;
            region.crust = CrustType::CONTINENTAL;
            region.river.flow = RiverFlowDirection::NO;
            region.features = FeatureMask::None;
        }
    auto& anchor = world.regions[size_t(anchorZ) * regions + anchorX];
    anchor.land =
        feature == FeatureMask::PLATEAU ? LandType::HILLS : LandType::PLAINS;
    anchor.features = feature;
    world.featureContext = test::selectorContext(
        WorldShape::SphereOctahedral, uint32_t(world.genSettings.feature_seed));
    return world;
}

uint32_t reliefFlags(const Region& region) {
    return uint32_t(region.features) &
           uint32_t(FeatureMask::PLATEAU | FeatureMask::CRATER);
}

World syntheticSphereVolcano(uint32_t featureSeed, int regions,
                             unsigned anchorX, unsigned anchorZ) {
    World world = syntheticSphereRelief(featureSeed, regions, FeatureMask::None,
                                        anchorX, anchorZ);
    auto& anchor = world.regions[size_t(anchorZ) * regions + anchorX];
    anchor.land = LandType::HILLS;
    anchor.features = FeatureMask::VOLCANO;
    return world;
}

// Flag one canonical ravine cell in a uniform synthetic sphere atlas. The
// returned strip is the same owner the sampler reconstructs from any member.
World syntheticSphereRavine(uint32_t featureSeed, int regions, int cellStartX,
                            int cellStartZ, uint16_t selector,
                            landforms::RavineStrip* stripOut = nullptr) {
    World world =
        syntheticSphereRelief(featureSeed, regions, FeatureMask::None, 0, 0);
    const int cellSizeX =
        std::min(landforms::RavineCellRegions, regions - cellStartX);
    const int cellSizeZ =
        std::min(landforms::RavineCellRegions, regions - cellStartZ);
    const auto strip = landforms::ravineStripAtCanonicalCell(
        cellStartX, cellStartZ, uint32_t(world.genSettings.feature_seed),
        cellSizeX, cellSizeZ, selector,
        test::selectorProbe(WorldShape::SphereOctahedral));
    if (stripOut) *stripOut = strip;
    if (!strip.active) return world;
    const int x0 = std::min(strip.startRegionX, strip.endRegionX);
    const int x1 = std::max(strip.startRegionX, strip.endRegionX);
    const int z0 = std::min(strip.startRegionZ, strip.endRegionZ);
    const int z1 = std::max(strip.startRegionZ, strip.endRegionZ);
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) {
            auto& region = world.regions[size_t(z) * regions + size_t(x)];
            region.ravine = selector;
            region.addFeature(FeatureMask::RAVINE);
        }
    return world;
}

// Find a deterministic active strip in a small synthetic atlas. With
// `nearEdge`, the strip's row reaches the canonical right edge so its dent is
// also visible through the mirrored seam image.
bool findSphereRavineStrip(uint32_t& seedOut, uint16_t& selectorOut,
                           landforms::RavineStrip& stripOut, int regions = 4,
                           bool nearEdge = true) {
    for (uint32_t candidate = 1; candidate < 20000; ++candidate) {
        const uint32_t featureSeed =
            uint32_t(WorldGenSettings::fromSeed(candidate).feature_seed);
        for (uint16_t selector = 1; selector <= landforms::RavineSelectorMax;
             ++selector) {
            const auto strip = landforms::ravineStripAtCanonicalCell(
                0, 0, featureSeed, regions, regions, selector,
                test::selectorProbe(WorldShape::SphereOctahedral));
            if (!strip.active) continue;
            if (nearEdge &&
                std::max(strip.startRegionX, strip.endRegionX) != regions - 1)
                continue;
            seedOut = candidate;
            selectorOut = selector;
            stripOut = strip;
            return true;
        }
    }
    return false;
}

// Mirrors the production curve so tests can sample the strip's actual
// centreline instead of the straight start-to-end axis.
double ravineCurveOffset(const landforms::RavineStrip& strip, double along) {
    if (strip.length <= 0 || along <= 0 || along >= strip.length) return 0;
    constexpr double Pi = 3.14159265358979323846;
    const double t = along / strip.length;
    return strip.curveAmplitude * std::sin(Pi * t) *
           (.35 + .65 * std::sin(2 * Pi * 1.35 * t + strip.curvePhase));
}

struct SphereRavineFixture {
    World world;
    landforms::RavineStrip strip;
    int sampleX = -1;
    int sampleZ = -1;
};

// A synthetic atlas whose continuous field puts the strip's middle on dry
// land, so the dent can actually form above sea level. This isolates ravine
// seam handling from other landmarks and from hydrology.
bool findSphereRavineFixture(SphereRavineFixture& out, int regions = 4,
                             bool nearEdge = true) {
    for (uint32_t candidate = 1; candidate < 20000; ++candidate) {
        const uint32_t featureSeed =
            uint32_t(WorldGenSettings::fromSeed(candidate).feature_seed);
        for (uint16_t selector = 1; selector <= landforms::RavineSelectorMax;
             ++selector) {
            const auto strip = landforms::ravineStripAtCanonicalCell(
                0, 0, featureSeed, regions, regions, selector,
                test::selectorProbe(WorldShape::SphereOctahedral));
            if (!strip.active) continue;
            if (nearEdge &&
                std::max(strip.startRegionX, strip.endRegionX) != regions - 1)
                continue;
            World world =
                syntheticSphereRavine(candidate, regions, 0, 0, selector);
            const auto halo = TerrainNeighborhood::baseCapture(
                world, {unsigned(regions / 2), unsigned(regions / 2)}, true);
            const double along = strip.length * .5;
            const double bend = ravineCurveOffset(strip, along);
            const double perpX = -strip.dirZ;
            const double perpZ = strip.dirX;
            const int sampleX = int(
                std::floor(strip.startX + strip.dirX * along + perpX * bend));
            const int sampleZ = int(
                std::floor(strip.startZ + strip.dirZ * along + perpZ * bend));
            const double base = halo.field.surfaceYAt(sampleX, sampleZ);
            if (base < SEA_LEVEL_Y + 40) continue;
            const TerrainSampler sampler(halo);
            if (base - sampler.surface(sampleX, sampleZ) <= 10) continue;
            out.world = std::move(world);
            out.strip = strip;
            out.sampleX = sampleX;
            out.sampleZ = sampleZ;
            return true;
        }
    }
    return false;
}

float nearLatitude(const World& world, int rx, int rz) {
    const SurfaceTopology topology = world.topology();
    constexpr double Region = WorldWrap::RegionSize;
    const auto direction = sphere_octahedral::directionFromAtlas(
        (rx + .5) * Region, (rz + .5) * Region, topology.tilesX());
    return float(std::abs(direction.y));
}

// Pre-landmark sphere generation baseline. Landmark parity is expected to
// change new-world output and rebase this fingerprint at that step; old saves
// keep their recorded region data independently.
// A synthetic salt pan whose canonical cell touches an atlas edge. The seed
// search only evaluates the cluster roll, so no full world generation is
// needed for the seam geometry case.
bool findEdgeSaltCluster(uint32_t& seedOut,
                         landforms::LandformCluster& clusterOut,
                         int regions = 16) {
    const SurfaceTopology topology =
        SurfaceTopology::forSphere(regions * WorldWrap::RegionSize);
    for (uint32_t seed = 1; seed < 2000; ++seed) {
        const uint32_t featureSeed =
            uint32_t(WorldGenSettings::fromSeed(seed).feature_seed);
        for (int cz = 0; cz < regions; cz += landforms::SaltFlatsCellRegions)
            for (int cx = 0; cx < regions;
                 cx += landforms::SaltFlatsCellRegions) {
                const auto cell = landforms::seam::canonicalCellAt(
                    cx, cz, landforms::SaltFlatsCellRegions,
                    landforms::SaltFlatsCellRegions, regions, regions);
                if (!cell.valid()) continue;
                const bool edge =
                    cell.startX == 0 || cell.startX + cell.sizeX == regions ||
                    cell.startZ == 0 || cell.startZ + cell.sizeZ == regions;
                if (!edge) continue;
                const auto cluster = landforms::clusterAtSphere(
                    landforms::ClusterFamily::SaltFlats,
                    cell.startX + cell.sizeX / 2, cell.startZ + cell.sizeZ / 2,
                    featureSeed, topology,
                    test::selectorProbe(WorldShape::SphereOctahedral));
                if (!cluster.active || !cluster.fitsSphere(regions, regions))
                    continue;
                seedOut = seed;
                clusterOut = cluster;
                return true;
            }
    }
    return false;
}

World syntheticSphereSalt(uint32_t worldSeed, int regions,
                          const landforms::LandformCluster& cluster) {
    World world =
        syntheticSphereRelief(worldSeed, regions, FeatureMask::None, 0, 0);
    // The shared level is derived from the actual uncarved base height at the
    // pan centre, like production generation does.
    const Vec2u center{unsigned(cluster.referenceRegionX),
                       unsigned(cluster.referenceRegionZ)};
    const auto data = TerrainNeighborhood::baseCapture(world, center, false);
    const TerrainSampler base(data, false, true);
    const int level = std::max(
        1,
        int(std::floor(base.baseHeight(cluster.centerX, cluster.centerZ))) - 8);
    for (int z = cluster.cellStartZ; z < cluster.cellStartZ + cluster.cellSizeZ;
         ++z)
        for (int x = cluster.cellStartX;
             x < cluster.cellStartX + cluster.cellSizeX; ++x) {
            if (x < 0 || z < 0 || x >= regions || z >= regions) continue;
            if (!cluster.coversRegionCenter(x, z)) continue;
            auto& region =
                world.regions[size_t(z) * size_t(regions) + size_t(x)];
            region.addFeature(FeatureMask::SALT_FLATS);
            region.landform_level_m = level;
        }
    return world;
}

using test::sphereRegionFingerprint;

}  // namespace

TEST(sphere_generation_produces_a_map) {
    // 32 regions is still far below the 128-region production minimum, but a
    // 16-region atlas is too coarse for this seed to grow a connected reach:
    // the Torus-like elevation leaves it as scattered islands with no river.
    const World world = generateSphere(4242, 32);
    EQUAL(world.width, 32, "atlas width");
    EQUAL(world.height, 32, "atlas height");
    EQUAL(world.regions.size(), size_t(1024), "region count");
    CHECK(world.isSphere());
    CHECK(world.topology().valid());
    CHECK(world.hydrology != nullptr);
    CHECK(!world.hydrology->riverReaches().empty());
    EQUAL(world.previewWater.size(), size_t(1024), "preview water");

    int water = 0;
    int graves = 0;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const auto& region = world.regions[size_t(z) * world.width + x];
            if (region.hasFeature(FeatureMask::ICE_GRAVE)) {
                ++graves;
                CHECK(ice_grave::candidateSphereRegion(x, z, world.width));
                CHECK(ice_grave::eligible(region.temperature_c));
            }
            CHECK(std::isfinite(region.height));
            CHECK(std::isfinite(region.temperature_c));
            CHECK(std::isfinite(region.humidity));
            CHECK(region.land_height_m >= 0);
            CHECK(region.water_distance != INT_MAX);
            water += region.land_height_m < SEA_LEVEL_Y;
        }
    CHECK(graves > 0);
    CHECK(water > 0);
    CHECK(water < int(world.regions.size()));
    CHECK(!world.rivers.empty());
}

TEST(sphere_elevation_matches_the_torus_height_distribution) {
    // Aggregate several seeds so one continent-heavy world cannot dominate.
    // The old sphere field biased land high: about 31% water, 22% mountains
    // and peaks, and a wide flat cap at HeightProfile::PeakY. The Torus path
    // sits near two thirds water, a median normalized height around 0.45 and
    // only a few percent above the mountain threshold.
    std::vector<float> heights;
    int water = 0, highland = 0, peak = 0, total = 0;
    for (uint64_t seed :
         {1ull, 2ull, 3ull, 4ull, 5ull, 777ull, 2026ull, 4242ull, 12345ull}) {
        const World world = generateSphere(seed, 16);
        heights.reserve(heights.size() + world.regions.size());
        for (const auto& region : world.regions) {
            heights.push_back(region.height);
            ++total;
            water += region.land_height_m < SEA_LEVEL_Y;
            highland += region.height >= .7f;
            peak += region.height >= .85f;
        }
    }
    std::sort(heights.begin(), heights.end());
    const float median = heights[heights.size() / 2];
    CHECK(median > .40f && median < .50f);
    CHECK(water * 100 > total * 55);
    CHECK(water * 100 < total * 80);
    CHECK(highland * 100 < total * 8);
    // The soft cap peaks below HeightProfile::MountainTop, so no region can
    // land on the flat maximum-height plateau.
    CHECK(peak == 0);
}

TEST(sphere_generation_produces_dunes_and_dry_lowlands) {
    const World world = generateSphere(2, 128);
    CHECK(world.hydrology != nullptr);
    const auto& hydro = *world.hydrology;
    const auto topology = world.topology();
    constexpr int Side = WorldWrap::RegionSize;
    const int atlas = world.width * Side;
    int dunes = 0;
    bool foundDryColumn = false;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const Region& region = world.regions[i];
        if (region.hasFeature(FeatureMask::DESERT_DUNES)) {
            ++dunes;
            CHECK(region.temperature_c >= 18.f);
            CHECK(region.humidity < .3f);
        }
        if (region.land != LandType::DEPRESSION) continue;
        CHECK(region.land_height_m < SEA_LEVEL_Y);
        CHECK(!world.previewWater[i]);
        CHECK(hydro.candidateBody(int(i)) != GeneratedHydrology::Sea);
        if (foundDryColumn) continue;

        const int x = int(region.coord.x) * Side + Side / 2;
        const int z = int(region.coord.y) * Side + Side / 2;
        const auto [ground, water] = hydro.sampleColumn(x, z);
        if (ground >= SEA_LEVEL_Y || water.wet()) continue;
        CHECK(!hydro.connectedAt(GeneratedHydrology::Sea, x, z,
                                 WaterSurface::SeaBoundary));
        const auto image = topology.nearestTileImage({x, 0, z}, -atlas, z);
        CHECK(image.unwrapped != image.canonical);
        CHECK(
            !hydro.waterAt(image.unwrapped.x, image.unwrapped.z, ground).wet());
        bool resolved = false;
        CHECK(!hydro.previewWaterAt(x, z, ground, true, &resolved).wet());
        CHECK(resolved);

        World legacy = world;
        legacy.generatorVersion = WorldMeta::SphereLandmarksVersion;
        const auto legacyWater = GeneratedHydrology::build(legacy, {}, false);
        CHECK(legacyWater != nullptr);
        EQUAL(legacyWater->waterAt(x, z, ground).body, GeneratedHydrology::Sea,
              "legacy sphere sea rule");
        foundDryColumn = true;
    }
    CHECK(dunes > 0);
    CHECK(foundDryColumn);
}

TEST(sphere_generation_is_deterministic) {
    const World first = generateSphere(777, 4);
    const World second = generateSphere(777, 4);
    EQUAL(first.regions.size(), second.regions.size(), "region count");
    for (size_t i = 0; i < first.regions.size(); ++i) {
        const auto& a = first.regions[i];
        const auto& b = second.regions[i];
        EQUAL(a.height, b.height, "height");
        EQUAL(a.temperature_c, b.temperature_c, "temperature");
        EQUAL(a.humidity, b.humidity, "humidity");
        EQUAL(a.land_height_m, b.land_height_m, "land height");
        CHECK(a.features == b.features);
        CHECK(a.land == b.land);
        CHECK(a.biome == b.biome);
        CHECK(a.vegetation == b.vegetation);
        CHECK(a.water_distance == b.water_distance);
    }
    EQUAL(first.rivers.size(), second.rivers.size(), "river count");
    for (size_t i = 0; i < first.rivers.size(); ++i) {
        EQUAL(first.rivers[i].path.size(), second.rivers[i].path.size(),
              "river path size");
        CHECK(first.rivers[i].frames == second.rivers[i].frames);
        for (size_t k = 0; k < first.rivers[i].path.size(); ++k) {
            EQUAL(first.rivers[i].path[k].first.x,
                  second.rivers[i].path[k].first.x, "river x");
            EQUAL(first.rivers[i].path[k].first.y,
                  second.rivers[i].path[k].first.y, "river z");
        }
    }
}

TEST(sphere_landmark_baseline) {
    // Recorded before the sphere landmark work as 17923104849896595937
    // (docs/handoff/sphere-world-landmarks.md, step 0). Step 1 left this
    // small atlas unchanged because its seed selected no relief site. Step 2
    // rebases it: the small-world fallback now takes the best unused crater
    // roll, so an 8-region atlas carries one even when no natural roll passed.
    // Existing sphere saves keep their stored region arrays and remain
    // loadable.
    // Generator 71 records the ocean receiver in each coarse path; generator
    // 90 adds the sphere Ice Grave polar caps.
    const World world = generateSphere(20261212, 8);
    EQUAL(sphereRegionFingerprint(world), 7410927430574889543ull,
          "recorded sphere region fingerprint including the crater fallback");
    CHECK(std::any_of(world.regions.begin(), world.regions.end(),
                      [](const Region& region) {
                          return region.hasFeature(FeatureMask::CRATER);
                      }));
}

TEST(sphere_landmark_relief_baseline) {
    // First sphere world that actually selects the broad relief slice. Step 3
    // rebased this fixture for volcano selection, step 4 left it unchanged
    // (this atlas has no cliff cell that passes the water/river veto), and
    // step 5 rebased it again because the same atlas now selects bounded
    // ravines before the cliff pass. Step 6 runs the clustered dry provinces
    // first, so the same seed now also suppresses a relief site inside a
    // badlands cell; the previous value was 2330839022307863298.
    // Generator 71 records the ocean receiver in each coarse path.
    const World world = generateSphere(20261212, 64);
    // Generator 89 selects bounded glacier owners on land and at sea;
    // generator 90 sizes the sphere polar caps for parity with the bands.
    // Generator 93 enforces the global landform exclusion rule, so later
    // families yield to any intersecting earlier footprint.
    EQUAL(sphereRegionFingerprint(world), 1365632032613002237ull,
          "recorded sphere landmark region fingerprint");
}

TEST(sphere_landmark_cliff_baseline) {
    // Small atlas with one canonical cliff cell after relief, volcanoes and
    // the dry/river vetoes. Step 5 rebased this fingerprint because the ravine
    // pass now runs before cliffs; step 6 rebases it again because the
    // clustered dry provinces run before the relief selection. The previous
    // value was 7033634635781964195.
    // Generator 76 excludes river channels from sharp landmark footprints.
    const World world = generateSphere(27, 64);
    // Generator 89 selects bounded glacier owners on land and at sea;
    // generator 90 sizes the sphere polar caps for parity with the bands.
    EQUAL(sphereRegionFingerprint(world), 13288829316814670676ull,
          "recorded sphere cliff fingerprint");
    CHECK(std::any_of(world.regions.begin(), world.regions.end(),
                      [](const Region& region) {
                          return region.hasFeature(FeatureMask::CLIFF);
                      }));
}

TEST(sphere_landmark_relief_selection_matches_shared_rules) {
    // The sphere pass must select exactly what the shared Torus/sphere relief
    // selector would choose, including its deterministic overlap rejection.
    const uint32_t seed = 20261212;
    const World world = generateSphere(seed, 64);
    int candidates = 0;
    int selected = 0;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const auto& region = world.regions[size_t(z) * world.width + x];
            const auto site = landforms::reliefSiteAt(world, x, z);
            if (site.candidate) {
                ++candidates;
                CHECK(!landforms::riverInLandmarkSquare(world, x, z));
            }
            const bool keep =
                site.candidate && !landforms::reliefOverlapsSelected(
                                      world, x, z, site.footprint, false);
            const uint32_t expected =
                keep ? uint32_t(site.kind == landforms::LandmarkKind::Crater
                                    ? FeatureMask::CRATER
                                    : FeatureMask::PLATEAU)
                     : 0u;
            EQUAL(reliefFlags(region), expected, "sphere relief flag");
            if (keep) ++selected;
        }
    CHECK(candidates > 0);
    CHECK(selected > 0);
}

TEST(sphere_landmark_relief_surface_is_seam_consistent) {
    const uint32_t seed = 20261212;
    constexpr int Regions = 4;
    const double n = double(Regions) * WorldWrap::RegionSize;
    const double midpoint = n * .5;

    // West edge and side midpoint: a plateau anchored at region (0,1) reaches
    // both atlas edges around its centre.
    {
        const World world =
            syntheticSphereRelief(seed, Regions, FeatureMask::PLATEAU, 0, 1);
        const auto footprint = landforms::landmarkFootprint(
            landforms::LandmarkKind::Plateau, 0, 1, seed,
            WorldMeta::GeneratorVersion,
            test::selectorProbe(WorldShape::SphereOctahedral));
        const auto halo = TerrainNeighborhood::baseCapture(world, {0, 1}, true);
        const TerrainSampler sampler(halo);
        CHECK(sampler.landmarkAt(footprint.centerX, footprint.centerZ).present);
        // The relief profile actually reaches the column: the shaped surface
        // differs from the bare base height at the owner centre.
        CHECK(std::abs(sampler.surface(footprint.centerX, footprint.centerZ) -
                       sampler.baseHeight(footprint.centerX,
                                          footprint.centerZ)) > .5);
        // Both atlas images of a boundary point are the same physical point.
        for (const double t : {footprint.centerZ, footprint.centerZ + 8.0,
                               footprint.centerZ - 8.0}) {
            CHECK(
                nearly(sampler.surface(0, t), sampler.surface(0, n - t), 1e-9));
            CHECK(
                nearly(sampler.surface(n, t), sampler.surface(n, n - t), 1e-9));
        }
        // The side midpoint is the hardest canonical alias: the same edge
        // point appears at z = midpoint +/- delta. The relief profile must be
        // continuous there.
        for (const double delta : {1.0, 5.0, 12.0}) {
            const double a = sampler.surface(0, midpoint + delta);
            const double b = sampler.surface(0, midpoint - delta);
            EQUAL(nearly(a, b, 1e-9), true,
                  "side midpoint images agree at delta " +
                      std::to_string(delta) + ": " + std::to_string(a) +
                      " vs " + std::to_string(b));
        }
    }

    // South corner: choose a seed whose plateau footprint reaches the corner,
    // then compare all four corner aliases and their rotated images.
    uint32_t cornerSeed = 0;
    landforms::LandmarkFootprint cornerFootprint;
    for (uint32_t candidate = 1; candidate < 100000; ++candidate) {
        const auto footprint = landforms::landmarkFootprint(
            landforms::LandmarkKind::Plateau, 0, 0, candidate,
            WorldMeta::GeneratorVersion,
            test::selectorProbe(WorldShape::SphereOctahedral));
        if (footprint.radius >
            std::hypot(footprint.centerX, footprint.centerZ) + 2.0) {
            cornerSeed = candidate;
            cornerFootprint = footprint;
            break;
        }
    }
    CHECK(cornerSeed != 0);
    const World world =
        syntheticSphereRelief(cornerSeed, Regions, FeatureMask::PLATEAU, 0, 0);
    const auto halo = TerrainNeighborhood::baseCapture(world, {0, 0}, true);
    const TerrainSampler sampler(halo);
    CHECK(sampler.landmarkAt(cornerFootprint.centerX, cornerFootprint.centerZ)
              .present);
    // All four atlas corners are the South Pole alias of one landmark point.
    const double corner = sampler.surface(0, 0);
    CHECK(nearly(sampler.surface(n, 0), corner, 1e-9));
    CHECK(nearly(sampler.surface(0, n), corner, 1e-9));
    CHECK(nearly(sampler.surface(n, n), corner, 1e-9));
}

TEST(sphere_landmark_crater_surface_is_seam_consistent) {
    constexpr int Regions = 4;
    const double n = double(Regions) * WorldWrap::RegionSize;
    uint32_t seed = 0;
    landforms::LandmarkFootprint footprint;
    for (uint32_t candidate = 1; candidate < 100000; ++candidate) {
        const auto site = landforms::landmarkFootprint(
            landforms::LandmarkKind::Crater, 0, 1, candidate,
            WorldMeta::GeneratorVersion,
            test::selectorProbe(WorldShape::SphereOctahedral));
        if (site.radius > site.centerX + 8.0) {
            seed = candidate;
            footprint = site;
            break;
        }
    }
    CHECK(seed != 0);
    const World world =
        syntheticSphereRelief(seed, Regions, FeatureMask::CRATER, 0, 1);
    const auto halo = TerrainNeighborhood::baseCapture(world, {0, 1}, true);
    const TerrainSampler sampler(halo);
    CHECK(sampler.landmarkAt(footprint.centerX, footprint.centerZ).present);
    for (const double t : {footprint.centerZ, footprint.centerZ + 8.0,
                           footprint.centerZ - 8.0}) {
        CHECK(nearly(sampler.surface(0, t), sampler.surface(0, n - t), 1e-9));
        CHECK(nearly(sampler.surface(n, t), sampler.surface(n, n - t), 1e-9));
    }
    for (const double t : {footprint.centerX, footprint.centerX + 8.0,
                           footprint.centerX - 8.0}) {
        CHECK(nearly(sampler.surface(t, 0), sampler.surface(n - t, 0), 1e-9));
        CHECK(nearly(sampler.surface(t, n), sampler.surface(n - t, n), 1e-9));
    }
}

TEST(sphere_landmark_relief_ceiling_covers_canonical_neighbours) {
    const uint32_t seed = 20261212;
    constexpr int Regions = 4;
    const World world =
        syntheticSphereRelief(seed, Regions, FeatureMask::PLATEAU, 0, 1);
    const int baseY = SEA_LEVEL_Y + 80;
    // The owner region and every canonical region whose square the footprint
    // reaches must report the relief rim, so chunk/LOD bounds do not clip it.
    int covered = 0;
    for (int z = 0; z < Regions; ++z)
        for (int x = 0; x < Regions; ++x)
            if (landforms::regionCeiling(world, x, z, true) >= baseY + 8)
                ++covered;
    CHECK(landforms::regionCeiling(world, 0, 1, true) >= baseY + 8);
    CHECK(covered >= 2);
    CHECK(landforms::regionCeiling(world, 2, 3, true) < baseY + 8);
}

TEST(sphere_landmark_small_world_crater_fallback) {
    const uint32_t seed = 20261212;
    constexpr int Regions = 4;
    World world = syntheticSphereRelief(seed, Regions, FeatureMask::None, 0, 0);
    CHECK(std::none_of(world.regions.begin(), world.regions.end(),
                       [](const Region& region) {
                           return region.hasFeature(FeatureMask::CRATER);
                       }));
    CHECK(landforms::selectMissingCrater(world));
    int craters = 0;
    int chosenX = -1, chosenZ = -1;
    for (int z = 0; z < Regions; ++z)
        for (int x = 0; x < Regions; ++x) {
            if (!world.regions[size_t(z) * Regions + x].hasFeature(
                    FeatureMask::CRATER))
                continue;
            ++craters;
            chosenX = x;
            chosenZ = z;
        }
    EQUAL(craters, 1, "small-world fallback selects exactly one crater");
    CHECK(chosenX >= 0 && chosenZ >= 0);
    // The shared pass rolls from the derived feature seed carried by the
    // world, not the master seed passed to WorldGenSettings::fromSeed.
    const uint32_t featureSeed = uint32_t(world.genSettings.feature_seed);
    const double chosen = landforms::reliefCraterRoll(
        chosenX, chosenZ, featureSeed,
        test::selectorProbe(WorldShape::SphereOctahedral));
    for (int z = 0; z < Regions; ++z)
        for (int x = 0; x < Regions; ++x) {
            if (x == chosenX && z == chosenZ) continue;
            const Region& region = world.regions[size_t(z) * Regions + x];
            if (region.land != LandType::PLAINS &&
                region.land != LandType::HILLS)
                continue;
            if (region.hasFeature(FeatureMask::CRATER | FeatureMask::PLATEAU))
                continue;
            if (landforms::riverInLandmarkSquare(world, x, z)) continue;
            CHECK(chosen <=
                  landforms::reliefCraterRoll(
                      x, z, featureSeed,
                      test::selectorProbe(WorldShape::SphereOctahedral)) +
                      1e-15);
        }
    // A world that already has a crater is left alone.
    CHECK(!landforms::selectMissingCrater(world));
}

TEST(sphere_landmark_relief_seam_queries_agree) {
    constexpr int Regions = 4;
    const double n = double(Regions) * WorldWrap::RegionSize;
    // Find an owner whose footprint reaches through the west edge so the
    // comparison exercises the landmark owner, not a bare base surface.
    uint32_t seed = 0;
    landforms::LandmarkFootprint footprint;
    for (uint32_t candidate = 1; candidate < 100000; ++candidate) {
        // Landmark owners roll from WorldGenSettings::feature_seed, derived
        // from the master seed, so the search must use the same value the
        // synthetic world will carry.
        const uint32_t featureSeed =
            uint32_t(WorldGenSettings::fromSeed(candidate).feature_seed);
        const auto site = landforms::landmarkFootprint(
            landforms::LandmarkKind::Plateau, 0, 1, featureSeed,
            WorldMeta::GeneratorVersion,
            test::selectorProbe(WorldShape::SphereOctahedral));
        if (site.radius > site.centerX + 8.0) {
            seed = candidate;
            footprint = site;
            break;
        }
    }
    CHECK(seed != 0);
    const World world =
        syntheticSphereRelief(seed, Regions, FeatureMask::PLATEAU, 0, 1);
    const auto halo = TerrainNeighborhood::baseCapture(world, {0, 1}, true);
    landforms::LandmarkField field;
    field.build(halo);
    TerrainSampler sampler(halo);
    const double z = footprint.centerZ;
    CHECK(field.at(0, z).present);
    const auto a = field.at(0, z);
    const auto b = field.at(0, n - z);
    EQUAL(a.present, b.present, "seam landmark presence");
    EQUAL(a.owner, b.owner, "seam landmark owner");
    EQUAL(int(a.kind), int(b.kind), "seam landmark kind");
    CHECK(nearly(a.distance, b.distance, 1e-9));
    CHECK(nearly(a.weight, b.weight, 1e-9));
    EQUAL(field.ceilingAt(0, z), field.ceilingAt(0, n - z),
          "seam landmark ceiling");
    CHECK(nearly(sampler.surface(0, z), sampler.surface(0, n - z), 1e-9));
    // A region query is stable through an even-period image of the same
    // canonical region; that is the identity copy, not the reflected
    // neighbour stored on the other side of the atlas.
    EQUAL(field.regionCeiling(0, 1), field.regionCeiling(2 * Regions, 1),
          "LandmarkField region ceiling image");
    EQUAL(landforms::regionCeiling(world, 0, 1, true),
          landforms::regionCeiling(world, 2 * Regions, 1, true),
          "global region ceiling image");
    CHECK(field.regionCeiling(0, 1) >= field.at(0, z).baseY + 8);
    // The water-exclusion probe resolves the same signed chart image.
    EQUAL(landforms::dryAt(world, 0, int64_t(z)),
          landforms::dryAt(world, 0, int64_t(n - z)), "seam dry probe");
}

TEST(sphere_landmark_relief_overlap_rejects_seam_pair) {
    constexpr int Regions = 4;
    const auto topology =
        SurfaceTopology::forSphere(Regions * WorldWrap::RegionSize);
    // Regions (0,1) and (0,2) meet across the west edge on a four-region
    // atlas. Find a seed whose two crater footprints overlap there.
    uint32_t seed = 0;
    uint32_t featureSeed = 0;
    landforms::LandmarkFootprint west, east;
    for (uint32_t candidate = 1; candidate < 100000; ++candidate) {
        const uint32_t derived =
            uint32_t(WorldGenSettings::fromSeed(candidate).feature_seed);
        const auto a = landforms::landmarkFootprint(
            landforms::LandmarkKind::Crater, 0, 1, derived,
            WorldMeta::GeneratorVersion,
            test::selectorProbe(WorldShape::SphereOctahedral));
        const auto b = landforms::landmarkFootprint(
            landforms::LandmarkKind::Crater, 0, 2, derived,
            WorldMeta::GeneratorVersion,
            test::selectorProbe(WorldShape::SphereOctahedral));
        const double gap = landforms::seam::ownerDistance(
            topology, a.centerX, a.centerZ, b.centerX, b.centerZ);
        if (gap < a.radius + b.radius) {
            seed = candidate;
            featureSeed = derived;
            west = a;
            east = b;
            break;
        }
    }
    CHECK(seed != 0);
    World world = syntheticSphereRelief(seed, Regions, FeatureMask::None, 0, 0);
    EQUAL(uint32_t(world.genSettings.feature_seed), featureSeed,
          "overlap fixture feature seed");
    world.regions[size_t(1) * Regions + 0].features = FeatureMask::CRATER;
    world.regions[size_t(2) * Regions + 0].features = FeatureMask::CRATER;
    // The pair meets across the west edge, so the selected-site check must
    // reject at least one of them instead of letting both shape one ridge.
    CHECK(landforms::reliefOverlapsSelected(world, 0, 2, east, true));
    // Reflected images must not invent an overlap for a distant region.
    int checkedFar = 0;
    for (int z = 0; z < Regions; ++z)
        for (int x = 0; x < Regions; ++x) {
            if ((x == 0 && (z == 1 || z == 2))) continue;
            const auto self = landforms::landmarkFootprint(
                landforms::LandmarkKind::Crater, x, z, featureSeed,
                WorldMeta::GeneratorVersion,
                test::selectorProbe(WorldShape::SphereOctahedral));
            bool physicalOverlap = false;
            for (const auto& other : {west, east}) {
                const double gap = landforms::seam::ownerDistance(
                    topology, self.centerX, self.centerZ, other.centerX,
                    other.centerZ);
                physicalOverlap |= gap < self.radius + other.radius;
            }
            if (physicalOverlap) continue;
            CHECK(!landforms::reliefOverlapsSelected(world, x, z, self, true));
            ++checkedFar;
        }
    CHECK(checkedFar > 0);
}

TEST(sphere_landmark_relief_avoids_rivers_and_marine_regions) {
    const World world = generateSphere(20261212, 64);
    int relief = 0;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const Region& region = world.regions[size_t(z) * world.width + x];
            if (!reliefFlags(region)) continue;
            ++relief;
            CHECK(region.river.flow == RiverFlowDirection::NO);
            CHECK(region.land != LandType::DEEP_WATER);
            CHECK(region.land != LandType::WATER);
            CHECK(region.land != LandType::SHORE);
            CHECK(!region.hasFeature(FeatureMask::VOLCANO));
            CHECK(!landforms::riverInLandmarkSquare(world, x, z));
        }
    CHECK(relief > 0);
}

TEST(sphere_landmark_relief_lod_matches_detailed_columns) {
    const World world = generateSphere(20261212, 64);
    test::Assets assets;
    SurfaceSampler lod(world, assets);
    int checked = 0;
    for (int z = 0; z < world.height && checked < 4; ++z)
        for (int x = 0; x < world.width && checked < 4; ++x) {
            const Region& region = world.regions[size_t(z) * world.width + x];
            if (!reliefFlags(region)) continue;
            const auto kind = region.hasFeature(FeatureMask::CRATER)
                                  ? landforms::LandmarkKind::Crater
                                  : landforms::LandmarkKind::Plateau;
            const auto footprint = landforms::landmarkFootprint(
                kind, x, z, uint32_t(world.genSettings.feature_seed),
                world.generatorVersion,
                test::selectorProbe(WorldShape::SphereOctahedral));
            const int sampleX = int(std::floor(footprint.centerX));
            const int sampleZ = int(std::floor(footprint.centerZ));
            if (sampleX < 0 || sampleZ < 0 || sampleX >= lod.width() ||
                sampleZ >= lod.depth())
                continue;
            const int chunkX = sampleX / Chunk::SIZE_X;
            const int chunkZ = sampleZ / Chunk::SIZE_Z;
            const Vec2u center{unsigned(sampleX / WorldWrap::RegionSize),
                               unsigned(sampleZ / WorldWrap::RegionSize)};
            const auto halo =
                TerrainNeighborhood::capture(world, center, assets);
            const TerrainSampler detailed(halo);
            const auto columns = detailed.columns(chunkX, chunkZ);
            const int localX = sampleX % Chunk::SIZE_X;
            const int localZ = sampleZ % Chunk::SIZE_Z;
            const int detailedY =
                columns.columns[size_t(localZ) * Chunk::SIZE_X + localX]
                    .surface_y;
            EQUAL(detailedY, lod.height(sampleX, sampleZ),
                  "detailed and LOD relief column disagree");
            ++checked;
        }
    CHECK(checked > 0);
}

TEST(sphere_landmark_relief_preview_keeps_canonical_flags) {
    const World world = generateSphere(20261212, 64);
    const PreviewStage stage =
        preview_stage::capture(world, PreviewStageKind::Final, 0, 0);
    EQUAL(stage.cells.size(), world.regions.size(), "preview cell count");
    for (size_t i = 0; i < world.regions.size(); ++i) {
        EQUAL(uint32_t(stage.cells[i].features) &
                  uint32_t(reliefFlags(world.regions[i])),
              reliefFlags(world.regions[i]), "preview relief flag");
        EQUAL(stage.cells[i].height, world.regions[i].height,
              "preview region height");
    }
}

TEST(sphere_landmark_old_versions_have_no_relief_flags) {
    CHECK(WorldMeta::SphereLandmarksVersion >
          WorldMeta::SphereHydrologyVersion);
    // A pre-landmark sphere save has stored regions but no feature flags. The
    // sampler and hydrology owner must both see an empty landmark field.
    {
        World world =
            syntheticSphereRelief(20261212, 4, FeatureMask::None, 0, 0);
        world.generatorVersion = WorldMeta::SphereHydrologyVersion;
        const auto halo = TerrainNeighborhood::baseCapture(world, {0, 0}, true);
        const TerrainSampler sampler(halo);
        CHECK(!sampler.landmarkAt(64, 64).present);
    }
    // The baseline sphere pass already sets PERMAFROST, and hydration can add
    // OASIS to a dune lake. They are not enabled sphere landmark families yet,
    // so neither may shape the continuous surface (and an old save that
    // somehow stored the bits keeps its base terrain).
    for (const int version : {WorldMeta::SphereHydrologyVersion,
                              WorldMeta::SphereLandmarksVersion}) {
        World world =
            syntheticSphereRelief(20261212, 4, FeatureMask::None, 0, 0);
        world.generatorVersion = version;
        world.regions[size_t(1) * 4 + 1].features =
            FeatureMask::PERMAFROST | FeatureMask::OASIS;
        const auto halo = TerrainNeighborhood::baseCapture(world, {1, 1}, true);
        const TerrainSampler sampler(halo);
        CHECK(!sampler.landmarkAt(192, 192).present);
        CHECK(nearly(sampler.surface(192, 192), halo.field.surfaceYAt(192, 192),
                     1e-9));
    }
}

TEST(sphere_landmark_volcano_surface_is_seam_consistent) {
    constexpr int Regions = 4;
    const double n = double(Regions) * WorldWrap::RegionSize;
    const World world = syntheticSphereVolcano(20261212, Regions, 0, 1);
    const uint32_t featureSeed = uint32_t(world.genSettings.feature_seed);
    const int baseY = world.regions[size_t(1) * Regions].land_height_m;
    landforms::VolcanoOwner owner;
    CHECK(landforms::volcanoOwnerForCell(
        0, 1, baseY, featureSeed, owner,
        test::selectorProbe(WorldShape::SphereOctahedral)));
    // Region (0,1) sits near the west edge, so its cone footprint reaches
    // through the seam while its summit stays inside the canonical region.
    CHECK(owner.outerRadius > owner.centerX + 8.0);

    const auto halo = TerrainNeighborhood::baseCapture(world, {0, 1}, true);
    const TerrainSampler sampler(halo);
    landforms::VolcanoField field;
    field.build(halo);
    CHECK(field.any());
    CHECK(sampler.volcanoAt(int64_t(owner.centerX), int64_t(owner.centerZ))
              .present);
    const SurfaceTopology topology = world.topology();

    const auto checkPoint = [&](double x, double z, bool requiredMultiple) {
        const auto images = topology.pointImages(x, z, -n, -n, 2 * n, 2 * n);
        if (requiredMultiple) CHECK(images.size() >= 2);
        if (images.size() < 2) return;
        const auto& first = images.front();
        const auto reference = field.at(first.x, first.z);
        const int referenceCeiling = field.ceilingAt(first.x, first.z);
        const bool referenceDry = field.dryAt(first.x, first.z);
        const double referenceSurface = sampler.surface(first.x, first.z);
        for (size_t i = 1; i < images.size(); ++i) {
            const auto& image = images[i];
            const auto sample = field.at(image.x, image.z);
            EQUAL(sample.present, reference.present, "seam volcano presence");
            EQUAL(sample.owner, reference.owner, "seam volcano owner");
            EQUAL(sample.crater, reference.crater, "seam volcano crater");
            EQUAL(sample.vent, reference.vent, "seam volcano vent");
            EQUAL(sample.ventCenter, reference.ventCenter,
                  "seam volcano vent centre");
            EQUAL(sample.floorY, reference.floorY, "seam volcano floor");
            EQUAL(sample.rimY, reference.rimY, "seam volcano rim");
            EQUAL(sample.lavaTopY, reference.lavaTopY, "seam volcano lava");
            EQUAL(field.ceilingAt(image.x, image.z), referenceCeiling,
                  "seam volcano ceiling");
            EQUAL(field.dryAt(image.x, image.z), referenceDry,
                  "seam volcano dry");
            CHECK(nearly(sampler.surface(image.x, image.z), referenceSurface,
                         1e-9));
        }
    };

    // The summit and rim keep the same origin from any image they expose. Use
    // tile centres so the continuous image floor is the canonical tile.
    checkPoint(std::floor(owner.centerX) + .5, std::floor(owner.centerZ) + .5,
               false);
    checkPoint(std::floor(owner.centerX + owner.rimOuter - 1.0) + .5,
               std::floor(owner.centerZ) + .5, false);
    // A footprint that crosses the west edge must agree from both sides.
    checkPoint(.5, std::floor(owner.centerZ) + .5, true);
    checkPoint(n - .5, std::floor(owner.centerZ) + .5, true);

    // South corner: find a cone whose footprint reaches the corner, then
    // compare every corner alias. All four atlas corners are one physical
    // point around the South Pole.
    uint32_t cornerSeed = 0;
    landforms::VolcanoOwner cornerOwner;
    for (uint32_t candidate = 1; candidate < 100000; ++candidate) {
        const uint32_t derived =
            uint32_t(WorldGenSettings::fromSeed(candidate).feature_seed);
        if (!landforms::volcanoOwnerForCell(
                0, 0, SEA_LEVEL_Y + 80, derived, cornerOwner,
                test::selectorProbe(WorldShape::SphereOctahedral)))
            continue;
        if (cornerOwner.outerRadius >
            std::hypot(cornerOwner.centerX, cornerOwner.centerZ) + 2.0) {
            cornerSeed = candidate;
            break;
        }
    }
    CHECK(cornerSeed != 0);
    const World corner = syntheticSphereVolcano(cornerSeed, Regions, 0, 0);
    const auto cornerHalo =
        TerrainNeighborhood::baseCapture(corner, {0, 0}, true);
    const TerrainSampler cornerSampler(cornerHalo);
    const double south = cornerSampler.surface(0, 0);
    CHECK(nearly(cornerSampler.surface(n, 0), south, 1e-9));
    CHECK(nearly(cornerSampler.surface(0, n), south, 1e-9));
    CHECK(nearly(cornerSampler.surface(n, n), south, 1e-9));
}

TEST(sphere_landmark_volcano_selection_is_canonical) {
    const uint32_t seed = 20261212;
    const World world = generateSphere(seed, 64);
    const uint32_t featureSeed = uint32_t(world.genSettings.feature_seed);
    // Compare with all relief owners independently of the generator's
    // local search window.
    std::vector<landforms::LandmarkFootprint> relief;
    for (const auto& r : world.regions) {
        if (!r.hasFeature(FeatureMask::CRATER | FeatureMask::PLATEAU)) continue;
        const auto kind = r.hasFeature(FeatureMask::CRATER)
                              ? landforms::LandmarkKind::Crater
                              : landforms::LandmarkKind::Plateau;
        relief.push_back(landforms::landmarkFootprint(
            kind, r.coord.x, r.coord.y, featureSeed, world.generatorVersion,
            test::selectorProbe(WorldShape::SphereOctahedral)));
    }
    const auto topology = world.topology();
    int selected = 0;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const Region& region =
                world.regions[size_t(z) * world.width + size_t(x)];
            const bool candidate =
                landforms::siteEligible(region) &&
                landforms::volcanoSiteSelected(
                    x, z, featureSeed,
                    test::selectorProbe(WorldShape::SphereOctahedral));
            if (!candidate) {
                CHECK(!region.hasFeature(FeatureMask::VOLCANO));
                continue;
            }
            landforms::VolcanoOwner owner;
            CHECK(landforms::volcanoOwnerForCell(
                x, z, region.land_height_m, featureSeed, owner,
                test::selectorProbe(WorldShape::SphereOctahedral)));
            const bool overlaps = std::any_of(
                relief.begin(), relief.end(), [&](const auto& site) {
                    const double gap = landforms::seam::ownerDistance(
                        topology, site.centerX, site.centerZ, owner.centerX,
                        owner.centerZ);
                    return gap < owner.outerRadius + site.radius;
                });
            if (overlaps) {
                CHECK(!region.hasFeature(FeatureMask::VOLCANO));
                continue;
            }
            // A candidate may still be removed by the global exclusion rule
            // when its cone touches an earlier salt, badlands, relief or
            // volcano footprint. Any surviving flag must be a pure candidate.
            if (!region.hasFeature(FeatureMask::VOLCANO)) continue;
            ++selected;
            CHECK(region.river.flow == RiverFlowDirection::NO);
            CHECK(region.land != LandType::DEEP_WATER);
            CHECK(region.land != LandType::WATER);
            CHECK(region.land != LandType::SHORE);
            CHECK(!region.hasFeature(
                FeatureMask::CRATER | FeatureMask::PLATEAU |
                FeatureMask::DESERT_DUNES | FeatureMask::SALT_FLATS |
                FeatureMask::BADLANDS | FeatureMask::RAVINE |
                FeatureMask::CLIFF));
            EQUAL(int(owner.region.x), x, "canonical volcano owner X");
            EQUAL(int(owner.region.y), z, "canonical volcano owner Y");
        }
    CHECK(selected > 0);
}

TEST(sphere_landmark_volcano_vent_lava_and_dry_summit) {
    test::Assets assets;
    constexpr int Regions = 5;
    World world = syntheticSphereVolcano(20261212, Regions, 2, 2);
    world.hydrology = GeneratedHydrology::build(world);
    CHECK(world.hydrology != nullptr);
    const auto halo = TerrainNeighborhood::capture(world, {2, 2}, assets);
    const TerrainSampler sampler(halo);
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
    EQUAL(ventColumns, 1, "one vent block per sphere volcano");
    CHECK(lavaTop > ventY);

    const int ventX = int(ventCX * Chunk::SIZE_X) + ventLX;
    const int ventZ = int(ventCZ * Chunk::SIZE_Z) + ventLZ;
    CHECK(sampler.volcanoDry(ventX, ventZ));
    CHECK(!sampler.water(ventX, ventZ, ventY).wet());
    CHECK(landforms::dryAt(world, ventX, ventZ));
    // The generated hydrology must not read the vent pool as a water body.
    CHECK(!world.hydrology->waterAt(ventX, ventZ, ventY).wet());
}

TEST(sphere_landmark_volcano_preview_matches_generated_centre) {
    const World world = generateSphere(20261212, 64);
    const uint32_t featureSeed = uint32_t(world.genSettings.feature_seed);
    const PreviewStage stage =
        preview_stage::capture(world, PreviewStageKind::Final, 0, 0);
    std::vector<std::pair<double, double>> ownerCenters;
    int checked = 0;
    for (int z = 0; z < world.height && checked < 2; ++z)
        for (int x = 0; x < world.width && checked < 2; ++x) {
            const Region& region =
                world.regions[size_t(z) * world.width + size_t(x)];
            if (!region.hasFeature(FeatureMask::VOLCANO)) continue;
            const PreviewCell& cell =
                stage.cells[size_t(z) * world.width + size_t(x)];
            EQUAL(uint32_t(cell.features) & uint32_t(FeatureMask::VOLCANO),
                  uint32_t(FeatureMask::VOLCANO), "preview volcano flag");
            landforms::VolcanoOwner owner;
            CHECK(landforms::volcanoOwnerForCell(
                x, z, region.land_height_m, featureSeed, owner,
                test::selectorProbe(WorldShape::SphereOctahedral)));
            // Preview draws the cone at this canonical owner centre.
            CHECK(owner.centerX >= x * WorldWrap::RegionSize &&
                  owner.centerX < (x + 1) * WorldWrap::RegionSize);
            CHECK(owner.centerZ >= z * WorldWrap::RegionSize &&
                  owner.centerZ < (z + 1) * WorldWrap::RegionSize);
            const auto halo = TerrainNeighborhood::baseCapture(
                world, {unsigned(x), unsigned(z)}, true);
            const TerrainSampler sampler(halo);
            const auto summit = sampler.volcanoAt(int64_t(owner.centerX),
                                                  int64_t(owner.centerZ));
            CHECK(summit.present);
            EQUAL(summit.owner, owner.key, "preview and terrain owner key");
            CHECK(summit.crater);
            // The summit owns its water. A generated reach or basin must not
            // put a lake on the crater floor or vent.
            CHECK(!sampler
                       .water(int64_t(owner.centerX), int64_t(owner.centerZ),
                              summit.floorY)
                       .wet());
            CHECK(!world.hydrology
                       ->waterAt(int64_t(owner.centerX), int64_t(owner.centerZ),
                                 summit.floorY)
                       .wet());
            ownerCenters.push_back({owner.centerX, owner.centerZ});
            ++checked;
        }
    CHECK(checked > 0);

    preview_raster::Request request;
    request.regionsX = world.width;
    request.regionsZ = world.height;
    request.sphere = true;
    request.x0 = 0;
    request.z0 = 0;
    request.x1 = world.width;
    request.z1 = world.height;
    request.pixelWidth = request.pixelHeight = 256;
    request.outline = false;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.featureSeed = featureSeed;
    request.presentation = test::volcanoPresentation();
    request.cellAt = [&stage](int x, int z) {
        return stage.cells[size_t(z) * size_t(stage.width) + size_t(x)];
    };
    const auto icons = preview_raster::rasterize(request);
    request.drawSymbols = false;
    const auto bare = preview_raster::rasterize(request);
    CHECK(!icons.empty() && !bare.empty());
    const double pixelsPerRegion =
        double(request.pixelWidth) / double(world.width);
    for (const auto& [worldX, worldZ] : ownerCenters) {
        const int cx =
            int(std::lround(worldX / WorldWrap::RegionSize * pixelsPerRegion));
        const int cy =
            int(std::lround(worldZ / WorldWrap::RegionSize * pixelsPerRegion));
        int changed = 0;
        for (int y = std::max(0, cy - 8);
             y <= std::min(icons.height - 1, cy + 8); ++y)
            for (int x = std::max(0, cx - 8);
                 x <= std::min(icons.width - 1, cx + 8); ++x) {
                const size_t i = (size_t(y) * icons.width + size_t(x)) * 4;
                if (icons.rgba[i] != bare.rgba[i] ||
                    icons.rgba[i + 1] != bare.rgba[i + 1] ||
                    icons.rgba[i + 2] != bare.rgba[i + 2])
                    ++changed;
            }
        CHECK(changed > 5);
    }
}

TEST(sphere_landmark_volcano_lod_matches_detailed_columns) {
    const World world = generateSphere(20261212, 64);
    test::Assets assets;
    SurfaceSampler lod(world, assets);
    int checked = 0;
    for (int z = 0; z < world.height && checked < 4; ++z)
        for (int x = 0; x < world.width && checked < 4; ++x) {
            const Region& region =
                world.regions[size_t(z) * world.width + size_t(x)];
            if (!region.hasFeature(FeatureMask::VOLCANO)) continue;
            landforms::VolcanoOwner owner;
            CHECK(landforms::volcanoOwnerForCell(
                x, z, region.land_height_m,
                uint32_t(world.genSettings.feature_seed), owner,
                test::selectorProbe(WorldShape::SphereOctahedral)));
            const int sampleX = int(std::floor(owner.centerX));
            const int sampleZ = int(std::floor(owner.centerZ));
            if (sampleX < 0 || sampleZ < 0 || sampleX >= lod.width() ||
                sampleZ >= lod.depth())
                continue;
            const int chunkX = sampleX / Chunk::SIZE_X;
            const int chunkZ = sampleZ / Chunk::SIZE_Z;
            const Vec2u center{unsigned(sampleX / WorldWrap::RegionSize),
                               unsigned(sampleZ / WorldWrap::RegionSize)};
            const auto halo =
                TerrainNeighborhood::capture(world, center, assets);
            const TerrainSampler detailed(halo);
            const auto columns = detailed.columns(chunkX, chunkZ);
            const int localX = sampleX % Chunk::SIZE_X;
            const int localZ = sampleZ % Chunk::SIZE_Z;
            const int detailedY =
                columns.columns[size_t(localZ) * Chunk::SIZE_X + localX]
                    .surface_y;
            EQUAL(detailedY, lod.height(sampleX, sampleZ),
                  "detailed and LOD volcano column disagree");
            ++checked;
        }
    CHECK(checked > 0);
}

TEST(sphere_landmark_old_versions_have_no_volcano) {
    World world = syntheticSphereVolcano(20261212, 4, 1, 1);
    world.generatorVersion = WorldMeta::SphereLandmarksVersion - 1;
    const auto halo = TerrainNeighborhood::baseCapture(world, {1, 1}, true);
    const TerrainSampler sampler(halo);
    const double x = 192, z = 192;
    CHECK(!sampler.volcanoAt(int64_t(x), int64_t(z)).present);
    CHECK(!landforms::dryAt(world, int64_t(x), int64_t(z)));
    CHECK(nearly(sampler.surface(x, z), halo.field.surfaceYAt(x, z), 1e-9));
}

TEST(sphere_landmark_cliff_selection_is_canonical) {
    const uint32_t seed = 27;
    const World world = generateSphere(seed, 64);
    const uint32_t featureSeed = uint32_t(world.genSettings.feature_seed);
    const auto centerEligible = [](const Region& region) {
        return region.land != LandType::DEEP_WATER &&
               region.land != LandType::WATER &&
               region.land != LandType::SHORE &&
               region.river.flow == RiverFlowDirection::NO &&
               !region.hasFeature(FeatureMask::SWAMP) &&
               !region.hasFeature(FeatureMask::MARSH) &&
               !region.hasFeature(FeatureMask::OASIS) &&
               !region.hasFeature(FeatureMask::LAKE) &&
               !region.hasFeature(FeatureMask::DELTA);
    };
    const auto memberBlocked = [](const Region& region) {
        return region.land == LandType::DEEP_WATER ||
               region.land == LandType::WATER ||
               region.land == LandType::SHORE ||
               region.land_height_m < SEA_LEVEL_Y ||
               region.river.flow != RiverFlowDirection::NO ||
               region.hasFeature(FeatureMask::SWAMP) ||
               region.hasFeature(FeatureMask::MARSH) ||
               region.hasFeature(FeatureMask::OASIS) ||
               region.hasFeature(FeatureMask::LAKE) ||
               region.hasFeature(FeatureMask::DELTA) ||
               region.hasFeature(FeatureMask::BADLANDS) ||
               region.hasFeature(FeatureMask::SALT_FLATS) ||
               region.hasFeature(FeatureMask::PLATEAU) ||
               region.hasFeature(FeatureMask::CRATER) ||
               region.hasFeature(FeatureMask::VOLCANO) ||
               region.hasFeature(FeatureMask::RAVINE) ||
               region.hasFeature(FeatureMask::ICE_SHEET) ||
               region.hasFeature(FeatureMask::GLACIER);
    };
    const std::vector<uint16_t> lakeCoverage =
        world.hydrology ? world.hydrology->refinedLakeCoverage()
                        : std::vector<uint16_t>{};
    const auto cellWet = [&](const landforms::CliffCell& cell) {
        constexpr int Side = WorldWrap::RegionSize;
        for (int z = cell.startZ; z < cell.endZ; ++z)
            for (int x = cell.startX; x < cell.endX; ++x) {
                const size_t i = size_t(z) * world.width + size_t(x);
                const Region& region = world.regions[i];
                const int tx = int(region.coord.x) * Side;
                const int tz = int(region.coord.y) * Side;
                if (region.land_height_m < SEA_LEVEL_Y ||
                    region.river.flow != RiverFlowDirection::NO ||
                    region.hasFeature(FeatureMask::SWAMP | FeatureMask::MARSH |
                                      FeatureMask::OASIS | FeatureMask::LAKE |
                                      FeatureMask::DELTA))
                    return true;
                if (i < lakeCoverage.size() && lakeCoverage[i] != 0)
                    return true;
                if (world.hydrology &&
                    (world.hydrology->hasChannel(tx, tz, tx + Side,
                                                 tz + Side) ||
                     world.hydrology->regionHasOcean(int(i))))
                    return true;
            }
        return false;
    };
    int selected = 0;
    for (int cz = 0; cz < world.height; cz += TerrainTuning::CliffCellRegions)
        for (int cx = 0; cx < world.width;
             cx += TerrainTuning::CliffCellRegions) {
            const auto cell =
                landforms::cliffCellAt(cx, cz, world.width, world.height);
            if (!cell.valid()) continue;
            const Region& center =
                world.regions[size_t(cell.centerZ) * world.width +
                              size_t(cell.centerX)];
            bool blocked = false;
            for (int z = cell.startZ; z < cell.endZ && !blocked; ++z)
                for (int x = cell.startX; x < cell.endX && !blocked; ++x)
                    blocked = memberBlocked(
                        world.regions[size_t(z) * world.width + size_t(x)]);
            const bool expected =
                centerEligible(center) && !blocked && !cellWet(cell) &&
                landforms::cliffSiteSelected(
                    cell.startX, cell.startZ, featureSeed,
                    test::selectorProbe(WorldShape::SphereOctahedral));
            EQUAL(center.hasFeature(FeatureMask::CLIFF), expected,
                  "sphere cliff cell selection");
            if (!expected) continue;
            ++selected;
            for (int z = cell.startZ; z < cell.endZ; ++z)
                for (int x = cell.startX; x < cell.endX; ++x) {
                    const Region& member =
                        world.regions[size_t(z) * world.width + size_t(x)];
                    // A ridge may span the whole cell, so no member region
                    // may already carry a river, sea or wet landmark.
                    CHECK(member.land_height_m >= SEA_LEVEL_Y);
                    CHECK(member.river.flow == RiverFlowDirection::NO);
                    CHECK(!member.hasFeature(
                        FeatureMask::SWAMP | FeatureMask::MARSH |
                        FeatureMask::OASIS | FeatureMask::LAKE |
                        FeatureMask::DELTA));
                    if (x == cell.centerX && z == cell.centerZ) continue;
                    CHECK(!member.hasFeature(FeatureMask::CLIFF));
                }
        }
    CHECK(selected > 0);

    // The flag is stored only on the canonical cell centre, so every chunk
    // derives the same owner from its own cell.
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const Region& region =
                world.regions[size_t(z) * world.width + size_t(x)];
            if (!region.hasFeature(FeatureMask::CLIFF)) continue;
            const auto cell =
                landforms::cliffCellAt(x, z, world.width, world.height);
            EQUAL(cell.centerX, x, "cliff flag canonical centre x");
            EQUAL(cell.centerZ, z, "cliff flag canonical centre z");
        }

    // The preview raster keeps the canonical flags without duplicating them
    // across a seam.
    const PreviewStage stage =
        preview_stage::capture(world, PreviewStageKind::Final, 0, 0);
    EQUAL(stage.cells.size(), world.regions.size(), "preview cell count");
    for (size_t i = 0; i < world.regions.size(); ++i)
        EQUAL(
            uint32_t(stage.cells[i].features) & uint32_t(FeatureMask::CLIFF),
            uint32_t(world.regions[i].features) & uint32_t(FeatureMask::CLIFF),
            "preview cliff flag");
}

TEST(sphere_landmark_cliff_surface_is_seam_consistent) {
    constexpr int Regions = 4;
    const double n = double(Regions) * WorldWrap::RegionSize;
    uint32_t foundSeed = 0;
    int foundX = -1, foundZ = -1;
    for (uint32_t candidate = 1; candidate < 2000 && foundSeed == 0;
         ++candidate) {
        const World world =
            syntheticSphereRelief(candidate, Regions, FeatureMask::CLIFF, 3, 3);
        const auto halo = TerrainNeighborhood::baseCapture(world, {3, 3}, true);
        const TerrainSampler sampler(halo);
        for (int z = 0; z < int(n) && foundSeed == 0; z += 2)
            for (int x = int(n) - 1; x >= int(n) - 64 && foundSeed == 0; --x) {
                const auto cliff = sampler.cliff(x, z);
                if (!cliff.shaped || !cliff.present) continue;
                foundSeed = candidate;
                foundX = x;
                foundZ = z;
            }
    }
    CHECK(foundSeed != 0);
    CHECK(foundX >= 0 && foundZ >= 0);
    if (foundSeed == 0) return;

    const World world =
        syntheticSphereRelief(foundSeed, Regions, FeatureMask::CLIFF, 3, 3);
    const auto halo = TerrainNeighborhood::baseCapture(world, {3, 3}, true);
    const TerrainSampler sampler(halo);
    const auto reference = sampler.cliff(foundX, foundZ);
    CHECK(reference.shaped);
    CHECK(reference.present);
    const double referenceSurface = sampler.surface(foundX, foundZ);
    const SurfaceTopology topology = world.topology();
    // Tile centres identify the same voxel in every image. The sample point
    // at a tile corner and the owning voxel rotate by different offsets.
    const auto images =
        topology.pointImages(foundX + .5, foundZ + .5, -n, -n, 2 * n, 2 * n);
    CHECK(images.size() >= 2);
    CHECK(
        std::any_of(images.begin(), images.end(), [](const PointImage& image) {
            return image.turn == SurfaceTurn::Rotate180;
        }));
    for (const auto& image : images) {
        const int x = int(std::floor(image.x));
        const int z = int(std::floor(image.z));
        const auto sample = sampler.cliff(x, z);
        EQUAL(sample.shaped, reference.shaped, "seam cliff shaped");
        EQUAL(sample.present, reference.present, "seam cliff roof presence");
        EQUAL(sample.floorY, reference.floorY, "seam cliff floor");
        EQUAL(sample.roofTopY, reference.roofTopY, "seam cliff roof top");
        EQUAL(sample.roofUnderY, reference.roofUnderY,
              "seam cliff roof underside");
        EQUAL(sample.ownerRegionX, reference.ownerRegionX,
              "seam cliff owner region x");
        EQUAL(sample.ownerRegionZ, reference.ownerRegionZ,
              "seam cliff owner region z");
    }
    for (const auto& image :
         topology.pointImages(foundX, foundZ, -n, -n, 2 * n, 2 * n))
        CHECK(
            nearly(sampler.surface(image.x, image.z), referenceSurface, 1e-9));
}

TEST(sphere_landmark_cliff_lod_matches_detailed_columns) {
    constexpr int Regions = 4;
    // The shared test asset set only provides intrusive rock. A synthetic
    // continental atlas keeps both the chunk columns and the distant sampler
    // on the same rock path while still exercising the sphere cliff owner.
    test::Assets assets;
    int checked = 0;
    for (uint32_t candidate = 1; candidate < 2000 && checked == 0;
         ++candidate) {
        World world =
            syntheticSphereRelief(candidate, Regions, FeatureMask::CLIFF, 3, 3);
        const Vec2u centerRegion{3, 3};
        const auto halo =
            TerrainNeighborhood::capture(world, centerRegion, assets);
        const TerrainSampler detailed(halo);
        SurfaceSampler lod(world, assets);
        const auto cell =
            landforms::cliffCellAt(3, 3, world.width, world.height);
        const double cxWorld = (double(cell.startX) + double(cell.endX)) * .5 *
                               TerrainTuning::RegionX;
        const double czWorld = (double(cell.startZ) + double(cell.endZ)) * .5 *
                               TerrainTuning::RegionZ;
        for (int dz = -2; dz <= 2 && checked == 0; ++dz)
            for (int dx = -2; dx <= 2 && checked == 0; ++dx) {
                const int sampleX =
                    int(std::floor(cxWorld + dx * TerrainTuning::RegionX / 2));
                const int sampleZ =
                    int(std::floor(czWorld + dz * TerrainTuning::RegionZ / 2));
                if (sampleX < 0 || sampleZ < 0 || sampleX >= lod.width() ||
                    sampleZ >= lod.depth())
                    continue;
                const auto cliff = detailed.cliff(sampleX, sampleZ);
                if (!cliff.shaped) continue;
                EQUAL(cliff.roofTopY, lod.height(sampleX, sampleZ),
                      "detailed and LOD cliff column disagree");
                const auto columns = detailed.columns(sampleX / Chunk::SIZE_X,
                                                      sampleZ / Chunk::SIZE_Z);
                const int localX = sampleX % Chunk::SIZE_X;
                const int localZ = sampleZ % Chunk::SIZE_Z;
                EQUAL(columns.columns[size_t(localZ) * Chunk::SIZE_X + localX]
                          .surface_y,
                      lod.height(sampleX, sampleZ),
                      "detailed chunk column and LOD cliff disagree");
                ++checked;
            }
    }
    CHECK(checked > 0);
}

TEST(sphere_landmark_cliff_map_round_trip) {
    const World world = generateSphere(27, 64);
    int cellX = -1, cellZ = -1, sampleX = -1, sampleZ = -1;
    for (int z = 0; z < world.height && sampleX < 0; ++z)
        for (int x = 0; x < world.width && sampleX < 0; ++x) {
            if (!world.regions[size_t(z) * world.width + size_t(x)].hasFeature(
                    FeatureMask::CLIFF))
                continue;
            const auto cell =
                landforms::cliffCellAt(x, z, world.width, world.height);
            const Vec2u center{unsigned(cell.centerX), unsigned(cell.centerZ)};
            const auto halo =
                TerrainNeighborhood::baseCapture(world, center, true);
            const TerrainSampler sampler(halo);
            for (int sz = cell.startZ * WorldWrap::RegionSize;
                 sz < cell.endZ * WorldWrap::RegionSize && sampleX < 0; ++sz)
                for (int sx = cell.startX * WorldWrap::RegionSize;
                     sx < cell.endX * WorldWrap::RegionSize; ++sx)
                    if (sampler.cliff(sx, sz).shaped) {
                        cellX = cell.centerX;
                        cellZ = cell.centerZ;
                        sampleX = sx;
                        sampleZ = sz;
                        break;
                    }
        }
    CHECK(sampleX >= 0 && sampleZ >= 0);
    if (sampleX < 0) return;

    const auto bytes = world_map_codec::encode(world);
    World decoded = world_map_codec::decode(bytes);
    decoded.setShape(world.shape);
    decoded.generatorVersion = world.generatorVersion;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        EQUAL(
            uint32_t(decoded.regions[i].features) &
                uint32_t(FeatureMask::CLIFF),
            uint32_t(world.regions[i].features) & uint32_t(FeatureMask::CLIFF),
            "cliff flag round-trip");
    }

    World before = world;
    before.hydrology.reset();
    World after = decoded;
    after.hydrology.reset();
    const Vec2u center{unsigned(cellX), unsigned(cellZ)};
    const auto beforeHalo =
        TerrainNeighborhood::baseCapture(before, center, true);
    const auto afterHalo =
        TerrainNeighborhood::baseCapture(after, center, true);
    const TerrainSampler beforeSampler(beforeHalo);
    const TerrainSampler afterSampler(afterHalo);
    EQUAL(beforeSampler.cliff(sampleX, sampleZ).roofTopY,
          afterSampler.cliff(sampleX, sampleZ).roofTopY,
          "cliff roof round-trip");
    CHECK(nearly(beforeSampler.surface(sampleX, sampleZ),
                 afterSampler.surface(sampleX, sampleZ), 1e-9));
}

TEST(sphere_landmark_old_versions_have_no_cliffs) {
    CHECK(WorldMeta::SphereLandmarksVersion > WorldMeta::CliffLandmarkVersion);
    World world = syntheticSphereRelief(20261212, 4, FeatureMask::CLIFF, 3, 3);
    world.generatorVersion = WorldMeta::SphereLandmarksVersion - 1;
    const auto halo = TerrainNeighborhood::baseCapture(world, {3, 3}, true);
    CHECK(halo.cliffOverhangs());
    CHECK(!halo.cliffLandmarks());
    World control = world;
    control.regions[size_t(3) * 4 + 3].features = FeatureMask::None;
    const auto controlHalo =
        TerrainNeighborhood::baseCapture(control, {3, 3}, true);
    const TerrainSampler sampler(halo);
    const TerrainSampler reference(controlHalo);
    const int n = 4 * WorldWrap::RegionSize;
    for (int z = 0; z < n; z += 16)
        for (int x = 0; x < n; x += 16)
            CHECK(nearly(sampler.surface(x, z), reference.surface(x, z), 1e-9));
}

TEST(sphere_landmark_ravine_baseline) {
    // Bounded ravines join the sphere feature pass before cliffs. Recorded
    // after the step-5 slice; the earlier relief/cliff fixtures were rebased
    // because the same seeds now select strips. Step 6 rebases it again
    // because badlands and salt provinces are selected before relief; the
    // previous value was 14644340753605240538.
    // Generator 71 records the ocean receiver in each coarse path.
    const World world = generateSphere(90, 64);
    // Generator 89 selects bounded glacier owners on land and at sea;
    // generator 90 sizes the sphere polar caps for parity with the bands.
    // Generator 93 enforces the global landform exclusion rule.
    EQUAL(sphereRegionFingerprint(world), 9498067939804526416ull,
          "recorded sphere ravine fingerprint");
    CHECK(std::any_of(world.regions.begin(), world.regions.end(),
                      [](const Region& region) {
                          return region.hasFeature(FeatureMask::RAVINE);
                      }));
}

TEST(sphere_landmark_ravine_selection_is_canonical) {
    const uint32_t seed = 90;
    const World world = generateSphere(seed, 64);
    const uint32_t featureSeed = uint32_t(world.genSettings.feature_seed);
    const int w = world.width, h = world.height;
    std::vector<char> expected(world.regions.size(), 0);
    int selected = 0;
    for (int cz = 0; cz < h; cz += landforms::RavineCellRegions)
        for (int cx = 0; cx < w; cx += landforms::RavineCellRegions) {
            const int cellSizeX =
                std::min(landforms::RavineCellRegions, w - cx);
            const int cellSizeZ =
                std::min(landforms::RavineCellRegions, h - cz);
            if (cellSizeX < 1 || cellSizeZ < 1) continue;
            std::vector<landforms::RavineStrip> plains, lower;
            for (uint16_t selector = 1;
                 selector <= landforms::RavineSelectorMax; ++selector) {
                const auto strip = landforms::ravineStripAtCanonicalCell(
                    cx, cz, featureSeed, cellSizeX, cellSizeZ, selector,
                    test::selectorProbe(WorldShape::SphereOctahedral));
                if (!strip.active ||
                    !landforms::ravineStripEligible(world, strip))
                    continue;
                const Region& end =
                    world.regions[size_t(strip.endRegionZ) * size_t(w) +
                                  size_t(strip.endRegionX)];
                (end.land == LandType::PLAINS ? plains : lower)
                    .push_back(strip);
            }
            const auto& choices = !plains.empty() ? plains : lower;
            if (choices.empty()) continue;
            const double roll = SoilGenerator::unit(
                cx, cz, featureSeed ^ landforms::RavineSelectSalt);
            const size_t chosen = std::min(
                choices.size() - 1, size_t(roll * double(choices.size())));
            const auto& strip = choices[chosen];
            const int x0 = std::min(strip.startRegionX, strip.endRegionX);
            const int x1 = std::max(strip.startRegionX, strip.endRegionX);
            const int z0 = std::min(strip.startRegionZ, strip.endRegionZ);
            const int z1 = std::max(strip.startRegionZ, strip.endRegionZ);
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x)
                    expected[size_t(z) * size_t(w) + size_t(x)] = 1;
            ++selected;
        }
    CHECK(selected > 0);
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const Region& region = world.regions[i];
        const uint32_t flags =
            uint32_t(region.features) & uint32_t(FeatureMask::RAVINE);
        if (flags) CHECK(expected[i] != 0);
        if (!flags) {
            EQUAL(region.ravine, 0, "unflagged region selector");
            continue;
        }
        CHECK(region.ravine >= 1 &&
              region.ravine <= landforms::RavineSelectorMax);
        CHECK(landforms::ravineRegionEligible(region));
        const auto strip = landforms::sphereRavineStripForRegion(
            region.coord.x, region.coord.y, featureSeed, w, h, region.ravine,
            test::selectorProbe(WorldShape::SphereOctahedral));
        CHECK(strip.active);
        EQUAL(strip.selector, region.ravine, "member selector");
        CHECK(strip.containsRegion(region.coord.x, region.coord.y));
        CHECK(landforms::ravineStripEligible(world, strip));
    }

    const PreviewStage stage =
        preview_stage::capture(world, PreviewStageKind::Final, 0, 0);
    EQUAL(stage.cells.size(), world.regions.size(), "preview cell count");
    for (size_t i = 0; i < world.regions.size(); ++i)
        EQUAL(
            uint32_t(stage.cells[i].features) & uint32_t(FeatureMask::RAVINE),
            uint32_t(world.regions[i].features) & uint32_t(FeatureMask::RAVINE),
            "preview ravine flag");
}

TEST(sphere_landmark_ravine_surface_is_seam_consistent) {
    SphereRavineFixture fixture;
    CHECK(findSphereRavineFixture(fixture, 4, true));
    if (fixture.sampleX < 0) return;
    const World& world = fixture.world;
    const auto halo = TerrainNeighborhood::baseCapture(world, {2, 2}, true);
    const TerrainSampler sampler(halo);
    const double reference = sampler.surface(fixture.sampleX, fixture.sampleZ);
    const double base = halo.field.surfaceYAt(fixture.sampleX, fixture.sampleZ);
    CHECK(base - reference > 10.0);

    const SurfaceTopology topology = world.topology();
    const double n = double(world.width) * WorldWrap::RegionSize;
    const auto images = topology.pointImages(fixture.sampleX, fixture.sampleZ,
                                             -n, -n, 2 * n, 2 * n);
    CHECK(images.size() >= 2);
    CHECK(
        std::any_of(images.begin(), images.end(), [](const PointImage& image) {
            return image.turn == SurfaceTurn::Rotate180;
        }));
    for (const auto& image : images) {
        const double surface = sampler.surface(image.x, image.z);
        CHECK(nearly(surface, reference, 1e-9));
        CHECK(halo.field.surfaceYAt(image.x, image.z) - surface > 10.0);
    }
}

TEST(sphere_landmark_ravine_lod_matches_detailed_columns) {
    test::Assets assets;
    SphereRavineFixture fixture;
    CHECK(findSphereRavineFixture(fixture, 4, false));
    if (fixture.sampleX < 0) return;
    const World& world = fixture.world;
    const auto halo = TerrainNeighborhood::capture(
        world,
        {unsigned(fixture.sampleX / WorldWrap::RegionSize),
         unsigned(fixture.sampleZ / WorldWrap::RegionSize)},
        assets);
    const TerrainSampler detailed(halo);
    SurfaceSampler lod(world, assets);
    const double base = halo.field.surfaceYAt(fixture.sampleX, fixture.sampleZ);
    CHECK(base - detailed.surface(fixture.sampleX, fixture.sampleZ) > 10);
    EQUAL(detailed.tileSurface(fixture.sampleX, fixture.sampleZ),
          lod.height(fixture.sampleX, fixture.sampleZ),
          "detailed and LOD ravine column disagree");
    const auto hydrology = GeneratedHydrology::build(world, {}, false);
    CHECK(hydrology);
    const auto [bed, water] =
        hydrology->sampleColumn(fixture.sampleX, fixture.sampleZ);
    EQUAL(bed, detailed.floorSurface(fixture.sampleX, fixture.sampleZ),
          "hydrology sees the carved ravine floor");
    CHECK(!water.reach);
    const auto columns =
        detailed.columns(unsigned(fixture.sampleX / Chunk::SIZE_X),
                         unsigned(fixture.sampleZ / Chunk::SIZE_Z));
    EQUAL(columns
              .columns[size_t(fixture.sampleZ % Chunk::SIZE_Z) * Chunk::SIZE_X +
                       size_t(fixture.sampleX % Chunk::SIZE_X)]
              .surface_y,
          lod.height(fixture.sampleX, fixture.sampleZ),
          "detailed chunk column and LOD ravine disagree");
}

TEST(sphere_landmark_ravine_map_round_trip) {
    SphereRavineFixture fixture;
    CHECK(findSphereRavineFixture(fixture, 4, false));
    if (fixture.sampleX < 0) return;
    const World& world = fixture.world;
    const auto bytes = world_map_codec::encode(world);
    World decoded = world_map_codec::decode(bytes);
    decoded.setShape(world.shape);
    decoded.generatorVersion = world.generatorVersion;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        EQUAL(
            uint32_t(decoded.regions[i].features) &
                uint32_t(FeatureMask::RAVINE),
            uint32_t(world.regions[i].features) & uint32_t(FeatureMask::RAVINE),
            "ravine flag round-trip");
        EQUAL(decoded.regions[i].ravine, world.regions[i].ravine,
              "ravine selector round-trip");
    }

    World before = world;
    before.hydrology.reset();
    World after = decoded;
    after.hydrology.reset();
    const Vec2u center{unsigned(fixture.sampleX / WorldWrap::RegionSize),
                       unsigned(fixture.sampleZ / WorldWrap::RegionSize)};
    const auto beforeHalo =
        TerrainNeighborhood::baseCapture(before, center, true);
    const auto afterHalo =
        TerrainNeighborhood::baseCapture(after, center, true);
    const TerrainSampler beforeSampler(beforeHalo);
    const TerrainSampler afterSampler(afterHalo);
    const double base =
        beforeHalo.field.surfaceYAt(fixture.sampleX, fixture.sampleZ);
    CHECK(base - beforeSampler.surface(fixture.sampleX, fixture.sampleZ) > 10);
    CHECK(nearly(beforeSampler.surface(fixture.sampleX, fixture.sampleZ),
                 afterSampler.surface(fixture.sampleX, fixture.sampleZ), 1e-9));
}

TEST(sphere_landmark_ravine_clipped_edge_cell) {
    // An 8-region atlas has one full cell and one clipped two-region cell at
    // the canonical far edge. Every region must still belong to exactly one
    // cell, and a strip in the clipped cell must reconstruct from each member
    // without inventing a wrapping cell.
    constexpr int Regions = 8;
    uint32_t seed = 0;
    uint16_t selector = 0;
    landforms::RavineStrip strip;
    for (uint32_t candidate = 1; candidate < 20000 && !seed; ++candidate) {
        const uint32_t featureSeed =
            uint32_t(WorldGenSettings::fromSeed(candidate).feature_seed);
        for (uint16_t code = 1; code <= landforms::RavineSelectorMax; ++code) {
            const auto candidateStrip = landforms::ravineStripAtCanonicalCell(
                6, 6, featureSeed, 2, 2, code,
                test::selectorProbe(WorldShape::SphereOctahedral));
            if (!candidateStrip.active) continue;
            seed = candidate;
            selector = code;
            strip = candidateStrip;
            break;
        }
    }
    CHECK(seed != 0);
    if (!seed) return;
    World world = syntheticSphereRavine(seed, Regions, 6, 6, selector, &strip);
    CHECK(strip.active);
    CHECK(strip.regionCount == 2);
    const auto halo = TerrainNeighborhood::baseCapture(world, {6, 6}, true);
    landforms::RavineField field;
    field.build(halo);
    CHECK(field.any());
    for (int z = 6; z < 8; ++z)
        for (int x = 6; x < 8; ++x) {
            const auto& region = world.regions[size_t(z) * Regions + size_t(x)];
            const bool member = strip.containsRegion(x, z);
            EQUAL(region.hasFeature(FeatureMask::RAVINE), member,
                  "clipped cell member flag");
            if (!member) continue;
            EQUAL(region.ravine, selector, "clipped cell member selector");
            const auto again = landforms::sphereRavineStripForRegion(
                x, z, uint32_t(world.genSettings.feature_seed), Regions,
                Regions, region.ravine,
                test::selectorProbe(WorldShape::SphereOctahedral));
            CHECK(again.active);
            EQUAL(again.key, strip.key, "clipped cell owner key");
            CHECK(again.containsRegion(x, z));
        }
}

TEST(sphere_landmark_old_versions_have_no_ravines) {
    uint32_t seed = 0;
    uint16_t selector = 0;
    landforms::RavineStrip found;
    CHECK(findSphereRavineStrip(seed, selector, found, 4, false));
    if (!findSphereRavineStrip(seed, selector, found, 4, false)) return;
    World world = syntheticSphereRavine(seed, 4, 0, 0, selector);
    world.generatorVersion = WorldMeta::SphereLandmarksVersion - 1;
    World control = world;
    for (auto& region : control.regions) {
        region.ravine = 0;
        region.removeFeature(FeatureMask::RAVINE);
    }
    const auto halo = TerrainNeighborhood::baseCapture(world, {2, 2}, true);
    const auto controlHalo =
        TerrainNeighborhood::baseCapture(control, {2, 2}, true);
    const TerrainSampler sampler(halo);
    const TerrainSampler reference(controlHalo);
    CHECK(!halo.cliffLandmarks());
    const int n = 4 * WorldWrap::RegionSize;
    for (int z = 0; z < n; z += 16)
        for (int x = 0; x < n; x += 16)
            CHECK(nearly(sampler.surface(x, z), reference.surface(x, z), 1e-9));
}

TEST(sphere_generation_climate_uses_spherical_latitude) {
    const World world = generateSphere(2026, 8);
    // Find the coldest and warmest generated regions by latitude. Altitude and
    // noise perturb the mean, but the latitude term dominates at the poles.
    int polar = 0, equatorial = 0;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const int i = z * world.width + x;
            if (nearLatitude(world, x, z) >
                nearLatitude(world, polar % world.width, polar / world.width))
                polar = i;
            if (nearLatitude(world, x, z) <
                nearLatitude(world, equatorial % world.width,
                             equatorial / world.width))
                equatorial = i;
        }
    CHECK(world.regions[polar].temperature_c <
          world.regions[equatorial].temperature_c);

    // Seasonal amplitude is a function of spherical latitude, vanishing at
    // the equator and maximal at both poles.
    EQUAL(world_climate::seasonalAmplitudeSphere(0), 0.f,
          "equatorial seasonal amplitude");
    EQUAL(world_climate::seasonalOffsetSphere(0, 0), 0.f,
          "equatorial seasonal offset");
    CHECK(nearly(world_climate::seasonalAmplitudeSphere(1),
                 world_climate::PoleSeasonalAmplitudeC, 1e-6));
    CHECK(nearly(world_climate::seasonalAmplitudeSphere(-1),
                 world_climate::PoleSeasonalAmplitudeC, 1e-6));
    // Northern midwinter at day 0: +Y north is cold, south is warm.
    CHECK(world_climate::seasonalOffsetSphere(1, 0) < 0);
    CHECK(world_climate::seasonalOffsetSphere(-1, 0) > 0);
    CHECK(world_climate::seasonalOffsetSphere(1, 180) > 0);

    // The dated sample uses the same latitude at both poles instead of an
    // atlas row.
    const auto north = sphere_octahedral::directionFromAtlas(
        world.width * WorldWrap::RegionSize / 2,
        world.height * WorldWrap::RegionSize / 2,
        world.width * WorldWrap::RegionSize);
    CHECK(north.y > .99);
    const auto sample =
        world_climate::at(world, world.width * WorldWrap::RegionSize / 2,
                          world.height * WorldWrap::RegionSize / 2, 100.0);
    CHECK(std::isfinite(sample.temperatureC));
}

TEST(sphere_natural_ramps_reach_chunks_and_lod_across_seams) {
    const auto world = generateSphere(31337, 8);
    test::Assets assets;
    SurfaceSampler lod(world, assets);
    const int n = world.topology().tilesX();
    const std::vector<RegionLayer> layers = {
        {RegionLayerType::Rock, 1, WORLD_HEIGHT_Y, 0, 0, 1}};
    bool found = false;
    for (int z = 0; z < n && !found; z += Chunk::SIZE_Z) {
        const int rz = z / WorldWrap::RegionSize;
        const auto halo =
            TerrainNeighborhood::capture(world, {0, unsigned(rz)}, assets);
        const TerrainSampler sampler(halo);
        const auto columns = sampler.columns(0, z / Chunk::SIZE_Z);
        for (int lz = 0; lz < Chunk::SIZE_Z; ++lz) {
            const auto& column = columns.columns[lz * Chunk::SIZE_X];
            if (column.water.wet() || !column.groundShape.code()) continue;
            const int y = column.surface_y;
            const int imageZ = n - 1 - (z + lz);
            const auto seamHalo = TerrainNeighborhood::capture(
                world, {0, unsigned(imageZ / WorldWrap::RegionSize)}, assets);
            const TerrainSampler acrossSeam(seamHalo);
            // (-1, imageZ) is the rotated image of the canonical edge tile.
            EQUAL(acrossSeam.tileSurface(-1, imageZ), y, "signed image height");
            EQUAL(acrossSeam.surfaceShape(-1, imageZ).code(),
                  column.groundShape.rotated(2).code(), "signed image ramp");
            EQUAL(lod.groundShape(0, z + lz).code(), column.groundShape.code(),
                  "LOD ramp");
            EQUAL(lod.groundShape(-1, imageZ).code(),
                  column.groundShape.rotated(2).code(), "signed LOD ramp");

            Chunk chunk;
            LocationGenerator{}.generateChunk(
                chunk,
                {0, unsigned(y / Chunk::SIZE_Y), unsigned(z / Chunk::SIZE_Z)},
                {}, world.regions[size_t(rz) * world.width], layers, {},
                &columns);
            const auto cell = chunk.cellAt(0, y % Chunk::SIZE_Y, lz);
            CHECK(cell.tile.isSolid());
            EQUAL(cell.shape.code(), column.groundShape.code(), "chunk ramp");

            auto legacy = halo;
            legacy.generatorVersion = WorldMeta::SphereNaturalShapeVersion - 1;
            CHECK(!TerrainSampler(legacy).surfaceShape(0, z + lz).code());
            found = true;
            break;
        }
    }
    CHECK(found);
}

TEST(sphere_terrain_sampling_is_seam_consistent) {
    const World world = generateSphere(31337, 2);
    test::Assets assets;
    const auto neighborhood =
        TerrainNeighborhood::capture(world, {0, 0}, assets);
    CHECK(neighborhood.isSphere());
    const TerrainSampler sampler(neighborhood);
    const double n = double(world.width * WorldWrap::RegionSize);

    // The closed atlas edges fold onto themselves: (0,z) and (0,N-z), and
    // (x,0) and (N-x,0), are the same spherical point. Both sides of every
    // outer edge must therefore produce the same surface.
    const std::vector<double> samples{1.5, 16.5, n * .25, n * .5, n - 16.5};
    for (const double t : samples) {
        CHECK(nearly(sampler.surface(0, t), sampler.surface(0, n - t), 1e-9));
        CHECK(nearly(sampler.surface(n, t), sampler.surface(n, n - t), 1e-9));
        CHECK(nearly(sampler.surface(t, 0), sampler.surface(n - t, 0), 1e-9));
        CHECK(nearly(sampler.surface(t, n), sampler.surface(n - t, n), 1e-9));
    }
    // All four corners are the South Pole.
    const double corner = sampler.surface(0, 0);
    CHECK(nearly(sampler.surface(n, 0), corner, 1e-9));
    CHECK(nearly(sampler.surface(0, n), corner, 1e-9));
    CHECK(nearly(sampler.surface(n, n), corner, 1e-9));

    // The inner equator and octant boundaries are C0 in the atlas: points
    // immediately either side of the fold share the same sphere direction.
    const double centre = n * .5;
    for (const double t : {n * .2, n * .35, n * .65, n * .8}) {
        const auto a =
            sphere_octahedral::directionFromAtlas(centre - 1e-4, t, int(n));
        const auto b =
            sphere_octahedral::directionFromAtlas(centre + 1e-4, t, int(n));
        const double dot = a.x * b.x + a.y * b.y + a.z * b.z;
        CHECK(dot > 1.0 - 1e-6);
        // The surface is continuous, so two distinct directions this close
        // differ only by their slope times the step. The old integer base
        // rounded both sides to the same whole metre, hiding the difference.
        CHECK(nearly(sampler.surface(centre - 1e-4, t),
                     sampler.surface(centre + 1e-4, t), .01));
    }
}

TEST(sphere_surface_field_delegates_and_is_continuous) {
    const World world = generateSphere(99, 2);
    const SurfaceField field = SurfaceField::fromWorld(world);
    CHECK(field.isSphere());
    const double n = double(world.width * WorldWrap::RegionSize);

    // Continuous fields agree from both sides of every outer edge.
    for (const double t : {0.0, 7.0, n * .5, n - 7.0}) {
        CHECK(nearly(field.value(0, t, 64, 5), field.value(0, n - t, 64, 5),
                     1e-12));
        CHECK(nearly(field.value(n, t, 64, 5), field.value(n, n - t, 64, 5),
                     1e-12));
        CHECK(nearly(field.value(t, 0, 64, 5), field.value(n - t, 0, 64, 5),
                     1e-12));
        CHECK(nearly(field.value(t, n, 64, 5), field.value(n - t, n, 64, 5),
                     1e-12));
    }
    // Direction-derived fields are identical at all South Pole aliases.
    const double pole = field.elevationAt(0, 0);
    CHECK(nearly(field.elevationAt(n, 0), pole, 1e-12));
    CHECK(nearly(field.elevationAt(0, n), pole, 1e-12));
    CHECK(nearly(field.elevationAt(n, n), pole, 1e-12));

    // The inner equator |u|+|v|=1 is a projection fold. Points immediately
    // either side map to nearly the same direction, so a sphere field is C0
    // there even though its atlas derivative may jump.
    const double diamondX = n * .75, diamondZ = n * .75;
    for (const double eps : {1e-4, 1e-3}) {
        const auto inside = sphere_octahedral::directionFromAtlas(
            diamondX - eps, diamondZ - eps, int(n));
        const auto outside = sphere_octahedral::directionFromAtlas(
            diamondX + eps, diamondZ + eps, int(n));
        const double dot =
            inside.x * outside.x + inside.y * outside.y + inside.z * outside.z;
        CHECK(dot > 1.0 - 1e-6);
        CHECK(nearly(field.elevationAt(diamondX - eps, diamondZ - eps),
                     field.elevationAt(diamondX + eps, diamondZ + eps), 1e-4));
    }

    // Per-cell values hash the canonical cell, so signed copies agree.
    for (int i = 0; i < 8; ++i) {
        const int64_t x = 3 + i * 17, z = 11 + i * 23;
        const double value = field.unit(x, z, 123);
        CHECK(nearly(field.unit(x + 2 * int64_t(n), z, 123), value, 1e-12));
        CHECK(nearly(field.unit(x, z + 2 * int64_t(n), 123), value, 1e-12));
    }
}

TEST(sphere_daylight_helper_matches_sun_dot) {
    SkyState noon{};
    noon.sun = {0.f, 1.f, 0.f, 1.f};
    CHECK(nearly(daylightFactor(noon, 0, 1, 0), 1.f, 1e-6));
    CHECK(nearly(daylightFactor(noon, 0, -1, 0), 0.f, 1e-6));
    // A perpendicular direction sits in the twilight band, not at zero.
    const float horizon = daylightFactor(noon, 1, 0, 0);
    CHECK(horizon > 0.f && horizon < 1.f);

    SkyState night{};
    night.sun = {0.f, -1.f, 0.f, 1.f};
    CHECK(nearly(daylightFactor(night, 0, 1, 0), 0.f, 1e-6));

    // A low sun gives partial daylight between the horizon and civil twilight.
    SkyState low{};
    low.sun = {1.f, 0.f, 0.f, 1.f};
    const float lowSun = daylightFactor(low, 0, 1, 0);
    CHECK(lowSun > 0.f && lowSun < 1.f);
}

TEST(sphere_river_rechecks_stay_local_on_large_atlas) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(5565953055363094502ULL);
    settings.width = settings.height = 512;
    settings.setShape(WorldShape::SphereOctahedral);
    const auto world =
        WorldGenerator{}.generate(settings, &assets, [] { return false; });
    CHECK(world.hydrology);
    const auto& hydro = *world.hydrology;
    const auto& reaches = hydro.riverReaches();
    CHECK(!reaches.empty());
    CHECK(!hydro.deltaFans().empty());
    // This seed rejects several channels and adds distant delta fans.
    // At least one full pass worth of work should be avoided overall.
    const auto stats = hydro.footprintStats();
    CHECK(stats.riverChecks > reaches.size());
    CHECK(stats.reusedRiverChecks >= reaches.size());
    for (const auto& fan : hydro.deltaFans()) {
        CHECK(std::any_of(reaches.begin(), reaches.end(), [&](const auto& r) {
            return r.id == fan.reach &&
                   r.end == GeneratedHydrology::RiverEnd::Sea;
        }));
    }
}

TEST(sphere_parallel_river_grades_match_serial_generation) {
    const World world = generateSphere(4242, 32);
    CHECK(world.hydrology);
    CHECK(world.hydrology->riverReaches().size() > 1);
    const auto serial = GeneratedHydrology::build(
        world, {}, true, true, true, true, true, true, true, nullptr, {}, 1);
    CHECK(serial);
    CHECK(serial->encodeRiverProfiles(world.generatorVersion) ==
          world.hydrology->encodeRiverProfiles(world.generatorVersion));
}

TEST(sphere_hydrology_carves_reaches_and_publishes_preview_paths) {
    const World world = generateSphere(4242, 32);
    CHECK(world.hydrology != nullptr);
    const auto segments = world.hydrology->previewRiverSegments();
    CHECK(!segments.empty());
    const int side = world.width * WorldWrap::RegionSize;
    bool foundChannel = false;
    bool foundWater = false;
    for (const auto& segment : segments) {
        // Published preview geometry must stay inside the canonical atlas.
        CHECK(segment.fromX >= 0 && segment.fromX < side);
        CHECK(segment.fromZ >= 0 && segment.fromZ < side);
        CHECK(segment.toX >= 0 && segment.toX < side);
        CHECK(segment.toZ >= 0 && segment.toZ < side);
        CHECK(segment.radius0 > 0 && segment.radius1 > 0);
        const int x = (segment.fromX + segment.toX) / 2;
        const int z = (segment.fromZ + segment.toZ) / 2;
        const auto channel = world.hydrology->riverAt(x, z);
        if (!channel) continue;
        foundChannel = true;
        const auto [groundY, water] = world.hydrology->sampleColumn(x, z);
        CHECK(groundY >= 0 && groundY < WORLD_HEIGHT_Y);
        if (water.wet() && water.surfaceY > groundY) foundWater = true;
    }
    CHECK(foundChannel);
    CHECK(foundWater);
}

TEST(sphere_chunk_terrain_carves_generated_rivers) {
    const World world = generateSphere(4242, 32);
    CHECK(world.hydrology != nullptr);
    test::Assets assets;
    bool carved = false;
    for (const auto& segment : world.hydrology->previewRiverSegments()) {
        const int x = (segment.fromX + segment.toX) / 2;
        const int z = (segment.fromZ + segment.toZ) / 2;
        const Vec2u region{unsigned(x / WorldWrap::RegionSize),
                           unsigned(z / WorldWrap::RegionSize)};
        const auto halo = TerrainNeighborhood::capture(world, region, assets);
        TerrainSampler sampler(halo);
        const int ground = sampler.tileSurface(x, z);
        const WaterSurface water = sampler.water(x, z, ground);
        if (!water.wet() || water.surfaceY <= ground) continue;
        if (water.reach || water.body > GeneratedHydrology::Sea) {
            carved = true;
            break;
        }
    }
    CHECK(carved);
}

TEST(sphere_preview_river_symbols_stay_in_the_canonical_atlas) {
    const World world = generateSphere(4242, 32);
    CHECK(world.hydrology != nullptr);
    preview_symbols::StitchStats stats;
    const preview_symbols::RiverSegmentSource source =
        [hydro = world.hydrology.get()](
            const preview_symbols::RiverSegmentSink& sink) {
            hydro->forEachPreviewRiverSegment([&](const auto& span) {
                sink({span.fromX, span.fromZ, span.toX, span.toZ, span.radius0,
                      span.radius1, span.reach});
            });
        };
    const auto paths = preview_symbols::stitchRiverPathsFrom(
        source, previewMapWrap(true, world.wrap()), &stats,
        [] { return false; });
    CHECK(!paths.empty());
    const int side = world.width * WorldWrap::RegionSize;
    for (const auto& path : paths)
        for (const auto& point : path.points) {
            CHECK(point.x >= 0 && point.x <= side);
            CHECK(point.z >= 0 && point.z <= side);
        }
}

TEST(sphere_river_frames_round_trip_through_the_map_codec) {
    World world = generateSphere(4242, 32);
    CHECK(!world.rivers.empty());
    for (const auto& river : world.rivers)
        EQUAL(river.frames.size(), river.path.size(), "frame per point");

    const auto encoded = world_map_codec::encode(world);
    World decoded = world_map_codec::decode(encoded);
    EQUAL(decoded.rivers.size(), world.rivers.size(), "river count");
    for (size_t i = 0; i < decoded.rivers.size(); ++i) {
        CHECK(decoded.rivers[i].frames == world.rivers[i].frames);
        EQUAL(decoded.rivers[i].path.size(), world.rivers[i].path.size(),
              "path size");
        for (size_t k = 0; k < decoded.rivers[i].path.size(); ++k) {
            EQUAL(decoded.rivers[i].path[k].first.x,
                  world.rivers[i].path[k].first.x, "river point x");
            EQUAL(decoded.rivers[i].path[k].first.y,
                  world.rivers[i].path[k].first.y, "river point z");
        }
    }

    // A legacy torus-style payload has no frames and stays on RIVR version 1.
    World legacy;
    legacy.genSettings = WorldGenSettings::fromSeed(1);
    legacy.width = 2;
    legacy.height = 2;
    legacy.regions.resize(4);
    for (int i = 0; i < 4; ++i)
        legacy.regions[size_t(i)].coord = {unsigned(i % 2), unsigned(i / 2)};
    legacy.rivers.resize(1);
    legacy.rivers[0].path = {{Vec2{0, 0}, 1.f}, {Vec2{1, 1}, 1.f}};
    const auto legacyBytes = world_map_codec::encode(legacy);
    World legacyDecoded = world_map_codec::decode(legacyBytes);
    EQUAL(legacyDecoded.rivers.size(), size_t(1), "legacy river count");
    CHECK(legacyDecoded.rivers[0].frames.empty());
}

TEST(sphere_saved_map_round_trips_with_sphere_hydrology) {
    World world = generateSphere(4242, 32);
    const auto root = std::filesystem::path(TEST_SCRATCH_DIR) / "sphere_map";
    std::filesystem::remove_all(root);
    const SaveSlot slot = save_catalog::create(world, {0, 0}, root);
    CHECK(slot.meta.shape == WorldShape::SphereOctahedral);
    EQUAL(slot.meta.generatorVersion, WorldMeta::GeneratorVersion,
          "generator version");
    // Exercise the sphere river-profile cache as well as the map rebuild.
    save_catalog::writeRiverProfiles(slot, *world.hydrology);
    const auto loaded = save_catalog::readWorldMap(slot);
    CHECK(loaded->isSphere());
    CHECK(loaded->hydrology != nullptr);
    // The rebuilt graph is deterministic and keeps the carved reaches.
    EQUAL(loaded->hydrology->riverReaches().size(),
          world.hydrology->riverReaches().size(), "reach count");
    EQUAL(loaded->hydrology->previewRiverSegments().size(),
          world.hydrology->previewRiverSegments().size(), "span count");
    EQUAL(loaded->rivers.size(), world.rivers.size(), "river count");
    for (size_t i = 0; i < loaded->rivers.size(); ++i)
        CHECK(loaded->rivers[i].frames == world.rivers[i].frames);
    for (size_t i = 0; i < world.regions.size(); ++i) {
        CHECK(loaded->regions[i].land == world.regions[i].land);
        EQUAL(loaded->hydrology->candidateBody(int(i)),
              world.hydrology->candidateBody(int(i)), "saved water body");
        EQUAL(reliefFlags(loaded->regions[i]), reliefFlags(world.regions[i]),
              "saved relief flag");
        EQUAL(loaded->regions[i].landform_level_m,
              world.regions[i].landform_level_m, "saved landform level");
    }
    std::filesystem::remove_all(root);
}

TEST(sphere_landmark_relief_map_round_trip) {
    const World world = generateSphere(20261212, 64);
    int relief = 0;
    int sampleX = -1, sampleZ = -1;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        if (!reliefFlags(world.regions[i])) continue;
        ++relief;
        if (sampleX >= 0) continue;
        const int rx = int(i % size_t(world.width));
        const int rz = int(i / size_t(world.width));
        const auto kind = world.regions[i].hasFeature(FeatureMask::CRATER)
                              ? landforms::LandmarkKind::Crater
                              : landforms::LandmarkKind::Plateau;
        const auto footprint = landforms::landmarkFootprint(
            kind, rx, rz, uint32_t(world.genSettings.feature_seed),
            world.generatorVersion,
            test::selectorProbe(WorldShape::SphereOctahedral));
        sampleX = int(std::floor(footprint.centerX));
        sampleZ = int(std::floor(footprint.centerZ));
    }
    CHECK(relief > 0);
    CHECK(sampleX >= 0 && sampleZ >= 0);

    const auto bytes = world_map_codec::encode(world);
    World decoded = world_map_codec::decode(bytes);
    // The generation snapshot restores topology before terrain queries.
    CHECK(decoded.shape == world.shape);
    CHECK(decoded.generatorVersion == world.generatorVersion);
    EQUAL(decoded.regions.size(), world.regions.size(), "region count");
    for (size_t i = 0; i < world.regions.size(); ++i) {
        EQUAL(reliefFlags(decoded.regions[i]), reliefFlags(world.regions[i]),
              "relief flag round-trip");
        EQUAL(decoded.regions[i].landform_level_m,
              world.regions[i].landform_level_m, "landform level round-trip");
        EQUAL(decoded.regions[i].land_height_m, world.regions[i].land_height_m,
              "land height round-trip");
    }
    // Compare the shaped surface without a hydrology graph on either side, so
    // the check isolates the relief terrain the region map owns.
    World before = world;
    before.hydrology.reset();
    World after = decoded;
    after.hydrology.reset();
    const Vec2u center{unsigned(sampleX / WorldWrap::RegionSize),
                       unsigned(sampleZ / WorldWrap::RegionSize)};
    const auto beforeHalo =
        TerrainNeighborhood::baseCapture(before, center, true);
    const auto afterHalo =
        TerrainNeighborhood::baseCapture(after, center, true);
    const TerrainSampler beforeSampler(beforeHalo);
    const TerrainSampler afterSampler(afterHalo);
    CHECK(nearly(beforeSampler.surface(sampleX, sampleZ),
                 afterSampler.surface(sampleX, sampleZ), 1e-9));
}

TEST(sphere_ice_grave_polar_candidates) {
    CHECK(ice_grave::sphereCoreRegions(128) > 3);
    CHECK(ice_grave::sphereCoreRegions(128) < 39);
    EQUAL(ice_grave::sphereCoreRegions(512), 39, "512 atlas requests 39x39");
    EQUAL(ice_grave::sphereCoreRegions(1024), 78,
          "cap width scales with world size");
    CHECK(ice_grave::sphereCoreRegions(2048) >
          ice_grave::sphereCoreRegions(1024));

    // At 512 the poles sit on region-grid vertices, so the 39x39 request
    // becomes a symmetric 40x40 block: around the atlas centre and as 20x20
    // in each of the four South corners (also a 40x40 physical block).
    constexpr int side = 512;
    int north = 0, south = 0;
    for (int z = 0; z < side; ++z)
        for (int x = 0; x < side; ++x) {
            if (!ice_grave::candidateSphereRegion(x, z, side)) continue;
            const int dx = std::abs(x - side / 2);
            const int dz = std::abs(z - side / 2);
            if (dx <= 20 && dz <= 20)
                ++north;
            else
                ++south;
        }
    EQUAL(north, 1600, "north pole core");
    EQUAL(south, 1600, "four south corner cores");
    for (int z = 236; z <= 275; ++z)
        for (int x = 236; x <= 275; ++x)
            CHECK(ice_grave::candidateSphereRegion(x, z, side));
    CHECK(!ice_grave::candidateSphereRegion(235, 236, side));
    for (const auto [x, z] :
         {std::pair{0, 0}, std::pair{19, 19}, std::pair{side - 1, 0},
          std::pair{side - 1, side - 1}}) {
        CHECK(ice_grave::candidateSphereRegion(x, z, side));
        CHECK(
            ice_grave::candidateSphereRegion(side - 1 - x, side - 1 - z, side));
    }
    CHECK(!ice_grave::candidateSphereRegion(20, 20, side));
    CHECK(!ice_grave::candidateSphereRegion(side / 2, 0, side));
    CHECK(!ice_grave::candidateSphereRegion(side / 4, side / 4, side));
}

TEST(sphere_ice_grave_regions_weights_and_climate) {
    const World cold = generateSphere(20261212, 16);
    int flagged = 0;
    for (int z = 0; z < cold.height; ++z)
        for (int x = 0; x < cold.width; ++x) {
            const auto& region = cold.regions[size_t(z) * cold.width + x];
            if (!region.hasFeature(FeatureMask::ICE_GRAVE)) continue;
            ++flagged;
            CHECK(ice_grave::candidateSphereRegion(x, z, cold.width));
            CHECK(ice_grave::eligible(region.temperature_c));
            CHECK(region.vegetation == VegetationType::NONE);
        }
    CHECK(flagged > 0);

    auto warmSettings = WorldGenSettings::fromSeed(20261212);
    warmSettings.width = warmSettings.height = 16;
    warmSettings.min_temp_c = 10;
    warmSettings.max_temp_c = 30;
    warmSettings.setShape(WorldShape::SphereOctahedral);
    const World warm =
        WorldGenerator{}.generate(warmSettings, nullptr, [] { return false; });
    for (const auto& region : warm.regions)
        CHECK(!region.hasFeature(FeatureMask::ICE_GRAVE));
    const int n = cold.width * WorldWrap::RegionSize;
    const double mid = double(n) * .5;
    EQUAL(ice_grave::weightAt(warm, mid, mid), 0.f, "warm poles ordinary");
    EQUAL(ice_grave::weightAt(cold, mid, mid), 1.f, "north pole core");
    // All four south-pole corner aliases are the same frozen point.
    EQUAL(ice_grave::weightAt(cold, 0, 0), 1.f, "south corner 00");
    EQUAL(ice_grave::weightAt(cold, n, 0), 1.f, "south corner N0");
    EQUAL(ice_grave::weightAt(cold, 0, n), 1.f, "south corner 0N");
    EQUAL(ice_grave::weightAt(cold, n, n), 1.f, "south corner NN");
    // Every signed image of a point near a fold sees the same weight.
    const SurfaceTopology topology = cold.topology();
    for (const auto [x, z] :
         {std::pair{48.5, 32.5}, std::pair{double(n / 2) - 24.5, 72.5}}) {
        const float expected = ice_grave::weightAt(cold, x, z);
        const auto images =
            topology.pointImages(x, z, -2.0 * n, -2.0 * n, 2.0 * n, 2.0 * n);
        CHECK(!images.empty());
        for (const auto& image : images)
            CHECK(nearly(ice_grave::weightAt(cold, image.x, image.z), expected,
                         1e-4));
    }
    // The captured terrain halo computes the same margin from its signed
    // neighbor images: core, taper and corner samples all agree with World.
    const auto compareHalo = [&](int x, int z) {
        const auto center = Vec2u{unsigned(x / WorldWrap::RegionSize),
                                  unsigned(z / WorldWrap::RegionSize)};
        const auto halo = TerrainNeighborhood::baseCapture(cold, center, true);
        CHECK(nearly(halo.iceGraveWeight(x, z), ice_grave::weightAt(cold, x, z),
                     1e-5));
    };
    compareHalo(int(mid) + 8, int(mid) + 8);
    compareHalo(48, 32);
    compareHalo(2 * WorldWrap::RegionSize + 64, 64);
    // The core cools the sphere climate and weather toward the world minimum.
    const double day = 100.0;
    const auto core = world_climate::at(cold, mid, mid, day);
    const auto ordinary =
        world_climate::at(cold, mid, mid, day, std::nullopt, false);
    CHECK(core.temperatureC < ordinary.temperatureC);
    CHECK(std::abs(core.temperatureC - cold.min_temp_c) < .01f);
    const auto coreWeather = world_weather::at(cold, mid, mid, day);
    CHECK(std::abs(coreWeather.temperatureC - cold.min_temp_c) < .01f);

    const auto centre =
        std::clamp(int(mid / WorldWrap::RegionSize), 0, cold.width - 1);
    const auto halo = TerrainNeighborhood::baseCapture(
        cold, {unsigned(centre), unsigned(centre)}, true);
    const TerrainSampler sampler(halo);
    const auto columns = sampler.columns(unsigned(int(mid) / Chunk::SIZE_X),
                                         unsigned(int(mid) / Chunk::SIZE_Z));
    for (const auto& column : columns.columns)
        EQUAL(int(column.snowDepth), ice_grave::SnowDepth, "core snow stock");
    const snow::polar::Baselines baseline(cold);
    EQUAL(baseline.stock(int(mid), int(mid), 0), double(ice_grave::SnowDepth),
          "snow ledger core stock");
}

TEST(sphere_polar_snow_uses_direction_latitude) {
    World world = generateSphere(2026, 16);
    const snow::polar::Baselines baseline(world);
    constexpr int day = 0;  // northern midwinter
    const int n = world.width * WorldWrap::RegionSize;
    const double north = baseline.depth(n / 2, n / 2, day);
    const double south = baseline.depth(0, 0, day);
    const double equator = baseline.depth(n / 2, 0, day);
    CHECK(north > 0);
    CHECK(south > 0);
    CHECK(north > equator);
    CHECK(south > equator);
    CHECK(equator < .5);
}

TEST(sphere_sparse_ground_cover_reaches_cold_and_dry_land) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    World world = syntheticSphereRelief(42, 64, FeatureMask::None, 0, 0);
    const auto sample = [&](float temperature, float humidity, bool dunes) {
        for (auto& region : world.regions) {
            region.land = LandType::PLAINS;
            region.vegetation = VegetationType::NONE;
            region.temperature_c = temperature;
            region.humidity = humidity;
            region.features =
                dunes ? FeatureMask::DESERT_DUNES : FeatureMask::None;
        }
        size_t covered = 0;
        for (int rz = 3; rz < world.height; rz += 8)
            for (int rx = 3; rx < world.width; rx += 8) {
                const auto halo = TerrainNeighborhood::capture(
                    world, {unsigned(rx), unsigned(rz)}, assets);
                TerrainSampler terrain(halo);
                constexpr int size = WorldWrap::RegionSize;
                for (int lz : {32, 64, 96})
                    for (int lx : {32, 64, 96}) {
                        const int x = rx * size + lx, z = rz * size + lz;
                        const auto ground = terrain.sample(x, z);
                        if (terrain.water(x, z, ground.surface_y).wet())
                            continue;
                        const auto soil = terrain.soil(x, z, ground, {});
                        if (soil.cover) {
                            CHECK(soil.layers[0].topsoil);
                            ++covered;
                        }
                    }
            }
        return covered;
    };
    CHECK(sample(-20.f, .35f, false) > 20);
    CHECK(sample(15.f, .18f, false) > 20);
    EQUAL(sample(25.f, .18f, true), size_t(0), "dunes stay bare");
    world.generatorVersion = WorldMeta::SphereNaturalShapeVersion;
    EQUAL(sample(-20.f, .35f, false), size_t(0), "legacy moss baseline");
}

TEST(sphere_preview_snow_matches_generated_pack) {
    const World world = generateSphere(2026, 16);
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const snow::polar::Baselines baseline(world);
    SurfaceSampler preview(world, assets);
    constexpr int day = 0;
    constexpr int size = WorldWrap::RegionSize;
    int packed = 0, bare = 0;
    for (const auto& region : world.regions) {
        const int x = int(region.coord.x) * size + size / 2;
        const int z = int(region.coord.y) * size + size / 2;
        if (baseline.depth(x, z, day) <= 0.) continue;
        const auto halo =
            TerrainNeighborhood::capture(world, region.coord, assets);
        const auto columns =
            TerrainSampler(halo).columns(x / Chunk::SIZE_X, z / Chunk::SIZE_Z);
        const auto& column =
            columns.columns[(z % Chunk::SIZE_Z) * Chunk::SIZE_X +
                            x % Chunk::SIZE_X];
        if (column.generatedWet || column.lavaTopY >= 0) continue;
        const auto pack = baseline.at(x, z, column, day);
        const float expected =
            pack ? float(double(pack->volume()) / snow::UnitsPerCubicMetre)
                 : 0.f;
        for (auto mode : {SurfaceSampler::PreviewSurface::Geometry,
                          SurfaceSampler::PreviewSurface::Full,
                          SurfaceSampler::PreviewSurface::RiverClip})
            EQUAL(preview.initialSurface(x, z, mode).snowDepth, expected,
                  "preview snow depth follows the starting pack");
        if (pack)
            ++packed;
        else
            ++bare;
    }
    CHECK(packed > 0);
    CHECK(bare > 0);
}

TEST(sphere_landmark_badlands_selection_is_canonical) {
    const World world = generateSphere(36, 64);
    const auto topology = world.topology();
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    const int w = world.width, h = world.height;
    int flagged = 0;
    for (int z = 0; z < h; ++z)
        for (int x = 0; x < w; ++x) {
            const Region& region =
                world.regions[size_t(z) * size_t(w) + size_t(x)];
            if (!region.hasFeature(FeatureMask::BADLANDS)) continue;
            ++flagged;
            const auto cluster = landforms::clusterAtSphere(
                landforms::ClusterFamily::Badlands, x, z, seed, topology,
                test::selectorProbe(WorldShape::SphereOctahedral));
            CHECK(cluster.active);
            CHECK(cluster.fitsSphere(w, h));
            CHECK(cluster.containsCellRegion(x, z));
            CHECK(cluster.coversRegionCenter(x, z));
            CHECK(region.river.flow == RiverFlowDirection::NO);
            CHECK(region.land != LandType::DEEP_WATER);
            CHECK(region.land != LandType::WATER);
            CHECK(region.land != LandType::SHORE);
            CHECK(!region.hasFeature(FeatureMask::VOLCANO));
            CHECK(!region.hasFeature(FeatureMask::RAVINE));
            CHECK(!region.hasFeature(FeatureMask::CLIFF));
        }
    CHECK(flagged > 0);

    const PreviewStage stage =
        preview_stage::capture(world, PreviewStageKind::Final, 0, 0);
    EQUAL(stage.cells.size(), world.regions.size(), "preview cell count");
    for (size_t i = 0; i < world.regions.size(); ++i)
        EQUAL(
            uint32_t(stage.cells[i].features) & uint32_t(FeatureMask::BADLANDS),
            uint32_t(world.regions[i].features) &
                uint32_t(FeatureMask::BADLANDS),
            "preview badlands flag");
}

TEST(sphere_landmark_badlands_surface_is_seam_consistent) {
    const World world = generateSphere(36, 64);
    const auto topology = world.topology();
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    int rx = -1, rz = -1;
    landforms::LandformCluster cluster;
    for (const Region& region : world.regions) {
        if (!region.hasFeature(FeatureMask::BADLANDS)) continue;
        rx = int(region.coord.x);
        rz = int(region.coord.y);
        cluster = landforms::clusterAtSphere(
            landforms::ClusterFamily::Badlands, rx, rz, seed, topology,
            test::selectorProbe(WorldShape::SphereOctahedral));
        break;
    }
    CHECK(rx >= 0 && cluster.active);
    if (rx < 0) return;
    const Vec2u center{unsigned(cluster.referenceRegionX),
                       unsigned(cluster.referenceRegionZ)};
    const auto halo = TerrainNeighborhood::baseCapture(world, center, true);
    const TerrainSampler sampler(halo);
    const double sampleX = cluster.centerX;
    const double sampleZ = cluster.centerZ;
    const double base = halo.field.surfaceYAt(sampleX, sampleZ);
    const double shaped = sampler.surface(sampleX, sampleZ);
    CHECK(shaped > base + 1.0);

    const double n = double(world.width) * WorldWrap::RegionSize;
    const auto images =
        topology.pointImages(sampleX, sampleZ, -n, -n, 2 * n, 2 * n);
    CHECK(images.size() >= 2);
    for (const auto& image : images)
        CHECK(nearly(sampler.surface(image.x, image.z), shaped, 1e-9));
}

TEST(sphere_landmark_salt_selection_and_shared_level) {
    const World world = generateSphere(2, 128);
    const auto topology = world.topology();
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    const int w = world.width, h = world.height;
    std::vector<int> levels(world.regions.size(),
                            std::numeric_limits<int>::min());
    int flagged = 0;
    int interiorX = -1, interiorZ = -1;
    int interiorLevel = 0;
    for (int z = 0; z < h; ++z)
        for (int x = 0; x < w; ++x) {
            const Region& region =
                world.regions[size_t(z) * size_t(w) + size_t(x)];
            if (!region.hasFeature(FeatureMask::SALT_FLATS)) continue;
            ++flagged;
            const auto cluster = landforms::clusterAtSphere(
                landforms::ClusterFamily::SaltFlats, x, z, seed, topology,
                test::selectorProbe(WorldShape::SphereOctahedral));
            CHECK(cluster.active);
            CHECK(cluster.fitsSphere(w, h));
            CHECK(cluster.containsCellRegion(x, z));
            CHECK(cluster.coversRegionCenter(x, z));
            CHECK(region.river.flow == RiverFlowDirection::NO);
            CHECK(region.land != LandType::DEEP_WATER);
            CHECK(region.land != LandType::WATER);
            CHECK(region.land != LandType::SHORE);
            CHECK(region.landform_level_m > 0);
            CHECK(region.land_height_m >= region.landform_level_m);
            const size_t key = size_t(cluster.cellStartZ) * size_t(w) +
                               size_t(cluster.cellStartX);
            if (levels[key] == std::numeric_limits<int>::min())
                levels[key] = region.landform_level_m;
            else
                EQUAL(region.landform_level_m, levels[key],
                      "shared salt pan level");
            if (region.land_height_m == region.landform_level_m) {
                interiorX = x;
                interiorZ = z;
                interiorLevel = region.landform_level_m;
            }
        }
    CHECK(flagged > 0);
    CHECK(interiorX >= 0);
    if (interiorX < 0) return;
    const int tx = int((interiorX + .5) * WorldWrap::RegionSize);
    const int tz = int((interiorZ + .5) * WorldWrap::RegionSize);
    CHECK(world.hydrology);
    CHECK(!world.hydrology->waterAt(tx, tz, interiorLevel).wet());

    const auto cluster = landforms::clusterAtSphere(
        landforms::ClusterFamily::SaltFlats, interiorX, interiorZ, seed,
        topology, test::selectorProbe(WorldShape::SphereOctahedral));
    const int crustX = int(std::floor(cluster.centerX));
    const int crustZ = int(std::floor(cluster.centerZ));
    CHECK(landforms::saltFlatAt(world, crustX, crustZ));
    CHECK(!landforms::saltFlatAt(world, cluster.centerX + cluster.radiusX * 2.0,
                                 cluster.centerZ));
}

TEST(sphere_landmark_salt_pan_surface_is_seam_consistent) {
    uint32_t seed = 0;
    landforms::LandformCluster cluster;
    CHECK(findEdgeSaltCluster(seed, cluster, 16));
    if (!cluster.active) return;
    constexpr int Regions = 16;
    const World world = syntheticSphereSalt(seed, Regions, cluster);
    int level = 0;
    for (const Region& region : world.regions)
        if (region.hasFeature(FeatureMask::SALT_FLATS)) {
            level = region.landform_level_m;
            break;
        }
    CHECK(level > 0);
    const auto topology = world.topology();
    const Vec2u center{unsigned(cluster.referenceRegionX),
                       unsigned(cluster.referenceRegionZ)};
    const auto halo = TerrainNeighborhood::baseCapture(world, center, true);
    const TerrainSampler sampler(halo);
    const double sampleX = cluster.centerX;
    const double sampleZ = cluster.centerZ;
    const double base = halo.field.surfaceYAt(sampleX, sampleZ);
    const double shaped = sampler.surface(sampleX, sampleZ);
    CHECK(base > shaped + 4.0);
    CHECK(nearly(shaped, level, 1.5));

    World depression = world;
    for (auto& region : depression.regions)
        if (region.hasFeature(FeatureMask::SALT_FLATS))
            region.land = LandType::DEPRESSION;
    const auto dryHalo =
        TerrainNeighborhood::baseCapture(depression, center, true);
    CHECK(nearly(TerrainSampler(dryHalo).surface(sampleX, sampleZ), shaped,
                 1e-9));

    const double n = double(world.width) * WorldWrap::RegionSize;
    const auto images =
        topology.pointImages(sampleX, sampleZ, -n, -n, 2 * n, 2 * n);
    CHECK(images.size() >= 2);
    for (const auto& image : images)
        CHECK(nearly(sampler.surface(image.x, image.z), shaped, 1e-9));
}

TEST(sphere_landmark_cluster_lod_matches_detailed_columns) {
    test::Assets assets;
    const World world = generateSphere(2, 128);
    const auto topology = world.topology();
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    int rx = -1, rz = -1;
    landforms::LandformCluster cluster;
    for (const Region& region : world.regions) {
        if (!region.hasFeature(FeatureMask::SALT_FLATS)) continue;
        rx = int(region.coord.x);
        rz = int(region.coord.y);
        cluster = landforms::clusterAtSphere(
            landforms::ClusterFamily::SaltFlats, rx, rz, seed, topology,
            test::selectorProbe(WorldShape::SphereOctahedral));
        break;
    }
    CHECK(rx >= 0 && cluster.active);
    if (rx < 0) return;
    const Vec2u center{unsigned(cluster.referenceRegionX),
                       unsigned(cluster.referenceRegionZ)};
    const auto halo = TerrainNeighborhood::capture(world, center, assets);
    const TerrainSampler detailed(halo);
    SurfaceSampler lod(world, assets);
    const int sampleX = int(std::floor(cluster.centerX));
    const int sampleZ = int(std::floor(cluster.centerZ));
    EQUAL(detailed.tileSurface(sampleX, sampleZ), lod.height(sampleX, sampleZ),
          "detailed and LOD salt pan disagree");
}

TEST(sphere_landmark_cluster_map_round_trip) {
    const World world = generateSphere(2, 128);
    const auto topology = world.topology();
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    int rx = -1, rz = -1;
    landforms::LandformCluster cluster;
    for (const Region& region : world.regions) {
        if (!region.hasFeature(FeatureMask::SALT_FLATS)) continue;
        rx = int(region.coord.x);
        rz = int(region.coord.y);
        cluster = landforms::clusterAtSphere(
            landforms::ClusterFamily::SaltFlats, rx, rz, seed, topology,
            test::selectorProbe(WorldShape::SphereOctahedral));
        break;
    }
    CHECK(rx >= 0 && cluster.active);
    if (rx < 0) return;
    const auto bytes = world_map_codec::encode(world);
    World decoded = world_map_codec::decode(bytes);
    decoded.setShape(world.shape);
    decoded.generatorVersion = world.generatorVersion;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        EQUAL(uint32_t(decoded.regions[i].features) &
                  uint32_t(FeatureMask::SALT_FLATS | FeatureMask::BADLANDS),
              uint32_t(world.regions[i].features) &
                  uint32_t(FeatureMask::SALT_FLATS | FeatureMask::BADLANDS),
              "cluster flag round-trip");
        EQUAL(decoded.regions[i].landform_level_m,
              world.regions[i].landform_level_m, "salt level round-trip");
    }
    World before = world;
    before.hydrology.reset();
    World after = decoded;
    after.hydrology.reset();
    const Vec2u center{unsigned(cluster.referenceRegionX),
                       unsigned(cluster.referenceRegionZ)};
    const auto beforeHalo =
        TerrainNeighborhood::baseCapture(before, center, true);
    const auto afterHalo =
        TerrainNeighborhood::baseCapture(after, center, true);
    const TerrainSampler beforeSampler(beforeHalo);
    const TerrainSampler afterSampler(afterHalo);
    CHECK(nearly(beforeSampler.surface(cluster.centerX, cluster.centerZ),
                 afterSampler.surface(cluster.centerX, cluster.centerZ), 1e-9));
}

TEST(sphere_landmark_old_versions_have_no_clusters) {
    uint32_t seed = 0;
    landforms::LandformCluster cluster;
    CHECK(findEdgeSaltCluster(seed, cluster, 16));
    if (!cluster.active) return;
    constexpr int Regions = 16;
    World world = syntheticSphereSalt(seed, Regions, cluster);
    World control = world;
    for (auto& region : control.regions) {
        region.removeFeature(FeatureMask::SALT_FLATS | FeatureMask::BADLANDS);
        region.landform_level_m = std::numeric_limits<int>::min();
    }
    world.generatorVersion = WorldMeta::SphereLandmarksVersion - 1;
    control.generatorVersion = WorldMeta::SphereLandmarksVersion - 1;
    const Vec2u center{unsigned(cluster.referenceRegionX),
                       unsigned(cluster.referenceRegionZ)};
    const auto halo = TerrainNeighborhood::baseCapture(world, center, true);
    const auto controlHalo =
        TerrainNeighborhood::baseCapture(control, center, true);
    const TerrainSampler sampler(halo);
    const TerrainSampler reference(controlHalo);
    const int n = Regions * WorldWrap::RegionSize;
    for (int z = 0; z < n; z += 16)
        for (int x = 0; x < n; x += 16)
            CHECK(nearly(sampler.surface(x, z), reference.surface(x, z), 1e-9));
}

TEST(sphere_landmark_salt_excludes_ordinary_plants) {
    const World world = generateSphere(2, 128);
    const auto topology = world.topology();
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    int rx = -1, rz = -1;
    landforms::LandformCluster cluster;
    for (const Region& region : world.regions) {
        if (!region.hasFeature(FeatureMask::SALT_FLATS)) continue;
        rx = int(region.coord.x);
        rz = int(region.coord.y);
        cluster = landforms::clusterAtSphere(
            landforms::ClusterFamily::SaltFlats, rx, rz, seed, topology,
            test::selectorProbe(WorldShape::SphereOctahedral));
        break;
    }
    CHECK(rx >= 0 && cluster.active);
    if (rx < 0) return;
    const Vec2u center{unsigned(cluster.referenceRegionX),
                       unsigned(cluster.referenceRegionZ)};
    const auto halo = TerrainNeighborhood::baseCapture(world, center, true);
    const TerrainSampler sampler(halo);
    const int x = int(std::floor(cluster.centerX));
    const int z = int(std::floor(cluster.centerZ));
    const auto sample = sampler.landmarkAt(x, z);
    CHECK(sample.present);
    CHECK(int(sample.kind) == int(landforms::LandmarkKind::SaltFlats));
    CHECK(sample.salt);
    CHECK(landforms::saltFlatAt(world, x, z));
}

TEST(sphere_landmark_wetland_bodies_and_replay) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    constexpr int Side = WorldWrap::RegionSize;
    for (const auto [flag, rx, rz] :
         std::array{std::tuple{FeatureMask::OASIS, 0, 1},
                    std::tuple{FeatureMask::SWAMP, 0, 1},
                    std::tuple{FeatureMask::MARSH, 0, 1}}) {
        World world = syntheticSphereRelief(2026, 8, flag, rx, rz);
        world.hydrology = GeneratedHydrology::build(world, {}, false);
        CHECK(world.hydrology);
        const auto halo = TerrainNeighborhood::baseCapture(
            world, {unsigned(rx), unsigned(rz)});
        const TerrainSampler terrain(halo);
        SurfaceSampler lod(world, assets);
        const auto topology = world.topology();
        const uint32_t body =
            landforms::LandmarkBodyBase + (rz * world.width + rx) * 4;
        int count = 0;
        int sampleX = 0, sampleZ = 0;
        WaterVolume volume = 0;
        for (int z = rz * Side; z < (rz + 1) * Side; ++z)
            for (int x = rx * Side; x < (rx + 1) * Side; ++x) {
                const int floor = terrain.floorSurface(x, z);
                const auto water = terrain.water(x, z, floor);
                if (water.body != body) continue;
                ++count;
                for (int y = floor + 1; y < water.surfaceY; ++y)
                    volume += water.fillAt(y, floor);
                if (count > 1 && x > sampleX) continue;
                sampleX = x;
                sampleZ = z;
                const auto distant = lod.waterAt(x, z);
                EQUAL(distant.body, body, "distant wetland body");
                EQUAL(distant.surfaceY, water.surfaceY, "distant waterline");
                const auto image = topology.nearestTileImage(
                    TilePos{x, 0, z}, -Side, world.height * Side - z - 1);
                EQUAL(
                    terrain.floorSurface(image.unwrapped.x, image.unwrapped.z),
                    floor, "signed image floor");
                EQUAL(world.hydrology
                          ->waterAt(image.unwrapped.x, image.unwrapped.z, floor)
                          .body,
                      body, "signed image body");
                CHECK(world.hydrology->needsLocalGround(image.unwrapped.x,
                                                        image.unwrapped.z));
                CHECK(world.hydrology->connectedAt(body, image.unwrapped.x,
                                                   image.unwrapped.z,
                                                   water.surfaceY));
            }
        CHECK(count > 0);
        CHECK(body >= landforms::LandmarkBodyBase && body < 0x80000000u);
        if (flag == FeatureMask::OASIS) {
            bool bank = false;
            for (int z = rz * Side; z < (rz + 1) * Side && !bank; ++z)
                for (int x = rx * Side; x < (rx + 1) * Side; ++x) {
                    if (!terrain.landmarkAt(x, z).bank) continue;
                    const auto image = topology.nearestTileImage(
                        {x, 0, z}, -Side, world.height * Side - z - 1);
                    CHECK(landforms::oasisBankAt(world, image.unwrapped.x,
                                                 image.unwrapped.z));
                    bank = true;
                    break;
                }
            CHECK(bank);
        }
        EQUAL(world.hydrology->storageCurve(body).capacity(), volume,
              "generated water volume");
        World decoded = world_map_codec::decode(world_map_codec::encode(world));
        decoded.setShape(world.shape);
        decoded.generatorVersion = world.generatorVersion;
        decoded.hydrology = GeneratedHydrology::build(decoded, {}, false);
        CHECK(decoded.hydrology);
        EQUAL(decoded.hydrology->storageCurve(body).capacity(), volume,
              "replayed water volume");
        if (count > 0) {
            const int floor = terrain.floorSurface(sampleX, sampleZ);
            const auto natural = terrain.water(sampleX, sampleZ, floor);
            EQUAL(decoded.hydrology->waterAt(sampleX, sampleZ, floor).body,
                  body, "replayed water body");
            const auto preview =
                preview_raster::atlasTileSample(world, sampleX, sampleZ);
            CHECK(preview.wet);
            EQUAL(preview.groundY, floor, "preview wetland bed");
            EQUAL(preview.waterSurfaceY, natural.surfaceY, "preview waterline");
            CHECK(!world.hydrology->uniformWater(sampleX, sampleZ, sampleX + 1,
                                                 sampleZ + 1, 0, true));

            Reservoirs ledger(world.hydrology);
            ledger.setTopology(topology);
            SurfaceIceInput lid;
            lid.body = body;
            lid.cellY = int16_t(natural.topTile());
            lid.waterline = natural.height();
            lid.thickness = .05f;
            lid.stage = 1;
            EQUAL(ledger.freezeSurface({sampleX, sampleZ}, 12, lid), 12,
                  "freeze credits ice from the generated pool");
            Reservoirs restored(decoded.hydrology);
            restored.setTopology(topology);
            restored.restore(ledger.encode());
            EQUAL(restored.volume(body), volume - 12, "saved liquid volume");
            CHECK(restored.snapshot()->surfaceIceAt(sampleX, sampleZ));
        }
        decoded.generatorVersion = WorldMeta::SphereWetlandVersion - 1;
        decoded.hydrology = GeneratedHydrology::build(decoded, {}, false);
        EQUAL(decoded.hydrology->storageCurve(body).capacity(), 0,
              "legacy sphere has no generated wetland body");
    }
}

TEST(sphere_landmark_wetland_yields_to_seam_reach) {
    constexpr int Side = WorldWrap::RegionSize;
    // This route intersects pools on both sides of the fold at the current
    // swamp pool threshold.
    World world = syntheticSphereRelief(2045, 8, FeatureMask::SWAMP, 0, 1);
    world.generatorVersion = WorldMeta::RiverOutletVersion - 1;
    const auto topology = world.topology();
    const auto opposite = topology.canonicalRegion(-1, 1);
    world
        .regions[size_t(opposite.canonicalZ) * world.width +
                 opposite.canonicalX]
        .addFeature(FeatureMask::SWAMP);
    auto& river = world.rivers.emplace_back();
    for (int x : {1, 0, -1, -2}) {
        const auto region = topology.canonicalRegion(x, 1);
        river.path.emplace_back(Vec2{float(x), 1.125f}, 8.f);
        river.frames.push_back(region.turn == SurfaceTurn::Rotate180 ? 1 : 0);
    }
    world.hydrology = GeneratedHydrology::build(world);
    CHECK(world.hydrology);
    int overlap = 0;
    std::array<int, 2> riverWater{};
    for (int z = Side; z < 2 * Side; ++z)
        for (int x = -Side; x < Side; ++x) {
            const auto channel = world.hydrology->riverAt(x, z);
            if (!channel ||
                channel->distance >
                    channel->radius + GeneratedHydrology::RiverBankWidth)
                continue;
            if (!world.hydrology->needsLocalGround(x, z)) continue;
            ++overlap;
            const auto [ground, water] = world.hydrology->sampleColumn(x, z);
            CHECK(water.body < landforms::LandmarkBodyBase);
            if (water.reach) ++riverWater[x < 0];
        }
    CHECK(overlap > 0);
    CHECK(riverWater[0] > 0);
    CHECK(riverWater[1] > 0);
}

TEST(sphere_landmark_wetland_aquifer_selection) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(2);
    settings.width = settings.height = 128;
    settings.setShape(WorldShape::SphereOctahedral);
    const World world =
        WorldGenerator{}.generate(settings, &assets, [] { return false; });
    CHECK(world.hydrology);
    LayersGenerator layers(settings, &assets);
    const auto topology = world.topology();
    constexpr int Side = WorldWrap::RegionSize;
    std::array<bool, 3> haveWater{};
    int seamRegions = 0;
    const auto wetland =
        FeatureMask::OASIS | FeatureMask::SWAMP | FeatureMask::MARSH;
    for (const auto& region : world.regions) {
        if (!region.hasFeature(wetland) || region.hasFeature(FeatureMask::LAKE))
            continue;
        CHECK(!region.hasFeature(FeatureMask::SALT_FLATS |
                                 FeatureMask::BADLANDS | FeatureMask::VOLCANO));
        const bool oasis = region.hasFeature(FeatureMask::OASIS);
        const bool swamp = region.hasFeature(FeatureMask::SWAMP);
        if (oasis) CHECK(region.hasFeature(FeatureMask::DESERT_DUNES));
        const float minimum = oasis ? .20f : swamp ? .28f : .18f;
        CHECK(
            std::ranges::any_of(layers.get(region, 20), [&](const auto& layer) {
                return layer.aquifer_saturation > minimum;
            }));
        const int index =
            int(region.coord.y) * world.width + int(region.coord.x);
        const int family = oasis ? 0 : swamp ? 1 : 2;
        if (!haveWater[family]) {
            const uint32_t body =
                landforms::LandmarkBodyBase + uint32_t(index) * 4;
            haveWater[family] =
                world.hydrology->storageCurve(body).capacity() > 0;
        }

        const int edge = world.width - 1;
        const double span = world.width * Side;
        const double x = (region.coord.x + .5) * Side;
        const double z = (region.coord.y + .5) * Side;
        const bool edgeX = region.coord.x == 0 || int(region.coord.x) == edge;
        const bool edgeZ = region.coord.y == 0 || int(region.coord.y) == edge;
        if (!oasis && (edgeX || edgeZ)) {
            const auto original = landforms::wetland_cluster::clusterAt(
                x, z, settings.feature_seed, topology);
            const auto image =
                edgeX ? topology.nearestPointImage(
                            x, z, region.coord.x == 0 ? -Side : span + Side,
                            span - z)
                      : topology.nearestPointImage(
                            x, z, span - x,
                            region.coord.y == 0 ? -Side : span + Side);
            const auto reflected = landforms::wetland_cluster::clusterAt(
                image.x, image.z, settings.feature_seed, topology);
            CHECK(original.active && reflected.active);
            CHECK(image.x < 0 || image.x > span || image.z < 0 ||
                  image.z > span);
            EQUAL(reflected.centerX, original.centerX, "province owner X");
            EQUAL(reflected.centerZ, original.centerZ, "province owner Z");
            CHECK(nearly(reflected.strength, original.strength, 1e-9));
            ++seamRegions;
        }
    }
    CHECK(haveWater[0] && haveWater[1] && haveWater[2]);
    CHECK(seamRegions > 0);
}

TEST(sphere_landmark_wetland_breach_survey_crosses_seam) {
    const World world =
        syntheticSphereRelief(2026, 8, FeatureMask::SWAMP, 0, 1);
    const auto topology = world.topology();
    const Vec2i gate{0, 172};
    const auto image = topology.canonicalTile(gate.x - 1, gate.y).canonical;
    const Vec2i valley{image.x, image.z};
    CHECK(valley != gate && valley.y != gate.y);

    Reservoirs::BasinSurvey survey(
        gate, 10, world.wrap().tiles,
        [&](Vec2i column) {
            return column == gate ? 8 : column == valley ? 6 : 12;
        },
        true, false, {}, 32, topology);
    for (int step = 0; step < 32 && !survey.finished(); ++step) survey.step(2);
    CHECK(survey.status() == Reservoirs::BasinSurvey::Status::Complete);
    CHECK(survey.survey().columns.front().tile == valley);
    CHECK(survey.route().front() == TilePos(valley.x, 6, valley.y));
    CHECK(survey.touches(gate.x - 1, gate.y, 0));
}
