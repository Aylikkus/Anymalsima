#include "world/physics/voxel_collision.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {

using ConvexSolid = tile_geometry::CellGeometry::ConvexSolid;
using tile_geometry::Plane;

constexpr double PlaneEpsilon = 1e-5;
constexpr double Pi = 3.14159265358979323846;

// Maps a signed chart point into a slab's canonical local chunk coordinates.
// A Rotate180 image reflects both horizontal axes about the chunk's vertical
// centre; Y is unchanged.
physics::Vec3 localInSlab(const physics::Vec3& point,
                          const physics::Vec3& origin, SurfaceTurn turn) {
    const double x = point.x - origin.x;
    const double y = point.y - origin.y;
    const double z = point.z - origin.z;
    if (turn == SurfaceTurn::Rotate180)
        return {double(Chunk::SIZE_X) - x, y, double(Chunk::SIZE_Z) - z};
    return {x, y, z};
}

bool inside(const Plane& plane, physics::Vec3 point) {
    return plane.normal.x * point.x + plane.normal.y * point.y +
               plane.normal.z * point.z <=
           plane.offset + PlaneEpsilon;
}

// Vertices of the intersection of outward half-spaces. Each triple of planes
// gives one candidate; keep it only when it lies inside every plane. The
// result is a convex point cloud suitable for a hull shape.
std::vector<physics::Vec3> hullPoints(const std::vector<Plane>& planes) {
    std::vector<physics::Vec3> points;
    const size_t count = planes.size();
    for (size_t a = 0; a < count; ++a)
        for (size_t b = a + 1; b < count; ++b)
            for (size_t c = b + 1; c < count; ++c) {
                const auto& pa = planes[a];
                const auto& pb = planes[b];
                const auto& pc = planes[c];
                const double det = pa.normal.x * (pb.normal.y * pc.normal.z -
                                                  pb.normal.z * pc.normal.y) -
                                   pa.normal.y * (pb.normal.x * pc.normal.z -
                                                  pb.normal.z * pc.normal.x) +
                                   pa.normal.z * (pb.normal.x * pc.normal.y -
                                                  pb.normal.y * pc.normal.x);
                if (std::abs(det) < 1e-8) continue;
                const physics::Vec3 rhs{pa.offset, pb.offset, pc.offset};
                const physics::Vec3 crossB{
                    pb.normal.y * pc.normal.z - pb.normal.z * pc.normal.y,
                    pb.normal.z * pc.normal.x - pb.normal.x * pc.normal.z,
                    pb.normal.x * pc.normal.y - pb.normal.y * pc.normal.x};
                const physics::Vec3 crossC{
                    pc.normal.y * pa.normal.z - pc.normal.z * pa.normal.y,
                    pc.normal.z * pa.normal.x - pc.normal.x * pa.normal.z,
                    pc.normal.x * pa.normal.y - pc.normal.y * pa.normal.x};
                const physics::Vec3 crossA{
                    pa.normal.y * pb.normal.z - pa.normal.z * pb.normal.y,
                    pa.normal.z * pb.normal.x - pa.normal.x * pb.normal.z,
                    pa.normal.x * pb.normal.y - pa.normal.y * pb.normal.x};
                const physics::Vec3 point =
                    (crossB * rhs.x + crossC * rhs.y + crossA * rhs.z) / det;
                if (!std::isfinite(point.x) || !std::isfinite(point.y) ||
                    !std::isfinite(point.z))
                    continue;
                bool contained = true;
                for (const auto& plane : planes)
                    if (!inside(plane, point)) {
                        contained = false;
                        break;
                    }
                if (!contained) continue;
                const bool duplicate =
                    std::ranges::any_of(points, [&](const auto& existing) {
                        return (existing - point).length() < 1e-6;
                    });
                if (!duplicate) points.push_back(point);
            }
    return points;
}

struct ChunkBuild {
    std::vector<physics::SubShape> shapes;
    std::vector<std::pair<TilePos, tile_geometry::PieceId>> cells;
};

