#include <cmath>
#include <map>
#include <optional>
#include <utility>

#include "items/ice_strength.hpp"
#include "selector_fixture.hpp"
#include "test.hpp"
#include "world/editing/world_editor.hpp"
#include "world/grounded_probe.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/weather/snow_settlement.hpp"
#include "world/world.hpp"
#include "world_fixture.hpp"

namespace {

struct FakeTerrain final : surface_ice::Terrain {
    std::map<std::pair<int, int>, surface_ice::Column> columns;
    int max = 420;

    std::optional<surface_ice::Column> column(int x, int z) const override {
        const auto it = columns.find({x, z});
        return it == columns.end() ? std::nullopt : std::optional(it->second);
    }
    std::optional<tile_geometry::CellGeometry> cell(
        TilePos pos) const override {
        if (pos.y < 0 || pos.y >= max) return std::nullopt;
        return tile_geometry::CellGeometry{};
    }
    bool inBounds(int x, int z) const override {
        return x >= 0 && z >= 0 && x < 32 && z < 32;
    }
    int maxY() const override { return max; }
};

WaterSurface surface(uint32_t body, int top, uint8_t fill = 255,
                     uint32_t reach = 0) {
    return WaterSurface{top, body, reach, {}, body == 0 && reach == 0, fill};
}

void freezeStep(Reservoirs& water, surface_ice::Simulation& simulation,
                FakeTerrain& terrain, double days, float temperature,
                double now = 10.) {
    simulation.update(
        water, terrain,
        [temperature](int, int, double, double) { return temperature; }, now,
        days, 8, 8, 8);
}

}  // namespace

TEST(surface_ice_stage_progression_and_balance) {
    constexpr uint32_t body = 42;
    Reservoirs water(nullptr);
    water.define(body, StorageCurve::constantArea(1, 400, 410));
    const auto capacity = water.volume(body);
    FakeTerrain terrain;
    terrain.columns[{1, 1}] = {400, surface(body, 410)};
    surface_ice::Simulation simulation;

    freezeStep(water, simulation, terrain, .1, -10.f);
    const auto* early = water.surfaceIceAt(1, 1);
    CHECK((!early || early->frozen == 0));
    freezeStep(water, simulation, terrain, .1, -10.f);
    const auto* state = water.surfaceIceAt(1, 1);
    CHECK(state);
    EQUAL(state->stage, uint8_t(1), "the first lid is the 5 cm stage");
    CHECK(std::abs(state->thickness - .05f) < 1e-5f);
    CHECK(std::abs(state->waterline - 410.f) < 1e-5f);
    EQUAL(state->frozen, surface_ice::waterUnitsForMetres(.05),
          "ice is one 5 cm water-equivalent layer");
    EQUAL(water.volume(body), capacity - state->frozen,
          "the body is debited exactly once");
    EQUAL(water.liquidTotal() + water.frozenTotal(), capacity,
          "freeze conserves water equivalent");

    // Prolonged cold grows one stage at a time; the sub-stage remainder is
    // retained rather than reset.
    freezeStep(water, simulation, terrain, .1, -10.f);
    freezeStep(water, simulation, terrain, .1, -10.f);
    const auto* grown = water.surfaceIceAt(1, 1);
    CHECK(grown);
    CHECK(grown->thickness >= .10f - 1e-5f);
    EQUAL(water.liquidTotal() + water.frozenTotal(), capacity,
          "later stages keep the balance sheet closed");
}

TEST(surface_ice_sliced_sweep_matches_full_update) {
    FakeTerrain terrain;
    constexpr uint32_t body = 42;
    for (int z = 0; z <= 3; ++z)
        for (int x = 0; x <= 3; ++x)
            terrain.columns[{x, z}] = {400, surface(body, 410)};
    Reservoirs full(nullptr), sliced(nullptr);
    full.define(body, StorageCurve::constantArea(16, 400, 410));
    sliced.define(body, StorageCurve::constantArea(16, 400, 410));
    surface_ice::Simulation fullSweep, slicedSweep;
    const auto temperature = [](int, int, double, double) { return -10.f; };
    const auto expected =
        fullSweep.update(full, terrain, temperature, 10., .25, 1, 1, 2);
    size_t visited = 0;
    for (size_t start = 0; start < 25; start += 7)
        visited += slicedSweep
                       .update(sliced, terrain, temperature, 10., .25, 1, 1, 2,
                               7, start)
                       .visited;
    EQUAL(visited, expected.visited, "each valid edge footprint is visited");
    CHECK(full.frozenTotal() > 0);
    CHECK(full.encode() == sliced.encode());
}

