#include "world/lod/cave_lod.hpp"

#include <BS_thread_pool.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <future>
#include <iostream>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "core/assets_api.hpp"
#include "core/profiling.hpp"
#include "render/ui_context.hpp"
#include "world/generation/caves/cave_path.hpp"
#include "world/generation/caves/cave_sampler.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"

namespace caves {
namespace {

using path::lerp;
using path::mix64;
using path::PathVertex;
using path::Pi;
using path::TwoPi;
using path::unitHash;

constexpr int FarCells = 8;

struct FarShape {
    enum class Type : uint8_t { Ellipsoid, Corridor, Shaft };
    Type type = Type::Ellipsoid;
    // Owner-frame anchor for signed image placement.
    double anchorX = 0, anchorZ = 0;

    // Ellipsoid (chambers and junctions).
    double radiusX = 0, radiusZ = 0, vertical = 0;
    int centerY = 0;
    int minY = 0, maxY = 0;

    // Corridor (path coordinates in the owner's canonical signed frame).
    std::vector<PathVertex> path;

    // Shaft (sky-open mouth column) or corridor roof opening.
    double radius = 0;
    bool openSky = false;
    bool opensRoof = false;

    double minX = 0, maxX = 0, minZ = 0, maxZ = 0;
};

FarShape makeCorridorShape(double anchorX, double anchorZ,
                           std::vector<PathVertex> path, bool openSky) {
    FarShape shape;
    shape.type = FarShape::Type::Corridor;
    shape.anchorX = anchorX;
    shape.anchorZ = anchorZ;
    shape.openSky = openSky;
    if (path.empty()) return shape;
    shape.path = std::move(path);
    double minX = std::numeric_limits<double>::max();
    double minZ = std::numeric_limits<double>::max();
    double maxX = std::numeric_limits<double>::lowest();
    double maxZ = std::numeric_limits<double>::lowest();
    double minFloor = std::numeric_limits<double>::max();
    double maxTop = std::numeric_limits<double>::lowest();
    for (const auto& v : shape.path) {
        const double margin = v.halfWidth + 1.35;
        minX = std::min(minX, v.x - margin);
        maxX = std::max(maxX, v.x + margin);
        minZ = std::min(minZ, v.z - margin);
        maxZ = std::max(maxZ, v.z + margin);
        minFloor = std::min(minFloor, v.floor);
        maxTop = std::max(maxTop, v.floor + double(v.baseHeight) + 2.0);
    }
    shape.minX = minX;
    shape.maxX = maxX;
    shape.minZ = minZ;
    shape.maxZ = maxZ;
    shape.minY = std::clamp(int(std::floor(minFloor)) - 2, MinCarveY,
                            WORLD_HEIGHT_Y - 1);
    shape.maxY =
        std::clamp(int(std::ceil(maxTop)), MinCarveY, WORLD_HEIGHT_Y - 1);
    return shape;
}

class PlanStore {
   public:
    explicit PlanStore(const Fields& fields) : fields_(fields) {}

    std::shared_ptr<const std::vector<FarShape>> shapes(int rx, int rz) const {
        const uint64_t key = (uint64_t(uint32_t(rx)) << 32) | uint32_t(rz);
        {
            std::lock_guard lock(mutex_);
            if (auto it = shapes_.find(key); it != shapes_.end())
                return it->second;
        }
        const auto source = fields_.farShapes(rx, rz);
        auto built = std::make_shared<std::vector<FarShape>>();
        built->reserve(source.size() + 2);
        for (const auto& shape : source) {
            if (shape.type == CaveLodShape::Type::Chamber) {
                FarShape far;
                far.type = FarShape::Type::Ellipsoid;
                far.anchorX = shape.anchorX;
                far.anchorZ = shape.anchorZ;
                far.radiusX = shape.radiusX * 1.25 + 1.5;
                far.radiusZ = shape.radiusZ * 1.25 + 1.5;
                far.vertical = shape.verticalRadius * 1.18 + 1.5;
                far.centerY = shape.centerY;
                far.minY = std::max(MinCarveY, shape.minY);
                far.maxY = std::min(WORLD_HEIGHT_Y - 1, shape.maxY);
                if (far.maxY < far.minY) far.maxY = far.minY;
                far.minX = shape.anchorX - far.radiusX;
                far.maxX = shape.anchorX + far.radiusX;
                far.minZ = shape.anchorZ - far.radiusZ;
                far.maxZ = shape.anchorZ + far.radiusZ;
                built->push_back(std::move(far));
            } else {
                auto far = makeCorridorShape(shape.anchorX, shape.anchorZ,
                                             shape.path, false);
                far.opensRoof = shape.opensRoof;
                if (!far.path.empty()) built->push_back(std::move(far));
            }
        }
        std::lock_guard lock(mutex_);
        if (shapes_.size() >= 1024) {
            for (int i = 0; i < 128 && !shapeOrder_.empty(); ++i) {
                shapes_.erase(shapeOrder_.front());
                shapeOrder_.pop_front();
            }
        }
        auto [it, added] = shapes_.emplace(key, built);
        if (added) shapeOrder_.push_back(key);
        return it->second;
    }

