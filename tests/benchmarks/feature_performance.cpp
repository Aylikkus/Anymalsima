// CPU performance, allocation and stress harness for data-driven features.
// Set ANYM_MEASURE=1 to report generation and hydrology phase timings.
//   feature_performance --sphere [side] [seed]
//   feature_performance --creation [side] [seed] [runs]
//   feature_performance --check
//   feature_performance --report [repeats] [--stress-only]
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(__linux__)
#include <ctime>
#endif
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/chunk/chunk.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/features/load.hpp"
#include "world/generation/layers_generator.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generation_task.hpp"
#include "world/generation/world_generator.hpp"
#include "world/lod/terrain_lod.hpp"
#include "world/preview/preview_build.hpp"
#include "world/save/world_meta.hpp"

#if defined(__linux__)
namespace {
std::atomic<uint64_t> allocationCount{0};
std::atomic<uint64_t> allocationBytes{0};
}  // namespace
void* operator new(std::size_t size) {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    allocationBytes.fetch_add(size, std::memory_order_relaxed);
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    allocationBytes.fetch_add(size, std::memory_order_relaxed);
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    allocationBytes.fetch_add(size, std::memory_order_relaxed);
    return std::malloc(size ? size : 1);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    allocationBytes.fetch_add(size, std::memory_order_relaxed);
    return std::malloc(size ? size : 1);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void* operator new(std::size_t size, std::align_val_t align) {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    allocationBytes.fetch_add(size, std::memory_order_relaxed);
    void* p = nullptr;
    if (posix_memalign(&p, std::size_t(align), size ? size : 1) == 0) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size, std::align_val_t align) {
    return ::operator new(size, align);
}
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}
#endif

namespace {
using Clock = std::chrono::steady_clock;
constexpr const char* Root = ASSET_ROOT;

struct Allocation {
    uint64_t count = 0;
    uint64_t bytes = 0;
    Allocation delta(const Allocation& before) const {
        return {count - before.count, bytes - before.bytes};
    }
};
Allocation allocations() {
#if defined(__linux__)
    return {allocationCount.load(std::memory_order_relaxed),
            allocationBytes.load(std::memory_order_relaxed)};
#else
    return {};
#endif
}

uint64_t peakRssBytes() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmHWM:", 0) == 0) {
            std::istringstream in(line.substr(6));
            uint64_t kb = 0;
            in >> kb;
            return kb * 1024ull;
        }
    }
    return 0;
}

uint64_t currentRssBytes() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            std::istringstream in(line.substr(6));
            uint64_t kb = 0;
            in >> kb;
            return kb * 1024ull;
        }
    }
    return 0;
}

struct Sample {
    double ms = 0;
    double cpuMs = 0;
    Allocation allocation;
};

uint64_t processCpuNanos() {
#if defined(__linux__)
    timespec ts{};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0)
        return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
#endif
    return 0;
}

template <typename F>
Sample measure(F&& function) {
    const auto before = allocations();
    const auto cpuStart = processCpuNanos();
    const auto start = Clock::now();
    function();
    const auto end = Clock::now();
    const auto cpuEnd = processCpuNanos();
    const auto after = allocations();
    return {
        std::chrono::duration<double, std::milli>(end - start).count(),
        double(cpuEnd - cpuStart) / 1e6,
        after.delta(before),
    };
}

double median(std::vector<double> values) {
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    return values.size() % 2 ? values[middle]
                             : (values[middle - 1] + values[middle]) / 2;
}

double standardDeviation(const std::vector<double>& values) {
    if (values.size() < 2) return 0;
    double mean = 0;
    for (double value : values) mean += value;
    mean /= double(values.size());
    double sum = 0;
    for (double value : values) sum += (value - mean) * (value - mean);
    return std::sqrt(sum / double(values.size() - 1));
}