TEST(surface_ice_shallow_bank_freezes_through_first) {
    Reservoirs water(nullptr);
    const TilePos shallowCell{2, 400, 2};
    const TilePos deepCell{3, 400, 2};
    EQUAL(water.creditLocal(shallowCell, 5, ReservoirExchange::Input), 5,
          "a two-centimetre bank");
    EQUAL(water.creditLocal(deepCell, 255, ReservoirExchange::Input), 255,
          "a one-metre pool");
    FakeTerrain terrain;
    terrain.columns[{2, 2}] = {399, surface(0, 401, 5)};
    terrain.columns[{3, 2}] = {399, surface(0, 401, 255)};
    surface_ice::Simulation simulation;

    freezeStep(water, simulation, terrain, .1, -10.f);
    const auto* shallow = water.surfaceIceAt(2, 2);
    CHECK(shallow);
    CHECK(shallow->through);
    CHECK(shallow->thickness < .05f);
    {
        const auto* deepEarly = water.surfaceIceAt(3, 2);
        CHECK((!deepEarly || deepEarly->frozen == 0));
    }

    // The deep pool eventually forms the 5 cm lid while the bank stays
    // frozen through at its own depth.
    freezeStep(water, simulation, terrain, .1, -10.f);
    freezeStep(water, simulation, terrain, .1, -10.f);
    const auto* deep = water.surfaceIceAt(3, 2);
    CHECK(deep);
    CHECK(!deep->through);
    CHECK(deep->thickness >= .05f - 1e-5f);

    // A frozen-through bank has no liquid surface left to sample. Its saved
    // column state still thaws back into the original cell.
    surface_ice::Simulation thawing;
    thawing.update(
        water, terrain, [](int, int, double, double) { return 10.f; }, 2., 2.,
        8, 8, 8);
    const auto* thawed = water.surfaceIceAt(2, 2);
    CHECK(!thawed || thawed->frozen == 0);
    CHECK(water.snapshot()->cells.fill(shallowCell) > 0);
}

TEST(surface_ice_thaw_restores_liquid_and_substage_progress) {
    constexpr uint32_t body = 7;
    Reservoirs water(nullptr);
    water.define(body, StorageCurve::constantArea(1, 400, 410));
    const auto capacity = water.volume(body);
    FakeTerrain terrain;
    terrain.columns[{1, 1}] = {400, surface(body, 410)};
    surface_ice::Simulation simulation;

    freezeStep(water, simulation, terrain, .1, -10.f);
    const auto* partial = water.surfaceIceAt(1, 1);
    CHECK(partial);
    const auto progress = partial->progress;
    CHECK(progress > 0);

    // Warming reverses the same sub-stage progress before any thaw.
    freezeStep(water, simulation, terrain, .02, 10.f);
    partial = water.surfaceIceAt(1, 1);
    CHECK(partial);
    CHECK(partial->progress < progress);
    EQUAL(partial->frozen, 0, "warming removes no ice before the threshold");

    freezeStep(water, simulation, terrain, .1, -10.f);
    freezeStep(water, simulation, terrain, .1, -10.f);
    const auto* frozen = water.surfaceIceAt(1, 1);
    CHECK(frozen);
    CHECK(frozen->frozen > 0);
    const auto before = water.volume(body);

    Reservoirs reloaded(nullptr);
    reloaded.define(body, StorageCurve::constantArea(1, 400, 410));
    reloaded.restore(water.encode());
    const auto* saved = reloaded.surfaceIceAt(1, 1);
    CHECK(saved);
    EQUAL(saved->frozen, frozen->frozen, "frozen volume survives reload");
    EQUAL(saved->stage, frozen->stage, "stage survives reload");
    EQUAL(saved->progress, frozen->progress, "sub-stage progress survives");
    EQUAL(reloaded.volume(body), water.volume(body),
          "the liquid debit survives reload");

    // A sustained warm spell thaws the lid and credits the body back.
    reloaded.restore(water.encode());
    surface_ice::Simulation thawing;
    FakeTerrain reloadedTerrain;
    reloadedTerrain.columns[{1, 1}] = {400, surface(body, 410)};
    thawing.update(
        reloaded, reloadedTerrain,
        [](int, int, double, double) { return 10.f; }, 11., 2., 8, 8, 8);
    const auto* melted = reloaded.surfaceIceAt(1, 1);
    CHECK(!melted || melted->frozen == 0);
    EQUAL(reloaded.volume(body), capacity,
          "thaw returns the water to the body");
    EQUAL(reloaded.liquidTotal() + reloaded.frozenTotal(), capacity,
          "thaw keeps the balance sheet closed");
    (void)before;
}

