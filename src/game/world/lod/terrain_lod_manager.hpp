#pragma once

#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>

#include "render/render_target.hpp"
#include "render/render_views.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/editing/terrain_edits.hpp"
#include "world/lighting/light_shadows.hpp"
#include "world/lod/detail_coverage.hpp"
#include "world/lod/lod_cover.hpp"
#include "world/lod/structure_lod.hpp"
#include "world/topology/surface_sun_uniforms.hpp"

class LightVolumeManager;

// Distant terrain in three tiers: voxel chunks near the camera (owned by
// DetailCoverage), stepped spacing-1 patches inside the exact radius, and
// smooth quadtree patches beyond it. Patches are independent cached meshes:
// each frame draws the finest available patch for every part of the desired
// layout and falls back to an ancestor or to finer leftovers, so a layout
// change never waits for, or discards, unrelated patches.
class TerrainLodManager {
   public:
    // edits: gameplay terrain changes shown at distance; optional.
    TerrainLodManager(
        const World& world, IAssets& assets, ThreadPool& pool,
        const TerrainLod::Quality& quality = TerrainLod::Qualities[0],
        TerrainEdits* edits = nullptr);
    ~TerrainLodManager();
    void update(const Camera& camera, Vec2 viewport,
                std::span<const TileBox> casterDetail = {});
    void render(RenderTarget& target, IRenderer& renderer, ChunkManager& chunks,
                const Camera& camera, Vec2 viewport,
                LightVolumeManager* lightVolumes = nullptr,
                const snow::ChunkColumns* pendingSnow = nullptr);
    ShaderProperty& waterUniform() { return water; }
    uint8_t surfaceFill(TilePos pos, const Tile& tile);
    float lakeMeshOffset(const LakeMeshSurface& surface);
    float eyeWaterline() const { return waterline; }
    bool eyeUnderwater() const { return underwater; }
    // Uniforms appended to every distant terrain draw (lights): patches use
    // the terrain_lod program, joins and structures the block program. They
    // must outlive the manager's draws.
    void setExtraUniforms(std::vector<ShaderProperty*> patchUniforms,
                          std::vector<ShaderProperty*> blockUniforms) {
        extraUniforms = std::move(patchUniforms);
        extraBlockUniforms = std::move(blockUniforms);
    }
    // Increments whenever the drawn distant geometry changes (patch
    // selection, joins, structure meshes); shadow maps refresh on it.
    uint64_t drawnVersion() const { return drawnRevision; }
    // Shadow caster pass of one light cube face: the patches, joins and
    // structure slabs drawn last frame that reach into the face.
    void submitShadowCasters(RenderTarget& target,
                             const LightShadows::Face& face,
                             ChunkManager& chunks);
    bool drawsColumn(unsigned x, unsigned z) const;
    // Inside this frame's chunk radius, whether blocks draw instead of distant
    // terrain and structure voxels: a detailed column or a slab outside the
    // column's exterior surface band.
    bool drawsChunk(const ChunkCoord& c) const;
    bool drawsWater(const ChunkCoord& c) const;
    // Generated structures drawn as voxels at distance (massive trees today;
    // StructureLod::setStructures); ignored without edit tracking (no
    // structure proxies).
    void setSnow(std::shared_ptr<const snow::polar::SurfaceSnapshot> value,
                 const snow::ChunkColumns& changed, bool all = false);
    void setStructures(std::vector<structure_voxels::SourcePtr> sources) {
        if (structures) structures->setStructures(std::move(sources));
    }
    bool drawsStructureVoxels() const { return structures != nullptr; }
    // Slabs of structure voxels, all levels or one.
    size_t voxelSlabs(int level = -1) const {
        return structures ? structures->voxelSlabCount(level) : 0;
    }
    size_t residentBytes() const {
        return resident + (joinsInitialised ? JoinBudget : 0) +
               (structures ? structures->residentBytes() : 0);
    }
    size_t structureCount() const {
        return structures ? structures->count() : 0;
    }
    // Merged meshes of coarse structure slabs.
    size_t structureGroups() const {
        return structures ? structures->groupCount() : 0;
    }
    // Debug: structure voxel slabs within `radius` of the eye that draw
    // nothing this frame (neither a proxy nor their real chunk).
    size_t structureGaps(const ChunkManager& chunks, const Camera& camera,
                         float radius) const;
    // Calls fn for every drawn patch image with its far-field grass clumps:
    // (patch, clumps, signed image origin X/Z, Rotate180 image). Used by
    // FloraRenderer to draw standing grass out to the quality grass range.
    void forEachDrawnGrass(
        const std::function<void(const TerrainLod::Patch&,
                                 const std::vector<TerrainLod::GrassClump>&,
                                 double, double, bool)>& fn) const;
    size_t patchCount() const { return drawn.size(); }
    size_t jobCount() const { return jobs.size(); }
    float visibleDistance() const { return selectionRange; }
    size_t terrainBacklog() const;
    size_t structureBacklog() const;
    size_t backlog() const;
    int drawnSpacingAt(int x, int z) const;
    size_t uploadedBytes() const { return uploaded; }
    const TerrainLod::Quality& settings() const { return quality; }

