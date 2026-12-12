#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

#include "test.hpp"
#include "test_assets.hpp"
#include "world/climate/world_climate.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/save/save_catalog.hpp"
#include "world/save/world_map_codec.hpp"
#include "world/save/world_meta.hpp"
#include "world/sky/day_night.hpp"
#include "world/topology/surface_field.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/weather/polar_snow.hpp"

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
    return world;
}

uint32_t reliefFlags(const Region& region) {
    return uint32_t(region.features) &
           uint32_t(FeatureMask::PLATEAU | FeatureMask::CRATER);
}

float nearLatitude(const World& world, int rx, int rz) {
    const SurfaceTopology topology = world.topology();
    constexpr double Region = WorldWrap::RegionSize;
    const auto direction = sphere_octahedral::directionFromAtlas(
        (rx + .5) * Region, (rz + .5) * Region, topology.tilesX());
    return float(std::abs(direction.y));
}

uint64_t mixHash(uint64_t hash, uint64_t value) {
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
    return hash;
}

// Pre-landmark sphere generation baseline. Landmark parity is expected to
// change new-world output and rebase this fingerprint at that step; old saves
// keep their recorded region data independently.
uint64_t sphereRegionFingerprint(const World& world) {
    uint64_t hash = 14695981039346656037ull;
    for (const Region& region : world.regions) {
        hash = mixHash(hash, uint64_t(region.coord.x));
        hash = mixHash(hash, uint64_t(region.coord.y));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.height));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.temperature));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.temperature_c));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.humidity));
        hash = mixHash(hash, uint64_t(region.land_height_m));
        hash = mixHash(hash, uint64_t(uint32_t(region.water_distance)));
        hash = mixHash(hash, uint64_t(static_cast<uint32_t>(region.features)));
        hash = mixHash(hash, uint64_t(region.land));
        hash = mixHash(hash, uint64_t(region.biome));
        hash = mixHash(hash, uint64_t(region.vegetation));
        hash = mixHash(hash, uint64_t(region.ravine));
        hash = mixHash(hash, uint64_t(region.landform_level_m));
    }
    hash = mixHash(hash, uint64_t(world.rivers.size()));
    for (const RiverPolyline& river : world.rivers) {
        hash = mixHash(hash, uint64_t(river.path.size()));
        hash = mixHash(hash, uint64_t(river.frames.size()));
        if (!river.path.empty()) {
            hash = mixHash(hash,
                           std::bit_cast<uint32_t>(river.path.front().first.x));
            hash = mixHash(hash,
                           std::bit_cast<uint32_t>(river.path.front().first.y));
            hash = mixHash(hash,
                           std::bit_cast<uint32_t>(river.path.back().first.x));
            hash = mixHash(hash,
                           std::bit_cast<uint32_t>(river.path.back().first.y));
        }
    }
    return hash;
}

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
    for (const auto& region : world.regions) {
        CHECK(!region.hasFeature(FeatureMask::ICE_GRAVE));
        CHECK(std::isfinite(region.height));
        CHECK(std::isfinite(region.temperature_c));
        CHECK(std::isfinite(region.humidity));
        CHECK(region.land_height_m >= 0);
        CHECK(region.water_distance != INT_MAX);
        water += region.land_height_m < SEA_LEVEL_Y;
    }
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
    // Recorded before the sphere landmark work (docs/handoff/
    // sphere-world-landmarks.md, step 0). Step 1 is expected to rebase this
    // fingerprint when new worlds start selecting landmark families; existing
    // sphere saves keep their stored region arrays and remain loadable.
    const World world = generateSphere(20261212, 8);
    EQUAL(sphereRegionFingerprint(world), 17923104849896595937ull,
          "recorded pre-landmark sphere region fingerprint");
}

TEST(sphere_landmark_relief_baseline) {
    // First sphere world that actually selects the broad relief slice. The
    // small pre-landmark fixture above stays unchanged because that seed and
    // atlas size happen to select no relief site.
    const World world = generateSphere(20261212, 64);
    EQUAL(sphereRegionFingerprint(world), 13869064808094034141ull,
          "recorded sphere landmark region fingerprint");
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
        const auto footprint =
            landforms::landmarkFootprint(landforms::LandmarkKind::Plateau, 0, 1,
                                         seed, WorldMeta::GeneratorVersion);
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
            WorldMeta::GeneratorVersion);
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
            WorldMeta::GeneratorVersion);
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
    std::filesystem::remove_all(root);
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
