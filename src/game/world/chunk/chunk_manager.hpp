#pragma once

#include <bitset>
#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "render/ui_context.hpp"
#include "world/chunk/camera_work_queue.hpp"
#include "world/chunk/chunk_mesher.hpp"
#include "world/consts.hpp"
#include "world/flora/flora_generator.hpp"
#include "world/generation/layers_generator.hpp"
#include "world/generation/location_generator.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/save/region_file.hpp"
#include "world/structures/structure_overrides.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/trees/tree_wood_lod.hpp"

class WorldEditor;
class TerrainEdits;

namespace anym::placeables {
class FullCellOverlay;
struct FullCellChange;
}  // namespace anym::placeables

enum class ChunkState { Unloaded, Queued, Ready };
enum class MeshState { None, Queued, Built };

struct ChunkHandle {
    Vec2u regionCoord{};
    uint64_t identity = 0;
    ChunkState state = ChunkState::Unloaded;
    std::shared_ptr<Chunk> data;
    MeshState meshState = MeshState::None;
    bool dirtyPending = false;
    bool meshUrgent = false;
    uint64_t meshRevision = 0;
    // Terrain/neighbor changes invalidate snapshots. Water-only changes can
    // leave a slightly older mesh drawable until its successor is ready.
    uint64_t meshTopologyRevision = 0;
    MeshHandle mesh, waterMesh;
    LakeMeshSurface lakeSurface;
    bool hasWaterGeometry = false;
    bool initialised = false;
    bool uploaded = false;
    uint64_t uploadedRevision = 0;
    // Tile contents differ from what the region file holds (freshly
    // generated, or modified through markModified). Lighting never sets it.
    bool persistDirty = false;
    // Loaded from disk with solid/air different from generated terrain
    // (an earlier gameplay edit).
    mutable std::optional<bool> edited;
    std::vector<uint32_t> waterBodies;
    std::vector<uint32_t> waterReaches;
    // Generated structure voxels at the revision used to prepare this chunk.
    // Tree wood is reconciled separately through TreeStamp.
    std::shared_ptr<const structure_voxels::Slab> structureBaseline;
    // Plants anchored in this chunk (null: none). Replaced, never mutated.
    FloraLayerPtr flora;
    // When its tree wood was last brought up to date (saved with plants).
    TreeStamp trees;
    std::vector<BlockVertex> vertices;
    std::vector<uint32_t> indices;

    bool canPublishMesh(uint64_t revision) const {
        return revision >= meshTopologyRevision &&
               (!uploaded || revision > uploadedRevision);
    }
};

struct FinishedMesh {
    ChunkCoord coord;
    ChunkMesh mesh;
    uint64_t identity;
    uint64_t revision;
};

struct SolidCellRevision {
    uint64_t chunkIdentity;
    uint64_t topology;
    uint16_t index;
    bool operator==(const SolidCellRevision&) const = default;
};

struct VersionedSolidCell {
    SolidCellSnapshot cell;
    SolidCellRevision revision;
};

// Main-thread requests/dispatch/publication, with bounded immutable worker
// jobs.
class ChunkManager {
   public:
    ChunkManager(const LocationGenerator& gen, ThreadPool& pool,
                 const ChunkMesher* mesher, const World& world, IAssets* assets,
                 std::optional<std::vector<TreeLandmark>> preparedLandmarks =
                     std::nullopt);
    ~ChunkManager();

