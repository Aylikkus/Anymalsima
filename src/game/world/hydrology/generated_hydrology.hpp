#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cassert>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "serialization/binary_stream.hpp"
#include "world/generation/features/set.hpp"
#include "world/generation/landforms.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/topology/surface_field.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"

struct TerrainNeighborhood;

// Deterministic basins (generator v14) and carved reaches (v15).
// Region IDs are row-major.
// Body zero is dry and body one is the sea. Lake IDs derive from their seed.
// Both shapes build this graph. A Torus works on the periodic atlas; a sphere
// keeps route construction in one signed unwrapped chart and publishes
// canonical spans, springs, outlets and lake inlets (generator v59).
class GeneratedHydrology {
   public:
    static constexpr uint32_t Sea = 1;
    struct Basin {
        uint32_t id = 0;
        int seed = -1;
        int outlet = -1;
        int sillY = -1;  // geometric boundary at the coarse spill saddle
        bool coastal = false;
        bool nearLowland = false;
        uint32_t regionCount = 0;
    };
    struct Lake {
        int surfaceY = -1;
        int sillY = -1;
        std::optional<Vec2i> outlet;  // verified exit from the search area
    };
    struct RiverBed {
        Vec2i tile;
        int groundY;
        uint32_t catchment;
        float strength;
    };

    static constexpr int MaxRiverWidth = WorldWrap::RegionSize;
    static constexpr int MaxRiverDepth = 32;
    static constexpr int MaxRiverCut = 96;
    // Damp bank either side of a reach. Wetland pools yield inside it.
    static constexpr double RiverBankWidth = 3.0;
    static constexpr int MaxFallDrop = 32;
    static constexpr int MinFallDrop = 8;

    enum class RiverEnd { Sea, Lake, Confluence, Plateau, ClosedBasin };
    struct Spring {
        Vec2i tile;
        int rockY;
        unsigned unitsPerStep;  // bounded source for the future fluid solver
    };
    struct Waterfall {
        Vec2i lip, landing;
        int lipY, landingY;
        float width;
        int drop() const { return lipY - landingY; }
    };
    struct LakeOutlet {
        uint32_t body;
        Vec2i tile;  // shore tile inside the verified lake footprint
    };
    struct Reach {
        uint32_t id;
        Spring spring;
        RiverEnd end;
        Vec2i outlet;
        uint32_t receiver = 0;  // body ID, or reach ID for a confluence
        std::vector<Waterfall> falls;
        std::optional<LakeOutlet> lakeSource = {};
    };
    struct Channel {
        WaterSurface water;
        int bedY;
        float distance;
        float radius;
    };
    struct LakeInflow {
        uint32_t body;
        Vec2i mouth;
        Channel channel;
    };
    struct DeltaOutlet {
        // The first separated part of the branch and its certified sea cell.
        Vec2i inlet;
        Vec2i mouth;
        uint16_t capacity;
    };
    // The low alluvial fan a DELTA reach spreads into at its sea mouth.
    // `x,z` is the inland fork, the unit `dir` points seaward, and the fan is
    // `length` tiles long and `halfWidth` wide at the shore. `stage` is the
    // reach surface at the fork. The distributaries share the parent reach
    // and have stable identities in cross-shore order.
    struct DeltaFan {
        double x = 0;
        double z = 0;
        double dirX = 0;
        double dirZ = 0;
        double length = 0;
        double halfWidth = 0;
        int stage = 0;
        uint32_t reach = 0;
        uint32_t seed = 0;
        std::vector<DeltaOutlet> outlets;
        std::vector<uint32_t> splitDischarge(uint32_t units) const;
    };
    const std::vector<DeltaFan>& deltaFans() const { return deltas; }
    // True inside a delta's low alluvial plain, used by carve so the land
    // between distributaries reads as one coastal fan.
    bool inDeltaPlain(double x, double z) const;

    static std::shared_ptr<const GeneratedHydrology> build(
        const World& world, const std::function<bool()>& cancelled = {},
        bool carveRivers = true, bool naturalRivers = false,
        bool boundRivers = false, bool riverSediment = false,
        bool connectLakeOutlets = false, bool connectCoastalBasins = false,
        bool oceanAcrossBasins = false,
        std::vector<uint16_t>* previewLakeCoverage = nullptr,
        ByteView riverProfiles = {}, unsigned workerCount = 0);
    // A closed sphere has no edge to seed the sea. Use its largest
    // face-connected component of submerged region centers.
    static std::vector<bool> sphereOceanRegions(
        const World& world, const std::function<bool()>& cancelled);
    Bytes encodeRiverProfiles(int generatorVersion) const;

