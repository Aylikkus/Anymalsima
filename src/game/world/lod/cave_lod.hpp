#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "core/geometry.hpp"
#include "render/renderer_api.hpp"
#include "render/ui_context.hpp"
#include "world/chunk/chunk_mesher.hpp"
#include "world/generation/caves/cave_plan.hpp"
#include "world/lod/terrain_lod.hpp"

class IAssets;
class SurfaceInputCache;
class World;

namespace caves {
namespace detail {
struct FarPlanStore;
}

// Distant simplified cave mesh for one terrain-style horizontal LOD patch.
// The patch is built from planner region candidates and connections, never
// from per-voxel chunk fields. Vertices are patch-local in tiles:
// [0, size] in X/Z and world Y in [0, WORLD_HEIGHT_Y]. Cave proxies use the
// same negative-U / V=2 convention as the exact StructureLod cave meshes.
ChunkMesh buildFarPatch(const World& world, const IAssets* assets,
                        const std::shared_ptr<SurfaceInputCache>& inputs,
                        const TerrainLod::Patch& patch,
                        const std::atomic_bool* cancelled = nullptr);

// Long-range cave LOD. Patches are selected with the same quadtree and
// distance rules as the surface LOD (terrain patches spacing 4..64, one
// region at the finest 128-tile patch) and built from simplified planner
// geometry (chambers as conservative ellipsoids, passages as traced tubes).
// Geometry stays inward-facing so it closes the cave from the inside.
class FarLod {
   public:
    struct Drawable {
        const MeshHandle* mesh = nullptr;
        int level = 0;
        double x0 = 0, y0 = 0, z0 = 0;
        double width = 0;
        AABB bounds{};
    };

    FarLod(const World& world, IAssets& assets, ThreadPool& pool,
           std::shared_ptr<SurfaceInputCache> inputs, size_t budget,
           float viewDistance);
    ~FarLod();
    FarLod(const FarLod&) = delete;
    FarLod& operator=(const FarLod&) = delete;

    void update(Vec3d eye, float viewportHeight);
    // Uploads ready meshes nearest first within the shared budget. Returns
    // uploaded bytes.
    size_t upload(IRenderer& renderer, size_t limit);
    template <typename Fn>
    void forEachDrawable(Fn&& fn) const {
        for (const auto& [patch, entry] : entries) {
            if (!entry.drawable || !entry.hasMesh) continue;
            const double size = patch.size();
            fn(Drawable{&entry.mesh,
                        0,
                        double(patch.x),
                        0,
                        double(patch.z),
                        size,
                        {float(patch.x), 0.f, float(patch.z),
                         float(patch.x) + float(size), float(WORLD_HEIGHT_Y),
                         float(patch.z) + float(size)}});
        }
    }
    size_t residentBytes() const { return resident; }
    size_t count() const { return entries.size(); }
    size_t drawnCount() const;
    size_t backlog() const;
    size_t selectedCount() const { return desired.size(); }
    float farthestSelected(Vec3d eye) const;
    bool empty() const { return desired.empty() && entries.empty(); }

   private:
    struct Entry {
        std::optional<ChunkMesh> cpu;
        MeshHandle mesh;
        bool drawable = false;
        bool hasMesh = false;
        bool skipped = false;
        size_t bytes = 0;
        AABB bounds{};
    };
    struct Job {
        TerrainLod::Patch patch;
        uint64_t selection = 0;
        std::shared_ptr<std::atomic_bool> cancel;
        std::future<ChunkMesh> future;
    };
    void select(Vec3d eye, float viewportHeight);
    void collect();
    void request(Vec3d eye);
    float patchDistance(const TerrainLod::Patch& patch, Vec3d eye) const;

    const World& world;
    IAssets& assets;
    ThreadPool& pool;
    std::shared_ptr<SurfaceInputCache> inputs;
    size_t budget;
    float range = 0;
    int periodX = 0, periodZ = 0;
    std::map<TerrainLod::Patch, Entry> entries;
    std::vector<TerrainLod::Patch> desired;
    std::vector<Job> jobs;
    std::shared_ptr<detail::FarPlanStore> planStore;
    uint64_t selection = 1;
    std::array<int, 5> lastFocus{INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN};
    Vec3d lastEye{0, 0, 0};
    size_t resident = 0;
    static constexpr size_t MaxJobs = 3;
};

}  // namespace caves
