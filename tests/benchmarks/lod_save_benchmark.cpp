// Headless measurement of distant-terrain patch builds against a real saved
// world: the same inputs gameplay's TerrainLodManager captures (world map,
// generated hydrology, water ledger, snow-free surfaces), without a window,
// GPU or audio device. Reports the cost of every patch of a static layout so
// the slow ones can be identified by spacing and position.
//
// Usage: lod_save_benchmark <save-directory> [quality] [view-distance]
#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "test_assets.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/lod/terrain_lod.hpp"
#include "world/save/world_map_codec.hpp"
#include "world/save/world_meta.hpp"

namespace {
struct Timed {
    double ms = 0;
    int spacing = 1;
    int x = 0, z = 0;
    size_t bytes = 0;
};
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: lod_save_benchmark <save-directory> [quality] "
                     "[view-distance]\n");
        return 2;
    }
    const std::filesystem::path dir = argv[1];
    const int quality = std::clamp(argc > 2 ? std::atoi(argv[2]) : 2, 0,
                                   TerrainLod::QualityCount - 1);

    test::FloraAssets assets;
    test::loadAllContent(assets);

    WorldMeta meta;
    meta.deserialize(FileIO::readJson((dir / "world.json").string()));
    World world =
        world_map_codec::decode(FileIO::readBytes(dir / "world_map.dat"));
    world.generatorVersion = meta.generatorVersion;
    std::printf("world=%dx%d regions version=%d\n", world.width, world.height,
                world.generatorVersion);
    const auto hydroStart = std::chrono::steady_clock::now();
    world.hydrology = GeneratedHydrology::build(
        world, {}, true, true, true, true, true, true, true, nullptr, {});
    std::printf("hydrology_build_ms=%.1f\n",
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - hydroStart)
                    .count());
    Reservoirs reservoirs(world.hydrology);
    {
        std::error_code ec;
        const auto path = dir / "water.dat";
        if (std::filesystem::exists(path, ec))
            reservoirs.restore(FileIO::readBytes(path));
    }
    const auto water = reservoirs.snapshot();
    std::printf("pools=%zu levels=%zu streams=%zu cells=%zu\n",
                water->pools.size(), water->levels.size(),
                water->streams.size(), water->cells.size());

    const auto& q = TerrainLod::Qualities[quality];
    const float viewDistance =
        argc > 3 ? float(std::atof(argv[3])) : q.viewDistance;
    const Vec3 eye{meta.camera ? meta.camera->position.x : 0.f,
                   meta.camera ? meta.camera->position.y : 0.f,
                   meta.camera ? meta.camera->position.z : 0.f};
    std::printf("camera=%.1f %.1f %.1f view=%.0f\n", eye.x, eye.y, eye.z,
                viewDistance);

    if (argc > 4 && std::string(argv[4]) == "capture_probe") {
        // Isolate what a region input costs: a full 5x5 halo capture against
        // one assembled from the shared per-region cache.
        const int side = 16;
        const unsigned rx0 = unsigned(eye.x) / 128, rz0 = unsigned(eye.z) / 128;
        auto probe = std::make_shared<SurfaceInputCache>();
        const auto t0 = std::chrono::steady_clock::now();
        for (int dz = 0; dz < side; ++dz)
            for (int dx = 0; dx < side; ++dx)
                (void)TerrainNeighborhood::capture(
                    world,
                    {unsigned(int(rx0) + dx) % unsigned(world.width),
                     unsigned(int(rz0) + dz) % unsigned(world.height)},
                    assets);
        const auto t1 = std::chrono::steady_clock::now();
        for (int dz = 0; dz < side; ++dz)
            for (int dx = 0; dx < side; ++dx)
                (void)probe->neighborhood(
                    world,
                    {unsigned(int(rx0) + dx) % unsigned(world.width),
                     unsigned(int(rz0) + dz) % unsigned(world.height)},
                    assets);
        const auto t2 = std::chrono::steady_clock::now();
        for (int dz = 0; dz < side; ++dz)
            for (int dx = 0; dx < side; ++dx)
                (void)probe->neighborhood(
                    world,
                    {unsigned(int(rx0) + dx) % unsigned(world.width),
                     unsigned(int(rz0) + dz) % unsigned(world.height)},
                    assets);
        const auto t3 = std::chrono::steady_clock::now();
        const auto ms = [](auto a, auto b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        std::printf(
            "capture_probe regions=%d plain_ms=%.1f cached_cold_ms=%.1f "
            "cached_hot_ms=%.1f\n",
            side * side, ms(t0, t1), ms(t1, t2), ms(t2, t3));
        size_t rockBytes = 0;
        const auto t4 = std::chrono::steady_clock::now();
        {
            LayersGenerator layers(world.genSettings, &assets);
            for (int dz = 0; dz < side; ++dz)
                for (int dx = 0; dx < side; ++dx) {
                    const auto& region =
                        world.regions[size_t(unsigned(int(rz0) + dz) %
                                             unsigned(world.height)) *
                                          world.width +
                                      unsigned(int(rx0) + dx) %
                                          unsigned(world.width)];
                    rockBytes += layers.get(region).size();
                }
        }
        const auto t5 = std::chrono::steady_clock::now();
        const auto t6 = std::chrono::steady_clock::now();
        std::printf("layers_ms=%.1f (layers=%zu)\n", ms(t4, t5), rockBytes);
        (void)t6;
        return 0;
    }

    auto layout = TerrainLod::select(
        world.width * 128, world.height * 128, eye, 1080,
        [&](const auto& p) { return p.spacing * q.pixelError; }, false,
        q.pixelError, q.exactRadius, std::nullopt, viewDistance,
        TerrainLod::wrapsExactly(world.width * 128, viewDistance)
            ? world.width * 128
            : 0,
        world.height * 128);
    if (argc > 4 && std::string(argv[4]) == "roots") {
        // Only the coarsest (root) patches: the resolution class that was by
        // far the slowest in the gameplay captures.
        const int root = TerrainLod::Cells * TerrainLod::RootSpacing;
        const int ring = argc > 5 ? std::atoi(argv[5]) : 1;
        layout.clear();
        const int bx = int(eye.x) / root, bz = int(eye.z) / root;
        for (int dz = -ring; dz <= ring; ++dz)
            for (int dx = -ring; dx <= ring; ++dx) {
                const int x =
                    int(WorldWrap::mod((bx + dx) * root, world.width * 128));
                int z = (bz + dz) * root;
                if (z < 0 || z >= world.height * 128) continue;
                layout.push_back({x, z, TerrainLod::RootSpacing, 0});
            }
    }
    std::printf("patches=%zu\n", layout.size());

    const auto inputs = std::make_shared<SurfaceInputCache>();
    std::atomic_bool cancelled{false};
    const int repeat = argc > 6 ? std::max(1, std::atoi(argv[6])) : 1;
    const bool nocache = argc > 7 && std::string(argv[7]) == "nocache";
    // CPU threads: the manager runs several patch jobs at once on the shared
    // pool, which is when the shared snapshot caches are contended.
    const int threads = argc > 8 ? std::max(1, std::atoi(argv[8])) : 1;
    std::vector<Timed> timings;
    timings.reserve(layout.size() * size_t(repeat));
    const auto started = std::chrono::steady_clock::now();
    size_t bytes = 0;
    std::mutex timingsMutex;
    for (int pass = 0; pass < repeat; ++pass) {
        double passMs = 0;
        std::atomic<size_t> next{0};
        std::atomic<size_t> passBytes{0};
        const auto begin = std::chrono::steady_clock::now();
        const auto worker = [&] {
            for (;;) {
                const size_t i = next.fetch_add(1);
                if (i >= layout.size()) return;
                const auto& p = layout[i];
                const auto start = std::chrono::steady_clock::now();
                SurfaceSampler sampler(
                    world, assets, nocache ? nullptr : inputs, nullptr,
                    SurfaceSampler::WaterDetail::Exact, water);
                const auto mesh = TerrainLod::build(p, sampler, cancelled,
                                                    q.materialMap, true);
                const double ms = std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - start)
                                      .count();
                passBytes += mesh.bytes();
                std::lock_guard<std::mutex> lock(timingsMutex);
                timings.push_back({ms, p.spacing, p.x, p.z, mesh.bytes()});
            }
        };
        std::vector<std::thread> pool;
        for (int t = 1; t < threads; ++t) pool.emplace_back(worker);
        worker();
        for (auto& t : pool) t.join();
        passMs = std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - begin)
                     .count();
        if (pass == 0) bytes = passBytes;
        std::printf("pass=%d total_ms=%.1f\n", pass, passMs);
    }
    const double total = std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    std::sort(timings.begin(), timings.end(),
              [](const Timed& a, const Timed& b) { return a.ms > b.ms; });
    struct rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    std::printf("total_ms=%.1f mean_ms=%.2f bytes_MiB=%.2f maxrss_MiB=%ld\n",
                total, total / double(timings.size()),
                double(bytes) / 1048576.0, usage.ru_maxrss / 1024);
    std::printf("slowest:\n");
    for (size_t i = 0; i < std::min<size_t>(12, timings.size()); ++i)
        std::printf("  %9.1fms spacing=%-3d patch %d,%d bytes=%zu\n",
                    timings[i].ms, timings[i].spacing, timings[i].x,
                    timings[i].z, timings[i].bytes);
    // Sum per spacing so a single bad resolution class is visible.
    std::vector<std::pair<int, std::pair<double, int>>> bySpacing;
    for (const auto& t : timings) {
        auto it =
            std::find_if(bySpacing.begin(), bySpacing.end(),
                         [&](const auto& e) { return e.first == t.spacing; });
        if (it == bySpacing.end()) {
            bySpacing.push_back({t.spacing, {t.ms, 1}});
            continue;
        }
        it->second.first += t.ms;
        ++it->second.second;
    }
    if (const auto* hydro = world.hydrology.get()) {
        const auto st = hydro->footprintStats();
        std::printf(
            "footprints hits=%llu shared=%llu produced=%llu evictions=%llu "
            "refused=%llu entries=%llu bytes_MiB=%.1f\n",
            (unsigned long long)st.hits, (unsigned long long)st.shared,
            (unsigned long long)st.produced, (unsigned long long)st.evictions,
            (unsigned long long)st.refused, (unsigned long long)st.cacheEntries,
            double(st.cacheBytes) / 1048576.0);
        std::printf(
            "surveys lake=%llu/%.1fms ocean=%llu/%.1fms "
            "connected=%llu/%.1fms\n",
            (unsigned long long)st.lakeSurveys, double(st.lakeNanos) / 1e6,
            (unsigned long long)st.oceanSurveys, double(st.oceanNanos) / 1e6,
            (unsigned long long)st.connectedSurveys,
            double(st.connectedNanos) / 1e6);
    }
    std::sort(bySpacing.begin(), bySpacing.end());
    for (const auto& [spacing, sum] : bySpacing)
        std::printf("spacing=%-3d patches=%-4d total_ms=%.1f mean_ms=%.2f\n",
                    spacing, sum.second, sum.first,
                    sum.first / double(sum.second));
    return 0;
}
