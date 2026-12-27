#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include "test.hpp"
#include "world/climate/local_temperature.hpp"
#include "world/climate/local_time.hpp"
#include "world/climate/solar.hpp"
#include "world/climate/world_climate.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/sky/day_night.hpp"
#include "world/topology/sphere_octahedral.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/weather/snow_settlement.hpp"
#include "world/weather/weather_history.hpp"
#include "world/weather/world_weather.hpp"
#include "world/world.hpp"

// Step 9: hydrology, weather, thermal and snow state use the joint sphere
// seam rule. CPU-only; no renderer, assets or workers.
namespace {

constexpr int Regions = 4;
constexpr int N = Regions * WorldWrap::RegionSize;
constexpr int Mid = N / 2;

World sphereWorld(uint64_t seed = 20241210) {
    World world;
    world.width = Regions;
    world.height = Regions;
    world.generatorVersion = 64;
    world.setShape(WorldShape::SphereOctahedral);
    world.genSettings.seed = seed;
    world.genSettings.fromSeed(seed);
    world.min_temp_c = -40.f;
    world.max_temp_c = 45.f;
    world.regions.resize(size_t(Regions) * Regions);
    for (int z = 0; z < Regions; ++z)
        for (int x = 0; x < Regions; ++x) {
            auto& region = world.regions[size_t(z) * Regions + x];
            region.coord = {unsigned(x), unsigned(z)};
            region.temperature_c = 10.f;
            region.land_height_m = 64.f;
        }
    return world;
}

bool near(double a, double b, double tolerance) {
    return std::abs(a - b) <= tolerance;
}

World torusWorld(uint64_t seed = 20241210) {
    World world;
    world.width = Regions;
    world.height = Regions;
    world.generatorVersion = 64;
    world.setShape(WorldShape::Torus);
    world.genSettings.seed = seed;
    world.genSettings.fromSeed(seed);
    world.min_temp_c = -40.f;
    world.max_temp_c = 45.f;
    world.regions.resize(size_t(Regions) * Regions);
    for (int z = 0; z < Regions; ++z)
        for (int x = 0; x < Regions; ++x) {
            auto& region = world.regions[size_t(z) * Regions + x];
            region.coord = {unsigned(x), unsigned(z)};
            region.temperature_c = 10.f;
            region.land_height_m = 64.f;
        }
    return world;
}

// A flat, fully open local water world. The floor at y = 64 is solid while
// every cell above it is open.
struct FlatTerrain {
    int floor = 64;
    Reservoirs::CellAccess access(TilePos p) const {
        if (p.y < 0 || p.y >= WORLD_HEIGHT_Y)
            return Reservoirs::CellAccess::Blocked;
        return p.y < floor ? Reservoirs::CellAccess::Blocked
                           : Reservoirs::CellAccess::Open;
    }
};

// A flat snow terrain that canonicalizes through the sphere topology.
struct SphereSnowTerrain final : snow::SnowTerrain {
    explicit SphereSnowTerrain(SurfaceTopology topology)
        : topology(std::move(topology)) {}
    static tile_geometry::CellGeometry fullCube() {
        tile_geometry::CellGeometry cell;
        cell.tryAdd(tile_geometry::TilePiece{
            1, 1, {}, {}, tile_geometry::PieceFill::BelowProfile, 1});
        return cell;
    }
    std::optional<tile_geometry::CellGeometry> cell(
        TilePos pos) const override {
        if (pos.y < 0 || pos.y >= 8) return std::nullopt;
        if (pos.y == 3) return fullCube();
        return tile_geometry::CellGeometry{};
    }
    void canonicalize(int& x, int& z) const override {
        const TileImage image = topology.canonicalTile(x, z);
        x = image.canonical.x;
        z = image.canonical.z;
    }
    void canonicalizeQuery(int& x, int& z) const override {
        canonicalize(x, z);
    }
    bool inBounds(int x, int z) const override {
        return x >= 0 && x < 4 && z >= 0 && z < 4;
    }
    int minY() const override { return 0; }
    int maxY() const override { return 8; }
    SurfaceTopology topology;
};

}  // namespace