    Signal<const ChunkCoord&> becameReady;
    Signal<const ChunkCoord&> removed;
    // Tile light or opacity of a Ready chunk changed. Geometry may be
    // unchanged; listeners refresh light volumes around the chunk.
    Signal<const ChunkCoord&> lightChanged;
    Signal<const ChunkCoord&> waterChanged;
    Signal<uint64_t> columnWaterChanged;
    // Published placed-item full cells changed. Consumers invalidate the
    // listed buckets; the overlay itself is immutable and queried through
    // fullCells(). Full cells are not terrain edits and never enter chunk
    // storage or saves.
    Signal<const anym::placeables::FullCellChange&> fullCellsChanged;
    const World& world() const { return terrainWorld; }
    Reservoirs* reservoirs() const { return terrainWorld.reservoirs.get(); }
    WaterVolume transferWater(uint32_t body, WaterVolume amount,
                              ReservoirExchange reason);
    WaterVolume divertWater(uint32_t body, TilePos recipient,
                            WaterVolume amount);
    size_t flowWater(size_t cellBudget, bool gameTime = false);
    // The standing body or reach owning a loaded reservoir water cell. The
    // dated weather input boundary uses it to route rain and meltwater.
    std::optional<Reservoirs::Sink> waterSinkAt(TilePos pos);
    // Recheck edited faces against live tiles before moving any water.
    void waterBlockEdited(TilePos pos);
    // Generator-38 swamp/marsh water is plain tile water with no reservoir
    // body. Adopt the connected puddle into the local finite-volume solver so
    // it can spill and evaporate. Surface ice passes wake=false.
    bool adoptWetlandWater(TilePos pos, bool wake = true);
    void commitWaterEdits();
    void advanceLava(uint64_t targetStep, WorldEditor& editor);
    Signal<std::span<const TilePos>> lavaInundated;
    // Bind the world save before any streaming jobs are requested.
    void setTerrainEdits(TerrainEdits& edits) { terrainEdits = &edits; }
    // Allows cheap steps to keep up with the x1000 gameplay cap. The time
    // budget takes precedence when steps are expensive.
    static constexpr size_t MaxWaterStepsPerUpdate = 256;
    // Numeric work limits for one update. They bound the flood's total frame
    // cost instead of letting one broad basin or a fast-forward sweep spend
    // an arbitrary amount at once. The defaults are conservative headroom for
    // the reference machine; callers may lower them in tests or diagnostics.
    struct WaterWorkLimits {
        size_t surveySites = 4;
        size_t surveySamples = 2048;
        size_t surveyTraceCells = 8192;
        size_t flowCells = 65536;
        size_t drainCells = 8192;
    };
    struct WaterWorkStats {
        size_t surveySamples = 0;
        size_t surveyTraceCells = 0;
        size_t flowCells = 0;
        size_t drainCells = 0;
        size_t publications = 0;
        size_t dirtyChunks = 0;
        size_t pendingSurveys = 0;
        bool limited = false;
    };
    void setWaterWorkLimits(WaterWorkLimits limits) {
        waterWorkLimits = limits;
    }
    WaterWorkLimits waterLimits() const { return waterWorkLimits; }
    WaterWorkStats lastWaterWorkStats() const { return waterWorkStats_; }
    size_t pendingWaterSurveys() const;
    // Advance toward the clock's game seconds, leaving unprocessed seconds
    // on the ledger for later frames. Check the time budget between steps.
    void advanceWater(uint64_t targetStep,
                      std::chrono::steady_clock::duration workBudget =
                          std::chrono::milliseconds(3));
    // Immutable render heights for falls in and around a slab.
    ChunkMesher::WaterDropFn captureWaterDrops(ChunkCoord coord) const;
    // The aquifer saturation of the rock stratum at this tile, or 0 when the
    // tile is air, water, soil, or above the surface. Springs register an
    // outlet where an edit exposes such rock to open air.
    float aquiferAt(int x, int y, int z);
    // Emitted when an edit exposes or seals an aquifer-bearing rock face:
    // (tile, exposed). TerrainEditState routes these to Reservoirs outlets.
    Signal<std::pair<TilePos, bool>> aquiferExposed;
    // A chunk's drawn geometry changed (new mesh uploaded, or emptied).
    Signal<const ChunkCoord&> meshUploaded;
    // The plants of a Ready chunk changed (setFlora). Chunks becoming
    // ready announce their plants through becameReady.
    Signal<const ChunkCoord&> floraChanged;
    // Generated structures changed in a column: key (x << 32 | z).
    Signal<uint64_t> columnStructuresChanged;
    Signal<const ChunkCoord&> structureRebased;
    // A chunk column's last chunk was unregistered: column key.
    Signal<uint64_t> columnReleased;
    void setFocus(Vec3 value) { focus = value; }
    // X wrapping of the world this manager streams (disabled without a map).
    WorldWrap wrap() const { return terrainWorld.wrap(); }
    // Shape-independent topology authority for canonical tile/chunk/region
    // identity and signed image frames. Torus delegates to WorldWrap; sphere
    // uses the joint block parity and never wraps X and Z independently.
    const SurfaceTopology& topology() const {
        // Fixtures and world loaders may install dimensions after the manager
        // is constructed; keep the authority live while the world is static.
        if (!topologyValid_ || cachedShape_ != terrainWorld.shape ||
            cachedProjection_ != terrainWorld.projectionVersion ||
            cachedWidth_ != terrainWorld.width ||
            cachedHeight_ != terrainWorld.height ||
            cachedGenerator_ != terrainWorld.generatorVersion) {
            surfaceTopology = terrainWorld.topology();
            cachedShape_ = terrainWorld.shape;
            cachedProjection_ = terrainWorld.projectionVersion;
            cachedWidth_ = terrainWorld.width;
            cachedHeight_ = terrainWorld.height;
            cachedGenerator_ = terrainWorld.generatorVersion;
            topologyValid_ = true;
        }
        return surfaceTopology;
    }
    TileImage canonicalTileAt(int64_t x, int64_t z, int y = 0) const {
        return topology().canonicalTile(x, z, y);
    }
    ChunkImage canonicalChunkAt(int64_t cx, int64_t cy, int64_t cz) const {
        return topology().canonicalChunk(cx, cy, cz);
    }
    // Canonical Z tile/chunk; negative/overflowing values wrap for new
    // worlds and stay out of bounds for older saves.
    int canonicalTileZ(int z) const {
        const auto w = wrap();
        return w.wrapsZ() ? int(w.wrapTileZ(z)) : z;
    }
    int64_t canonicalChunkZ(int64_t z) const {
        const auto w = wrap();
        return w.wrapsZ() ? w.wrapChunkZ(z) : z;
    }
    void update(WorldEditor* editor = nullptr);
    // stored: saved chunk payload; the chunk is decoded instead of generated.
    // storedFlora: its saved plants; a saved chunk without them regrows its
    // generated plants.
    void registerChunk(const ChunkCoord& coord, const ChunkCoord& regionOrigin,
                       const Region* region, ChunkBlob stored = nullptr,
                       ChunkBlob storedFlora = nullptr,
                       ChunkBlob storedBaseline = nullptr);
    Chunk* request(const ChunkCoord& coord);
    Chunk* requestLighting(const ChunkCoord& coord, ChunkCoord beneficiary);
    bool isRegistered(const ChunkCoord& coord) const;
    bool isReady(const ChunkCoord& coord) const;
    // Requested and waiting for (or running) its generation job.
    bool isQueued(const ChunkCoord& coord) const;
    // A ready slab differs from the terrain or structures it was built against.
    bool isEdited(const ChunkCoord& coord) const;
    uint8_t generatedTerrainBlock(unsigned chunkX, unsigned chunkZ,
                                  const ColumnGenerationInput& column,
                                  int y) const;
    const structure_voxels::Slab* structureBaseline(
        const ChunkCoord& coord) const;
    // Generated surface inputs of a registered chunk column, or null for an
    // unregistered column or a world without a map (fixtures).
    std::shared_ptr<const ChunkColumnInputs> generatedColumns(unsigned chunkX,
                                                              unsigned chunkZ);
    // Uploaded for the current solid topology; water may have stepped again.
    bool isMeshUploaded(const ChunkCoord& coord) const;
    // An older uploaded revision remains drawable while its replacement is
    // queued (for example, after sunlight changes).
    bool hasUploadedMesh(const ChunkCoord& coord) const;
    Chunk* getChunk(const ChunkCoord& coord);
    std::shared_ptr<Chunk> getChunkShared(const ChunkCoord& coord);
    const Tile* tileAt(int tx, int ty, int tz);
    std::optional<ShapedTile> cellAt(int tx, int ty, int tz);
    // Owner-thread read. The returned value may outlive the loaded slab.
    std::optional<VersionedSolidCell> solidCellAt(TilePos pos);
    // The chunk's own solids without the environmental projection. Used by
    // the snow simulation as its terrain.
    std::optional<tile_geometry::CellGeometry> rawCellGeometryAt(TilePos pos);
    // Projected water at a loaded column. `ground` is the column's surface
    // tile. Missing columns return nullopt.
    std::optional<std::pair<int, WaterSurface>> projectedWaterAt(int x, int z);
    // Generated + reservoir water of a registered column, without reading the
    // live cell. Used by habitat checks that then look at the tiles.
    std::optional<std::pair<int, WaterSurface>> waterSurfaceAt(int x, int z);
    // Main-thread queries. Missing means unloaded or non-soil.
    std::optional<int> soilQualityAt(TilePos p) const;
    // Known plant supports and unloaded generated surface billboards.
    int supportQuality(TilePos p) const;
    double growthRateAt(TilePos p) const {
        return soil_quality::growthRate(supportQuality(p));
    }
    bool setSoilQuality(TilePos p, int quality);
    Signal<const ChunkCoord&> soilChanged;
    bool usesSoilQuality() const;
    // Cover species the current supporting soil would use in its column,
    // resolved from the same cover rules as generation.
    GroundCoverProfile coverProfileAt(int64_t x, int64_t z, uint8_t soilId,
                                      bool submerged = false);
    // Whether an existing plant still has the water habitat its species
    // requires (submersion, sea/fresh kind and depth). Dry terrestrial plants
    // pass. Unloaded water columns pass until they can be checked.
    bool floraHabitatValid(const ChunkCoord& coord, const FloraInstance& plant,
                           const FloraSpeciesRule& rule);
    // Environmental solids projected over the world (deposited snow). They
    // participate in meshing and queries but never in saves or edit history.
    void setEnvironment(std::shared_ptr<const EnvironmentMap> environment);
    // Increases when the projected environment is replaced or mutated in
    // place. Physics colliders mix it into their stale-snapshot check.
    uint64_t environmentRevision() const { return environmentRevision_; }
    std::shared_ptr<const ChunkEnvironment> environmentFor(
        const ChunkCoord& coord) const;
    // Placed-item full-cell overlay consumed by sky, light, fluid and room
    // queries. Null means no certified full cells. Publishing a new overlay
    // wakes local water and announces the affected buckets; it never marks a
    // chunk persist-dirty because the placed records own the save data.
    void setFullCells(
        std::shared_ptr<const anym::placeables::FullCellOverlay> overlay);
    std::shared_ptr<const anym::placeables::FullCellOverlay> fullCells() const {
        return fullCells_;
    }
    bool fullCellAt(int x, int y, int z) const;
    // Geometry of a cell that needs sub-cell water capacity. Nullopt means a
    // uniform open cell (full 1 m capacity); a certified full-cell item is a
    // closed profile even when its chunk is not resident.
    std::optional<fluid::Profile> fluidProfileAt(TilePos pos);
    // Exact profiles of partial cells are expensive (65 volume buckets).
    // Reuse them while the solid-cell revision is unchanged.
    struct CachedFluidProfile {
        SolidCellRevision revision;
        fluid::Profile profile;
    };
    static constexpr size_t MaxCachedProfiles = 8192;
    std::unordered_map<TilePos, CachedFluidProfile> profileCache;
    // In-memory storage edit for the owner thread. This invalidates mesh
    // snapshots. Gameplay edits go through WorldEditor for persistence
    // and notifications.
    CellPieceEdit setCellPieces(TilePos pos, SolidCellRevision expected,
                                std::span<const CellPiece> replacement,
                                bool playerEdit = false);
    // Main-thread view of the substrate under a living root.
    const RootVoxel* rootAt(int x, int y, int z);
    void unregister(const ChunkCoord& coord);
    void markDirty(const ChunkCoord& coord, bool urgent = false,
                   bool waterOnly = false);
    void markAllDirty();
    // Announces new light values without remeshing.
    void markLightChanged(const ChunkCoord& coord);
    // Records a gameplay edit of a Ready chunk, including shape-only changes.
    // This invalidates pending topology work and marks the chunk for saving.
    void markModified(const ChunkCoord& coord);
    bool isPersistDirty(const ChunkCoord& coord) const;
    // Monotonic stamp of a Ready chunk's solid storage and topology. Physics
    // colliders use it to discard stale snapshots without reading mesh state.
    uint64_t collisionRevision(const ChunkCoord& coord) const {
        const auto it = chunks.find(coord);
        if (it == chunks.end()) return 0;
        const uint64_t data = it->second.data ? it->second.data->solidStamp : 0;
        return it->second.identity ^
               (it->second.meshTopologyRevision * 0x9E3779B97F4A7C15ull) ^
               (data * 0xC2B2AE3D27D4EB4Full);
    }
    // Owner-thread solid snapshot of one cell in a Ready chunk, including
    // environmental cover. Physics collider builders use this instead of
    // re-deriving provenance.
    std::optional<SolidCellSnapshot> solidCellInChunk(const ChunkCoord& coord,
                                                      int x, int y,
                                                      int z) const {
        const auto it = chunks.find(coord);
        if (it == chunks.end() || it->second.state != ChunkState::Ready)
            return std::nullopt;
        const ChunkMeshSnapshot view{it->second.data,
                                     it->second.structureBaseline,
                                     grownBlocks(), environmentFor(coord)};
        return view.solidCellAt(Chunk::cell(x, y, z));
    }
    // Plants of a Ready chunk (null when none or not ready).
    FloraLayerPtr flora(const ChunkCoord& coord) const;
    std::optional<float> floraAnchorHeight(const ChunkCoord& coord,
                                           const FloraInstance& plant,
                                           const FloraSpeciesRule& rule);
    // Replaces a Ready chunk's plants and announces it (floraChanged).
    // persist: the change must be saved (false for derived bookkeeping such
    // as FloraLayer::resolvedDay, which is recomputed after a reload).
    void setFlora(const ChunkCoord& coord, FloraLayerPtr layer,
                  bool persist = true);
    // Species rules (empty without flora data).
    const FloraSpeciesTable& floraSpecies() const { return *floraTable; }
    // Seed of the world's plant placement (generateFlora).
    uint32_t floraSeed() const { return floraSeed_; }
    // Tree species rules (empty without tree data).
    const TreeSpeciesTable& treeSpecies() const { return *treeTable; }
    // Living wood block ids: edit detection and distant structures treat
    // them as air (docs/handoff/trees.md).
    const GrownBlockSet& grownBlocks() const { return treeTable->grown(); }
    // Massive trees of the whole map (placeTreeLandmarks).
    const std::vector<TreeLandmark>& treeLandmarks() const { return landmarks; }
    // Trees over a registered chunk column, or null while its region tree
    // jobs are still running (or for an unregistered column).
    std::shared_ptr<const TreeColumn> treeColumn(unsigned chunkX,
                                                 unsigned chunkZ) const;
    // What a registered chunk column's generated content comes from:
    // terrain inputs and structure voxels. Prepared on demand (terrain
    // sampling, tree set jobs); std::nullopt until the trees are ready, for
    // unregistered columns and without a world map. Main thread.
    struct ColumnSources {
        std::shared_ptr<const ChunkColumnInputs> terrain;
        structure_voxels::ColumnPtr structures;
        bool hasTrees = false;
    };
    std::optional<ColumnSources> columnSources(unsigned chunkX,
                                               unsigned chunkZ);
    // Day tree wood is generated for (setFloraDay).
    int32_t woodDay() const { return floraDay; }
    // Capture a column's generation inputs without registering any slabs.
    // The returned work may generate missing tree sets on a worker.
    std::function<ColumnSources()> snapshotColumnSources(unsigned cx,
                                                         unsigned cz);
    // Replace the generated indexes for kinds other than trees. This affects
    // generation, sky and landmarks. Live tile changes go through WorldEditor.
    void setGeneratedStructureKinds(std::vector<structure_voxels::Kind> kinds);
    void appendStructureLandmarks(
        std::vector<structure_voxels::SourcePtr>& sources, const Vec3& eye,
        float range) const;
    void setStructureOverrides(structure_voxels::Overrides overrides);
    const structure_voxels::Overrides& structureOverrides() const {
        return savedStructures;
    }
    uint64_t structureOverrideRevision() const { return overrideRevision; }
    uint64_t generatedStructureRevision() const { return structureRevision; }
    // Tree stamp of a Ready chunk.
    TreeStamp treeStamp(const ChunkCoord& coord) const;
    // Records that a Ready chunk's wood is up to date with `stamp`.
    // persist: its tiles changed and must be saved with the stamp.
    void setTreeStamp(const ChunkCoord& coord, TreeStamp stamp, bool persist);
    // Cut and planted trees (structures.dat). Set the loaded overrides before
    // regions register; later changes come with updateTree.
    void setTreeOverrides(TreeOverridesPtr overrides);
    const TreeOverridesPtr& treeOverrides() const { return overrides; }
    // Seed of tree placement (RegionTreesInput::seed).
    uint32_t treePlacementSeed() const { return treeSeed; }
    // Replaces (or adds) one tree in the set of the region holding its
    // anchor and rebuilds the tree columns it covers (old and new bounds).
    // Chunk jobs that used an older column are redone.
    void updateTree(const TreeInstancePtr& tree,
                    const TreeTileBox& oldBounds = {});
    // Takes a tree out of the world (it died): its region set, landmark
    // cache, billboards and the tree lists of the columns it touched. Its
    // removal must already be in the overrides (TreeRecord::removed, or
    // the planted record erased), so rebuilt sets agree.
    void removeTree(const TreeInstancePtr& tree);
    // fn(chunkX, chunkZ, column) for every built tree column with trees.
    template <typename F>
    void forEachTreeColumn(F&& fn) const {
        for (const auto& [key, cache] : columnInputs)
            if (cache.trees && !cache.trees->trees.empty())
                fn(unsigned(key >> 32), unsigned(key & 0xFFFFFFFFu),
                   *cache.trees);
    }
    // fn(tree) for every tree of the built region sets (the regions around
    // the loaded area: distant trees).
    template <typename F>
    void forEachTree(F&& fn) const {
        for (const auto& [region, set] : treeSets)
            for (const auto& tree : *set) fn(tree);
    }
    // Landmarks within `range` tiles of (x, z), built ones only; the
    // regions of missing ones get tree jobs. Landmarks stay cached once
    // built (a handful per world), so they are seen from kilometres away.
    std::vector<TreeInstancePtr> landmarkTrees(double x, double z,
                                               double range);
    // Regions whose tree sets the renderer wants (crowns out to the distant
    // mesh range), nearest first: they get low-priority-order tree jobs
    // after the sets chunks wait for, and stay built while wanted.
    void wantTreeSets(const std::vector<Vec2u>& regions);
    bool hasTreeSet(Vec2u region) const { return treeSets.contains(region); }
    // Increases whenever a region tree set is built or released.
    uint64_t treeSetsRevision() const { return treeSetsRevision_; }
    // Far billboards of a region (regionBillboards and large flora), or null
    // until built. Cached until releaseBillboards.
    struct RegionBillboards {
        std::vector<TreeBillboard> trees;
        std::vector<FloraBillboard> flora;
        // Vertical extent of the large flora for region culling.
        float floraLow = 0, floraHigh = 0;
    };
    using BillboardSet = std::shared_ptr<const RegionBillboards>;
    BillboardSet billboards(Vec2u region) const;
    // Regions whose billboards are wanted, nearest first: update() keeps
    // MaxBillboardJobs low-priority jobs busy building them.
    void wantBillboards(std::vector<Vec2u> regions);
    // Increases whenever a billboard set is built.
    uint64_t billboardRevision() const { return billboardRevision_; }
    // Drops billboard sets of regions farther than `range` tiles.
    void releaseBillboards(double x, double z, double range);
    static constexpr size_t MaxBillboardJobs = 2;
    // World map size in regions along Z (0 without a map).
    int worldHeightRegions() const { return terrainWorld.height; }
    // Increases whenever a tree changes (renderers refresh).
    uint64_t treeRevision() const { return treeRevision_; }
    // Game day new chunks generate their plants for: the epoch's placement
    // (FloraSimulation::CatchUpDays long), ages counted back from this day.
    void setFloraDay(int32_t day) { floraDay = std::max(0, day); }
    static uint32_t floraEpochSalt(int32_t day) {
        return uint32_t(day / FloraEpochDays) * 0x9e3779b9u;
    }
    static constexpr int32_t FloraEpochDays = 365;
    // Plants of a Ready chunk as generation would place them with the world
    // seed varied by `salt`, on its live tiles. Synchronous (a few ms);
    // empty without generation inputs (map-less fixtures).
    FloraLayer regenerateFlora(const ChunkCoord& coord, uint32_t salt);
    // Captures immutable copies of dirty Ready chunks and clears their
    // persistDirty flags.
    RegionSnapshot snapshotRegion(Vec2u region);
    // The same for one chunk column (all slabs), appended to out.
    void snapshotColumn(unsigned cx, unsigned cz, RegionSnapshot& out);
    int getColumnTopY(unsigned cx, unsigned cz) const;
    int getStructureTopY(unsigned cx, unsigned cz) const;
    void raiseColumnTopY(unsigned cx, unsigned cz, int worldY);
    int generatedSurfaceY(unsigned tileX, unsigned tileZ,
                          bool includeWaterCover = false);
    size_t cachedColumnInputs() const { return columnInputs.size(); }
    // Uploads finished meshes. Call on the main thread before drawing. Kept
    // inline: the headless test library does not link bgfx.
    void uploadReadyMeshes(IRenderer& renderer) {
        // Meshes whose GPU buffers could not be created (out of bgfx
        // handles) wait for the next frame; the chunk stays not uploaded, so
        // distant proxies and tree stand-ins keep covering it.
        decltype(readyMeshes) retry;
        for (auto& result : readyMeshes) {
            auto it = chunks.find(result.coord);
            if (it == chunks.end() || it->second.identity != result.identity ||
                !it->second.canPublishMesh(result.revision))
                continue;
            auto& handle = it->second;
            // Reserve both replacements before touching either drawn buffer.
            // A failed allocation keeps the previously complete presentation.
            MeshHandle ground, water;
            const auto reserve = [&](const ChunkGeometry& geometry,
                                     const MeshHandle& existing,
                                     MeshHandle& replacement) {
                if (geometry.vertices.empty()) return true;
                if (existing.drawable()) {
                    const auto& gpu = std::get<DynamicMesh>(existing.get());
                    if (geometry.vertices.size() <= gpu.capacityVerts &&
                        geometry.indices.size() <= gpu.capacityIndices)
                        return true;
                }
                replacement.initDynamic<BlockVertex>(&renderer,
                                                     geometry.vertices.size(),
                                                     geometry.indices.size());
                return replacement.drawable();
            };
            if (!reserve(result.mesh, handle.mesh, ground) ||
                !reserve(result.mesh.water, handle.waterMesh, water)) {
                retry.push_back(std::move(result));
                continue;
            }
            const auto upload = [](const ChunkGeometry& geometry,
                                   MeshHandle& existing,
                                   MeshHandle& replacement) {
                if (geometry.vertices.empty()) {
                    existing.release();
                    return;
                }
                if (replacement.drawable()) {
                    replacement.update(
                        geometry.vertices.data(), geometry.vertices.size(),
                        geometry.indices.data(), geometry.indices.size(), true);
                    existing = std::move(replacement);
                } else {
                    existing.update(
                        geometry.vertices.data(), geometry.vertices.size(),
                        geometry.indices.data(), geometry.indices.size(), true);
                }
            };
            upload(result.mesh, handle.mesh, ground);
            upload(result.mesh.water, handle.waterMesh, water);
            handle.initialised = !result.mesh.vertices.empty();
            handle.uploaded = true;
            handle.uploadedRevision = result.revision;
            handle.lakeSurface = result.mesh.lakeSurface;
            handle.vertices = std::move(result.mesh.vertices);
            handle.indices = std::move(result.mesh.indices);
            handle.hasWaterGeometry = !result.mesh.water.indices.empty();
            if (handle.initialised || handle.hasWaterGeometry)
                meshed.insert(result.coord);
            else
                meshed.erase(result.coord);
            meshUploaded.emit(result.coord);
        }
        readyMeshes = std::move(retry);
    }
    MeshHandle* getMesh(const ChunkCoord& coord);
    MeshHandle* getWaterMesh(const ChunkCoord& coord);
    const LakeMeshSurface& waterMeshSurface(ChunkCoord coord) const {
        return chunks.at(coord).lakeSurface;
    }

