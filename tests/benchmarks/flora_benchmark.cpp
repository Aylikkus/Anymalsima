// Headless measurement of the production plant simulation (`FloraSimulation`).
// Loads real generated chunks and plant layers through `ChunkManager`, then
// advances the clock the way gameplay does and reports the main-thread cost of
// one update. No window, GPU or audio device is needed.
//
// Usage: flora_benchmark [days_per_update] [updates] [chunk_side]
//
// `days_per_update` is how far the world clock moves between two updates; at
// 1x speed it is 1/4320 of a day per 1/60 s frame, and accelerated clocks
// move it further.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <vector>

#include "flora_assets.hpp"
#include "test_assets.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/climate/world_clock.hpp"
#include "world/consts.hpp"
#include "world/editing/terrain_edits.hpp"
#include "world/flora/flora_simulation.hpp"
#include "world/flora/grass.hpp"
#include "world/generation/location_generator.hpp"
#include "world/save/terrain_edits_codec.hpp"
#include "world/save/world_meta.hpp"
#include "world/sky/sky_height_map.hpp"

namespace {
World meadowWorld(int width, int height) {
    World world{};
    world.width = width;
    world.height = height;
    world.genSettings.width = width;
    world.genSettings.height = height;
    world.genSettings.height_seed = 1234;
    world.genSettings.feature_seed = 5678;
    world.regions.resize(size_t(width) * height);
    for (int z = 0; z < height; ++z)
        for (int x = 0; x < width; ++x) {
            auto& r = world.regions[size_t(z) * width + x];
            r = test::regionAt(SEA_LEVEL_Y + 24);
            r.coord = {unsigned(x), unsigned(z)};
            r.land = LandType::PLAINS;
            r.biome = BiomeType::TEMPERATE;
            r.vegetation = VegetationType::GRASS;
            r.humidity = .65f;
            r.temperature_c = 16;
        }
    return world;
}
}  // namespace