void reportSeries(const std::string& name, const std::vector<Sample>& samples,
                  const std::string& unit = "ms", uint64_t work = 0) {
    std::vector<double> values, cpuValues;
    uint64_t allocationsMin = UINT64_MAX, allocationsMax = 0;
    uint64_t bytesMin = UINT64_MAX, bytesMax = 0;
    for (const auto& sample : samples) {
        values.push_back(sample.ms);
        cpuValues.push_back(sample.cpuMs);
        allocationsMin = std::min(allocationsMin, sample.allocation.count);
        allocationsMax = std::max(allocationsMax, sample.allocation.count);
        bytesMin = std::min(bytesMin, sample.allocation.bytes);
        bytesMax = std::max(bytesMax, sample.allocation.bytes);
    }
    std::sort(values.begin(), values.end());
    double mean = 0;
    for (double value : values) mean += value;
    mean /= double(values.size());
    double cpuMean = 0;
    for (double value : cpuValues) cpuMean += value;
    cpuMean /= double(cpuValues.size());
    const double cpuMedian = median(cpuValues);
    const double cpuSd = standardDeviation(cpuValues);
    std::printf(
        "metric %-34s n=%zu median=%.3f mean=%.3f sd=%.3f min=%.3f "
        "max=%.3f cpu_median=%.3f cpu_mean=%.3f cpu_sd=%.3f unit=%s work=%llu "
        "alloc=[%llu..%llu] bytes=[%llu..%llu]\n",
        name.c_str(), samples.size(), median(values), mean,
        standardDeviation(values), values.front(), values.back(), cpuMedian,
        cpuMean, cpuSd, unit.c_str(), (unsigned long long)work,
        (unsigned long long)allocationsMin, (unsigned long long)allocationsMax,
        (unsigned long long)bytesMin, (unsigned long long)bytesMax);
}

struct Workload {
    const char* name;
    WorldShape shape;
    uint64_t seed;
    int size;
    int chunks[4][3];
};

constexpr Workload Workloads[] = {
    {"T8",
     WorldShape::Torus,
     20261212,
     8,
     {{0, 0, 0}, {0, 23, 0}, {4, 29, 60}, {63, 63, 63}}},
    {"S8",
     WorldShape::SphereOctahedral,
     20261212,
     8,
     {{0, 0, 0}, {0, 33, 0}, {4, 33, 4}, {63, 63, 63}}},
    {"T64",
     WorldShape::Torus,
     20261212,
     64,
     {{236, 8, 28}, {180, 30, 12}, {268, 31, 60}, {292, 25, 108}}},
    {"S64",
     WorldShape::SphereOctahedral,
     20261212,
     64,
     {{60, 8, 12}, {460, 23, 36}, {412, 24, 44}, {284, 36, 52}}},
};

WorldGenSettings settingsFor(const Workload& workload) {
    auto settings = WorldGenSettings::fromSeed(workload.seed);
    settings.width = settings.height = workload.size;
    settings.setShape(workload.shape);
    return settings;
}

struct Loaded {
    test::FloraAssets assets;
    std::shared_ptr<const features::Catalog> catalog;
};

void loadContent(test::FloraAssets& assets) {
    test::loadAllContent(assets);
    assets.loadContent<Material>("materials/weather.json");
    assets.loadContent<Block>("blocks/weather.json");
}

void loadCatalog(Loaded& loaded) {
    features::loadCatalog(
        loaded.assets,
        FileIO::readJson(std::string(Root) + "/assets/definitions.json")
            .at("data"),
        Root);
    loaded.catalog = loaded.assets.getCatalog<features::Catalog>();
}

World generateWorld(const Loaded& loaded, const Workload& workload) {
    const auto settings = settingsFor(workload);
    const auto never = [] { return false; };
    return WorldGenerator{}.generate(
        settings, const_cast<test::FloraAssets*>(&loaded.assets), never, {},
        loaded.catalog);
}

uint8_t materialBlock(const Loaded& loaded, const char* key) {
    const auto& blocks = loaded.assets.getStorage<Block>();
    const auto found = blocks.indexByName.find(key);
    return found == blocks.indexByName.end() ? 0
                                             : blocks.items[found->second].id;
}

struct ChunkInputs {
    TerrainNeighborhood halo;
    std::vector<RegionLayer> stack;
    SoilProfile soil;
    ChunkColumnInputs columns;
};

ChunkInputs chunkInputs(const World& world, const Loaded& loaded,
                        const ChunkCoord& chunk) {
    const Vec2u region{chunk.x / CHUNKS_PER_REGION,
                       chunk.z / CHUNKS_PER_REGION};
    auto halo = TerrainNeighborhood::capture(world, region, loaded.assets);
    const auto columns = TerrainSampler(halo).columns(chunk.x, chunk.z);
    const auto& r = world.regions.at(size_t(region.y) * world.width + region.x);
    LayersGenerator layers(world.genSettings, &loaded.assets,
                           world.featureContext.get());
    auto stack = layers.get(r);
    auto soil =
        SoilGenerator::select(r, loaded.assets, world.genSettings.feature_seed,
                              world.featureContext.get());
    return {std::move(halo), std::move(stack), soil, columns};
}