    bool hasGenerationWork() const {
        return !generationQueue.empty() || !generationJobs.empty() ||
               !treeJobs.empty() || !treeRequests.empty();
    }
    bool hasStructureWork() const {
        return !rebaseQueue.empty() || !structureJobs.empty();
    }
    size_t generationInFlight() const { return generationJobs.size(); }
    // Region tree-set jobs running, and regions waiting for a job slot.
    size_t treeJobsInFlight() const { return treeJobs.size(); }
    size_t pendingTreeSets() const { return treeRequests.size(); }
    // Caps concurrent tree-set jobs (0 holds every request; tests use it to
    // keep a region's trees from building).
    void setMaxTreeJobs(size_t value) { maxTreeJobs = value; }
    size_t meshInFlight() const { return meshJobs.size(); }
    // The worker pool (for systems that build on chunk data, like tree
    // wood updates).
    ThreadPool& threadPool() const { return pool; }
    bool meshInFlight(ChunkCoord coord) const {
        return std::any_of(meshJobs.begin(), meshJobs.end(),
                           [&](const auto& job) { return job.coord == coord; });
    }
    size_t pendingGeneration() const { return generationQueue.size(); }
    // Main-thread time per update() for choosing and submitting jobs (tests
    // use 0: exactly one pick per update).
    void setDispatchBudget(std::chrono::nanoseconds value) {
        dispatchBudget = value;
    }
    // Withdraws queued chunks (not yet submitted) outside the cube of
    // `radius` chunks around `centre`, unless they are the sunlight
    // prerequisite of a chunk inside it. Fast travel otherwise leaves an
    // ever-growing queue behind the camera.
    void withdrawOutside(ChunkCoord centre, int radius);

