#include <array>

#include "test.hpp"
#include "world/hydrology/lava_flow.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/topology/surface_topology.hpp"

TEST(liquid_water_cadence_survives_wake_and_reload) {
    constexpr int period = 32;
    constexpr TilePos source{period - 1, 16, 2};
    constexpr TilePos below{source.x, source.y - 1, source.z};
    constexpr TilePos bottom{source.x, source.y - 2, source.z};
    for (const auto& topology : {SurfaceTopology::forTorus({period, period}),
                                 SurfaceTopology::forSphere(period)}) {
        const auto neighbor =
            topology.canonicalTile(period, source.z, source.y).canonical;
        const TilePos west{source.x - 1, source.y, source.z};
        bool drop = true;
        const auto access = [&](TilePos p) {
            return p == source || p == neighbor || p == west ||
                           (drop && (p == below || p == bottom))
                       ? Reservoirs::CellAccess::Open
                       : Reservoirs::CellAccess::Blocked;
        };
        Reservoirs water(nullptr);
        water.setTopology(topology);
        EQUAL(water.creditLocal(source, 255, ReservoirExchange::Input), 255,
              "full source cell");
        water.advanceTo(1);
        water.flow(16, access, period, {}, true);
        EQUAL(int(water.snapshot()->cells.fill(below)), 255,
              "one gravity step moves the full source fill");
        EQUAL(int(water.snapshot()->cells.fill(bottom)), 0,
              "the next cell cannot relay that water in the same second");
        EQUAL(int(water.snapshot()->cells.fill(neighbor)), 0,
              "other faces share the already spent source allowance");

        Reservoirs loaded(nullptr);
        loaded.setTopology(topology);
        loaded.restore(water.encode());
        loaded.wakeLocalBox(source, source, period);
        loaded.flow(16, access, period, {}, true);
        EQUAL(int(loaded.snapshot()->cells.fill(source)), 0,
              "reload and edits do not grant a second allowance");
        EQUAL(int(loaded.snapshot()->cells.fill(bottom)), 0,
              "reloading does not relay a newly wet cell early");

        drop = false;
        loaded.creditLocal(source, 255, ReservoirExchange::Input);
        loaded.advanceTo(2);
        loaded.flow(16, access, period, {}, true);
        const auto state = loaded.snapshot();
        const int left = state->cells.fill(west),
                  right = state->cells.fill(neighbor);
        CHECK(left > 0 && right > 0);
        EQUAL(left + right, Reservoirs::LocalUnitsPerSecond,
              "lateral exits share the source allowance across the seam");
        EQUAL(left + right + int(state->cells.fill(source)) +
                  state->cells.fill(below),
              510, "volume stays accounted for");
    }
}

TEST(liquid_water_cadence_limits_openings_across_frame_schedules) {
    constexpr int period = 32;
    constexpr TilePos source{period - 1, 16, 2};
    constexpr TilePos below{source.x, source.y - 1, source.z};
    for (const auto& topology : {SurfaceTopology::forTorus({period, period}),
                                 SurfaceTopology::forSphere(period)}) {
        const auto east =
            topology.canonicalTile(period, source.z, source.y).canonical;
        const auto access = [&](TilePos p) {
            return p == source || p == below || p == east
                       ? Reservoirs::CellAccess::Open
                       : Reservoirs::CellAccess::Blocked;
        };
        const auto run = [&](size_t workPerFrame) {
            Reservoirs water(nullptr);
            water.setTopology(topology);
            auto aperture = fluid::Profile::open();
            aperture.capacity = 112 / 255.f;
            aperture.openingArea[size_t(uint8_t(Face::PosY))] = .25f;
            water.setProfileQuery([&](TilePos p) {
                return p == below ? std::optional(aperture) : std::nullopt;
            });
            water.creditLocal(source, 255, ReservoirExchange::Input);
            for (uint64_t step = 1; step <= 3; ++step) {
                water.advanceTo(step);
                while (water.flow(workPerFrame, access, period, {}, true)) {
                }
                if (step == 1)
                    EQUAL(int(water.snapshot()->cells.fill(below)), 112,
                          "gravity fills the available receiving capacity "
                          "through an open face");
            }
            return water.snapshot();
        };
        const auto sparse = run(1), batched = run(32);
        for (const auto p : {source, below, east})
            EQUAL(sparse->cells.fill(p), batched->cells.fill(p),
                  "equal game time yields equal cell volume");

        const TilePos west{source.x - 1, source.y, source.z};
        Reservoirs lateral(nullptr);
        lateral.setTopology(topology);
        auto narrowSide = fluid::Profile::open();
        narrowSide.openingArea[size_t(uint8_t(Face::PosX))] = .25f;
        lateral.setProfileQuery([&](TilePos p) {
            return p == west ? std::optional(narrowSide) : std::nullopt;
        });
        lateral.creditLocal(source, 255, ReservoirExchange::Input);
        lateral.advanceTo(1);
        lateral.flow(16, [&](TilePos p) {
            return p == source || p == west ? Reservoirs::CellAccess::Open
                                             : Reservoirs::CellAccess::Blocked;
        }, period, {}, true);
        EQUAL(int(lateral.snapshot()->cells.fill(west)),
              Reservoirs::LocalUnitsPerSecond / 4,
              "the narrow sideways face still limits the transfer");
    }
}

TEST(liquid_crater_mouths_share_one_discharge_budget) {
    constexpr int period = 32;
    constexpr TilePos source{period - 1, 4, 2};
    for (const auto& topology : {SurfaceTopology::forTorus({period, period}),
                                 SurfaceTopology::forSphere(period)}) {
        const auto east =
            topology.canonicalTile(period, source.z, source.y).canonical;
        const TilePos west{source.x - 1, source.y, source.z};
        const TilePos south{source.x, source.y, source.z + 1};
        const std::array mouths{east, west, south};
        LavaFlow lava;
        constexpr int capacity = 200 * LavaFlow::Full;
        lava.define(1, {{source.y, 100}, {source.y + 1, 100}});
        for (const auto mouth : mouths) lava.connect(1, source, mouth, 0);
        LavaFlow::Access access{
            .canonical =
                [&](TilePos p) {
                    return topology.canonicalTile(p.x, p.z, p.y).canonical;
                },
            .capacity = [&](TilePos p) -> std::optional<int> {
                return p == source || p == east || p == west || p == south
                           ? LavaFlow::Full
                           : 0;
            },
            .water = [](TilePos) { return false; },
            .craterCell = [&](TilePos p) { return p == source; },
            .opening =
                [](TilePos, TilePos) {
                    return LavaFlow::Passage{0, LavaFlow::Full};
                },
            .solidify = [](TilePos, uint8_t) { return false; },
            .changed = [](TilePos, bool) {},
            .craterChanged = [](uint64_t) {}};
        lava.advance(1, 2, access);
        const int before = lava.crater(1)->remaining;
        EQUAL(capacity - before, LavaFlow::CraterUnitsPerSecond,
              "two mouths use the crater's whole allowance");
        LavaFlow reloaded;
        reloaded.restore(lava.encode());
        reloaded.advance(1, 16, access);
        EQUAL(reloaded.crater(1)->remaining, before,
              "a third mouth cannot spend again after a mid-step reload");
        reloaded.advance(2, 16, access);
        const int next = before - reloaded.crater(1)->remaining;
        CHECK(next > 0 && next <= LavaFlow::CraterUnitsPerSecond);
        for (const auto mouth : mouths) CHECK(reloaded.local(mouth) > 0);
    }
}
