#pragma once

#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "world/editing/terrain_edits.hpp"
#include "world/generation/layers_generator.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/weather/polar_snow.hpp"

namespace grass {
struct Patch;
}

// Ground cover of a distant column, as stored in TerrainLod::Mesh::covers:
// overlay layer + 1 (0 = none), density 0-255, tint RGB565 little endian.
struct CoverTexel {
    uint8_t layer = 0;
    uint8_t density = 0;
    uint16_t tint = 0;
};

// Fresh-world exterior used by the overhead map.
struct GeneratedSurfaceSample {
    float height = 0;
    float waterDepth = 0;
    float snowDepth = 0;
    uint16_t material = 0;
    CoverTexel cover{};
    uint8_t coverType = 0;
    bool ice = false;
    bool iceSheet = false;
    bool glacier = false;
    bool lava = false;
};

struct SurfaceColumn {
    int surfaceY = 0;
    WaterSurface water;
    SoilColumn soil;
    uint16_t material = 0;
    uint16_t rockMaterial = 0;
    TileShape groundShape{};
    float snowTop = 0;
    bool glacier = false;
    // Top tile of the lower ground and inclusive underside of the roof.
    int floorY = 0;
    int roofUnderY = -1;
};

// One distant grass clump sample (TerrainLod builds far-field grass cards):
// current blade length, cover coverage, base origin and ground tint.
struct GrassCanopySample {
    float height = 0;
    float coverage = 0;
    float baseY = 0;  // grass mesh instance Y (root is one tile above it)
    float r = 1, g = 1, b = 1;
    uint32_t seed = 0;
    uint8_t species = 0;
};

// Per-region sampling inputs: captured terrain neighbourhood and rock layers.
// Immutable once built, so workers can share them.
struct SurfaceRegionInput {
    TerrainNeighborhood terrain;
    std::vector<RegionLayer> rocks;
};

// Thread-safe cache of SurfaceRegionInput shared by many samplers, so each
// LOD job does not re-capture the regions its neighbours just captured.
class SurfaceInputCache {
   public:
    // A coarse root patch covers 16x16 regions and the manager runs several
    // such jobs at once; the cache must hold their whole working set or every
    // job re-captures what another one evicted.
    explicit SurfaceInputCache(size_t maxRegions = 4096)
        : maxRegions(std::max<size_t>(8, maxRegions)) {}
    template <typename Make>
    std::shared_ptr<const SurfaceRegionInput> get(uint64_t key, Make&& make) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto it = regions.find(key); it != regions.end())
                return it->second;
        }
        // Built outside the lock; a concurrent duplicate is identical.
        auto value = std::make_shared<const SurfaceRegionInput>(make());
        std::lock_guard<std::mutex> lock(mutex);
        if (regions.size() >= maxRegions) evict();
        auto [it, added] = regions.try_emplace(key, std::move(value));
        if (added) inserted.push_back(key);
        return it->second;
    }
    // A region's generation inputs, captured once however many halos need it.
    // A 5x5 halo would otherwise redo 25 regions per requested one.
    std::shared_ptr<const TerrainRegion> region(const World& world, int x,
                                                int z, const IAssets& assets) {
        const uint64_t key = (uint64_t(uint32_t(x)) << 32) | uint32_t(z);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto it = captured.find(key); it != captured.end())
                return it->second;
        }
        auto value = std::make_shared<const TerrainRegion>(
            TerrainNeighborhood::captureRegion(world, x, z, assets));
        std::lock_guard<std::mutex> lock(mutex);
        if (captured.size() >= maxRegions) {
            for (size_t i = 0; i < maxRegions / 8 && !capturedOrder.empty();
                 ++i) {
                captured.erase(capturedOrder.front());
                capturedOrder.pop_front();
            }
        }
        auto [it, added] = captured.try_emplace(key, std::move(value));
        if (added) capturedOrder.push_back(key);
        return it->second;
    }
    TerrainNeighborhood neighborhood(const World& world, Vec2u center,
                                     const IAssets& assets) {
        return TerrainNeighborhood::assemble(world, center, [&](int x, int z) {
            return *region(world, x, z, assets);
        });
    }

   private:
    // Oldest first: a patch walks its regions in order, so the entries a job
    // still needs are the most recently inserted ones.
    void evict() {
        const size_t drop = maxRegions / 8;
        for (size_t i = 0; i < drop && !inserted.empty(); ++i) {
            regions.erase(inserted.front());
            inserted.pop_front();
        }
    }
    const size_t maxRegions;
    std::mutex mutex;
    std::deque<uint64_t> inserted;
    std::deque<uint64_t> capturedOrder;
    std::unordered_map<uint64_t, std::shared_ptr<const SurfaceRegionInput>>
        regions;
    std::unordered_map<uint64_t, std::shared_ptr<const TerrainRegion>> captured;
};

