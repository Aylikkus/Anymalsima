// Headless timing for the falling-tree lifecycle: the physics step while a
// huge trunk is in contact with terrain, and the settlement slices that turn
// the moving wood back into tiles. No device, GPU or runtime assets.
//
//   build/tests/falling_benchmark [log|slab] [length] [width] [fracture]
//
// `log` lays a trunk of `length` x `width` x `width` cells on its side (local
// up horizontal), like a tipped redwood. `slab` drops a flat pancake. The
// fracture value is joules per hardness; the default disables damage.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

#include "test_assets.hpp"
#include "world/editing/terrain_edit_tracker.hpp"
#include "world/editing/world_editor.hpp"
#include "world/physics/falling_payload.hpp"

namespace {

using Clock = std::chrono::steady_clock;
double ms(Clock::duration d) {
    return std::chrono::duration<double, std::milli>(d).count();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::string mode = argc > 1 ? argv[1] : "log";
        const bool log = mode != "slab";
        const int length = argc > 2 ? std::stoi(argv[2]) : 100;
        const int width = argc > 3 ? std::stoi(argv[3]) : 8;
        const double fracture = argc > 4 ? std::stod(argv[4]) : 1e12;
        if (length <= 0 || width <= 0)
            throw std::runtime_error("length and width must be positive");

        test::Assets assets;
        World world{};
        Region region = test::regionAt(31);
        LocationGenerator generator;
        ThreadPool pool(8);
        ChunkMesher mesher{assets};
        ChunkManager chunks(generator, pool, &mesher, world, &assets);
        SunLightPropagator sunlight{chunks, assets.getStorage<Block>(), pool};

        const int spanX = length + 32;
        const int spanZ = width + 32;
        const int chunksX = (spanX + 15) / 16;
        const int chunksZ = (spanZ + 15) / 16;
        for (int z = 0; z < chunksZ; ++z)
            for (int x = 0; x < chunksX; ++x)
                for (unsigned y = 0; y < 2; ++y) {
                    const ChunkCoord c{unsigned(x), y, unsigned(z)};
                    chunks.registerChunk(c, {0, 0, 0}, &region);
                    chunks.request(c);
                }
        for (int i = 0; i < 10000 && chunks.hasGenerationWork(); ++i) {
            chunks.update();
            if (!pool.wait_for(std::chrono::seconds(5)))
                throw std::runtime_error("generation timed out");
        }
        // One flat floor layer at local Y=4.
        chunks.forEachReady([&](const ChunkCoord& c, Chunk& chunk) {
            test::fill(chunk);
            if (c.y != 0) return;
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x) chunk.tiles[z][4][x].block_id = 1;
        });

        WorldEditor editor{chunks, &sunlight, assets.getStorage<Block>()};
        TerrainEdits edits;
        TerrainEditTracker tracker{chunks, edits, false};
        tracker.watch(editor);
        falling::Simulation sim{chunks, editor, assets.getStorage<Block>()};
        sim.requestSlab = [&](const ChunkCoord& coord) {
            if (!chunks.isRegistered(coord))
                chunks.registerChunk(coord, {0, 0, 0}, &region);
            chunks.request(coord);
            return true;
        };
        sim.setFractureJoulesPerHardness(fracture);

        falling::Payload payload;
        payload.density = 600;
        payload.trunk = log;
        payload.species = "trees.redwood";
        if (log) {
            for (int y = 0; y < length; ++y)
                for (int z = 0; z < width; ++z)
                    for (int x = 0; x < width; ++x)
                        payload.cells.push_back({x, y, z, 1});
        } else {
            for (int y = 0; y < 2; ++y)
                for (int z = 0; z < width; ++z)
                    for (int x = 0; x < length; ++x)
                        payload.cells.push_back({x, y, z, 1});
        }
        falling::Spawn spawn;
        spawn.position = {10, 24, 10};
        if (log)
            spawn.rotation =
                physics::Quat::axisAngle({0, 0, 1}, -std::numbers::pi / 2);
        const auto id = sim.spawn(std::move(payload), spawn);
        if (!id) throw std::runtime_error("cannot spawn the payload");
        const size_t payloadCells = sim.payload(id)->cells.size();

        std::vector<double> frames;
        double settleMs = 0;
        double worstMs = 0;
        int worstStep = -1;
        size_t previousPlaced = 0;
        physics::Pose lastPose{};
        int settleFrames = 0;
        for (int step = 0; step < 1800 && sim.active(); ++step) {
            if (const auto pose = sim.meshPose(id)) lastPose = *pose;
            const auto start = Clock::now();
            sim.update(1. / 60.);
            const auto elapsed = ms(Clock::now() - start);
            if (elapsed > worstMs) {
                worstMs = elapsed;
                worstStep = step;
            }
            // Pump streaming outside the measured falling work, like the game
            // frame does after its physics update.
            chunks.update();
            pool.wait_for(std::chrono::milliseconds(0));
            frames.push_back(elapsed);
            const auto placed = sim.counters().depositPlaced;
            if (placed != previousPlaced) {
                previousPlaced = placed;
                settleMs = std::max(settleMs, elapsed);
                ++settleFrames;
            }
        }
        if (frames.empty()) throw std::runtime_error("no frames");
        const auto trackerStart = Clock::now();
        tracker.update();
        const auto trackerMs = ms(Clock::now() - trackerStart);
        std::vector<double> sorted = frames;
        std::sort(sorted.begin(), sorted.end());
        const double total = std::accumulate(frames.begin(), frames.end(), 0.0);
        const auto& counters = sim.counters();
        std::cout << "mode=" << (log ? "log" : "slab")
                  << " cells=" << payloadCells << " frames=" << frames.size()
                  << " total_ms=" << total
                  << " mean_ms=" << total / double(frames.size())
                  << " p95_ms=" << sorted[size_t(sorted.size() * .95)]
                  << " worst_ms=" << sorted.back()
                  << " worst_step=" << worstStep
                  << " settle_frames=" << settleFrames
                  << " settle_worst_ms=" << settleMs
                  << " settled=" << sim.settled(id)
                  << " deposits=" << counters.depositPlaced
                  << " deferred=" << counters.depositDeferred
                  << " solid=" << counters.depositSolid
                  << " contacts=" << counters.contacts
                  << " strikes=" << counters.strikes
                  << " removed=" << counters.removed
                  << " tracker_ms=" << trackerMs << " columns=" << edits.size()
                  << " pose_y=" << lastPose.position.y
                  << " up_y=" << lastPose.rotation.rotate({0, 1, 0}).y << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "falling_benchmark: " << e.what() << '\n';
        return 1;
    }
}