    uint32_t candidateBody(int region) const;
    bool regionHasOcean(int region) const;
    bool mayHaveStandingWater(int region) const;
    static constexpr int RiverPreviewStep = 8;
    static constexpr int RiverPreviewSide =
        WorldWrap::RegionSize / RiverPreviewStep;
    using RiverPreviewMask = std::bitset<RiverPreviewSide * RiverPreviewSide>;
    // Each marked square contains at least one tile with reach-owned water.
    bool regionHasRiverWater(int region,
                             RiverPreviewMask* preview = nullptr) const;
    bool hasLandmarkWater(int x0, int z0, int x1, int z1) const;
    // Wet tiles per region from the refined lake footprints, the same masks
    // that chunks and terrain LOD use. Candidate basins often refine to a
    // smaller lake or none at all, so the map preview should not draw them.
    // Surveys every basin on a few threads; empty when cancelled.
    std::vector<uint16_t> refinedLakeCoverage(
        const std::function<bool()>& cancelled = {}) const;
    uint32_t catchment(int region) const;
    const Basin* basin(uint32_t id) const;
    bool lakeSpringAt(uint32_t body, int x, int z) const {
        const auto* site = basin(body);
        return site && center(site->seed) == Vec2i{x, z};
    }
    Lake lake(uint32_t id) const;
    int ceiling(int region) const;
    WaterSurface waterAt(int x, int z, int groundY = -1) const;
    // True where the column's ground is part of the answer (generator 38
    // wetland pools follow their local tile instead of a flat body level).
    bool needsLocalGround(int x, int z) const;
    // Exact query for scattered points such as landmark candidates.
    bool wetAtPoint(int x, int z) const;
    bool needsRefinement(int x0, int z0, int x1, int z1) const;
    int waterCeilingAt(int x, int z) const;
    WaterSurface certifiedSeaAt(int x, int z) const;
    // resolved distinguishes an exact dry sample from an unavailable mask.
    WaterSurface previewWaterAt(int x, int z, int groundY,
                                bool surveyLakes = false,
                                bool* resolved = nullptr) const;
    StorageCurve storageCurve(uint32_t body) const;
    // True for the former generator-38 swamp/marsh body id. Wetland water is
    // plain tiles now; the loader uses this to drop legacy stores/channels.
    bool wetlandBody(uint32_t body) const {
        return landmarks.shallowWetlandBody(body);
    }
    bool uniformLoweredSea(int x0, int z0, int x1, int z1, int level) const;
    bool connectedAt(uint32_t body, int x, int z, int level) const;
    bool mayContainBody(uint32_t body, int x0, int z0, int x1, int z1) const;
    bool uniformWater(int x0, int z0, int x1, int z1, uint32_t expectedBody,
                      bool certifiedOnly = false) const;

    const std::vector<Reach>& riverReaches() const { return reaches; }
    int periodX() const { return width * Side; }
    int periodZ() const { return height * Side; }
    int wrapPeriodZ() const { return wrapZ ? periodZ() : 0; }
    bool containsColumn(int x, int z) const {
        if (isSphere()) {
            const auto image = topology.canonicalTile(x, z);
            return image.canonical.x >= 0 && image.canonical.x < periodX() &&
                   image.canonical.z >= 0 && image.canonical.z < height * Side;
        }
        if (wrapZ) z = int(WorldWrap::mod(z, periodZ()));
        if (wrapX) x = int(WorldWrap::mod(x, periodX()));
        return x >= 0 && x < periodX() && z >= 0 && z < height * Side;
    }
    // Optional nearest centerline station for cross-section surveys.
    std::optional<Channel> riverAt(int x, int z,
                                   Vec2i* station = nullptr) const;
    const LakeInflow* lakeInflowAt(int x, int z) const;
    double carve(int x, int z, double originalY) const;
    // Carved bed without creating any standing-water surveys.
    int sampleGround(int x, int z) const;
    std::pair<int, WaterSurface> sampleColumn(int x, int z) const;
    std::pair<int, WaterSurface> sampleRiverColumn(int x, int z) const;
    bool springRockAt(int x, int y, int z) const;
    bool usesRiverSediment() const { return riverSediment; }
    bool isSphere() const { return topology.isSphere(); }
    bool hasChannel(int x0, int z0, int x1, int z1,
                    std::span<const uint32_t> reachFilter = {}) const;
    int channelFloorLevel(int x, int z, int radius) const;