void generateChunk(const World& world, const Loaded& loaded,
                   const ChunkInputs& inputs, const ChunkCoord& chunk,
                   Chunk& result) {
    const Vec2u region{chunk.x / CHUNKS_PER_REGION,
                       chunk.z / CHUNKS_PER_REGION};
    const auto& r = world.regions.at(size_t(region.y) * world.width + region.x);
    uint8_t ice = materialBlock(loaded, "blocks.ice");
    uint8_t snow = materialBlock(loaded, "blocks.snow");
    if (loaded.catalog && loaded.catalog->worldMaterials) {
        ice = loaded.catalog->worldMaterials->frozenWaterBlock;
        snow = loaded.catalog->worldMaterials->snowDepositBlock;
    }
    LocationGenerator{}.generateChunk(
        result, chunk,
        {region.x * CHUNKS_PER_REGION, 0, region.y * CHUNKS_PER_REGION}, r,
        inputs.stack, inputs.soil, &inputs.columns, ice, snow);
}

void measureSampling(const Loaded& loaded, const Workload& workload,
                     const World& world) {
    std::vector<ChunkCoord> chunks;
    for (const auto& c : workload.chunks)
        chunks.push_back({unsigned(c[0]), unsigned(c[1]), unsigned(c[2])});

    // Cold production path: fresh halo, fresh sampler and one columns() call,
    // matching the exporter and chunk workers. Also count allocations for a
    // second call on the same sampler to isolate per-run cache growth.
    std::vector<Sample> columnsCold;
    std::vector<Sample> columnsWarm;
    for (const auto& chunk : chunks) {
        const Vec2u region{chunk.x / CHUNKS_PER_REGION,
                           chunk.z / CHUNKS_PER_REGION};
        const auto halo =
            TerrainNeighborhood::capture(world, region, loaded.assets);
        ChunkColumnInputs columns;
        for (int repeat = 0; repeat < 3; ++repeat) {
            const auto coldAlloc = allocations();
            const auto cpuStart = processCpuNanos();
            const auto coldStart = Clock::now();
            TerrainSampler sampler(halo);
            const auto afterCtor = Clock::now();
            columns = sampler.columns(chunk.x, chunk.z);
            const auto after = Clock::now();
            const auto cpuEnd = processCpuNanos();
            const auto delta = allocations().delta(coldAlloc);
            columnsCold.push_back(
                {std::chrono::duration<double, std::milli>(after - coldStart)
                     .count(),
                 double(cpuEnd - cpuStart) / 1e6, delta});
            if (std::getenv("ANYM_BENCH_VERBOSE") && repeat == 0)
                std::printf(
                    "ctor call chunk=%u,%u,%u ctor_ms=%.3f call_ms=%.3f\n",
                    chunk.x, chunk.y, chunk.z,
                    std::chrono::duration<double, std::milli>(afterCtor -
                                                              coldStart)
                        .count(),
                    std::chrono::duration<double, std::milli>(after - afterCtor)
                        .count());
        }
        {
            const auto warmAlloc = allocations();
            const auto cpuStart = processCpuNanos();
            const auto warmStart = Clock::now();
            TerrainSampler sampler(halo);
            const auto again = sampler.columns(chunk.x, chunk.z);
            const auto warmEnd = Clock::now();
            const auto cpuEnd = processCpuNanos();
            columnsWarm.push_back(
                {std::chrono::duration<double, std::milli>(warmEnd - warmStart)
                     .count(),
                 double(cpuEnd - cpuStart) / 1e6,
                 allocations().delta(warmAlloc)});
            CHECK(again.columns[0].surface_y == columns.columns[0].surface_y);
        }
    }
    if (std::getenv("ANYM_BENCH_VERBOSE"))
        for (size_t i = 0; i < columnsCold.size(); ++i)
            std::printf("detail %s columns chunk=%zu ms=%.3f alloc=%llu\n",
                        workload.name, i / 3, columnsCold[i].ms,
                        (unsigned long long)columnsCold[i].allocation.count);
    reportSeries(std::string(workload.name) + "/columns/chunk", columnsCold,
                 "ms", 256);
    reportSeries(std::string(workload.name) + "/columns/chunk+warm",
                 columnsWarm, "ms", 256);

    // Repeated call on the same sampler isolates allocations after cache
    // priming; production reuses a sampler for a region.
    {
        const Vec2u region{chunks[0].x / CHUNKS_PER_REGION,
                           chunks[0].z / CHUNKS_PER_REGION};
        const auto halo =
            TerrainNeighborhood::capture(world, region, loaded.assets);
        TerrainSampler sampler(halo);
        const auto& columns = sampler.columns(chunks[0].x, chunks[0].z);
        (void)columns;
        std::vector<Sample> repeats;
        for (int i = 0; i < 3; ++i)
            repeats.push_back(measure([&] {
                volatile int y = sampler.columns(chunks[0].x, chunks[0].z)
                                     .columns[0]
                                     .surface_y;
                (void)y;
            }));
        reportSeries(std::string(workload.name) + "/columns/repeat", repeats,
                     "ms", 256);
    }

    // Direct chunk fill from prepared inputs.
    std::vector<ChunkInputs> prepared;
    prepared.reserve(chunks.size());
    for (const auto& chunk : chunks)
        prepared.push_back(chunkInputs(world, loaded, chunk));
    std::vector<Sample> chunkSamples;
    Chunk result;
    for (int repeat = 0; repeat < 3; ++repeat)
        for (size_t i = 0; i < chunks.size(); ++i)
            chunkSamples.push_back(measure([&] {
                generateChunk(world, loaded, prepared[i], chunks[i], result);
            }));
    reportSeries(std::string(workload.name) + "/chunk/generate", chunkSamples,
                 "ms", 4096);

    // Surface sampling and LOD patches over the first sampled chunk. The root
    // patch lattice is 32 * 8 = 256 tiles; choose a patch anchored on the
    // site region so it includes terrain and feature shapes.
    {
        auto cache = std::make_shared<SurfaceInputCache>(256);
        SurfaceSampler sampler(world, loaded.assets, cache);
        const ChunkCoord& site = chunks[0];
        const int tileX = int(site.x) * Chunk::SIZE_X;
        const int tileZ = int(site.z) * Chunk::SIZE_Z;
        std::vector<Sample> surfaceSamples;
        for (int i = 0; i < 3; ++i)
            surfaceSamples.push_back(measure([&] {
                volatile int y = sampler.height(tileX + i * 7, tileZ + i * 11);
                (void)y;
            }));
        reportSeries(std::string(workload.name) + "/surface/column",
                     surfaceSamples, "ms", 1);
        const TerrainLod::Patch patch{
            (tileX / TerrainLod::Cells) * TerrainLod::Cells,
            (tileZ / TerrainLod::Cells) * TerrainLod::Cells, 1, 0};
        const std::atomic_bool cancelled{false};
        std::vector<Sample> lodSamples;
        for (int i = 0; i < 4; ++i) {
            TerrainLod::Mesh mesh;
            lodSamples.push_back(measure([&] {
                mesh = TerrainLod::build(patch, sampler, cancelled,
                                         TerrainLod::Cells * 2, false, false,
                                         false, true);
            }));
        }
        reportSeries(std::string(workload.name) + "/lod/patch", lodSamples,
                     "ms", 32 * 32);
    }

    // Creation overview CPU atlas at 256 px, the same API as preview_baseline.
    {
        preview_build::AtlasInput input;
        input.world = &world;
        input.assets = const_cast<test::FloraAssets*>(&loaded.assets);
        input.featureSeed = uint32_t(world.genSettings.feature_seed);
        input.featureContext = world.featureContext;
        preview_atlas::Input request;
        const int longSide = std::max(world.width, world.height);
        request.pixelWidth = 256 * world.width / longSide;
        request.pixelHeight = 256 * world.height / longSide;
        const auto never = [] { return false; };
        std::vector<Sample> previewSamples;
        for (int i = 0; i < 3; ++i)
            previewSamples.push_back(measure([&] {
                preview_build::AtlasInput copy = input;
                copy.world = &world;
                auto output =
                    preview_build::buildAtlasFrame(copy, request, never);
                CHECK(output.success);
            }));
        reportSeries(std::string(workload.name) + "/preview/atlas",
                     previewSamples, "ms", 256 * 256);
    }
}