// Adds the convex parts of one non-full cell. Coordinates stay chunk-local.
void appendCell(const SolidCellSnapshot& cell, int x, int y, int z,
                ChunkBuild& out) {
    const auto geometry = cell.geometry();
    const auto solids = geometry.convexSolids();
    for (const auto& solid : solids) {
        bool first = true;
        for (const auto& part : solid.parts) {
            auto points = hullPoints(part);
            if (points.size() < 4) continue;
            for (auto& point : points)
                point += physics::Vec3{double(x), double(y), double(z)};
            physics::SubShape sub;
            sub.shape = physics::Shape::hull(std::move(points));
            out.shapes.push_back(std::move(sub));
            if (first) {
                out.cells.push_back({{x, y, z}, solid.id});
                first = false;
            }
        }
    }
}

}  // namespace

VoxelCollision::VoxelCollision(ChunkManager& chunks) : chunks(chunks) {}

VoxelCollision::~VoxelCollision() { clear(); }

VoxelCollision::HitCell VoxelCollision::cellAt(uint64_t userData,
                                               physics::Vec3 point) const {
    const auto chunk = bodyCoords.find(userData);
    if (chunk == bodyCoords.end()) return {};
    const auto& slab = slabs.at(chunk->second);
    const auto coord = slab.coord;
    const auto local = localInSlab(point, slab.origin, slab.turn);
    const int cx = std::clamp(int(std::floor(local.x)), 0, Chunk::SIZE_X - 1);
    const int cy = std::clamp(int(std::floor(local.y)), 0, Chunk::SIZE_Y - 1);
    const int cz = std::clamp(int(std::floor(local.z)), 0, Chunk::SIZE_Z - 1);
    const auto resolve = [&](int x, int y, int z) -> HitCell {
        const size_t index =
            size_t((z * Chunk::SIZE_Y + y) * Chunk::SIZE_X + x);
        if (index >= slab.lookup.size()) return {};
        const int32_t slot = slab.lookup[index];
        if (slot < 0) return {};
        const auto& cell = slab.cells[size_t(slot)];
        return {{cell.first.x + int(coord.x) * Chunk::SIZE_X,
                 cell.first.y + int(coord.y) * Chunk::SIZE_Y,
                 cell.first.z + int(coord.z) * Chunk::SIZE_Z},
                cell.second,
                true};
    };
    if (const auto hit = resolve(cx, cy, cz); hit.valid) return hit;
    // A merged box face can round into the neighbouring cell; check the one
    // cell the point is nearest to along each axis.
    const int guess[3] = {cx, cy, cz};
    for (int axis = 0; axis < 3; ++axis)
        for (int delta : {-1, 1}) {
            int probe[3] = {guess[0], guess[1], guess[2]};
            probe[axis] = std::clamp(probe[axis] + delta, 0,
                                     axis == 0   ? Chunk::SIZE_X - 1
                                     : axis == 1 ? Chunk::SIZE_Y - 1
                                                 : Chunk::SIZE_Z - 1);
            if (const auto hit = resolve(probe[0], probe[1], probe[2]);
                hit.valid)
                return hit;
        }
    return {};
}

bool VoxelCollision::readyAt(physics::Vec3 point) const {
    if (point.y >= WORLD_HEIGHT_Y) return true;
    // Slab keys are the signed chart chunk image, so this is the same lookup
    // for Torus and sphere. A sphere never wraps X and Z independently here:
    // the signed image is the caller's chart cell.
    const auto slab = slabs.find({int(std::floor(point.x / Chunk::SIZE_X)),
                                  int(std::floor(point.y / Chunk::SIZE_Y)),
                                  int(std::floor(point.z / Chunk::SIZE_Z))});
    return slab != slabs.end() && slab->second.complete;
}