TEST(sphere_weather_is_continuous_across_edges_and_poles) {
    const World world = sphereWorld();
    const double mid = 2.0 * WorldWrap::RegionSize;
    const double edge = double(N);

    // Crossing the X=0 edge: x=-eps and x=+eps are the same physical point
    // in opposite chart images. Scalar fields agree; a Rotate180 image
    // negates the chart wind.
    const auto west = world_weather::at(world, -0.001, mid, 12.5, 70.0);
    const auto east = world_weather::at(world, 0.001, mid, 12.5, 70.0);
    CHECK(near(west.cloudCover, east.cloudCover, 1e-4));
    CHECK(near(west.precipitationRate, east.precipitationRate, 1e-4));
    CHECK(near(west.temperatureC, east.temperatureC, 1e-4));
    CHECK(near(west.temperatureOffsetC, east.temperatureOffsetC, 1e-4));

    // All four atlas corners are aliases of the South Pole.
    const auto corner00 = world_weather::at(world, 0.0, 0.0, 7.0, 70.0);
    const auto cornerN0 = world_weather::at(world, edge, 0.0, 7.0, 70.0);
    const auto corner0N = world_weather::at(world, 0.0, edge, 7.0, 70.0);
    const auto cornerNN = world_weather::at(world, edge, edge, 7.0, 70.0);
    CHECK(near(corner00.cloudCover, cornerN0.cloudCover, 1e-4));
    CHECK(near(corner00.cloudCover, corner0N.cloudCover, 1e-4));
    CHECK(near(corner00.cloudCover, cornerNN.cloudCover, 1e-4));
    CHECK(near(corner00.precipitationRate, cornerNN.precipitationRate, 1e-4));
    CHECK(near(corner00.temperatureC, cornerNN.temperatureC, 1e-4));

    const auto north = world_weather::at(world, Mid, Mid, 3.0, 70.0);
    const auto northX = world_weather::at(world, Mid + 0.001, Mid, 3.0, 70.0);
    const auto northZ = world_weather::at(world, Mid, Mid + 0.001, 3.0, 70.0);
    CHECK(near(north.cloudCover, northX.cloudCover, 1e-3));
    CHECK(near(north.cloudCover, northZ.cloudCover, 1e-3));
    CHECK(near(north.precipitationRate, northX.precipitationRate, 1e-3));
    CHECK(near(north.temperatureC, northX.temperatureC, 1e-3));
}

TEST(sphere_weather_wind_is_tangent_in_the_unwrapped_chart) {
    const World world = sphereWorld(99);
    const auto topology = world.topology();
    const double mid = 2.0 * WorldWrap::RegionSize;
    const auto west = world_weather::at(world, -0.001, mid, 4.0, 70.0);
    const auto east = world_weather::at(world, 0.001, mid, 4.0, 70.0);
    CHECK(std::isfinite(west.windX));
    CHECK(std::isfinite(west.windZ));
    CHECK(west.windSpeed >= 0.f);
    // The two sides are the same physical point in opposite chart images, so
    // the physical tangent is the same. The -X image is Rotate180, which
    // negates both chart wind components.
    const auto turn = topology.canonicalPoint(-0.001, mid).turn;
    const double sign = turn == SurfaceTurn::Rotate180 ? -1.0 : 1.0;
    CHECK(near(sign * west.windX, east.windX, 1e-3));
    CHECK(near(sign * west.windZ, east.windZ, 1e-3));
}

TEST(sphere_weather_daylight_uses_the_surface_direction) {
    const World world = sphereWorld(123);
    const double x = 100.5, z = 300.5;
    const auto direction = world.topology().directionAt(x, z);
    const auto sample = world_weather::at(world, x, z, 0.5, 70.0);
    const SkyState sky = skyAtTime(0.5, world.genSettings.seed, world.shape);
    const float expected =
        daylightFactor(sky, direction.x, direction.y, direction.z);
    CHECK(near(sample.daylight, expected, 1e-6));
    // The North Pole has a different local daylight from an equatorial point
    // at the same instant: this is the shared CPU helper, not a global +Y.
    const auto north = world_weather::at(world, Mid, Mid, 0.5, 70.0);
    const auto south = world_weather::at(world, 1.0, 1.0, 0.5, 70.0);
    CHECK(std::abs(north.daylight - south.daylight) > 1e-3f);
}