std::shared_ptr<const features::Catalog> addInactiveFeatures(
    const Loaded& loaded, int count) {
    std::vector<features::Definition> definitions;
    for (const auto& text : loaded.catalog->snapshot)
        definitions.push_back(features::parse("shipped.json", text));
    for (int i = 0; i < count; ++i) {
        const auto id = "mod:inactive_" + std::to_string(i);
        definitions.push_back(features::parse(
            id + ".json",
            R"({"schema_version":1,"id":")" + id +
                R"(","placement":[{"topology":"torus","stage":"regional","strategy":"per_region","when":{"field":"water_distance","gte":1000000}},{"topology":"sphere","stage":"regional","strategy":"per_region","when":{"field":"water_distance","gte":1000000}}]})"));
    }
    return features::compile(std::move(definitions), &loaded.assets);
}
std::shared_ptr<const features::Catalog> addDenseEffects(const Loaded& loaded,
                                                         int channels) {
    std::vector<features::Definition> definitions;
    for (const auto& text : loaded.catalog->snapshot)
        definitions.push_back(features::parse("shipped.json", text));
    const int owners = 4;
    for (int owner = 0; owner < owners; ++owner) {
        std::string effects;
        auto append = [&](const std::string& effect) {
            if (!effects.empty()) effects += ",";
            effects += effect;
        };
        for (int slot = 0; slot < channels / owners; ++slot) {
            const int c = owner * (channels / owners) + slot;
            const auto channel = "mod:dense_channel_" + std::to_string(c);
            append(R"({"op":"region_weight","priority":)" + std::to_string(c) +
                   R"(,"channel":")" + channel + R"(","fade":)" +
                   std::to_string(12 + c) + R"(,"warp":)" +
                   std::to_string(c % 5) + R"(,"salt":)" +
                   std::to_string(700000 + c) + "}");
        }
        if (owner == 0) {
            for (int c = 0; c < 7; ++c) {
                const auto channel = "mod:dense_channel_" + std::to_string(c);
                append(
                    R"({"op":"surface_patch","priority":)" +
                    std::to_string(200 + c) + R"(,"channel":")" + channel +
                    R"(","role":"ash","min_weight":0.1,"noise":{"scale":)" +
                    std::to_string(5 + c) + R"(,"salt":)" +
                    std::to_string(800000 + c) +
                    R"(,"weight":0.68},"detail":{"salt":)" +
                    std::to_string(900000 + c) +
                    R"(,"weight":0.32},"threshold":{"base":0.2,"span":0.1}})");
            }
        }
        // Every feature references channels from all owners so the dense
        // overlapping effects exercise cross-feature blending. Each feature
        // stays at the schema's 32-operation limit.
        for (int c = 0; c < channels; ++c) {
            if (c >= (owner == 0 ? 17 : 24)) break;
            const auto channel = "mod:dense_channel_" + std::to_string(c);
            const auto priority = std::to_string(100 + owner * channels + c);
            append(R"({"op":"quality_cap","priority":)" + priority +
                   R"(,"channel":")" + channel + R"(","cap":)" +
                   std::to_string(25 + (c + owner) % 50) + "}");
        }
        const auto id = "mod:dense_" + std::to_string(owner);
        definitions.push_back(features::parse(
            id + ".json",
            R"({"schema_version":1,"id":")" + id +
                R"(","tags":["vegetation"],"materials":{"ash":"blocks.ash"},"effects":[)" +
                effects +
                R"(],"placement":[{"topology":"torus","stage":"regional","strategy":"per_region","priority":)" +
                std::to_string(-50 + owner) +
                R"(,"when":{"field":"land","in":["plains","hills"]}},{"topology":"sphere","stage":"regional","strategy":"per_region","priority":)" +
                std::to_string(-50 + owner) +
                R"(,"when":{"field":"land","in":["plains","hills"]}}]})"));
    }
    return features::compile(std::move(definitions), &loaded.assets);
}