    template <typename F>
    void forEachReady(F&& fn) {
        for (auto& [coord, handle] : chunks)
            if (handle.state == ChunkState::Ready) fn(coord, *handle.data);
    }
    // Chunks that currently own an uploaded, non-empty GPU mesh. Much smaller
    // than the registered set, which covers every slab of resident regions.
    template <typename F>
    void forEachMeshed(F&& fn) {
        for (const auto& coord : meshed) fn(coord);
    }
    size_t meshedCount() const { return meshed.size(); }
    template <typename F>
    bool withChunkLocked(const ChunkCoord& coord, F&& fn) {
        std::lock_guard<std::mutex> lock(tileAtMutex);
        auto* chunk = getChunk(coord);
        if (!chunk) return false;
        fn(*chunk);
        return true;
    }

   private:
    struct PendingInfo {
        ChunkCoord regionOrigin;
        const Region* region;
        std::optional<ChunkCoord> beneficiary;
        ChunkBlob stored;
        ChunkBlob storedFlora;
        ChunkBlob storedBaseline;
    };
    struct GeneratedChunk {
        std::shared_ptr<Chunk> data;
        bool fromDisk = false;
        bool edited = false;
        FloraLayerPtr flora;
        // Plants were regrown for a saved chunk: save them.
        bool floraRegrown = false;
        TreeStamp trees = {};
        // Tree wood was added to a saved chunk: save it.
        bool treesPlaced = false;
        bool baselineChanged = false;
        bool iceApplied = false;
        // The source snapshot the job used; a replacement makes it stale.
        structure_voxels::ColumnPtr structuresUsed = {};
        std::shared_ptr<const structure_voxels::Slab> structureBaseline = {};
    };
    struct GenerationJob {
        ChunkCoord coord;
        uint64_t identity;
        std::future<GeneratedChunk> future;
    };
    struct MeshJob {
        ChunkCoord coord;
        uint64_t identity;
        std::future<FinishedMesh> future;
    };
    bool canMesh(ChunkCoord coord) const;
    // The greedy mesher would emit no geometry: the chunk is all air, or it
    // is solid and every face neighbour covers it. Reads live tiles.
    bool hasNoGeometry(ChunkCoord coord) const;
    void submitMesh(ChunkCoord coord);
    // Publishes an empty mesh without a worker job.
    void finishEmptyMesh(ChunkCoord coord);
    void dispatchGeneration();
    void dispatchMeshes();
    void publishGenerated(ChunkCoord coord, uint64_t identity,
                          GeneratedChunk data);
    void collect();