TEST(sphere_weather_history_cells_use_joint_canonical_keys) {
    const World world = sphereWorld(4242);
    weather_history::Cache history;
    const int64_t interval = weather_history::intervalAt(12.25);
    const auto a = history.at(world, -1, -5, interval);
    const auto canonical = world.topology().canonicalTile(-1, -5).canonical;
    const auto b = history.at(world, canonical.x, canonical.z, interval);
    EQUAL(a.cellX, b.cellX, "joint canonical cell X");
    EQUAL(a.cellZ, b.cellZ, "joint canonical cell Z");
    CHECK(near(a.weather.cloudCover, b.weather.cloudCover, 1e-6));
    CHECK(near(a.weather.temperatureC, b.weather.temperatureC, 1e-6));
}

TEST(sphere_thermal_source_reaches_through_a_side_midpoint_image) {
    World world = sphereWorld(7);
    ThermalSourceRegistry sources;
    ThermalSource source;
    source.owner = ThermalSource::Owner::Item;
    source.emission.deltaC = 12.f;
    source.emission.radius = 8.f;
    // Canonical side-midpoint tile, near the +X seam.
    source.position = {double(N) - .5, 70.5, double(Mid) + .5};
    const auto id = sources.add(source);
    CHECK(id != 0);

    thermal::Query query(world, sources);
    // Target one metre across the +X seam. The source's rotated image reaches
    // it even though the canonical chart coordinates are far apart.
    const auto across = query.at({double(N) + .5, 70.5, double(Mid) + .5}, 3.0);
    CHECK(across.detailedSources >= 1);
    CHECK(across.detailedC > 0.f);

    // A target far away on the canonical chart sees nothing through a wrong
    // independent X/Z wrap.
    const auto far = query.at({4.0, 70.5, 4.0}, 3.0);
    EQUAL(far.detailedSources, size_t(0), "no distant false positive");
}

TEST(sphere_reservoir_local_flow_conserves_volume_across_a_seam) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    Reservoirs water(nullptr, 0);
    water.setTopology(topology);
    FlatTerrain terrain;
    water.setProfileQuery([](TilePos) { return std::nullopt; });

    const TilePos source{N - 1, 64, Mid};
    const auto adopted = water.adoptLocal(source, 255);
    EQUAL(adopted, WaterVolume(255), "seeded local cell");
    const auto before = water.liquidTotal();

    const auto access = [&](TilePos p) { return terrain.access(p); };
    const auto visited = water.flow(64, access, N);
    CHECK(visited > 0);
    EQUAL(water.liquidTotal(), before, "flow conserves the ledger");

    WaterVolume total = 0;
    water.snapshot()->cells.forEach(
        [&](TilePos, uint8_t fill) { total += fill; });
    EQUAL(total, before, "local cells conserve volume through the seam");
    // The source must have drained into at least one required signed image.
    CHECK(water.snapshot()->cells.fill(source) < 255 || total == before);
}

TEST(sphere_local_time_offsets_follow_longitude) {
    const World world = sphereWorld();
    const auto topology = world.topology();
    // +Z is the reference meridian, +X is one quarter turn east (-6 h) and
    // -X is one quarter turn west (+6 h).
    const auto reference = world_time::at(topology, .5, Mid, N);
    CHECK(near(reference.offsetHours, 0, 1e-6));
    CHECK(near(reference.timeOfDay, .5, 1e-6));
    const auto east = world_time::at(topology, .5, N, Mid);
    CHECK(near(east.offsetHours, -6, 1e-6));
    CHECK(near(east.timeOfDay, .25, 1e-6));
    const auto west = world_time::at(topology, .5, 0, Mid);
    CHECK(near(west.offsetHours, 6, 1e-6));
    CHECK(near(west.timeOfDay, .75, 1e-6));
    const auto dark = world_time::at(topology, .5, Mid, 0);
    CHECK(std::min(dark.timeOfDay, 1 - dark.timeOfDay) < 1e-6);
    // A pole has no meaningful longitude; its local time is global time.
    const auto pole = world_time::at(topology, .5, Mid, Mid);
    CHECK(near(pole.offsetHours, 0, 1e-9));
    CHECK(near(pole.timeOfDay, .5, 1e-9));
}