    // Sampler stage of u_cover_map in terrain_lod.frag.
    static constexpr uint8_t CoverStage = 6;

    void appendUnpagedBlockUniforms(std::vector<ShaderProperty*>& uniforms) {
        uniforms.insert(uniforms.end(), {&joinLightChunk, &joinLightSlot,
                                         &joinLightVolume, &joinCoverVolume});
    }

   private:
    struct Entry {
        MeshHandle mesh, waterMesh;
        AABB waterBounds{};
        LakeMeshSurface lakeSurface;
        bgfx::TextureHandle waterMap = BGFX_INVALID_HANDLE;
        ShaderProperty waterMapUniform;
        bgfx::TextureHandle materialMap = BGFX_INVALID_HANDLE;
        // Ground cover (TerrainLod::Mesh::covers) at stage CoverStage, and
        // u_lod_cover: x = texels per side.
        bgfx::TextureHandle coverMap = BGFX_INVALID_HANDLE;
        ShaderProperty mapUniform;
        ShaderProperty coverUniform;
        ShaderProperty coverInfo;
        ShaderProperty patchUniform;
        // xy = canonical patch origin, z = atlas tiles, w = spherical world.
        // The vertex pass evaluates the local spherical sun from it.
        ShaderProperty sunFrame;
        std::optional<TerrainLod::Mesh> cpu;
        std::vector<TerrainLod::GrassClump> grass;
        std::vector<TerrainLod::ColumnBands> bands;
        AABB bounds{};
        size_t bytes = 0, waterBytes = 0;
        bool drawable = false;
        bool provisionalWater = false;
        bool weatherAffectsWater = false;
        // Frame in which the patch was last selected for drawing.
        uint64_t lastDrawn = 0;
        // Terrain edits changed under a drawable patch: it stays drawn until
        // a rebuilt mesh (built from edits revision >= staleRevision)
        // replaces it.
        bool stale = false;
        bool replaceWithNeighbors = false;
        uint64_t staleRevision = 0;
        std::optional<TerrainLod::Mesh> replacement, waterReplacement;
        uint64_t replacementRevision = 0;
        bool needsBuild() const {
            return stale &&
                   (!replacement || replacementRevision < staleRevision);
        }
        ~Entry();
    };
    using Entries = std::map<TerrainLod::Patch, std::unique_ptr<Entry>>;
    struct Job {
        TerrainLod::Patch patch;
        uint64_t editRevision = 0;
        bool refiningWater = false;
        bool waterOnly = false;
        std::shared_ptr<std::atomic_bool> cancel;
        std::future<TerrainLod::Mesh> future;
        bool waterChanged = false;
    };
    struct BandJob {
        ChunkCoord chunk;
        bool stale = false;
        std::future<TerrainLod::ColumnBands> future;
    };
    void choose(const Camera& camera, Vec2 viewport);
    void collect();
    void request();
    void upload(IRenderer& renderer);
    void uploadReplacements(IRenderer& renderer);
    void uploadWater(IRenderer& renderer);
    bool createWater(Entry& entry, const TerrainLod::Mesh& cpu,
                     IRenderer& renderer);
    // Creates the GPU mesh, material map and uniforms of an entry.
    bool createGpu(Entry& entry, const TerrainLod::Patch& patch,
                   const TerrainLod::Mesh& cpu, IRenderer& renderer);
    void editChanged(uint64_t column);
    void reservoirsChanged(const ReservoirChange& change);
    void surfaceChanged(const snow::ChunkColumns& columns);
    void invalidatePatches(
        const std::function<bool(const TerrainLod::Patch&)>& touches,
        bool replaceWithNeighbors = true);
    Signal<const ReservoirChange&>::Connection waterConnection;
    void selectDrawn();
    bool wanted(const TerrainLod::Patch& patch) const;
    bool isDrawable(const TerrainLod::Patch& patch) const;
    // Inside the world and the view distance at the last selection.
    bool inView(const TerrainLod::Patch& patch) const;
    // Nearest signed chart distance to a canonical patch (sphere) or the
    // existing wrapped rectangle distance (torus).
    float patchDistance(const TerrainLod::Patch& patch, Vec3d focus) const;
    TerrainLod::BuildPriority buildPriority(const TerrainLod::Patch& patch,
                                            Vec3d focus) const;
    bool fallbackSatisfied(const TerrainLod::Patch& patch) const;
    // Plan against the prospective layout. Publish the new GPU buffers
    // before discarding anything that still provides visible coverage.
    std::optional<std::vector<Entries::iterator>> roomFor(
        size_t bytes, const TerrainLod::Patch* incoming = nullptr);
    bool makeRoom(size_t bytes);
    void erase(Entries::iterator it);
    void releaseOutOfView();
    bool releaseHiddenFallbacks();
    void markDrawable(const TerrainLod::Patch& patch, int delta);
    // Not enough budget: select a coarser layout once per selection.
    void pressure();
    void updateCoverage(ChunkManager& chunks, const Camera& camera,
                        LightVolumeManager* lightVolumes,
                        const snow::ChunkColumns* pendingSnow);
    void uploadCoverage();
    void uploadJoins(IRenderer& renderer);
    size_t budget() const { return quality.gpuBudget - JoinBudget; }