    const std::vector<std::vector<RiverBed>>& riverBeds() const { return beds; }

    // One carved span as published to the map preview. The coordinates keep
    // the shortest unwrapped step between `from` and `to`; widths are the full
    // wetted width in tiles.
    struct RiverPreviewSegment {
        int fromX = 0;
        int fromZ = 0;
        int toX = 0;
        int toZ = 0;
        float radius0 = 0.0f;
        float radius1 = 0.0f;
        uint32_t reach = 0;
    };
    std::vector<RiverPreviewSegment> previewRiverSegments() const;

    // Visit the published spans in storage order without copying them into an
    // intermediate vector. The preview stitcher consumes this directly.
    template <typename Visitor>
    void forEachPreviewRiverSegment(Visitor&& visitor) const {
        for (const Span& span : spans) {
            const Vec2i from = span.from();
            const Vec2i to = span.to();
            visitor(RiverPreviewSegment{from.x, from.y, to.x, to.y,
                                        span.radius0(), span.radius1(),
                                        span.reach});
        }
    }

    // Refinement bookkeeping for profiling and benchmarks. Each cache miss
    // runs a full survey (lake flood fill or ocean connectivity search), so a
    // miss that another thread is already computing is pure duplicated work.
    struct FootprintStats {
        uint64_t hits = 0;          // served from the cache
        uint64_t shared = 0;        // joined another thread's in-flight result
        uint64_t produced = 0;      // ran a survey here
        uint64_t evictions = 0;     // entries dropped to stay in budget
        uint64_t refused = 0;       // keys not cached because no entry was free
        uint64_t cacheEntries = 0;  // entries currently held
        uint64_t cacheBytes = 0;    // approximate bytes held
        // Survey cost by kind: lakes are flood fills that may span regions,
        // ocean surveys only ever fill one region's mask.
        uint64_t lakeSurveys = 0, lakeNanos = 0;
        uint64_t oceanSurveys = 0, oceanNanos = 0;
        uint64_t connectedSurveys = 0, connectedNanos = 0;
        // Reach inspections during construction, including repeat passes.
        uint64_t riverChecks = 0, reusedRiverChecks = 0;
    };
    FootprintStats footprintStats() const;

    // Approximate resident bytes of the long-lived hydrology arrays and
    // indexes. `scratch` is populated for transient survey structures.
    struct MemoryUsage {
        uint64_t ground = 0;
        uint64_t regions = 0;
        uint64_t basins = 0;
        uint64_t beds = 0;
        uint64_t reaches = 0;
        uint64_t spans = 0;
        uint64_t deltas = 0;
        uint64_t indexes = 0;
        uint64_t lakeInflows = 0;
        uint64_t preparedLakes = 0;
        uint64_t cache = 0;
        uint64_t total() const {
            return ground + regions + basins + beds + reaches + spans + deltas +
                   indexes + lakeInflows + preparedLakes + cache;
        }
    };
    MemoryUsage memoryUsage() const;

   private:
    static constexpr int Side = WorldWrap::RegionSize;
    static constexpr int Area = Side * Side;
    static constexpr int MaxLakeRegions = 24;
    static constexpr int SharedShore = -2;
    // Footprints are immutable surveys shared by chunk generation, terrain
    // LOD and gameplay. Ocean surveys are a few KiB per region and needed in
    // bulk; lake surveys can approach a MiB. Budget by bytes, with a large
    // entry cap so the small ones are never evicted by the big ones.
    static constexpr size_t FootprintBudget = 32u << 20;
    static constexpr size_t MaxFootprintEntries = 8192;
    // Connectivity scratch reused across surveys in one sea-level pass.
    static constexpr size_t MaxOceanMembership = 8192;
    static constexpr size_t MaxReachOceanPaths = 4096;
    static constexpr size_t OutletLakeBudget = 16u << 20;