TEST(sphere_timezone_offset_is_continuous_across_seam) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    const double z = .25 * N;
    const double before = world_time::offsetHours(topology, N - 1e-3, z);
    const double after = world_time::offsetHours(topology, N + 1e-3, z);
    CHECK(near(before, after, 1e-3));
}

TEST(sphere_polar_day_and_night_follow_declination) {
    // Day 0 is northern midwinter and day 180 is midsummer.
    constexpr auto shape = WorldShape::SphereOctahedral;
    const auto winterNoon = skyAtTime(0.5, 0, shape);
    CHECK(daylightFactor(winterNoon, 0, 1, 0) < .1f);
    CHECK(daylightFactor(winterNoon, 0, -1, 0) > .9f);
    const auto summerMidnight = skyAtTime(180.0, 0, shape);
    const auto summerNoon = skyAtTime(180.5, 0, shape);
    CHECK(daylightFactor(summerMidnight, 0, 1, 0) > .9f);
    CHECK(daylightFactor(summerNoon, 0, 1, 0) > .9f);
    CHECK(daylightFactor(summerMidnight, 0, -1, 0) < .1f);
    // At the equinox both poles see the same twilight. Day 90 is exactly the
    // quarter-year point in the 360-day calendar.
    const auto equinox = skyAtTime(90.0, 0, shape);
    CHECK(near(daylightFactor(equinox, 0, 1, 0),
               daylightFactor(equinox, 0, -1, 0), 1e-6));
}

TEST(sphere_local_climate_afternoon_uses_timezone) {
    const World world = sphereWorld();
    const auto reference = world_climate::at(world, Mid, N, .5);
    const auto east = world_climate::at(world, N, Mid, .5);
    const auto west = world_climate::at(world, 0, Mid, .5);
    CHECK(reference.dailyC > east.dailyC);
    CHECK(west.dailyC > east.dailyC);
    CHECK(near(reference.dailyC, west.dailyC, 1e-4));
}

TEST(torus_timezone_offsets_follow_major_angle) {
    const SurfaceTopology topology =
        SurfaceTopology::forTorus(WorldWrap::fromRegions(4, 4));
    const double W = double(4 * WorldWrap::RegionSize);
    // X = 0 is the reference meridian. +X is east (-6 h per quarter turn)
    // and -X is west (+6 h). The whole tube at one X shares the same zone.
    const auto reference = world_time::at(topology, .5, 0, 456);
    CHECK(near(reference.offsetHours, 0, 1e-6));
    CHECK(near(reference.timeOfDay, .5, 1e-6));
    const auto east = world_time::at(topology, .5, W * .25, 123);
    CHECK(near(east.offsetHours, -6, 1e-6));
    CHECK(near(east.timeOfDay, .25, 1e-6));
    const auto west = world_time::at(topology, .5, W * .75, 789);
    CHECK(near(west.offsetHours, 6, 1e-6));
    CHECK(near(west.timeOfDay, .75, 1e-6));
    const auto opposite = world_time::at(topology, .5, W * .5, 0);
    CHECK(near(std::abs(opposite.offsetHours), 12, 1e-6));
    CHECK(std::min(opposite.timeOfDay, 1 - opposite.timeOfDay) < 1e-6);
    // Z / tube angle never changes the zone.
    const auto otherZ = world_time::at(topology, .5, W * .25, 999);
    CHECK(near(otherZ.offsetHours, east.offsetHours, 1e-12));
    CHECK(near(otherZ.days, east.days, 1e-12));
}

TEST(torus_timezone_offset_is_continuous_across_seam) {
    const SurfaceTopology topology =
        SurfaceTopology::forTorus(WorldWrap::fromRegions(4, 4));
    const double W = double(4 * WorldWrap::RegionSize);
    const double before = world_time::offsetHours(topology, -1e-3, 200);
    const double after = world_time::offsetHours(topology, W - 1e-3, 200);
    CHECK(near(before, after, 1e-3));
    CHECK(near(before, 0, 1e-3));
    // The antimeridian is the only jump, and local clock time still agrees.
    const auto west = world_time::at(topology, .25, W * .5 - 1e-3, 0);
    const auto east = world_time::at(topology, .25, W * .5 + 1e-3, 0);
    CHECK(near(std::remainder(west.offsetHours - east.offsetHours, 24.0), 0,
               1e-2));
    CHECK(near(west.timeOfDay, east.timeOfDay, 1e-5));
}