// Thread-confined cache over immutable world definitions. No chunk allocation,
// lighting, live voxel access or GPU calls. Owner must outlive the sampler.
class SurfaceSampler {
   public:
    enum class WaterDetail { Exact, CertifiedSea, Preview };
    // edits: gameplay changes to show instead of generated terrain (ground
    // height, top block, water). Structures above the generated surface are
    // not part of the height field; see structureTop().
    SurfaceSampler(
        const World& world, const IAssets& assets,
        std::shared_ptr<SurfaceInputCache> shared = nullptr,
        std::shared_ptr<const EditMap> edits = nullptr,
        WaterDetail waterDetail = WaterDetail::Exact,
        std::shared_ptr<const ReservoirSnapshot> reservoirs = nullptr)
        : world(world),
          assets(assets),
          layers(world.genSettings, &assets, world.featureContext.get()),
          shared(std::move(shared)),
          edits(std::move(edits)),
          waterDetail(waterDetail),
          reservoirs(reservoirs         ? std::move(reservoirs)
                     : world.reservoirs ? world.reservoirs->snapshot()
                                        : nullptr) {
        if (world.width <= 0 || world.height <= 0 ||
            world.regions.size() != size_t(world.width) * world.height)
            throw std::invalid_argument("Invalid surface sampling world");
    }
    // Surface after edits: the ground height, its block's material and water.
    SurfaceColumn column(int x, int z);
    enum class PreviewSurface { Geometry, Full, RiverClip };
    GeneratedSurfaceSample initialSurface(
        int x, int z, PreviewSurface detail = PreviewSurface::Full);
    bool fineSurfaceIntersects(int x, int z, int size);
    std::pair<uint16_t, uint16_t> surfaceMaterials(int x, int z);
    // Generated strata at height y. Edits keep the original layers, so a dug
    // pit shows them on its walls.
    uint16_t materialAt(int x, int y, int z);
    uint16_t materialAt(int x, int y, int z, CoverTexel* floorCover);
    // Raw ground height after edits, also used by hydrology and structure
    // support. Terrain meshes use the exterior height below.
    float seasonalTop(int x, int z);
    float exteriorHeight(int x, int z);
    float packTop(int x, int z);
    float iceTop(int x, int z);
    bool weatherAffectsWater(int x0, int z0, int x1, int z1,
                             bool includeSnow = true) const;
    void setSnow(std::shared_ptr<const snow::polar::SurfaceSnapshot> value);
    // Ground height after edits.
    int height(int x, int z);
    // Lower ground below a cliff roof, or the exposed ground elsewhere.
    int groundBed(int x, int z);
    // Surface profile after edits, at the column's ground tile.
    TileShape groundShape(int x, int z);
    WaterSurface waterAt(int x, int z);
    struct MoltenColumn {
        float bottom = 0, top = 0;
        bool falling = false;
        Vec2 flow{};
    };
    void setLava(std::shared_ptr<const LavaFlow::Surface> value) {
        lava = std::move(value);
    }
    MoltenColumn moltenAt(int x, int z);
    bool hasMolten(int x0, int z0, int x1, int z1) const;
    // The render thread can use published water while exact chunks stream in.
    bool submerged(int x, int z, float y, bool preview = false);
    int channelFloorLevel(int x, int z, int radius) const;
    bool hasChannel(int x0, int z0, int x1, int z1) const;
    bool hasUnrefinedWater(int x0, int z0, int x1, int z1) const;
    bool uniformWater(int x0, int z0, int x1, int z1, WaterSurface sample);
    // Ground cover of the column's surface after edits (none where an edit
    // moved the ground).
    CoverTexel cover(int x, int z);
    float grassHeight(int x, int z);
    GrassCanopySample grassCanopy(int x, int z);
    std::shared_ptr<const class FloraSpeciesTable> grassRules;
    // Highest structure tile of the chunk column containing (x, z), or -1.
    int structureTop(int x, int z);
    // Whether the tile belongs to a flagged 3x3 cliff landmark cell.
    bool hasCliffCell(int x, int z) const;
    bool hasCliffRoof(int x, int z);
    // Cliff roofs and glacier walls need explicit faces at coarse LODs.
    bool needsSteppedGeometry(int x0, int z0, int x1, int z1);
    // Replaces the edits and drops the derived caches.
    void setReservoirs(std::shared_ptr<const ReservoirSnapshot> value);
    void setEdits(std::shared_ptr<const EditMap> value);
    bool provisionalWater() const {
        return world.hydrology && waterDetail != WaterDetail::Exact;
    }
    int width() const { return world.width * TerrainTuning::RegionX; }
    int depth() const { return world.height * TerrainTuning::RegionZ; }
    // X and Z wrap around the world; older saves clamp Z to their depth.
    int wrapX(int x) const { return int(WorldWrap::mod(x, width())); }
    int wrapZ(int z) const {
        if (world.wrap().wrapsZ()) return int(WorldWrap::mod(z, depth()));
        return std::clamp(z, 0, depth() - 1);
    }
    // Sphere columns canonicalize as one pair through the joint parity rule;
    // a torus (or a legacy bounded-Z world) keeps independent X/Z wrapping.
    // Every two-coordinate sampler entry point uses this so an atlas boundary
    // alias samples the reflected canonical column instead of the opposite
    // atlas edge.
    void canonicalColumn(int& x, int& z) const;