    const World& world;
    // World width in tiles when distant terrain wraps on X, else 0 (worlds
    // whose width is not a whole number of LOD roots stay bounded at
    // distance).
    int periodX = 0;
    // World depth in tiles when the world wraps on Z; the final root may be
    // clipped to less than a full lattice root.
    int periodZ = 0;
    IAssets& assets;
    ThreadPool& pool;
    const TerrainLod::Quality quality;
    TerrainEdits* edits;
    Signal<uint64_t>::Connection editConnection;
    std::shared_ptr<SurfaceInputCache> inputs;
    SurfaceSampler detailSampler;
    std::shared_ptr<const snow::polar::SurfaceSnapshot> snowSurface;
    uint64_t surfaceRevision = 0;
    std::shared_ptr<const LavaFlow::Surface> lavaSnapshot;
    std::shared_ptr<const ReservoirSnapshot> waterSnapshot;
    // Built structures at distance; present when edits are tracked.
    std::unique_ptr<StructureLod> structures;
    ChunkCoord detailCentre{};
    TerrainLod::DetailCoverage detailCoverage, waterCoverage;
    struct CachedBands {
        TerrainLod::ColumnBands bands;
        bool stale = false;
    };
    std::map<TerrainLod::DetailCoverage::Key, CachedBands> surfaceBands;
    std::vector<TerrainLod::Patch> joinedLayout;
    uint64_t joinedCoverageVersion = UINT64_MAX;
    static constexpr size_t JoinBudget = TerrainLod::UploadBudget;
    MeshHandle detailJoins;
    // Tiles the join mesh is stored relative to (see uploadJoins).
    double joinOriginX = 0, joinOriginZ = 0;
    bool joinsInitialised = false, joinsDrawable = false;
    std::string joinShader = "block";