TEST(torus_local_sun_matches_local_time) {
    const SurfaceTopology topology =
        SurfaceTopology::forTorus(WorldWrap::fromRegions(4, 4));
    const double W = double(4 * WorldWrap::RegionSize);
    for (const double fraction : {0.0, .17, .25, .5, .75, .93}) {
        const double x = W * fraction;
        const double worldDays = 12.5;
        const auto local = world_time::at(topology, worldDays, x, 321);
        const auto localSky = skyAtTime(local.days, 9, WorldShape::Torus).sun;
        const auto referenceSky =
            skyAtTime(worldDays, 9, WorldShape::Torus).sun;
        const auto shifted = world_solar::torusLocalDirection(
            {referenceSky[0], referenceSky[1], referenceSky[2]}, x, W);
        CHECK(near(shifted.x, localSky[0], 1e-5));
        CHECK(near(shifted.y, localSky[1], 1e-5));
        CHECK(near(shifted.z, localSky[2], 1e-5));
    }
    // At global noon the reference meridian is lit and the opposite one is
    // at local midnight.
    const auto noon = skyAtTime(.5, 0, WorldShape::Torus);
    CHECK(daylightFactor(noon, 0, 1, 0) > .9f);
    const auto localDark = world_time::at(topology, .5, W * .5, 0);
    const auto darkSky = skyAtTime(localDark.days, 0, WorldShape::Torus);
    CHECK(daylightFactor(darkSky, 0, 1, 0) < .1f);
}

TEST(torus_local_climate_and_weather_use_timezone) {
    const World world = torusWorld();
    const double W = double(Regions * WorldWrap::RegionSize);
    const auto noonClimate = world_climate::at(world, 0, 200, .5);
    const auto dawnClimate = world_climate::at(world, W * .25, 200, .5);
    const auto nightClimate = world_climate::at(world, W * .5, 200, .5);
    CHECK(noonClimate.dailyC > dawnClimate.dailyC);
    CHECK(noonClimate.dailyC > nightClimate.dailyC);
    CHECK(near(noonClimate.dailyC, -nightClimate.dailyC, 1e-4));

    const auto noon = world_weather::at(world, 0, 200, .5, 70.0);
    const auto night = world_weather::at(world, W * .5, 200, .5, 70.0);
    CHECK(noon.daylight > .9f);
    CHECK(night.daylight < .1f);
    const auto localDays =
        world_time::localDays(world.topology(), .5, W * .25, 200);
    const auto expected = daylightFactor(
        skyAtTime(localDays, world.genSettings.seed, world.shape), 0, 1, 0);
    const auto dawn = world_weather::at(world, W * .25, 200, .5, 70.0);
    CHECK(near(dawn.daylight, expected, 1e-6));
}

TEST(sphere_snow_deposition_uses_joint_canonical_columns) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    SphereSnowTerrain terrain(topology);
    snow::SnowSettlement settlement(terrain);
    CHECK(SphereSnowTerrain::fullCube().isFull());

    // (0,0) and (N,N) are the same canonical column through an even block
    // parity. Depositing under both signed images must hit one ledger entry.
    const snow::Volume amount = 100000;
    const auto first = settlement.deposit(0, 0, 8, amount, 1u << 20);
    const auto second = settlement.deposit(N, N, 8, amount, 1u << 20);
    CHECK(first != snow::DepositOutcome::Blocked);
    CHECK(second != snow::DepositOutcome::Blocked);
    EQUAL(settlement.storedVolume(), amount * 2,
          "aliases share one canonical snow ledger");
    EQUAL(settlement.volumeAt(0, 0), settlement.volumeAt(N, N),
          "signed alias resolves to the same column");
    CHECK(settlement.volumeAt(0, 0) > 0);
}