int main(int argc, char** argv) {
    const double daysPerUpdate = argc > 1 ? std::atof(argv[1]) : 0.02;
    const int updates = argc > 2 ? std::atoi(argv[2]) : 400;
    const int side = argc > 3 ? std::atoi(argv[3]) : 4;

    test::FloraAssets assets;
    test::loadAllContent(assets);
    World world = meadowWorld(side + 2, side + 2);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    LocationGenerator generator;
    ThreadPool pool{4};
    ChunkMesher mesher{assets};
    ChunkManager chunks{generator, pool, &mesher, world, &assets};
    TerrainEdits skyEdits;
    chunks.setTerrainEdits(skyEdits);

    const auto registerColumn = [&](unsigned cx, unsigned cz) {
        const auto& region = world.regions[(cz / 8) * world.width + cx / 8];
        for (unsigned y = 0; y < Y_CHUNKS; ++y) {
            const ChunkCoord c{cx, y, cz};
            chunks.registerChunk(c, {(cx / 8) * 8, 0, (cz / 8) * 8}, &region);
            chunks.request(c);
        }
    };
    const auto pump = [&] {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(120);
        do {
            chunks.update();
            if (!pool.wait_for(std::chrono::seconds(10))) continue;
            chunks.update();
        } while (chunks.hasGenerationWork() &&
                 std::chrono::steady_clock::now() < deadline);
    };

    const auto generationStart = std::chrono::steady_clock::now();
    for (int cz = 0; cz < side; ++cz)
        for (int cx = 0; cx < side; ++cx) registerColumn(cx, cz);
    pump();
    std::printf("generation_ms=%.2f natural_soil_columns_saved=%zu\n",
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - generationStart)
                    .count(),
                skyEdits.snapshot()->soils.size());

    SkyHeightMap skyMap(chunks, skyEdits, assets.getStorage<Block>(), pool);
    for (int cz = 0; cz < side; ++cz)
        for (int cx = 0; cx < side; ++cx) skyMap.request(cx, cz);
    {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(120);
        do {
            chunks.update();
            skyMap.update();
            if (!pool.wait_for(std::chrono::seconds(10))) continue;
        } while (!skyMap.isIdle() &&
                 std::chrono::steady_clock::now() < deadline);
    }

    size_t roots = 0, plants = 0, ready = 0;
    chunks.forEachReady([&](const ChunkCoord& c, Chunk&) {
        ++ready;
        if (const auto layer = chunks.flora(c)) {
            ++roots;
            plants += layer->instances.size();
        }
    });
    std::printf("ready_chunks=%zu flora_layers=%zu plants=%zu anyLarge=%d\n",
                ready, roots, plants, int(chunks.floraSpecies().anyLarge()));

    size_t patches = 0;
    const auto start = std::chrono::steady_clock::now();
    chunks.forEachReady([&](const ChunkCoord& c, Chunk& chunk) {
        for (int x = 0; x < 16; x++)
            for (int z = 0; z < 16; z++)
                for (int y = 0; y < 16; y++) {
                    const auto& tile = chunk.tiles[z][y][x];
                    if (!tile.coverDensity()) continue;
                    TilePos p{int(c.x) * 16 + x, int(c.y) * 16 + y,
                              int(c.z) * 16 + z};
                    auto patch =
                        grass::at(chunks.floraSpecies(), world, p.x, p.y, p.z,
                                  tile, nullptr, 0, chunks.supportQuality(p));
                    if (!patch.rule) continue;
                    ++patches;
                    skyEdits.setGrass(
                        p, grass::Event{grass::State::Cut, patch.rule->site.id,
                                        tile.block_id, tile.cover,
                                        tile.coverDensity(), 100});
                }
    });
    auto bytes = terrain_edits_codec::encode(*skyEdits.snapshot());
    std::printf("grass_patches=%zu save_bytes=%zu cut_and_encode_ms=%.2f\n",
                patches, bytes.size(),
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count());
    FloraSimulation simulation(chunks, assets, world, skyMap);
    simulation.setGrassEdits(&skyEdits);
    double today = 100;
    // Warm up: resolve every layer once.
    for (int i = 0; i < 64; ++i) {
        simulation.update(today);
        today += daysPerUpdate;
    }

    std::vector<double> samples;
    samples.reserve(size_t(updates));
    for (int i = 0; i < updates; ++i) {
        const auto start = std::chrono::steady_clock::now();
        simulation.update(today);
        samples.push_back(std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - start)
                              .count());
        today += daysPerUpdate;
    }
    std::sort(samples.begin(), samples.end());
    const double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
    std::printf(
        "days_per_update=%.6f updates=%d mean_ms=%.3f median_ms=%.3f "
        "p95_ms=%.3f max_ms=%.3f\n",
        daysPerUpdate, updates, sum / double(samples.size()),
        samples[samples.size() / 2], samples[samples.size() * 95 / 100],
        samples.back());
    std::printf("flora_update_us_per_layer=%.1f\n",
                sum * 1000.0 / double(samples.size()) /
                    double(std::max<size_t>(1, roots)));
    // Measure explicit ratings separately so the base timings still refer
    // to untouched soil. Rate one exposed layer across the loaded area.
    const auto before =
        terrain_edits_codec::encode(*skyEdits.snapshot()).size();
    const auto editStart = std::chrono::steady_clock::now();
    size_t rated = 0;
    for (int cz = 0; cz < side; ++cz)
        for (int cx = 0; cx < side; ++cx) {
            const auto columns = chunks.generatedColumns(cx, cz);
            if (!columns) continue;
            for (int i = 0; i < 256; ++i) {
                const TilePos p{cx * 16 + i % 16, columns->columns[i].surface_y,
                                cz * 16 + i / 16};
                rated += chunks.setSoilQuality(p, 75);
            }
        }
    const auto after = terrain_edits_codec::encode(*skyEdits.snapshot()).size();
    std::printf(
        "rated_blocks=%zu added_save_bytes=%zu rate_and_encode_ms=%.2f\n",
        rated, after - before,
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - editStart)
            .count());
    return 0;
}