    std::shared_ptr<const EnvironmentMap> environment =
        std::make_shared<const EnvironmentMap>();
    uint64_t environmentRevision_ = 0;
    std::shared_ptr<const anym::placeables::FullCellOverlay> fullCells_;
    bool reconcileWater(Chunk& chunk, ChunkCoord coord,
                        const ChunkColumnInputs* columns,
                        bool refreshLocal = false,
                        const std::bitset<Chunk::SIZE_X * Chunk::SIZE_Z>*
                            dirty = nullptr) const;
    TilePos canonicalLava(TilePos p) const;
    uint64_t generatedLavaOwner(TilePos pos) const;
    void defineCrater(uint64_t owner);
    void trackLavaEdit(TilePos pos);
    void resumeLava(ChunkCoord coord);
    bool projectLava(Chunk& chunk, ChunkCoord coord,
                     const ChunkColumnInputs* columns, bool dirty = false);
    std::optional<int> lavaCapacity(
        TilePos pos, const tile_geometry::CellGeometry* geometry = nullptr,
        std::optional<int>* floor = nullptr);
    void dirtyCrater(uint64_t owner);
    void queueLavaProjection(ChunkCoord slab);
    std::deque<ChunkCoord> lavaProjection;
    std::unordered_set<ChunkCoord> queuedLavaProjection;
    uint64_t lavaStep = 0;
    struct RecentLiquidMotion {
        ChunkMesher::LiquidMotion motion;
        std::chrono::steady_clock::time_point updated;
        uint64_t step = 0;
    };
    std::unordered_map<ChunkCoord,
                       std::unordered_map<uint16_t, RecentLiquidMotion>>
        liquidMotion;
    void recordLiquidMotion(
        std::span<const ReservoirChange::Transfer> transfers, LiquidType kind);
    void expireLiquidMotion();