    struct Ground {
        features::Set features;
        int16_t y = 0;
        int16_t saltLevelY = -1;
        LandType land = LandType::PLAINS;
        // Hot, dry land. Generator 43 keeps standing water out of most of it.
        bool desert : 1 = false;
        // False where a desert region rejects lake water outright.
        bool desertWater : 1 = true;
        uint16_t ravine = 0;
    };
    static_assert(sizeof(Ground) <= 16);
    struct RegionWater {
        uint32_t body = 0;
        uint32_t catchment = 0;
        int shore = -1;  // basin seed, or SharedShore for competing candidates
        bool ocean : 1 = false;
        bool deep : 1 = false;
        bool oceanSource : 1 = false;
        bool nearOcean : 1 = false;
        bool possibleOcean : 1 = false;
    };
    static_assert(sizeof(RegionWater) <= 16);
    bool connectedSphereOcean() const;
    bool canCrossOcean(const RegionWater& region) const {
        return oceanAcrossBasins || region.body <= Sea;
    }
    bool canSurveyOcean(const RegionWater& region) const {
        return region.nearOcean && canCrossOcean(region);
    }
    bool canProjectOcean(const RegionWater& region) const {
        return oceanAcrossBasins ? region.possibleOcean
                                 : canSurveyOcean(region);
    }
    struct Mask {
        static constexpr int WordSize = 64;
        static_assert(Side % WordSize == 0);
        std::array<uint64_t, Area / WordSize> bits{};
        void set(int index);
        void reset(int index);
        bool test(int index) const;
        bool matches(int x0, int z0, int x1, int z1, bool wet) const;
    };
    struct Footprint {
        Lake lake;
        std::unordered_map<int, Mask> masks;
        bool ocean = false;
        std::unordered_map<int, std::vector<int16_t>> thresholds;
        StorageCurve::Levels storage{};
    };

    int regionAt(int x, int z) const;
    Vec2i center(int region) const;
    // Canonical tile and the canonical neighbour one face step away. A sphere
    // reflects the whole block, so the two axes cannot be wrapped separately.
    Vec2i canonicalTile(Vec2i tile) const;
    Vec2i canonicalStep(Vec2i tile, Vec2i dir) const;
    // Signed chart delta. A sphere keeps the unwrapped route contiguous;
    // a Torus keeps the existing periodic difference.
    int spanDeltaX(int to, int from) const;
    int spanDeltaZ(int to, int from) const;
    // Cap the internal route coordinates before they are published as
    // canonical spans. No-op for a Torus.
    void finalizeSpansForSphere();
    int lakeSeedAt(int region, Vec2i tile) const;
    std::array<int, 9> shoreNeighborhood(int region) const;
    std::array<int, 4> neighbors(int region) const;
    TerrainNeighborhood terrain(int region) const;
    bool buildOcean(const World& world, const std::function<bool()>& cancelled);
    bool buildBasins(const World& world,
                     const std::function<bool()>& cancelled);
    bool buildRiverBeds(const World& world,
                        const std::function<bool()>& cancelled);
    bool restoreRiverProfiles(ByteView bytes, int generatorVersion);
    bool buildReaches(const std::function<bool()>& cancelled,
                      bool naturalRivers, bool connectLakeOutlets);
    enum class OceanQuery { Footprint, Outlet, Point };
    WaterSurface standingWaterAt(
        int x, int z, int groundY,
        OceanQuery query = OceanQuery::Footprint) const;
    bool oceanConnectedAt(int region, Vec2i tile) const;
    // One carved span as published to the map preview. Coordinates stay in
    // the unwrapped shortest image, but the end offset is only a few tiles
    // because profiles are built station by station. Storing that offset as
    // int16 and packing the profile bytes keeps a span at 24 bytes; 2048^2
    // worlds publish hundreds of millions of them.
    struct Span {
        int32_t fromX = 0, fromZ = 0;
        int16_t deltaX = 0, deltaZ = 0;  // to - from, unwrapped
        uint32_t reach = 0;
        int16_t level0 = 0, level1 = 0;
        uint8_t depth0 = 0, depth1 = 0;
        uint8_t radiusQ0 = 0, radiusQ1 = 0;

        // Preserve the compact v54 layout. The top code represents the
        // full 64 m radius. Earlier profiles never exceed code 28.
        static constexpr uint8_t FullRadius = 255;
        static float decodeRadius(uint8_t code) {
            return code == FullRadius ? MaxRiverWidth * .5f : .25f * code;
        }
        static uint8_t encodeRadius(float meters) {
            return uint8_t(std::min(float(FullRadius), meters * 4));
        }

