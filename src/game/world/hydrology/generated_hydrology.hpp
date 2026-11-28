#pragma once

#include <array>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "world/hydrology/reservoirs.hpp"
#include "serialization/binary_stream.hpp"
#include "world/world.hpp"

struct TerrainNeighborhood;

// Deterministic basins (generator v14) and carved reaches (v15).
// Region IDs are row-major.
// Body zero is dry and body one is the sea. Lake IDs derive from their seed.
class GeneratedHydrology {
   public:
    static constexpr uint32_t Sea = 1;
    struct Basin {
        uint32_t id = 0;
        int seed = -1;
        int outlet = -1;
        int sillY = -1;  // geometric boundary at the coarse spill saddle
        bool coastal = false;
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

    static constexpr int MaxRiverDepth = 32;
    static constexpr int MaxRiverCut = 96;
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

    static std::shared_ptr<const GeneratedHydrology> build(
        const World& world, const std::function<bool()>& cancelled = {},
        bool carveRivers = true, bool naturalRivers = false,
        bool boundRivers = false, bool riverSediment = false,
        bool connectLakeOutlets = false, bool connectCoastalBasins = false,
        bool oceanAcrossBasins = false,
        std::vector<uint16_t>* previewLakeCoverage = nullptr,
        ByteView riverProfiles = {});
    Bytes encodeRiverProfiles(int generatorVersion) const;

    uint32_t candidateBody(int region) const;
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
    // Exact query for scattered points such as landmark candidates.
    bool wetAtPoint(int x, int z) const;
    bool needsRefinement(int x0, int z0, int x1, int z1) const;
    int waterCeilingAt(int x, int z) const;
    WaterSurface certifiedSeaAt(int x, int z) const;
    WaterSurface previewWaterAt(int x, int z, int groundY) const;
    StorageCurve storageCurve(uint32_t body) const;
    bool uniformLoweredSea(int x0, int z0, int x1, int z1, int level) const;
    bool connectedAt(uint32_t body, int x, int z, int level) const;
    bool mayContainBody(uint32_t body, int x0, int z0, int x1, int z1) const;
    bool uniformWater(int x0, int z0, int x1, int z1, uint32_t expectedBody,
                      bool certifiedOnly = false) const;

    const std::vector<Reach>& riverReaches() const { return reaches; }
    int periodX() const { return width * Side; }
    int periodZ() const { return height * Side; }
    bool containsColumn(int x, int z) const {
        if (wrapZ) z = int(WorldWrap::mod(z, periodZ()));
        if (wrapX) x = int(WorldWrap::mod(x, periodX()));
        return x >= 0 && x < periodX() && z >= 0 && z < height * Side;
    }
    std::optional<Channel> riverAt(int x, int z) const;
    const LakeInflow* lakeInflowAt(int x, int z) const;
    double carve(int x, int z, double originalY) const;
    std::pair<int, WaterSurface> sampleColumn(int x, int z) const;
    std::pair<int, WaterSurface> sampleRiverColumn(int x, int z) const;
    bool springRockAt(int x, int y, int z) const;
    bool usesRiverSediment() const { return riverSediment; }
    bool hasChannel(int x0, int z0, int x1, int z1,
                    std::span<const uint32_t> reachFilter = {}) const;
    int channelFloorLevel(int x, int z, int radius) const;

    const std::vector<std::vector<RiverBed>>& riverBeds() const { return beds; }

   private:
    static constexpr int Side = WorldWrap::RegionSize;
    static constexpr int Area = Side * Side;
    static constexpr int MaxLakeRegions = 24;
    static constexpr int SharedShore = -2;
    static constexpr size_t CacheSize = 256;
    static constexpr size_t OutletLakeBudget = 16u << 20;

    struct Ground {
        int y;
        LandType land;
        FeatureMask features;
    };
    struct RegionWater {
        uint32_t body = 0;
        uint32_t catchment = 0;
        int shore = -1;  // basin seed, or SharedShore for competing candidates
        bool ocean = false;
        bool deep = false;
        bool oceanSource = false;
        bool nearOcean = false;
        bool possibleOcean = false;
    };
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
    int lakeSeedAt(int region, Vec2i tile) const;
    std::array<int, 9> shoreNeighborhood(int region) const;
    std::array<int, 4> neighbors(int region) const;
    TerrainNeighborhood terrain(int region) const;
    bool buildOcean(const std::function<bool()>& cancelled);
    bool buildBasins(const std::function<bool()>& cancelled);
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
    struct Span {
        Vec2i from, to;  // unwrapped shortest image for this span
        uint32_t reach;
        int16_t level0, level1;
        uint8_t depth0, depth1;
        uint8_t radiusQ0, radiusQ1;  // quarter metres

        Span() = default;
        Span(Vec2i from, Vec2i to, int level0, int level1, int depth0,
             int depth1, float radius0, float radius1, uint32_t reach)
            : from(from),
              to(to),
              reach(reach),
              level0(int16_t(level0)),
              level1(int16_t(level1)),
              depth0(uint8_t(depth0)),
              depth1(uint8_t(depth1)),
              radiusQ0(uint8_t(radius0 * 4)),
              radiusQ1(uint8_t(radius1 * 4)) {}
        float radius0() const { return .25f * radiusQ0; }
        float radius1() const { return .25f * radiusQ1; }
    };
    int bankTop(int x, int z) const;
    void indexSpan(uint32_t index);
    const std::vector<uint32_t>* spansAt(int x, int z) const;
    std::vector<Reach> reaches;
    std::vector<Span> spans;
    std::unordered_map<uint64_t, int> springRock;
    // Region ceilings and a finer sparse index, both including the banks.
    std::unordered_map<int, int> riverCeilings;
    static constexpr int RiverBucket = 16;
    std::unordered_map<uint64_t, std::vector<uint32_t>> riverIndex;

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
                                   std::optional<Vec2i> point = {}) const;
    bool surveyedOceanAt(int region, Vec2i tile) const;
    uint64_t oceanKey(int region, int level) const;
    static constexpr uint64_t ConnectedOcean = uint64_t{1} << 63;
    struct OceanMembership {
        Mask wet, dry;
    };
    mutable std::mutex oceanSurveyMutex;
    mutable int oceanSurveyLevel = -1;
    mutable std::unordered_map<int, OceanMembership> oceanMembership;
    enum class DeepOcean : uint8_t { Unknown, Wet, Dry };
    mutable std::vector<DeepOcean> deepOceanMembership;
    const std::vector<int16_t>& seaThresholds() const;
    mutable std::once_flag seaThresholdsOnce;
    mutable std::vector<int16_t> oceanThreshold;
    std::shared_ptr<const Footprint> footprint(uint64_t key) const;

    int width = 0, height = 0;
    bool wrapX = false, wrapZ = false;
    bool naturalProfiles = false, boundedBanks = false;
    bool riverSediment = false;
    bool connectCoastalBasins = false;
    bool oceanAcrossBasins = false;
    uint32_t heightSeed = 0, featureSeed = 0;
    std::vector<Ground> ground;
    std::vector<RegionWater> regions;
    std::unordered_map<uint32_t, Basin> basins;
    std::vector<std::vector<RiverBed>> beds;

    // During reach derivation, retain just surveyed shore masks. A full
    // footprint also carries storage curves that river probes never read.
    struct ReachLakeMask {
        int surfaceY = -1;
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
    };
    mutable std::mutex cacheMutex;
    mutable uint64_t cacheClock = 0;
    mutable std::unordered_map<uint64_t, CacheEntry> cache;
};