void runStress(Loaded& loaded, int repeats) {
    const auto startAlloc = allocations();
    std::shared_ptr<const features::Catalog> inactive;
    const auto inactiveLoad =
        measure([&] { inactive = addInactiveFeatures(loaded, 512); });
    std::printf(
        "stress inactive_features=512 rules_torus=%zu rules_sphere=%zu "
        "compile_ms=%.3f compile_alloc=%llu\n",
        inactive->torus[size_t(features::Stage::Regional)].size(),
        inactive->sphere[size_t(features::Stage::Regional)].size(),
        inactiveLoad.ms, (unsigned long long)inactiveLoad.allocation.count);
    const Workload& workload = Workloads[0];
    const auto settings = settingsFor(workload);
    const auto never = [] { return false; };
    {
        std::vector<Sample> samples;
        World generated;
        for (int i = 0; i < repeats; ++i)
            samples.push_back(measure([&] {
                generated = WorldGenerator{}.generate(settings, &loaded.assets,
                                                      never, {}, inactive);
                CHECK(generated.regions.size() ==
                      size_t(workload.size) * workload.size);
            }));
        reportSeries("stress/inactive/T8/generate", samples, "ms",
                     size_t(workload.size) * workload.size);
        const auto halo =
            TerrainNeighborhood::capture(generated, {0, 0}, loaded.assets);
        TerrainSampler sampler(halo);
        const auto first = allocations();
        const auto columns = sampler.columns(0, 0);
        const auto cold = allocations().delta(first);
        const auto second = allocations();
        const auto again = sampler.columns(0, 0);
        const auto warm = allocations().delta(second);
        CHECK(columns.columns[0].surface_y == again.columns[0].surface_y);
        CHECK(cold.count <= 16);
        CHECK(warm.count == 0);
        std::printf("stress inactive_columns cold=%llu warm=%llu\n",
                    (unsigned long long)cold.count,
                    (unsigned long long)warm.count);
    }
    std::shared_ptr<const features::Catalog> dense;
    const auto denseLoad =
        measure([&] { dense = addDenseEffects(loaded, 28); });
    std::printf(
        "stress dense_effects weight_channels=%zu quality_effects=%zu "
        "density_effects=%zu patches=%zu compile_ms=%.3f compile_alloc=%llu\n",
        dense->weights.size(), dense->qualityEffects.size(),
        dense->treeEffects.size(), dense->patches.size(), denseLoad.ms,
        (unsigned long long)denseLoad.allocation.count);
    {
        std::vector<Sample> samples;
        World generated;
        for (int i = 0; i < repeats; ++i)
            samples.push_back(measure([&] {
                generated = WorldGenerator{}.generate(settings, &loaded.assets,
                                                      never, {}, dense);
                CHECK(generated.regions.size() ==
                      size_t(workload.size) * workload.size);
            }));
        reportSeries("stress/dense/T8/generate", samples, "ms",
                     size_t(workload.size) * workload.size);
        const auto halo =
            TerrainNeighborhood::capture(generated, {0, 0}, loaded.assets);
        TerrainSampler sampler(halo);
        const auto first = allocations();
        const auto columns = sampler.columns(0, 0);
        const auto cold = allocations().delta(first);
        const auto second = allocations();
        const auto again = sampler.columns(0, 0);
        const auto warm = allocations().delta(second);
        CHECK(columns.columns[0].surface_y == again.columns[0].surface_y);
        CHECK(cold.count <= 16);
        CHECK(warm.count == 0);
        std::printf("stress dense_columns cold=%llu warm=%llu\n",
                    (unsigned long long)cold.count,
                    (unsigned long long)warm.count);
    }
    const auto stressAlloc = allocations().delta(startAlloc);
    std::printf("stress allocations=%llu bytes=%llu\n",
                (unsigned long long)stressAlloc.count,
                (unsigned long long)stressAlloc.bytes);
}