        Span() = default;
        Span(Vec2i from, Vec2i to, int level0, int level1, int depth0,
             int depth1, float radius0, float radius1, uint32_t reach)
            : fromX(from.x),
              fromZ(from.y),
              deltaX(int16_t(to.x - from.x)),
              deltaZ(int16_t(to.y - from.y)),
              reach(reach),
              level0(int16_t(level0)),
              level1(int16_t(level1)),
              depth0(uint8_t(depth0)),
              depth1(uint8_t(depth1)),
              radiusQ0(encodeRadius(radius0)),
              radiusQ1(encodeRadius(radius1)) {
            assert(to.x - from.x == deltaX && to.y - from.y == deltaZ);
        }
        Vec2i from() const { return {fromX, fromZ}; }
        Vec2i to() const { return {fromX + deltaX, fromZ + deltaZ}; }
        float radius0() const { return decodeRadius(radiusQ0); }
        float radius1() const { return decodeRadius(radiusQ1); }
    };
    static_assert(sizeof(Span) <= 24);
    int bankTop(int x, int z) const;
    void indexSpan(uint32_t index);
    bool certifyReaches(const std::function<bool()>& cancelled,
                        std::span<const Span> trunks = {});
    bool buildCertifiedDeltas(const std::function<bool()>& cancelled);
    const std::vector<uint32_t>* spansAt(int x, int z) const;
    void indexDeltas();
    const std::vector<uint32_t>* deltasAt(int x, int z) const;
    // True in a region that owns a delta fan. Channels there use the shallow
    // distributary bed even a little upstream of the drawn fan, so the mouth
    // never opens from a deep trunk slot.
    bool inDeltaRegion(int x, int z) const;
    // Shared delta water surface at a point, or -1 outside every fan. Inside
    // a fan every candidate channel is clamped to this level so branches and
    // the trunk meet the sea on one smooth plane instead of stacked steps.
    int deltaSurfaceAt(double x, double z) const;
    std::vector<Reach> reaches;
    std::vector<Span> spans;
    std::vector<DeltaFan> deltas;
    std::unordered_map<uint64_t, int> springRock;
    std::unordered_map<uint64_t, uint16_t> riverGrade;
    // Region ceilings and a finer sparse index, both including the banks.
    std::unordered_map<int, int> riverCeilings;
    static constexpr int RiverBucket = 16;
    // Query buckets are coarser than the span merge length. Total index
    // entries scale with bucket area, while a point query still finds the
    // same capsule of spans and scans the same average candidates per bucket.
    // At 1024^2 this quarters the largest hydrology owner.
    static constexpr int RiverIndexBucket = 16;
    std::unordered_map<uint64_t, std::vector<uint32_t>> riverIndex;
    // Sphere route construction keeps its beds and spans in one signed
    // unwrapped chart. This parallel index serves those internal probes until
    // finalizeSpansForSphere publishes canonical spans.
    std::unordered_map<uint64_t, std::vector<uint32_t>> signedRiverIndex;
    bool spansCanonical_ = false;
    SurfaceTopology topology{};
    SurfaceField field{};
    std::unordered_map<uint64_t, std::vector<uint32_t>> deltaIndex;
    std::vector<uint8_t> deltaRegions;