    Reservoirs::CellAccess waterAccess(TilePos pos);
    // The standing body or reach owning a loaded reservoir water cell.
    WaterSurface waterSourceAt(TilePos pos);
    // Open fraction (0..255) of the face joining two cells, using the same
    // partial-solid geometry as local flow, meshing and collision.
    uint8_t waterOpeningAt(TilePos from, TilePos to, float sourceFill = 1.f);
    // Rendered continuity from an active spill to its receiving pool.
    struct WaterDrop {
        int bottom, top;
        float entryHeight;
        TilePos donor;
        uint64_t suppliedAt;
    };
    std::unordered_map<uint64_t, std::vector<WaterDrop>> waterDrops;
    void setWaterDrop(TilePos mouth, std::optional<WaterDrop> drop = {});
    void recordWaterDrop(TilePos donor, TilePos mouth, float donorFill = 0);
    void expireWaterDrops(uint64_t step);
    // Certifies dug channels whose local water links a standing body to a
    // lower receiver. New mouths start a resumable survey; stepBasinSurveys
    // advances them within the update's numeric budget.
    void surveyChannels(Reservoirs& water, size_t mouths);
    bool surveyChannel(Reservoirs& water, TilePos mouth,
                       size_t& traceCellBudget);
    struct PendingBasinSurvey;
    struct BasinFloorContext;
    void stepBasinSurveys(Reservoirs& water, size_t& sampleBudget);
    void cancelBasinSurveys(TilePos edited);
    std::optional<int> basinFloorAt(BasinFloorContext& context, Vec2i column,
                                    int head);
    const ColumnGenerationInput* waterColumnAt(TilePos pos) const;
    bool waterIntakeCandidate(TilePos pos);
    void updateWaterTopology(Reservoirs& water);
    void detectLakeSplit(Reservoirs& water, TilePos outlet);
    void reconnectLakes(Reservoirs& water);
    std::optional<std::pair<uint32_t, Reservoirs::BreachSurvey>> riverDamAt(
        TilePos pos, bool existing = false);
    std::optional<TilePos> riverMouthAnchor(Vec2i source, uint32_t reach) const;
    std::vector<TilePos> riverWallCandidates(TilePos source, uint32_t reach);
    void tickWater(Reservoirs& water, uint64_t step, size_t& drainCellBudget);
    void reservoirChanged(const ReservoirChange& change);
    void indexWater(ChunkCoord coord, const ChunkColumnInputs& columns);
    std::shared_ptr<const ChunkColumnInputs> projectedColumns(
        std::shared_ptr<const ChunkColumnInputs> columns, unsigned cx,
        unsigned cz, const ReservoirSnapshot& snapshot) const;
    Signal<const ReservoirChange&>::Connection reservoirConnection;
    std::unordered_map<uint32_t, std::unordered_set<ChunkCoord>> waterChunks;
    std::unordered_map<uint32_t, std::unordered_set<ChunkCoord>>
        waterReachChunks;
    bool lakeJoinsPending = false;
    std::set<TilePos, TilePosLess> waterEdits;
    std::set<TilePos, TilePosLess> waterTopologyEdits;
    std::set<TilePos, TilePosLess> waterDirectEdits;
    std::unique_ptr<TerrainEdits> localEdits;
    TerrainEdits* terrainEdits = nullptr;
    uint64_t soilRevision = 0;
    friend class WorldEditor;
    void soilBlockChanged(TilePos p, uint8_t block);
    void refreshSoil(TilePos p, int quality);
    std::optional<TilePos> waterEditCursor;
    std::optional<TilePos> channelCursor;
    std::unordered_map<TilePos, uint64_t> lastChannelSurvey;
    std::map<TilePos, std::shared_ptr<PendingBasinSurvey>, TilePosLess>
        basinSurveys;
    uint64_t waterTerrainRevision = 0;
    WaterWorkLimits waterWorkLimits;
    WaterWorkStats waterWorkStats_;