TEST(surface_ice_flowing_reach_forms_ice_slower) {
    Reservoirs still(nullptr);
    Reservoirs flowing(nullptr);
    FakeTerrain stillTerrain, flowingTerrain;
    stillTerrain.columns[{1, 1}] = {399, surface(0, 401, 255)};
    flowingTerrain.columns[{1, 1}] = {399, surface(0, 401, 255, 5)};
    surface_ice::Simulation stillSimulation, flowingSimulation;

    freezeStep(still, stillSimulation, stillTerrain, 1. / 24., -10.f);
    freezeStep(flowing, flowingSimulation, flowingTerrain, 1. / 24., -10.f);
    const auto* stillState = still.surfaceIceAt(1, 1);
    const auto* flowingState = flowing.surfaceIceAt(1, 1);
    CHECK(stillState && flowingState);
    CHECK(flowingState->progress < stillState->progress);
    const double ratio =
        double(flowingState->progress) / double(stillState->progress);
    CHECK(std::abs(ratio - surface_ice::FlowFreezeFactor) < .02);
}

TEST(surface_ice_projects_a_fractional_lid_and_distant_top) {
    Reservoirs water(nullptr);
    const TilePos cell{4, 400, 4};
    EQUAL(water.creditLocal(cell, 128, ReservoirExchange::Input), 128,
          "a half-full local cell");
    FakeTerrain terrain;
    terrain.columns[{4, 4}] = {399, surface(0, 401, 128)};
    surface_ice::Simulation simulation;
    freezeStep(water, simulation, terrain, .2, -10.f);
    const auto* state = water.surfaceIceAt(4, 4);
    CHECK(state);
    CHECK((std::abs(state->waterline - (400.f + 128.f / 255.f)) < 1e-5f));
    CHECK(state->frozen > 0);

    surface_ice::IceCover cover;
    cover.rebuild(water, terrain, 7);
    const auto* lid = cover.lidAt(4, 4);
    CHECK(lid);
    CHECK((std::abs(double(lid->top) / 1'000'000. - (400. + 128. / 255.)) <
           1e-5));

    const ChunkCoord coord{0, 25, 0};
    const auto slab = cover.environment()->find(coord);
    CHECK(slab != cover.environment()->end());
    const auto index = Chunk::cell(4, 400 % Chunk::SIZE_Y, 4);
    const auto geometry = slab->second->find(index);
    CHECK(geometry != slab->second->end());
    CHECK(!geometry->second->empty());
    const auto height = geometry->second->supportHeight({.2f, .2f}, {.8f, .8f});
    CHECK(height);
    CHECK((std::abs(*height - (128.f / 255.f)) < .01f));
}