    bool prepareLakes(const std::function<bool()>& cancelled,
                      std::vector<uint16_t>* coverage, bool forRivers);
    void retainOutletLake(uint32_t body);
    void buildLakeInflow(const Reach& reach);
    std::vector<LakeInflow> lakeInflows;
    std::unordered_map<uint64_t, size_t> lakeInflowTiles;
    Footprint refineCoastalBasin(const Basin& basin,
                                 const std::function<bool()>& cancelled) const;
    Footprint refineLake(uint32_t body,
                         const std::function<bool()>& cancelled = {}) const;
    Footprint refineOcean(int region, int level) const;
    Footprint surveyConnectedOcean(int region, int level,
                                   std::optional<Vec2i> point = {},
                                   bool anyWet = false, size_t tileBudget = 0,
                                   bool* aborted = nullptr) const;
    bool surveyedOceanAt(int region, Vec2i tile) const;
    void computeOceanRegions() const;
    uint64_t oceanKey(int region, int level) const;
    static constexpr uint64_t ConnectedOcean = uint64_t{1} << 63;
    struct OceanMembership {
        Mask wet, dry;
    };
    // Ocean connectivity is memoised per region. A survey samples terrain for
    // thousands of tiles, so the state is sharded by region and each shard
    // carries its own sea level: concurrent LOD, chunk and gameplay queries
    // then never wait for one another's surveys, and a level change only
    // invalidates the shards it touches.
    enum class DeepOcean : uint8_t { Unknown, Wet, Dry };
    static constexpr int OceanShards = 32;
    struct OceanShard {
        mutable std::mutex mutex;
        mutable int level = INT_MIN;
        mutable std::unordered_map<int, OceanMembership> members;
        mutable std::unordered_map<int, DeepOcean> deep;
    };
    mutable std::array<OceanShard, OceanShards> oceanShards;
    // Per-region sea connectivity, computed once from the ocean sources on a
    // connected sphere. Avoids rescanning every coastal region on each label
    // or cliff query.
    mutable std::once_flag oceanRegionsOnce;
    mutable std::atomic<bool> oceanRegionsReady{false};
    mutable std::vector<uint8_t> regionOcean;
    OceanShard& oceanShardFor(int region) const {
        return oceanShards[size_t(unsigned(region) % OceanShards)];
    }
    // Caller holds the shard lock.
    static void oceanShardAtLevel(OceanShard& shard, int level) {
        if (shard.level == level) return;
        shard.members.clear();
        shard.deep.clear();
        shard.level = level;
    }
    const std::vector<int16_t>& seaThresholds() const;
    mutable std::once_flag seaThresholdsOnce;
    mutable std::vector<int16_t> oceanThreshold;
    std::shared_ptr<const Footprint> footprint(uint64_t key) const;
    void trimCacheLocked() const;

    // Deterministic oasis and wetland pockets. The generation gate is held
    // here so old worlds keep their previous water and terrain baselines.
    landforms::LandmarkField landmarks;
    unsigned surveyWorkers = 1;
    uint64_t riverChecks = 0, reusedRiverChecks = 0;
    int generatorVersion = 0;
    int width = 0, height = 0;
    bool wrapX = false, wrapZ = false;
    bool naturalProfiles = false, boundedBanks = false;
    bool riverSediment = false;
    bool connectCoastalBasins = false;
    bool oceanAcrossBasins = false;
    std::shared_ptr<const features::Context> featureContext;
    uint32_t heightSeed = 0, featureSeed = 0;
    std::vector<Ground> ground;
    std::vector<RegionWater> regions;
    std::unordered_map<uint32_t, Basin> basins;
    std::vector<std::vector<RiverBed>> beds;

    // During reach derivation, retain just surveyed shore masks. A full
    // footprint also carries storage curves that river probes never read.
    struct ReachLakeMask {
        Lake lake;
        bool ocean = false;
        std::unordered_map<int, Mask> masks;
    };
    mutable std::unordered_map<uint32_t, ReachLakeMask> reachLakeMasks;
    mutable size_t reachLakeMaskBytes = 0;
    // Wet paths proven inside each river outlet's local survey window.
    mutable std::unordered_map<int, Mask> reachOceanPaths;
    // Temporary full footprints for bounded reuse while publishing reaches.
    std::unordered_map<uint32_t, std::shared_ptr<const Footprint>>
        preparedLakes;
    static constexpr size_t ReachLakeMaskBudget = 96u << 20;
    static constexpr size_t PreparedLakeBudget = 64u << 20;

    // Outlet lakes are surveyed at world creation. Retain their exact masks
    // within a fixed budget so a distant river and its receiver can arrive
    // together.
    std::unordered_map<uint32_t, std::shared_ptr<const Footprint>> outletLakes;
    size_t outletLakeBytes = 0;

    // Workers share immutable results. A future coalesces concurrent misses.
    using Cached = std::shared_future<std::shared_ptr<const Footprint>>;
    struct CacheEntry {
        Cached value;
        uint64_t lastUsed;
        size_t bytes = 0;  // once the survey has published its footprint
    };
    mutable std::mutex cacheMutex;
    mutable uint64_t cacheClock = 0;
    mutable std::unordered_map<uint64_t, CacheEntry> cache;
    mutable std::deque<uint64_t> cacheOrder;  // insertion order for eviction
    mutable size_t cacheBytes = 0;
    mutable std::atomic<uint64_t> statHits{0}, statShared{0}, statProduced{0},
        statEvictions{0}, statRefused{0};
    mutable std::atomic<uint64_t> statLakeSurveys{0}, statLakeNanos{0},
        statOceanSurveys{0}, statOceanNanos{0}, statConnectedSurveys{0},
        statConnectedNanos{0};
};