   private:
    bool hasEdits(int x0, int z0, int x1, int z1);
    bool grassSite(int x, int z, grass::Patch& patch, int& surfaceY, Tile& tile,
                   float& support);
    using RegionInput = SurfaceRegionInput;
    const RegionInput& input(int x, int z);
    uint64_t regionKey(int x, int z) const;
    // Region-scoped terrain sampler so the natural-shape height and proposal
    // caches survive every column of a patch instead of being rebuilt.
    TerrainSampler& samplerFor(int x, int z);
    // Edit of the chunk column containing the wrapped/clamped tile, or null.
    const ColumnEdit* editAt(int x, int z);
    WaterSurface sampleWater(int x, int z, bool preview);
    // Broad cold-water lid for unloaded terrain, derived from the dated
    // regional weather. Explicit ledger ice always wins.
    struct RegionalIce {
        float top = 0;
        bool feature = false;
    };
    RegionalIce regionalIceAt(int x, int z);
    bool iceFeatureAt(int x, int z, bool sea) const;
    WaterSurface projectedWater(int x, int z, bool preview);
    WaterSurface generatedWater(int x, int z, int groundY);
    WaterSurface generatedWaterUncached(int x, int z, int groundY) const;
    mutable std::unordered_map<uint64_t, std::pair<int, WaterSurface>>
        generatedSamples;
    SurfaceColumn generatedColumn(int x, int z);
    CoverTexel generatedCover(int x, int z, const SoilColumn& soil) const;
    uint16_t frozenMaterial(int x, int z, float top);
    std::shared_ptr<const LavaFlow::Surface> lava;
    const World& world;
    const IAssets& assets;
    LayersGenerator layers;
    std::shared_ptr<SurfaceInputCache> shared;
    std::shared_ptr<const EditMap> edits;
    WaterDetail waterDetail;
    std::shared_ptr<const ReservoirSnapshot> reservoirs;
    snow::polar::Baselines polar{world};
    std::shared_ptr<const snow::polar::SurfaceSnapshot> snow;
    std::unordered_map<uint64_t, float> packHeights;
    uint64_t lastEditKey = UINT64_MAX;
    const ColumnEdit* lastEdit = nullptr;
    std::unordered_map<uint64_t, std::shared_ptr<const RegionInput>> regions;
    std::unordered_map<uint64_t, std::unique_ptr<TerrainSampler>> samplers;
    std::unordered_map<uint64_t, int> heights;
    std::unordered_map<uint64_t, WaterSurface> waterSamples;
    std::unordered_map<uint64_t, SurfaceColumn> columns;
    std::unordered_map<uint64_t, bool> steppedGeometry;
    std::unordered_map<uint64_t, RegionalIce> regionalIceTops;
    mutable std::unordered_map<uint64_t, RockColumn> rockSamples;
    std::unordered_map<const Bytes*, std::unique_ptr<Chunk>> localGeometry;
    RockColumn rockColumnAt(const RegionInput& data, int x, int z) const;
    uint16_t material(const RegionInput& data, const SurfaceColumn& column,
                      int x, int y, int z) const;
};