   private:
    const Fields& fields_;
    mutable std::mutex mutex_;
    mutable std::unordered_map<uint64_t,
                               std::shared_ptr<const std::vector<FarShape>>>
        shapes_;
    mutable std::deque<uint64_t> shapeOrder_;
};

struct FarGrid {
    double originX = 0, originZ = 0;
    int cellsX = FarCells, cellsY = 0, cellsZ = FarCells;
    int cellX = 1, cellY = 1, cellZ = 1;
    // Padded in X/Z by one cell: indices -1..cellsX and -1..cellsZ.
    std::vector<uint8_t> cells;

    void allocate(int x, int z, int spacing) {
        originX = x;
        originZ = z;
        cellX = spacing * 4;
        cellZ = spacing * 4;
        cellsX = FarCells;
        cellsZ = FarCells;
        cellY = 4;
        cellsY = (WORLD_HEIGHT_Y + cellY - 1) / cellY;
        cells.assign(size_t(cellsX + 2) * cellsY * (cellsZ + 2), 0);
    }
    bool inY(int y) const { return y >= 0 && y < cellsY; }
    uint8_t& at(int x, int y, int z) {
        return cells[(size_t(z + 1) * cellsY + size_t(y)) * (cellsX + 2) +
                     size_t(x + 1)];
    }
    uint8_t at(int x, int y, int z) const {
        return cells[(size_t(z + 1) * cellsY + size_t(y)) * (cellsX + 2) +
                     size_t(x + 1)];
    }
    void mark(int x, int y, int z, uint8_t value) {
        if (!inY(y) || x < -1 || z < -1 || x > cellsX || z > cellsZ) return;
        auto& cell = at(x, y, z);
        cell = std::max(cell, value);
    }
};

void rasterizeShape(FarGrid& grid, const FarShape& shape,
                    const SurfaceTopology& topology, double patchX,
                    double patchZ, double patchSize, SurfaceSampler* ground,
                    const std::atomic_bool* cancelled) {
    const auto image = topology.nearestPointImage(shape.anchorX, shape.anchorZ,
                                                  patchX + patchSize * .5,
                                                  patchZ + patchSize * .5);
    const bool rotate = image.turn == SurfaceTurn::Rotate180;
    const double ax = double(image.x), az = double(image.z);
    const double padX0 = grid.originX - grid.cellX;
    const double padX1 =
        grid.originX + double(grid.cellsX) * grid.cellX + grid.cellX;
    const double padZ0 = grid.originZ - grid.cellZ;
    const double padZ1 =
        grid.originZ + double(grid.cellsZ) * grid.cellZ + grid.cellZ;
    const uint8_t air = shape.openSky ? 2 : 1;

    const auto cellRange = [&](double minX, double maxX, double minZ,
                               double maxZ, int& ix0, int& ix1, int& iz0,
                               int& iz1) {
        ix0 = std::max(-1, int(std::floor((minX - grid.originX) / grid.cellX)));
        ix1 = std::min(grid.cellsX,
                       int(std::ceil((maxX - grid.originX) / grid.cellX)) - 1);
        iz0 = std::max(-1, int(std::floor((minZ - grid.originZ) / grid.cellZ)));
        iz1 = std::min(grid.cellsZ,
                       int(std::ceil((maxZ - grid.originZ) / grid.cellZ)) - 1);
    };

    if (shape.type == FarShape::Type::Ellipsoid) {
        const double cx = ax, cz = az;
        const double rx = shape.radiusX;
        const double rz = shape.radiusZ;
        const int iy0 =
            std::max(0, int(std::floor(double(shape.minY) / grid.cellY)));
        const int iy1 =
            std::min(grid.cellsY - 1,
                     int(std::ceil(double(shape.maxY + 1) / grid.cellY)) - 1);
        if (cx + rx < padX0 || cx - rx > padX1 || cz + rz < padZ0 ||
            cz - rz > padZ1)
            return;
        int ix0, ix1, iz0, iz1;
        cellRange(cx - rx, cx + rx, cz - rz, cz + rz, ix0, ix1, iz0, iz1);
        for (int iy = iy0; iy <= iy1; ++iy) {
            if (cancelled && cancelled->load(std::memory_order_relaxed)) return;
            const double y0 = double(iy) * grid.cellY;
            const double y1 = y0 + grid.cellY;
            if (y1 <= shape.minY || y0 >= shape.maxY + 1) continue;
            const double cy = std::clamp(double(shape.centerY),
                                         std::max(y0, double(shape.minY)),
                                         std::min(y1, double(shape.maxY)));
            for (int iz = iz0; iz <= iz1; ++iz) {
                const double z0 = grid.originZ + double(iz) * grid.cellZ;
                const double z1 = z0 + grid.cellZ;
                const double pz = std::clamp(cz, z0, z1);
                const double dz = (pz - cz) / std::max(1.0, rz);
                for (int ix = ix0; ix <= ix1; ++ix) {
                    const double x0 = grid.originX + double(ix) * grid.cellX;
                    const double x1 = x0 + grid.cellX;
                    const double px = std::clamp(cx, x0, x1);
                    const double dx = (px - cx) / std::max(1.0, rx);
                    const double dy = (cy - double(shape.centerY)) /
                                      std::max(1.0, shape.vertical);
                    if (dx * dx + dy * dy + dz * dz <= 1.0)
                        grid.mark(ix, iy, iz, 1);
                }
            }
        }
        return;
    }

    if (shape.type == FarShape::Type::Shaft) {
        const double cx = ax, cz = az;
        const double radius = std::max(shape.radius, 1.0);
        const int iy0 =
            std::max(0, int(std::floor(double(shape.minY) / grid.cellY)));
        int ix0, ix1, iz0, iz1;
        cellRange(cx - radius, cx + radius, cz - radius, cz + radius, ix0, ix1,
                  iz0, iz1);
        const int iy1 =
            std::min(grid.cellsY - 1,
                     int(std::ceil(double(shape.maxY + 1) / grid.cellY)) - 1);
        for (int iy = iy0; iy <= iy1; ++iy) {
            if (cancelled && cancelled->load(std::memory_order_relaxed)) return;
            const double y0 = double(iy) * grid.cellY;
            if (y0 + grid.cellY <= shape.minY) continue;
            for (int iz = iz0; iz <= iz1; ++iz) {
                const double z0 = grid.originZ + double(iz) * grid.cellZ;
                const double z1 = z0 + grid.cellZ;
                const double pz = std::clamp(cz, z0, z1);
                for (int ix = ix0; ix <= ix1; ++ix) {
                    const double x0 = grid.originX + double(ix) * grid.cellX;
                    const double x1 = x0 + grid.cellX;
                    const double px = std::clamp(cx, x0, x1);
                    if (std::hypot(px - cx, pz - cz) <= radius)
                        grid.mark(ix, iy, iz, air);
                }
            }
        }
        return;
    }

    if (shape.path.size() < 2) return;
    std::vector<PathVertex> path;
    path.reserve(shape.path.size());
    for (const auto& vertex : shape.path) {
        const double relX = vertex.x - shape.anchorX;
        const double relZ = vertex.z - shape.anchorZ;
        PathVertex transformed = vertex;
        transformed.x = ax + (rotate ? -relX : relX);
        transformed.z = az + (rotate ? -relZ : relZ);
        path.push_back(transformed);
    }
    double boundsMinX = std::numeric_limits<double>::max();
    double boundsMaxX = std::numeric_limits<double>::lowest();
    double boundsMinZ = std::numeric_limits<double>::max();
    double boundsMaxZ = std::numeric_limits<double>::lowest();
    for (const auto& v : path) {
        const double margin = v.halfWidth + 1.35;
        boundsMinX = std::min(boundsMinX, v.x - margin);
        boundsMaxX = std::max(boundsMaxX, v.x + margin);
        boundsMinZ = std::min(boundsMinZ, v.z - margin);
        boundsMaxZ = std::max(boundsMaxZ, v.z + margin);
    }
    if (boundsMaxX < padX0 || boundsMinX > padX1 || boundsMaxZ < padZ0 ||
        boundsMinZ > padZ1)
        return;
    for (size_t i = 0; i + 1 < path.size(); ++i) {
        if (cancelled && cancelled->load(std::memory_order_relaxed)) return;
        const PathVertex& a = path[i];
        const PathVertex& b = path[i + 1];
        const double width = std::max(a.halfWidth, b.halfWidth) + 1.35;
        const double minX = std::min(a.x, b.x) - width;
        const double maxX = std::max(a.x, b.x) + width;
        const double minZ = std::min(a.z, b.z) - width;
        const double maxZ = std::max(a.z, b.z) + width;
        const double lowFloor = std::min(a.floor, b.floor) - 2.0;
        const double highTop =
            std::max(a.floor + a.baseHeight, b.floor + b.baseHeight) + 2.0;
        int ix0, ix1, iz0, iz1;
        cellRange(minX, maxX, minZ, maxZ, ix0, ix1, iz0, iz1);
        const double dx = b.x - a.x;
        const double dz = b.z - a.z;
        const double len2 = dx * dx + dz * dz;
        const double mx = a.x + dx * .5;
        const double mz = a.z + dz * .5;
        for (int iz = iz0; iz <= iz1; ++iz) {
            const double z0 = grid.originZ + double(iz) * grid.cellZ;
            const double z1 = z0 + grid.cellZ;
            if (z1 < minZ || z0 > maxZ) continue;
            for (int ix = ix0; ix <= ix1; ++ix) {
                const double x0 = grid.originX + double(ix) * grid.cellX;
                const double x1 = x0 + grid.cellX;
                if (x1 < minX || x0 > maxX) continue;
                const auto nearBox = [&](double px, double pz) {
                    const double qx = std::clamp(px, x0, x1);
                    const double qz = std::clamp(pz, z0, z1);
                    return std::hypot(qx - px, qz - pz) <= width;
                };
                if (!nearBox(a.x, a.z) && !nearBox(a.x + dx, a.z + dz) &&
                    !nearBox(mx, mz))
                    continue;
                const int ty0 =
                    std::max(0, int(std::floor(lowFloor / double(grid.cellY))));
                const int ty1 =
                    std::min(grid.cellsY - 1,
                             int(std::ceil(highTop / double(grid.cellY))) - 1);
                for (int iy = ty0; iy <= ty1; ++iy) {
                    const double y0 = double(iy) * grid.cellY;
                    if (y0 + grid.cellY <= lowFloor || y0 >= highTop) continue;
                    grid.mark(ix, iy, iz, air);
                }
                if (!shape.opensRoof || !ground) continue;
                const int cx = int(std::floor((x0 + x1) * .5));
                const int cz = int(std::floor((z0 + z1) * .5));
                const int surfaceY = ground->height(cx, cz);
                const double t =
                    len2 > 1e-9 ? std::clamp((((x0 + x1) * .5 - a.x) * dx +
                                              ((z0 + z1) * .5 - a.z) * dz) /
                                                 len2,
                                             0.0, 1.0)
                                : 0.0;
                const double floor = lerp(a.floor, b.floor, t);
                const double height = lerp(a.baseHeight, b.baseHeight, t);
                const int topTile = int(std::lround(floor)) + int(height) - 1;
                if (topTile <= surfaceY - RoofKeep) continue;
                const int oy0 =
                    std::max(0, int(std::floor(std::min(a.floor, b.floor) /
                                               double(grid.cellY))));
                const int oy1 =
                    std::min(grid.cellsY - 1,
                             int(std::floor(double(surfaceY) / grid.cellY)));
                for (int oy = oy0; oy <= oy1; ++oy) grid.mark(ix, oy, iz, 2);
            }
        }
    }
}

}  // namespace

namespace detail {
struct FarPlanStore {
    std::shared_ptr<PlanStore> impl;
};
}  // namespace detail

static ChunkMesh buildFarPatchWithStore(
    const World& world, const IAssets* assets,
    const std::shared_ptr<SurfaceInputCache>& inputs,
    const TerrainLod::Patch& patch, PlanStore& store,
    const std::atomic_bool* cancelled) {
    ChunkMesh mesh;
    if (!world.caverns || world.width <= 0 || world.height <= 0) return mesh;
    const auto& planner = world.caverns->planner();
    const auto& topology = planner.topology();
    FarGrid grid;
    grid.allocate(patch.x, patch.z, patch.spacing);

    std::optional<SurfaceSampler> ground;
    if (assets && !world.regions.empty()) {
        try {
            ground.emplace(world, *assets, inputs);
        } catch (const std::exception&) {
            ground.reset();
        }
    }

    // Build the simplified owner shapes whose bounds can overlap this patch.
    // The planner's owner search radius (two regions) covers the longest
    // cross-region connection plus its winding margin.
    const int regionX0 =
        int(std::floor(double(patch.x) / WorldWrap::RegionSize));
    const int regionZ0 =
        int(std::floor(double(patch.z) / WorldWrap::RegionSize));
    const int regionX1 = int(
        std::floor(double(patch.x + patch.size() - 1) / WorldWrap::RegionSize));
    const int regionZ1 = int(
        std::floor(double(patch.z + patch.size() - 1) / WorldWrap::RegionSize));
    constexpr int Search = tuning::OwnerSearchRegionRadius;
    std::vector<std::pair<int, int>> owners;
    for (int rz = regionZ0 - Search; rz <= regionZ1 + Search; ++rz)
        for (int rx = regionX0 - Search; rx <= regionX1 + Search; ++rx) {
            const auto image = topology.canonicalRegion(rx, rz);
            if (!planner.validRegion(image.canonicalX, image.canonicalZ))
                continue;
            owners.emplace_back(image.canonicalX, image.canonicalZ);
        }
    std::sort(owners.begin(), owners.end());
    owners.erase(std::unique(owners.begin(), owners.end()), owners.end());
    for (const auto& [rx, rz] : owners) {
        if (cancelled && cancelled->load(std::memory_order_relaxed)) return {};
        const auto shapeList = store.shapes(rx, rz);
        for (const auto& shape : *shapeList) {
            const bool shaft = shape.type == FarShape::Type::Shaft;
            const bool ellipsoid = shape.type == FarShape::Type::Ellipsoid;
            const double minX = ellipsoid ? shape.minX
                                : shaft   ? shape.anchorX - shape.radius
                                          : shape.minX;
            const double maxX = ellipsoid ? shape.maxX
                                : shaft   ? shape.anchorX + shape.radius
                                          : shape.maxX;
            const double minZ = ellipsoid ? shape.minZ
                                : shaft   ? shape.anchorZ - shape.radius
                                          : shape.minZ;
            const double maxZ = ellipsoid ? shape.maxZ
                                : shaft   ? shape.anchorZ + shape.radius
                                          : shape.maxZ;
            (void)minX;
            (void)maxX;
            (void)minZ;
            (void)maxZ;
            rasterizeShape(grid, shape, topology, patch.x, patch.z,
                           patch.size(), ground ? &*ground : nullptr,
                           cancelled);
        }
    }

    // Clip simplified cave occupancy to the actual local exterior surface.
    // Planner nodes are built from the macro region height, which can sit
    // well above a hill or valley; coarse cells extending above the local
    // ground otherwise appear as large black boxes on the surface. Keep
    // closed cells below the rock roof and open shafts within the ground top.
    if (ground) {
        for (int pz = -1; pz <= grid.cellsZ; ++pz) {
            for (int px = -1; px <= grid.cellsX; ++px) {
                const int wx0 = int(grid.originX) + px * grid.cellX;
                const int wz0 = int(grid.originZ) + pz * grid.cellZ;
                int minSurface = WORLD_HEIGHT_Y - 1;
                for (int sz = 0; sz < 3; ++sz)
                    for (int sx = 0; sx < 3; ++sx) {
                        const int wx = wx0 + (sx == 0   ? 0
                                              : sx == 1 ? grid.cellX / 2
                                                        : grid.cellX - 1);
                        const int wz = wz0 + (sz == 0   ? 0
                                              : sz == 1 ? grid.cellZ / 2
                                                        : grid.cellZ - 1);
                        minSurface =
                            std::min(minSurface, ground->height(wx, wz));
                    }
                const int roofCap = minSurface - RoofKeep;
                for (int iy = 0; iy < grid.cellsY; ++iy) {
                    auto& cell = grid.at(px, iy, pz);
                    if (!cell) continue;
                    const int y0 = iy * grid.cellY;
                    if (cell == 1) {
                        if (y0 > roofCap) cell = 0;
                    } else if (cell == 2 && y0 + grid.cellY > minSurface + 1) {
                        cell = 0;
                    }
                }
            }
        }
    }

    // Emit inward-facing rock faces on the air occupancy boundary. Greedy
    // rectangles merge uniform material runs; a tiny tangent overlap keeps
    // T junctions closed just like the exact cave proxy.
    const uint32_t tint = 0x80800000u;  // block 0, sky 0, neutral chroma
    constexpr int MaxRun = 4;
    constexpr float Pad = .001f;
    for (int axis = 0; axis < 3; ++axis) {
        const int uAxis = (axis + 1) % 3;
        const int vAxis = (axis + 2) % 3;
        const int dims[3] = {grid.cellsX, grid.cellsY, grid.cellsZ};
        const int cellSizes[3] = {grid.cellX, grid.cellY, grid.cellZ};
        const int slices = dims[axis], uSize = dims[uAxis], vSize = dims[vAxis];
        for (int sign : {-1, 1}) {
            for (int slice = 0; slice < slices; ++slice) {
                if (cancelled && cancelled->load(std::memory_order_relaxed))
                    return {};
                std::vector<uint64_t> mask(size_t(uSize) * vSize, 0);
                for (int v = 0; v < vSize; ++v)
                    for (int u = 0; u < uSize; ++u) {
                        int coord[3];
                        coord[axis] = slice;
                        coord[uAxis] = u;
                        coord[vAxis] = v;
                        const uint8_t cell =
                            grid.at(coord[0], coord[1], coord[2]);
                        if (cell == 0) continue;
                        int neighbor[3]{coord[0], coord[1], coord[2]};
                        neighbor[axis] -= sign;
                        bool rock = false;
                        if (neighbor[1] < 0) {
                            rock = true;
                        } else if (neighbor[1] >= grid.cellsY) {
                            rock = cell != 2;
                        } else {
                            const uint8_t across =
                                grid.at(neighbor[0], neighbor[1], neighbor[2]);
                            rock = across == 0;
                        }
                        // Open sky shafts have no ceiling cap.
                        if (rock && cell == 2 && axis == 1 && sign < 0)
                            rock = false;
                        if (!rock) continue;
                        uint16_t material = 0;
                        if (ground) {
                            const double x =
                                patch.x + (double(coord[0]) + .5) * grid.cellX;
                            const double y =
                                (double(coord[1]) + .5) * grid.cellY;
                            const double z =
                                patch.z + (double(coord[2]) + .5) * grid.cellZ;
                            material = ground->materialAt(int(std::floor(x)),
                                                          int(std::floor(y)),
                                                          int(std::floor(z)));
                        }
                        mask[size_t(v) * uSize + u] = uint64_t(material) + 1;
                    }
                for (int v = 0; v < vSize; ++v)
                    for (int u = 0; u < uSize; ++u) {
                        const uint64_t key = mask[size_t(v) * uSize + u];
                        if (!key) continue;
                        int w = 1, h = 1;
                        while (w < MaxRun && u + w < uSize &&
                               mask[size_t(v) * uSize + u + w] == key)
                            ++w;
                        while (h < MaxRun && v + h < vSize) {
                            int i = 0;
                            while (i < w &&
                                   mask[size_t(v + h) * uSize + u + i] == key)
                                ++i;
                            if (i < w) break;
                            ++h;
                        }
                        for (int i = 0; i < w; ++i)
                            for (int j = 0; j < h; ++j)
                                mask[size_t(v + j) * uSize + u + i] = 0;
                        const float plane = float(slice + (sign < 0 ? 1 : 0)) *
                                            float(cellSizes[axis]);
                        const float u0 = float(u) * float(cellSizes[uAxis]);
                        const float u1 = float(u + w) * float(cellSizes[uAxis]);
                        const float v0 = float(v) * float(cellSizes[vAxis]);
                        const float v1 = float(v + h) * float(cellSizes[vAxis]);
                        const uint32_t first = mesh.vertices.size();
                        for (int corner : {0, 1, 3, 2}) {
                            float p[3]{}, n[3]{};
                            p[axis] = plane;
                            n[axis] = float(sign);
                            p[uAxis] = (corner & 1) ? u1 + Pad : u0 - Pad;
                            p[vAxis] = (corner & 2) ? v1 + Pad : v0 - Pad;
                            mesh.vertices.push_back(
                                {p[0], p[1], p[2], n[0], n[1], n[2], 0, 0, 0,
                                 -1, 2, float(uint32_t(key) - 1), tint});
                        }
                        for (unsigned i : {0, 1, 2, 0, 2, 3})
                            mesh.indices.push_back(
                                first + (sign > 0 ? i : (4 - i) % 4));
                    }
            }
        }
    }
    return mesh;
}

ChunkMesh buildFarPatch(const World& world, const IAssets* assets,
                        const std::shared_ptr<SurfaceInputCache>& inputs,
                        const TerrainLod::Patch& patch,
                        const std::atomic_bool* cancelled) {
    if (!world.caverns) return {};
    PlanStore store(*world.caverns);
    return buildFarPatchWithStore(world, assets, inputs, patch, store,
                                  cancelled);
}

FarLod::FarLod(const World& world, IAssets& assets, ThreadPool& pool,
               std::shared_ptr<SurfaceInputCache> inputs, size_t budget,
               float viewDistance)
    : world(world),
      assets(assets),
      pool(pool),
      inputs(std::move(inputs)),
      budget(budget) {
    if (world.caverns)
        planStore = std::make_shared<detail::FarPlanStore>(
            detail::FarPlanStore{std::make_shared<PlanStore>(*world.caverns)});
    if (world.width > 0 && world.height > 0) {
        range = viewDistance;
        const int tilesX = world.width * WorldWrap::RegionSize;
        const int tilesZ = world.height * WorldWrap::RegionSize;
        if (world.isSphere()) {
            range = TerrainLod::sphereViewLimit(world.wrap().tiles, range);
            const bool wraps =
                world.wrap().depth == world.wrap().tiles &&
                TerrainLod::wrapsExactly(world.wrap().tiles, range);
            periodX = wraps ? world.wrap().tiles : 0;
            periodZ = wraps ? world.wrap().depth : 0;
        } else {
            periodX = TerrainLod::wrapsExactly(tilesX, range) ? tilesX : 0;
            periodZ = world.wrap().wrapsZ() ? tilesZ : 0;
        }
    }
}

FarLod::~FarLod() {
    for (auto& job : jobs) {
        if (job.cancel) job.cancel->store(true, std::memory_order_relaxed);
        if (job.future.valid()) job.future.wait();
    }
}

float FarLod::patchDistance(const TerrainLod::Patch& patch, Vec3d eye) const {
    if (!world.isSphere())
        return TerrainLod::horizontalDistance(patch, eye, periodX, periodZ);
    const auto image = world.topology().nearestPatchImage(
        patch.x, patch.z, patch.size(), int64_t(std::floor(eye.x)),
        int64_t(std::floor(eye.z)));
    const double minX = double(image.unwrappedX);
    const double minZ = double(image.unwrappedZ);
    const double dx =
        std::max({minX - eye.x, 0.0, eye.x - (minX + patch.size())});
    const double dz =
        std::max({minZ - eye.z, 0.0, eye.z - (minZ + patch.size())});
    const double dy = std::max({-eye.y, 0.0, eye.y - double(WORLD_HEIGHT_Y)});
    return float(std::sqrt(dx * dx + dy * dy + dz * dz));
}

void FarLod::collect() {
    using namespace std::chrono_literals;
    for (size_t i = 0; i < jobs.size();) {
        if (jobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(jobs[i]);
        jobs.erase(jobs.begin() + ptrdiff_t(i));
        if (job.cancel && job.cancel->load(std::memory_order_relaxed)) continue;
        if (job.selection != selection) continue;
        try {
            auto mesh = job.future.get();
            auto it = entries.find(job.patch);
            if (it == entries.end()) continue;
            it->second.cpu = std::move(mesh);
        } catch (const std::exception& e) {
            std::cerr << "Cave far LOD build failed: " << e.what() << '\n';
        }
    }
}

void FarLod::select(Vec3d eye, float viewportHeight) {
    desired.clear();
    if (!world.caverns || world.width <= 0 || world.height <= 0) {
        entries.clear();
        resident = 0;
        return;
    }
    const int width = world.width * WorldWrap::RegionSize;
    const int depth = world.height * WorldWrap::RegionSize;
    // The same quadtree lattice as terrain: spacing 4 is a 128-tile patch
    // with 16-tile cells; spacing 64 is the 2048-tile root with thick
    // simplified cells. Error is half a horizontal cell (2 * spacing); a
    // wider 12-pixel target keeps this simplified far shell light on the
    // shared upload budget while the exact voxel cave proxy owns the near
    // field. Stop refining below spacing 4.
    const TerrainLod::ErrorFn error = [](const TerrainLod::Patch& p) {
        return p.spacing <= 4 ? 0.f : float(p.spacing) * 2.f;
    };
    const auto selected = TerrainLod::select(
        width, depth, eye, std::max(1.f, viewportHeight), error, false, 12.f,
        0.f, std::nullopt, range, periodX, periodZ, nullptr, world.isSphere());
    desired.reserve(selected.size());
    for (const auto& p : selected) {
        if (p.spacing < 4 || p.spacing > 64) continue;
        desired.push_back(p);
    }
    std::sort(desired.begin(), desired.end(),
              [&](const TerrainLod::Patch& a, const TerrainLod::Patch& b) {
                  const float da = patchDistance(a, eye);
                  const float db = patchDistance(b, eye);
                  if (da != db) return da < db;
                  return a < b;
              });
    std::set<TerrainLod::Patch> keep(desired.begin(), desired.end());
    // New layout: kept patches reuse their mesh or ready CPU result.
    for (auto it = entries.begin(); it != entries.end();) {
        if (!keep.contains(it->first)) {
            resident -= it->second.bytes;
            it = entries.erase(it);
        } else {
            it->second.skipped = false;
            ++it;
        }
    }
    for (auto it = jobs.begin(); it != jobs.end();) {
        if (keep.contains(it->patch)) {
            it->selection = selection;
            ++it;
            continue;
        }
        if (it->cancel) it->cancel->store(true, std::memory_order_relaxed);
        it = jobs.erase(it);
    }
}

void FarLod::update(Vec3d eye, float viewportHeight) {
    ANYM_PROFILE_ZONE_NAMED("LOD/Cave far update");
    if (!world.caverns) return;
    collect();
    const std::array<int, 5> focus{
        int(std::floor(eye.x / 64)), int(std::floor(eye.z / 64)), 0,
        int(std::max(1.f, viewportHeight)), int(std::lround(range))};
    if (focus != lastFocus) {
        lastFocus = focus;
        lastEye = eye;
        ++selection;
        select(eye, viewportHeight);
    }
    request(eye);
}

void FarLod::request(Vec3d) {
    for (const auto& patch : desired) {
        if (jobs.size() >= MaxJobs) break;
        auto it = entries.find(patch);
        if (it == entries.end()) {
            auto [inserted, _] = entries.emplace(patch, Entry{});
            it = inserted;
        }
        auto& entry = it->second;
        if (entry.drawable || entry.cpu || entry.skipped) continue;
        if (std::any_of(jobs.begin(), jobs.end(),
                        [&](const Job& job) { return job.patch == patch; }))
            continue;
        // Do not build beyond the rough budget until the near ring landed.
        auto cancel = std::make_shared<std::atomic_bool>(false);
        const auto patchCopy = patch;
        auto store = planStore;
        jobs.push_back(
            {patch, selection, cancel,
             pool.submit_task(
                 [source = &world, definitions = &assets, shared = inputs,
                  patchCopy, cancel, store] {
                     ANYM_PROFILE_ZONE_NAMED("Worker/Cave far patch");
                     if (!store) return ChunkMesh{};
                     return buildFarPatchWithStore(*source, definitions, shared,
                                                   patchCopy, *store->impl,
                                                   cancel.get());
                 },
                 BS::pr::low)});
    }
}

size_t FarLod::upload(IRenderer& renderer, size_t limit) {
    size_t uploaded = 0;
    for (const auto& patch : desired) {
        auto it = entries.find(patch);
        if (it == entries.end()) continue;
        auto& entry = it->second;
        if (entry.drawable || !entry.cpu) continue;
        const auto& cpu = *entry.cpu;
        const size_t bytes = cpu.vertices.size() * sizeof(BlockVertex) +
                             cpu.indices.size() * sizeof(uint32_t);
        if (uploaded && uploaded + bytes > limit) break;
        if (bytes && resident + bytes > budget) {
            // Evict the farthest drawable patches until the nearby cavity
            // fits. Evicted patches retry when the layout next changes.
            for (auto victim = desired.rbegin();
                 victim != desired.rend() && resident + bytes > budget;
                 ++victim) {
                if (*victim == patch) continue;
                auto found = entries.find(*victim);
                if (found == entries.end() || !found->second.drawable ||
                    !found->second.bytes)
                    continue;
                resident -= found->second.bytes;
                found->second.bytes = 0;
                found->second.mesh = MeshHandle{};
                found->second.hasMesh = false;
                found->second.drawable = false;
                found->second.skipped = true;
                found->second.cpu.reset();
            }
        }
        if (bytes && resident + bytes > budget) {
            entry.skipped = true;
            entry.cpu.reset();
            continue;
        }
        if (bytes) {
            MeshHandle mesh;
            mesh.initDynamic<BlockVertex>(&renderer, cpu.vertices.size(),
                                          cpu.indices.size());
            const auto& gpu = std::get<DynamicMesh>(mesh.get());
            if (!bgfx::isValid(gpu.vbh) || !bgfx::isValid(gpu.ibh)) {
                entry.skipped = true;
                entry.cpu.reset();
                continue;
            }
            mesh.update(cpu.vertices.data(), cpu.vertices.size(),
                        cpu.indices.data(), cpu.indices.size(), true);
            entry.mesh = std::move(mesh);
            entry.hasMesh = true;
            resident += bytes;
            entry.bytes = bytes;
            uploaded += bytes;
        } else {
            entry.hasMesh = false;
        }
        entry.drawable = true;
        entry.bounds = {float(patch.x),        0.f,
                        float(patch.z),        float(patch.x + patch.size()),
                        float(WORLD_HEIGHT_Y), float(patch.z + patch.size())};
        entry.cpu.reset();
        if (uploaded >= limit) break;
    }
    return uploaded;
}

float FarLod::farthestSelected(Vec3d eye) const {
    float result = 0;
    for (const auto& patch : desired)
        result = std::max(result, patchDistance(patch, eye));
    return result;
}

size_t FarLod::drawnCount() const {
    return size_t(
        std::count_if(entries.begin(), entries.end(), [](const auto& entry) {
            return entry.second.drawable && entry.second.hasMesh;
        }));
}

size_t FarLod::backlog() const {
    return jobs.size() +
           size_t(std::count_if(desired.begin(), desired.end(),
                                [&](const TerrainLod::Patch& patch) {
                                    auto it = entries.find(patch);
                                    if (it == entries.end())
                                        return !jobs.empty();
                                    return !it->second.drawable &&
                                           !it->second.skipped &&
                                           !it->second.cpu;
                                }));
}

}  // namespace caves