    struct ColumnCache {
        size_t registrations = 0;
        std::shared_ptr<const ChunkColumnInputs> data;
        std::shared_ptr<const TreeColumn> trees;
        structure_voxels::ColumnPtr structures;
        int32_t structuresDay = -1;
    };
    std::shared_ptr<const ChunkColumnInputs> prepareColumns(
        ChunkCoord coord, const Region& region);
    // Trees of a column once every region tree set it needs is ready
    // (starting the missing jobs).
    std::shared_ptr<const TreeColumn> prepareTrees(ChunkCoord coord,
                                                   Vec2u region);
    structure_voxels::ColumnPtr prepareStructures(ChunkCoord coord,
                                                  const TreeColumn& trees);
    // Region tree set, or null while its job runs (requested if missing:
    // dispatchTreeJobs starts the nearest requests).
    const TreeSet* regionTrees(Vec2u region);
    // Columns meeting any of the boxes rebuild their tree lists.
    void refreshTreeColumns(std::initializer_list<const TreeTileBox*> boxes);
    // Landmarks within two regions of `region` (the generator's input).
    std::vector<TreeLandmark> landmarksNear(Vec2u region) const;
    // Regions whose sets the column trees of a chunk in `region` need.
    std::vector<Vec2u> treeRegionsAround(Vec2u region) const;
    // True when prepareTrees would succeed now; starts no job.
    bool treesReady(ChunkCoord coord, Vec2u region) const;
    // Starts tree jobs for the nearest requests, up to maxTreeJobs, and
    // drops requests no registered region needs any more.
    void dispatchTreeJobs();
    // Drops tree sets no registered region within two regions needs.
    void releaseTreeSets();
    const TerrainNeighborhood& terrainNeighborhood(Vec2u region) {
        return *terrainShared(region);
    }
    // Shared so generation jobs can keep it after the region unloads.
    std::shared_ptr<const TerrainNeighborhood> terrainShared(Vec2u region);
    const World& terrainWorld;
    mutable SurfaceTopology surfaceTopology;
    mutable bool topologyValid_ = false;
    mutable WorldShape cachedShape_ = WorldShape::Torus;
    mutable int cachedProjection_ = 0;
    mutable int cachedWidth_ = 0;
    mutable int cachedHeight_ = 0;
    mutable int cachedGenerator_ = 0;
    const LocationGenerator& generator;
    ThreadPool& pool;
    const ChunkMesher* mesher;
    LayersGenerator layersGenerator;
    const IAssets* soilAssets;
    uint8_t iceBlockId = 0;
    uint8_t snowBlockId = 0;
    uint8_t basaltBlockId = 0;
    uint32_t soilSeed;
    Vec3 focus{0, 0, 0};
    CameraWorkQueue generationQueue;
    CameraWorkQueue meshQueue;
    uint64_t generationDispatches = 0;
    uint64_t meshDispatches = 0;
    // Nearest-first generation order, reused while the camera stays in the
    // same chunk. Ranking thousands of queued chunks every update was one of
    // the largest fixed main-thread costs at an accelerated clock.
    std::vector<ChunkCoord> generationOrder;
    bool generationOrderValid = false;
    ChunkCoord generationOrderFocus{};
    int generationOrderFocusY = 0;
    size_t generationOrderUses = 0;
    size_t generationOrderQueueSize = 0;
    // In-flight worker caps, derived from the pool size.
    size_t maxGenerationJobs = 4;
    size_t maxMeshJobs = 2;
    // Main-thread time per update() spent choosing and submitting jobs.
    // Every update makes progress: at least one pick runs even past the
    // budget (ordering a huge queue must never use it all up).
    std::chrono::nanoseconds dispatchBudget = std::chrono::milliseconds(2);
    // Picks considered per update: nearest first, the rest wait.
    static constexpr size_t DispatchWindow = 1024;
    // Air chunks published synchronously per update(), without a job.
    static constexpr int AirChunksPerUpdate = 256;
    uint64_t nextIdentity = 0;
    std::unordered_map<Vec2u, std::vector<RegionLayer>> regionLayers;
    std::unordered_map<Vec2u, SoilProfile> regionSoils;
    std::unordered_map<Vec2u, int> regionCeilings;
    std::unordered_map<Vec2u, std::shared_ptr<const TerrainNeighborhood>>
        regionTerrain;
    std::shared_ptr<const FloraSpeciesTable> floraTable;
    std::shared_ptr<const TreeSpeciesTable> treeTable;
    using StructureKinds = std::vector<structure_voxels::Kind>;
    std::shared_ptr<const StructureKinds> structureKinds =
        std::make_shared<const StructureKinds>();
    void installStructureKinds(std::shared_ptr<const StructureKinds> kinds);
    StructureKinds generatedKinds;
    structure_voxels::Overrides savedStructures;
    uint64_t overrideRevision = 0;
    void updateStructureBaselines(WorldEditor* editor);
    struct StructureJob {
        ChunkCoord coord;
        uint64_t identity, revision;
        std::future<std::shared_ptr<const structure_voxels::Slab>> future;
    };
    CameraWorkQueue rebaseQueue;
    std::vector<StructureJob> structureJobs;
    uint64_t structureRevision = 0;
    struct CachedTreeVoxels {
        const TreeInstance* tree = nullptr;
        float age = 0;
        std::weak_ptr<const structure_voxels::Source> source;
    };
    std::unordered_map<uint64_t, CachedTreeVoxels> treeVoxels;
    std::vector<TreeLandmark> landmarks;
    std::unordered_set<Vec2u> landmarkRegions;
    // Regions around a chunk where a landmark anchor can still reach it
    // (at least 2): from the widest landmark species.
    int landmarkRadius = 2;
    uint32_t treeSeed = 0;
    std::unordered_map<Vec2u, std::shared_ptr<const TreeSet>> treeSets;
    struct TreeJob {
        Vec2u region;
        std::future<TreeSet> future;
        uint64_t soilRevision;
        TreeOverridesPtr overrides;  // the overrides it was built with
    };
    std::vector<TreeJob> treeJobs;
    // Regions waiting for a tree job. Capped and nearest-first so one
    // region's set cannot starve behind a flood of jobs while travelling.
    std::unordered_set<Vec2u> treeRequests;
    std::unordered_set<Vec2u> treeWishes;  // wantTreeSets
    uint64_t treeSetsRevision_ = 0;
    size_t maxTreeJobs = 2;
    TreeOverridesPtr overrides = std::make_shared<const TreeOverrideMap>();
    std::unordered_map<uint64_t, TreeInstancePtr> landmarkCache;
    std::unordered_map<Vec2u, BillboardSet> billboardSets;
    struct BillboardJob {
        Vec2u region;
        std::future<RegionBillboards> future;
        uint64_t soilRevision;
        TreeOverridesPtr overrides;  // removed trees it left out
    };
    std::vector<BillboardJob> billboardJobs;
    std::vector<Vec2u> billboardWishes;  // nearest first
    size_t billboardWishNext = 0;
    uint64_t billboardRevision_ = 0;
    void dispatchBillboards();
    // Regions whose set is built: landmark sites without a tree there were
    // dropped by generation (no ground) and are not asked for again.
    std::unordered_set<Vec2u> landmarkRegionsBuilt;
    uint64_t treeRevision_ = 0;
    uint32_t floraSeed_ = 0;
    int32_t floraDay = 0;
    std::unordered_map<Vec2u, size_t> regionRegistrations;
    std::unordered_map<uint64_t, ColumnCache> columnInputs;
    std::unordered_map<ChunkCoord, ChunkHandle> chunks;
    std::unordered_map<ChunkCoord, PendingInfo> pending;
    std::unordered_map<uint64_t, int> columnTopY;
    std::vector<GenerationJob> generationJobs;
    std::vector<MeshJob> meshJobs;
    std::vector<FinishedMesh> readyMeshes;
    std::unordered_set<ChunkCoord> meshed;
    std::mutex tileAtMutex;
};