int checkMode() {
    Loaded loaded;
    const auto contentLoad = measure([&] { loadContent(loaded.assets); });
    std::printf("loaded content_ms=%.3f alloc=%llu\n", contentLoad.ms,
                (unsigned long long)contentLoad.allocation.count);
    const auto catalogLoad = measure([&] { loadCatalog(loaded); });
    std::printf("loaded catalog_ms=%.3f alloc=%llu features=%zu\n",
                catalogLoad.ms,
                (unsigned long long)catalogLoad.allocation.count,
                loaded.catalog ? loaded.catalog->keys.size() : size_t(0));
    CHECK(loaded.catalog != nullptr);
    CHECK(loaded.catalog->keys.size() == 27);
    CHECK(loaded.catalog->entrances.size() == 3);
    const auto& regional = loaded.catalog->torus[0];
    CHECK(!regional.empty());
    for (const Workload& workload : Workloads) {
        auto world = generateWorld(loaded, workload);
        CHECK(world.regions.size() == size_t(workload.size) * workload.size);
        CHECK(!world.regions.empty());
        const ChunkCoord chunk{unsigned(workload.chunks[0][0]),
                               unsigned(workload.chunks[0][1]),
                               unsigned(workload.chunks[0][2])};
        const auto inputs = chunkInputs(world, loaded, chunk);
        Chunk result;
        generateChunk(world, loaded, inputs, chunk, result);
        CHECK(result.cellAt(0, 0, 0).tile.block_id != 0 ||
              result.hasCompounds());
    }
    // Zero per-region/column allocations after loading: one halo capture is
    // outside the per-column phase, then two consecutive column runs on the
    // same sampler must allocate nothing.
    {
        auto world = generateWorld(loaded, Workloads[0]);
        const ChunkCoord chunk{0, 0, 0};
        const auto inputs = chunkInputs(world, loaded, chunk);
        const auto halo =
            TerrainNeighborhood::capture(world, {0, 0}, loaded.assets);
        TerrainSampler sampler(halo);
        const auto first = allocations();
        const auto columns = sampler.columns(chunk.x, chunk.z);
        const auto afterFirst = allocations().delta(first);
        const auto second = allocations();
        const auto again = sampler.columns(chunk.x, chunk.z);
        const auto afterSecond = allocations().delta(second);
        CHECK(columns.columns[0].surface_y == again.columns[0].surface_y);
        std::printf("columns allocations first=%llu second=%llu surface=%d\n",
                    (unsigned long long)afterFirst.count,
                    (unsigned long long)afterSecond.count,
                    columns.columns[0].surface_y);
        CHECK(afterFirst.count <= 16);
        CHECK(afterSecond.count == 0);
        (void)inputs;
    }
    runStress(loaded, 1);
    return 0;
}