    // Split ancestors describe coverage. Only requested patches get new
    // terrain jobs. Roots provide coarse fallback across the view.
    std::set<TerrainLod::Patch> requested, splitSet, roots;
    // Request/upload order: foreground sibling groups before the horizon.
    std::vector<TerrainLod::Patch> queue;
    Entries entries;
    // Drawable entries strictly below each patch; bounds the fallback search.
    std::map<TerrainLod::Patch, int> drawableBelow;
    struct Estimate {
        float error;
        size_t bytes;
    };
    std::map<std::array<int, 3>, Estimate> estimates;
    bool errorsChanged = false, selectionDirty = true;
    std::vector<Job> jobs;
    std::vector<BandJob> bandJobs;
    size_t maxJobs = 2;
    std::array<int, 6> lastFocus{-1, -1, -1, -1, -1, -1};
    float errorScale = 1, selectedScale = 0;
    float rangeLimit = 0, selectionRange = 0, selectedRangeLimit = 0;
    // Sphere worlds clamp their view/far plane so the LOD root ring fits in
    // one atlas period. Torus keeps the quality preset's distance.
    float rangeCeiling = 0;
    Vec3d selectionEye{0, 0, 0};
    Vec3d detailFocus{};
    Vec3 viewForward{0, 0, 0};
    std::vector<TerrainLod::Patch> drawn;
    uint64_t frame = 1;
    size_t resident = 0, uploaded = 0;
    int detailX = 0, detailZ = 0;
    static constexpr int DetailSize = 32;
    // Canopy lift fades in over this distance outside detailed chunks, so
    // the detailed ground and distant meadow meet without a lifted step.
    static constexpr float CanopyFadeTiles = 16.0f;
    std::array<uint8_t, DetailSize * DetailSize * 4> coverage{};
    uint64_t groundCoverageUploaded = UINT64_MAX;
    uint64_t waterCoverageUploaded = UINT64_MAX;
    int uploadedDetailX = 0, uploadedDetailZ = 0;
    bgfx::TextureHandle detailMap = BGFX_INVALID_HANDLE;
    // Linear-filtered signed distance to the detailed region, 0.5 = edge.
    bgfx::TextureHandle canopyMap = BGFX_INVALID_HANDLE;
    ShaderProperty detailUniform, canopyUniform, canopyFade, detailOrigin,
        textureArray, fogUniform;
    // Oriented sphere image frames for patch and join draws (step 6).
    ImageFrameUniforms imageFrames;
    SurfaceSunUniforms surfaceSuns;
    ShaderProperty water;
    float flowSeconds = 0;
    bool underwater = false;
    float waterline = 0;
    bool debugEdges = false;
    // Normal maps: stage 3 in terrain_lod, stage 1 in the block program.
    ShaderProperty patchNormals, joinNormals;
    // Joins use the block program but have no voxel light volume. A 1^3
    // dummy volume plus u_light_chunk.w = 0 selects full sky light.
    bgfx::TextureHandle joinLightTexture = BGFX_INVALID_HANDLE;
    // Zero ground-cover density for the same draws (block.frag samples it).
    bgfx::TextureHandle joinCoverTexture = BGFX_INVALID_HANDLE;
    ShaderProperty joinLightVolume, joinLightChunk, joinLightSlot,
        joinCoverVolume;
    std::string shader = "terrain_lod";
    std::vector<ShaderProperty*> extraUniforms;
    std::vector<ShaderProperty*> extraBlockUniforms;
    uint64_t drawnRevision = 0;
    // u_detail_map at the light_shadow program's stage.
    ShaderProperty shadowDetail;
    std::array<ShaderProperty, RenderViews::MaxShadowViews> shadowOrigins;
};