void VoxelCollision::clear() {
    if (world_)
        for (const auto& [coord, slab] : slabs)
            for (const auto& [id, key] : slab.bodies) world_->removeBody(id);
    slabs.clear();
    bodyCoords.clear();
    world_ = nullptr;
}

void VoxelCollision::refresh(physics::World& world, physics::Vec3 center,
                             int radiusChunks) {
    refresh(world, std::span{&center, size_t(1)}, radiusChunks);
}

void VoxelCollision::refresh(physics::World& world,
                             std::span<const physics::Vec3> centers,
                             int radiusChunks) {
    if (world_ && world_ != &world) clear();
    world_ = &world;
    const auto started = std::chrono::steady_clock::now();
    struct WindowEntry {
        ChunkCoord coord;
        SurfaceTurn turn = SurfaceTurn::Identity;
    };
    const auto topology = chunks.topology();
    std::unordered_map<TilePos, WindowEntry> window;
    // Adds one signed image, keeping the first request when windows overlap.
    const auto addImage = [&window](int x, int y, int z,
                                    const ChunkCoord& coord, SurfaceTurn turn) {
        if (y < 0) return;
        window.try_emplace(TilePos{x, y, z}, WindowEntry{coord, turn});
    };
    for (const auto& center : centers) {
        const int cx = int(std::floor(center.x / Chunk::SIZE_X));
        const int cy = int(std::floor(center.y / Chunk::SIZE_Y));
        const int cz = int(std::floor(center.z / Chunk::SIZE_Z));
        if (topology.isSphere()) {
            // Enumerate the caller's signed chart rectangle. A side midpoint
            // contributes the same canonical chunk at two turns, and both
            // images need their own body and signed residency key.
            const int firstX = cx - radiusChunks;
            const int firstZ = cz - radiusChunks;
            const int endX = cx + radiusChunks + 1;
            const int endZ = cz + radiusChunks + 1;
            for (const auto& image :
                 topology.chunkImages(firstX, firstZ, endX, endZ))
                for (int y = cy - radiusChunks; y <= cy + radiusChunks; ++y) {
                    if (y < 0) continue;
                    const ChunkCoord coord{image.canonical.x, unsigned(y),
                                           image.canonical.z};
                    if (chunks.isReady(coord))
                        addImage(image.unwrapped.x, y, image.unwrapped.z, coord,
                                 image.turn);
                }
            continue;
        }
        // Torus keeps the original independent X/Z modulo, including a
        // legacy bounded Z.
        const auto wrap = chunks.wrap();
        for (int dy = -radiusChunks; dy <= radiusChunks; ++dy)
            for (int dz = -radiusChunks; dz <= radiusChunks; ++dz)
                for (int dx = -radiusChunks; dx <= radiusChunks; ++dx) {
                    const int x = cx + dx, y = cy + dy, z = cz + dz;
                    const auto xx = wrap.wrapChunk(x), zz = wrap.wrapChunkZ(z);
                    if (xx < 0 || y < 0 || zz < 0) continue;
                    const ChunkCoord coord{unsigned(xx), unsigned(y),
                                           unsigned(zz)};
                    if (chunks.isReady(coord))
                        addImage(x, y, z, coord, SurfaceTurn::Identity);
                }
    }
    for (auto it = slabs.begin(); it != slabs.end();) {
        const auto& [image, slab] = *it;
        const auto next = window.find(image);
        if (next != window.end() && slab.complete &&
            slab.turn == next->second.turn &&
            slab.coord == next->second.coord &&
            slab.revision == chunks.collisionRevision(slab.coord) &&
            slab.environment == chunks.environmentFor(slab.coord)) {
            window.erase(next);
            ++it;
            continue;
        }
        for (const auto& [id, key] : slab.bodies) {
            world.removeBody(id);
            bodyCoords.erase(key);
        }
        it = slabs.erase(it);
        ++revision_;
    }
    for (const auto& [image, entry] : window) {
        const auto& coord = entry.coord;
        if (buildBudgetMs < std::numeric_limits<double>::infinity() &&
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started)
                    .count() >= buildBudgetMs)
            break;
        const physics::Vec3 origin{double(image.x) * Chunk::SIZE_X,
                                   double(image.y) * Chunk::SIZE_Y,
                                   double(image.z) * Chunk::SIZE_Z};
        ChunkBuild build;
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int z = 0; z < Chunk::SIZE_Z; ++z) {
                int x = 0;
                while (x < Chunk::SIZE_X) {
                    const auto snapshot =
                        chunks.solidCellInChunk(coord, x, y, z);
                    if (!snapshot || !snapshot->hasSolid()) {
                        ++x;
                        continue;
                    }
                    const auto& cell = *snapshot;
                    // A plain full cube merges into a box run along X.
                    if (!cell.usesGeometry() && cell.base.tile.isSolid()) {
                        int end = x + 1;
                        while (end < Chunk::SIZE_X) {
                            const auto next =
                                chunks.solidCellInChunk(coord, end, y, z);
                            if (!next || next->usesGeometry() ||
                                !next->base.tile.isSolid())
                                break;
                            ++end;
                        }
                        physics::SubShape sub;
                        sub.shape =
                            physics::Shape::box({double(end - x) * .5, .5, .5});
                        sub.local.position = {double(x) + double(end - x) * .5,
                                              y + .5, z + .5};
                        build.shapes.push_back(std::move(sub));
                        for (int cx = x; cx < end; ++cx)
                            build.cells.push_back({{cx, y, z}, 0});
                        x = end;
                        continue;
                    }
                    appendCell(cell, x, y, z, build);
                    ++x;
                }
            }
        Slab slab{coord,
                  entry.turn,
                  chunks.collisionRevision(coord),
                  chunks.environmentFor(coord),
                  origin,
                  {},
                  std::move(build.cells),
                  {}};
        slab.lookup.assign(
            size_t(Chunk::SIZE_X) * Chunk::SIZE_Y * Chunk::SIZE_Z, -1);
        for (size_t i = 0; i < slab.cells.size(); ++i) {
            const auto& [cell, piece] = slab.cells[i];
            const size_t index = size_t(
                (cell.z * Chunk::SIZE_Y + cell.y) * Chunk::SIZE_X + cell.x);
            if (index < slab.lookup.size()) slab.lookup[index] = int32_t(i);
        }
        // Keep each compound bounded. A fully shaped slab can exceed what a
        // single static compound should carry; splitting also means one bad
        // group cannot remove the whole chunk's floor.
        constexpr size_t ShapesPerBody = 512;
        for (size_t offset = 0; offset < build.shapes.size();
             offset += ShapesPerBody) {
            const size_t count =
                std::min(ShapesPerBody, build.shapes.size() - offset);
            physics::BodySettings body;
            body.type = physics::BodyType::Static;
            body.shapes.assign(
                build.shapes.begin() + ptrdiff_t(offset),
                build.shapes.begin() + ptrdiff_t(offset + count));
            body.pose.position = origin;
            if (entry.turn == SurfaceTurn::Rotate180) {
                // Jolt rotates local coordinates about the body origin.
                // The image maps canonical local (lx,lz) to
                // signedOrigin + (size-lx, size-lz), so the rotated body pose
                // sits at the signed origin plus one chunk on X/Z. The slab's
                // `origin` stays the signed lower corner for point inversion.
                body.pose.position.x += Chunk::SIZE_X;
                body.pose.position.z += Chunk::SIZE_Z;
                body.pose.rotation = physics::Quat::axisAngle({0, 1, 0}, Pi);
            }
            const uint64_t key = nextBodyKey++;
            body.userData = key;
            const auto id = world.addBody(body);
            if (!id) {
                slab.complete = false;
                break;
            }
            slab.bodies.emplace_back(id, key);
            bodyCoords[key] = image;
        }
        slabs.emplace(image, std::move(slab));
        ++revision_;
    }
}