int reportMode(int repeats, bool stressOnly) {
    Loaded loaded;
    std::printf(
        "generator=%d torus_projection=%d sphere_projection=%d "
        "hardware_threads=%u\n",
        WorldMeta::GeneratorVersion, TorusProjectionVersion,
        SphereOctahedralProjectionVersion, std::thread::hardware_concurrency());
    const auto contentLoad = measure([&] { loadContent(loaded.assets); });
    if (!stressOnly) reportSeries("loading/content", {contentLoad});
    const auto catalogLoad = measure([&] { loadCatalog(loaded); });
    if (!stressOnly) reportSeries("loading/features", {catalogLoad});
    CHECK(loaded.catalog != nullptr);
    if (!stressOnly) {
        for (const Workload& workload : Workloads) {
            std::vector<Sample> samples;
            World last;
            for (int i = 0; i < repeats; ++i) {
                Sample sample;
                const auto settings = settingsFor(workload);
                const auto never = [] { return false; };
                const auto before = allocations();
                const auto cpuStart = processCpuNanos();
                const auto start = Clock::now();
                auto world = WorldGenerator{}.generate(
                    settings, &loaded.assets, never, {}, loaded.catalog);
                const auto end = Clock::now();
                const auto cpuEnd = processCpuNanos();
                sample.ms =
                    std::chrono::duration<double, std::milli>(end - start)
                        .count();
                sample.cpuMs = double(cpuEnd - cpuStart) / 1e6;
                sample.allocation = allocations().delta(before);
                samples.push_back(sample);
                std::printf(
                    "world %s regions=%zu memory_bytes=%llu rss_bytes=%llu\n",
                    workload.name, world.regions.size(),
                    (unsigned long long)world.memoryUsage().total(),
                    (unsigned long long)currentRssBytes());
                last = std::move(world);
            }
            reportSeries(std::string(workload.name) + "/region/generate",
                         samples, "ms", size_t(workload.size) * workload.size);
            if (last.regions.empty()) continue;
            if (std::string_view(workload.name) == "T64" ||
                std::string_view(workload.name) == "S64")
                measureSampling(loaded, workload, last);
        }
    }
    runStress(loaded, std::min(repeats, 2));
    std::printf("process peak_rss_bytes=%llu current_rss_bytes=%llu\n",
                (unsigned long long)peakRssBytes(),
                (unsigned long long)currentRssBytes());
    return 0;
}
// Drive the creation screen's CPU workers, including cancellation of stale
// atlas builds and retention of the preceding world until the next succeeds.
void measureCreation(Loaded& loaded, const WorldGenSettings& settings,
                     int runs) {
    WorldGenTask task;
    std::unique_ptr<World> world;
    preview_atlas::Streamer atlas;
    preview_river_clip::Baker clips;
    uint64_t revision = 0;
    bool done = false;
    task.onStage.connect([&](std::shared_ptr<const PreviewStage> stage) {
        std::cout << "stage=" << int(stage->kind)
                  << " rss=" << currentRssBytes() << std::endl;
        if (!stage->hasCells()) return;
        atlas.invalidate(++revision);
        auto input = std::make_shared<preview_build::AtlasInput>();
        input->capture(nullptr, stage);
        input->assets = &loaded.assets;
        atlas.setBuilder([input](const auto& request, const auto& cancelled) {
            return preview_build::buildAtlasFrame(*input, request, cancelled);
        });
        atlas.request(revision, 1024, 1024,
                      loaded.catalog->presentationRevision);
    });
    task.onRiverClips.connect(
        [&](auto input) { clips.start(std::move(input)); });
    task.onFailed.connect(
        [&] { throw std::runtime_error(task.failureMessage()); });
    task.onFinished.connect([&] { done = true; });
    for (int i = 0; i < runs; ++i) {
        done = false;
        int baked = 0;
        auto start = Clock::now();
        auto next = start;
        task.start(settings, &loaded.assets, 1024, 1024, true, loaded.catalog);
        while (!done) {
            task.update();
            if (Clock::now() >= next && clips.take()) {
                ++baked;
                clips.request();
                next = Clock::now() +
                       std::chrono::seconds(preview_river_clip::ClipSeconds);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        clips.stop();
        atlas.clear();
        world = task.takeResult();
        CHECK(world && world->hydrology);
        std::cout << "run=" << i + 1 << " seed=" << settings.seed
                  << " clips=" << baked << " wall_ms="
                  << std::chrono::duration<double, std::milli>(Clock::now() -
                                                               start)
                         .count()
                  << " rss=" << currentRssBytes()
                  << " peak_rss_bytes=" << peakRssBytes() << std::endl;
    }
}
}  // namespace

int main(int argc, char** argv) try {
    std::string mode = argc > 1 ? argv[1] : "--check";
    if (mode == "--sphere" || mode == "--creation") {
        const int side = argc > 2 ? std::stoi(argv[2]) : 512;
        const uint64_t seed = argc > 3 ? std::stoull(argv[3]) : 20261212;
        if (side < 1 || side > WorldGenSettings::MaxRegions)
            throw std::invalid_argument("invalid world side");
        Loaded loaded;
        loadContent(loaded.assets);
        loadCatalog(loaded);
        if (mode == "--creation") {
            measureCreation(
                loaded,
                settingsFor(
                    {"sphere", WorldShape::SphereOctahedral, seed, side, {}}),
                argc > 4 ? std::max(1, std::stoi(argv[4])) : 2);
            return 0;
        }
        World world;
        const auto sample = measure([&] {
            world = generateWorld(
                loaded,
                {"sphere", WorldShape::SphereOctahedral, seed, side, {}});
        });
        CHECK(world.regions.size() == size_t(side) * side);
        std::cout << "sphere side=" << side << " seed=" << seed
                  << " rivers=" << world.rivers.size()
                  << " wall_ms=" << sample.ms << " cpu_ms=" << sample.cpuMs
                  << " peak_rss_bytes=" << peakRssBytes()
                  << " world_bytes=" << world.memoryUsage().total() << '\n';
        return 0;
    }
    int repeats = 3;
    if (mode == "--report" && argc > 2) repeats = std::atoi(argv[2]);
    if (repeats < 1) repeats = 1;
    if (mode == "--check") return checkMode();
    if (mode == "--report")
        return reportMode(
            repeats, argc > 3 && std::string_view(argv[3]) == "--stress-only");
    std::fprintf(stderr,
                 "usage: %s --creation [side] [seed] [runs] | --sphere [side] "
                 "[seed] | --check | --report "
                 "[repeats] [--stress-only]\n",
                 argv[0]);
    return 2;
} catch (const std::exception& error) {
    std::fprintf(stderr, "feature_performance failed: %s\n", error.what());
    return 1;
}