TEST(surface_ice_fractional_lid_supports_weather_snow) {
    struct SnowOnLid : snow::SnowTerrain {
        surface_ice::IceCover ice;

        std::optional<tile_geometry::CellGeometry> cell(
            TilePos pos) const override {
            tile_geometry::CellGeometry geometry;
            if (pos.y == 400)
                geometry.tryAdd(
                    {1, 1, TileShape::make(TileShapeProfile::Ramp)});
            if (const auto lid = ice.cellAt(pos)) geometry.append(*lid);
            return geometry;
        }
        bool inBounds(int x, int z) const override { return x == 4 && z == 4; }
        int minY() const override { return 0; }
        int maxY() const override { return 420; }
        int top(int, int) const override { return 400; }
        std::optional<float> iceSupport(TilePos pos) const override {
            const auto lid = ice.cellAt(pos);
            return lid ? lid->supportHeight({0, 0}, {1, 1}) : std::nullopt;
        }
    } snowy;
    struct IceBank : surface_ice::Terrain {
        std::optional<surface_ice::Column> column(int x, int z) const override {
            if (x != 4 || z != 4) return std::nullopt;
            return surface_ice::Column{399, surface(42, 401, 128)};
        }
        std::optional<tile_geometry::CellGeometry> cell(
            TilePos pos) const override {
            tile_geometry::CellGeometry geometry;
            if (pos.y == 400)
                geometry.tryAdd(
                    {1, 1, TileShape::make(TileShapeProfile::Ramp)});
            return geometry;
        }
        bool inBounds(int x, int z) const override { return x == 4 && z == 4; }
        int maxY() const override { return 420; }
    } bank;
    Reservoirs water(nullptr);
    water.define(42, StorageCurve::constantArea(1, 399, 401));
    surface_ice::Simulation simulation;
    simulation.update(
        water, bank, [](int, int, double, double) { return -10.f; }, 10., .25,
        4, 4, 0);
    snowy.ice.rebuild(water, bank, 7);

    snow::SnowSettlement settlement(snowy);
    CHECK(settlement.snowfall(4, 4, 419, 20'000) ==
          snow::DepositOutcome::Settled);
    const auto* snow = settlement.columnAt(4, 4, 400);
    CHECK(snow);
    CHECK(std::abs(snow->baseLocal - 128.f / 255) < .001f);
    CHECK(settlement.level(*snow).value_or(400) > 400 + 128.f / 255);
}

TEST(surface_ice_regional_features_supply_deep_and_sea_ice) {
    World world{};
    world.width = 1;
    world.height = 3;
    world.regions.resize(3);
    for (int i = 0; i < 3; ++i) {
        world.regions[i].coord = {0, unsigned(i)};
        world.regions[i].land = LandType::WATER;
        world.regions[i].temperature_c = -20.f;
    }
    world.regions[0].addFeature(FeatureMask::ICE_SHEET);
    world.regions[1].addFeature(FeatureMask::SEA_ICE);
    test::bindSelector(world);
    surface_ice::Regional regional(world);
    CHECK(regional.update(0.));
    CHECK(regional.targetAt(64, 64) > 15.f);
    CHECK(
        (regional.targetAt(64, 192) > .5f && regional.targetAt(64, 192) < 2.f));
    EQUAL(regional.targetAt(64, 96), 16.f, "sheet interior");
    EQUAL(regional.targetAt(64, 160), 1.f, "sea ice interior");
    CHECK(regional.targetAt(64, 300) < .75f);
}

TEST(surface_ice_drained_lid_thaws_once_after_reload) {
    constexpr uint32_t body = 42;
    Reservoirs water(nullptr);
    water.define(body, StorageCurve::constantArea(2, 399, 410));
    const auto initial = water.volume(body);
    FakeTerrain terrain;
    terrain.columns[{1, 1}] = {399, surface(body, 410)};
    terrain.columns[{2, 1}] = {399, surface(body, 410)};
    surface_ice::Simulation simulation;
    const auto cold = [](int, int, double, double) { return -10.f; };
    int publications = 0;
    auto connection =
        water.changed.connect([&](const ReservoirChange&) { ++publications; });
    water.batchSurfaceIce([&] {
        const auto frozen =
            simulation.update(water, terrain, cold, 10., .25, 1, 1, 1);
        EQUAL(frozen.changed, size_t(2), "two patches grew");
    });
    EQUAL(publications, 1, "one notification for two patches");

    CHECK(simulation.breakPatch(water, terrain, {1, 409, 1}, 10.1));
    CHECK(!simulation.breakPatch(water, terrain, {1, 409, 1}, 10.1));
    const auto remaining = water.frozenTotal();
    CHECK(remaining > 0);
    const auto drained =
        -water.transfer(body, -initial / 2, ReservoirExchange::Disposal);
    CHECK(drained > 0);
    terrain.columns[{1, 1}].water = {};
    terrain.columns[{2, 1}].water = {};
    const auto drainedUpdate =
        simulation.update(water, terrain, cold, 10.2, .1, 1, 1, 1);
    EQUAL(drainedUpdate.frozen, 0, "unsupported ice does not grow");
    EQUAL(drainedUpdate.changed, size_t(1), "only the intact lid is stranded");
    CHECK(water.surfaceIceAt(2, 1)->stranded);
    surface_ice::IceCover cover;
    cover.rebuild(water, terrain, 1);
    CHECK(cover.lidAt(2, 1) && !cover.lidAt(2, 1)->bedSupported);
    CHECK(!cover.lidAt(1, 1));

    Reservoirs loaded(nullptr);
    loaded.define(body, StorageCurve::constantArea(2, 399, 410));
    loaded.restore(water.encode());
    CHECK(loaded.surfaceIceAt(2, 1)->stranded);
    freezeStep(loaded, simulation, terrain, 2., 10.f, 12.);
    EQUAL(loaded.frozenTotal(), 0, "stranded lid thawed");
    EQUAL(loaded.volume(body), initial - drained,
          "break, drain and thaw balance exactly");
    freezeStep(loaded, simulation, terrain, 1., 10.f, 13.);
    EQUAL(loaded.volume(body), initial - drained, "thaw is not repeated");
}

TEST(surface_ice_seasonal_cover_uses_water_source) {
    const auto sea = surface(GeneratedHydrology::Sea, 401);
    const auto river = surface(0, 401, 128, 1);
    CHECK(surface_ice::regionalThickness(sea, .1f) > 0);
    EQUAL(surface_ice::regionalThickness(sea, .04f), 0.f, "sea stays open");
    CHECK(surface_ice::regionalThickness(river, .04f) > 0);

    Reservoirs water(nullptr);
    FakeTerrain terrain;
    terrain.columns[{1, 1}] = {399, surface(0, 401, 1), true};
    water.creditLocal({1, 400, 1}, 1, ReservoirExchange::Input);
    surface_ice::IceCover cover;
    cover.rebuild(water, terrain, 7);
    CHECK(!cover.lidAt(1, 1));
    surface_ice::Simulation simulation;
    freezeStep(water, simulation, terrain, 1, -20);
    CHECK(!water.surfaceIceAt(1, 1));
    EQUAL(water.liquidTotal(), 1, "transient meltwater remains liquid");
}

TEST(surface_ice_fractures_do_not_freeze_runoff_films) {
    Reservoirs water(nullptr);
    FakeTerrain terrain;
    const TilePos cell{1, 400, 1};
    const SurfaceKey key{cell.x, cell.z};
    terrain.columns[{cell.x, cell.z}] = {399, surface(0, 401, 1), true};
    water.creditLocal(cell, 1, ReservoirExchange::Input);
    CHECK(water.breakSurface(key, cell.y, 255, 9.));

    surface_ice::Simulation simulation;
    freezeStep(water, simulation, terrain, 1, -20);
    CHECK(water.surfaceIceAt(key.x, key.z)->fractured);
    EQUAL(water.frozenTotal(), 0, "open fracture does not freeze a film");
    EQUAL(water.liquidTotal(), 1, "runoff is still available to drain");

    // Recreate a legacy frozen film resting above the lower liquid.
    SurfaceIceInput legacy;
    legacy.cellY = cell.y;
    legacy.waterline = terrain.columns.at({cell.x, cell.z}).water.height();
    legacy.thickness = 1.f / 255;
    legacy.stage = surface_ice::ThroughStage;
    legacy.through = true;
    EQUAL(water.freezeSurface(key, 1, legacy, 10.), 1, "legacy credit");
    terrain.columns[{cell.x, cell.z}] = {399, {}};
    surface_ice::IceCover cover;
    cover.rebuild(water, terrain, 7);
    CHECK(!cover.lidAt(key.x, key.z));

    freezeStep(water, simulation, terrain, .1, -20, 11.);
    EQUAL(water.frozenTotal(), 0, "retired film has no ice credit");
    EQUAL(water.liquidTotal(), 1, "film returned to liquid");
    CHECK(water.surfaceIceAt(key.x, key.z)->fractured);
}

TEST(surface_ice_loads_under_one_metre) {
    const auto strength = Json{{"strength_kg_per_square_metre", 10000.f},
                               {"light_probe_kg", 40.f},
                               {"heavy_probe_kg", 250.f}}
                              .get<IceStrength>();
    CHECK(!strength.breaks(.10f, false, strength.lightProbeKg));
    CHECK(strength.breaks(.10f, false, strength.heavyProbeKg));
    CHECK(!strength.breaks(.10f, true, strength.heavyProbeKg));
    CHECK(strength.breaks(.999f, false, 100000.f));
    CHECK(!strength.breaks(1.f, false, 100000.f));
    CHECK(!strength.breaks(4.f, false, 100000.f));
}

TEST(surface_ice_break_restores_only_the_contacted_patch) {
    Reservoirs water(nullptr);
    FakeTerrain terrain;
    surface_ice::Simulation simulation;
    surface_ice::IceCover cover;
    const TilePos edge{Chunk::SIZE_X - 1, 8, 4};
    const TilePos neighbour{Chunk::SIZE_X, 8, 4};
    const auto volume = surface_ice::waterUnitsForMetres(.1);
    for (const auto p : {edge, neighbour}) {
        water.creditLocal(p, 255, ReservoirExchange::Input);
        terrain.columns[{p.x, p.z}] = {4, surface(0, 9, 255)};
        SurfaceIceInput lid;
        lid.cellY = int16_t(p.y);
        lid.waterline = 9.f;
        lid.thickness = .1f;
        lid.stage = 2;
        lid.progress = surface_ice::ProgressPerMetre / 10;
        EQUAL(water.freezeSurface({p.x, p.z}, volume, lid, 9.), volume,
              "set up matching lids");
    }
    test::WorldFixture fixture;
    fixture.load({0, 0, 0});
    fixture.load({1, 0, 0});
    fixture.tile(edge.x, 4, edge.z).block_id = 1;
    cover.rebuild(water, terrain, 1);
    fixture.chunks.setEnvironment(cover.environment());
    auto probe = GroundedProbe::spawn(fixture.chunks,
                                      {edge.x + .5f, 10.f, edge.z + .5f});
    CHECK(probe && probe->grounded());
    const auto contact =
        cover.contactAt(edge.x, edge.z, {.5f, .5f}, probe->feet().y);
    CHECK(contact && *contact == edge);
    CHECK(!cover.contactAt(edge.x, edge.z, {.5f, .5f}, 10.f));
    const auto intact = cover.cellAt(neighbour);
    CHECK(intact);
    water.setProfileQuery([](TilePos) { return fluid::Profile::closed(); });
    WorldEditor editor(fixture.chunks, nullptr,
                       fixture.assets.getStorage<Block>());
    const std::set<std::pair<unsigned, unsigned>> dirty{{0, 0}};
    editor.setEnvironmentRemoval([&](TilePos p, auto) {
        if (!simulation.breakPatch(water, terrain, p, 10.)) return false;
        cover.rebuild(water, terrain, 1, &dirty);
        fixture.chunks.setEnvironment(cover.environment());
        return true;
    });
    const auto solid = fixture.chunks.solidCellAt(*contact);
    CHECK(solid && solid->cell.environment);
    const auto pieces = solid->cell.environment->convexSolids();
    CHECK(!pieces.empty());
    CHECK(editor.removePiece(*contact, solid->revision, pieces.front().id) ==
          CellPieceEdit::Applied);
    CHECK(!simulation.breakPatch(water, terrain, edge, 10.));
    EQUAL(water.thawSurface({edge.x, edge.z}, volume, {}, 10.), 0,
          "thaw cannot credit ice that has already broken");
    const auto state = water.snapshot();
    EQUAL(state->cells.fill(edge), 255, "broken mass returns to the open cell");
    EQUAL(state->cells.fill(neighbour), 255 - volume,
          "adjacent water unchanged");
    EQUAL(state->surfaceIceAt(edge.x, edge.z)->progress, 0, "reset growth");
    EQUAL(water.liquidTotal() + water.frozenTotal(), 510, "closed balance");
    CHECK(!cover.cellAt(edge));
    CHECK(!cover.contactAt(edge.x, edge.z, {.5f, .5f}, 9.f));
    CHECK(cover.cellAt(neighbour) == intact);
    fixture.chunks.setEnvironment(cover.environment());
    probe->update(fixture.chunks, {}, .25f);
    CHECK(!probe->grounded() && probe->feet().y < 9.f);

    Reservoirs loaded(nullptr);
    loaded.restore(water.encode());
    const auto reopened = loaded.snapshot();
    const auto* broken = reopened->surfaceIceAt(edge.x, edge.z);
    CHECK(broken && broken->fractured);
    const auto* adjacent = reopened->surfaceIceAt(neighbour.x, neighbour.z);
    CHECK(adjacent && !adjacent->fractured);
    EQUAL(adjacent->frozen, volume, "intact ice remains frozen after reload");
    EQUAL(reopened->cells.fill(edge), 255, "fracture's liquid credit persists");
    EQUAL(loaded.liquidTotal() + loaded.frozenTotal(), 510, "restored balance");
}
