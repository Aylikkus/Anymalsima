#include "world/physics/voxel_collision.hpp"

#include <algorithm>
#include <cmath>

namespace {

using ConvexSolid = tile_geometry::CellGeometry::ConvexSolid;
using tile_geometry::Plane;

constexpr double PlaneEpsilon = 1e-5;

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

uint64_t mix(uint64_t hash, uint64_t value) {
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
    return hash;
}

uint64_t packCoord(const ChunkCoord& coord) {
    return (uint64_t(coord.x) << 40) | (uint64_t(coord.y) << 20) | coord.z;
}

struct ChunkBuild {
    ChunkCoord coord;
    uint64_t originX, originY, originZ;
    std::vector<physics::SubShape> shapes;
    std::vector<std::pair<TilePos, tile_geometry::PieceId>> cells;
};

// Adds the convex parts of one non-full cell. Coordinates stay chunk-local.
void appendCell(const Chunk& chunk, const SolidCellSnapshot& cell, int x, int y,
                int z, ChunkBuild& out) {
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
    (void)chunk;
}

}  // namespace

VoxelCollision::VoxelCollision(ChunkManager& chunks) : chunks(chunks) {}

VoxelCollision::~VoxelCollision() { clear(); }

const ChunkCoord* VoxelCollision::chunkFor(uint64_t userData) const {
    const auto it = bodyCoords.find(userData);
    return it == bodyCoords.end() ? nullptr : &it->second;
}

bool VoxelCollision::hasBodyFor(TilePos pos) const {
    const auto wrap = chunks.wrap();
    const int x = int(wrap.wrapTile(pos.x));
    const int z = chunks.canonicalTileZ(pos.z);
    if (pos.y < 0 || x < 0 || z < 0) return false;
    const ChunkCoord coord{unsigned(x / Chunk::SIZE_X),
                           unsigned(pos.y / Chunk::SIZE_Y),
                           unsigned(z / Chunk::SIZE_Z)};
    return bodyChunkSet.contains(coord);
}

VoxelCollision::HitCell VoxelCollision::cellAt(uint64_t userData,
                                               physics::Vec3 point) const {
    const auto chunk = bodyCoords.find(userData);
    const auto cells = bodyCells.find(userData);
    if (chunk == bodyCoords.end() || cells == bodyCells.end()) return {};
    const physics::Vec3 local{
        point.x - double(chunk->second.x) * Chunk::SIZE_X,
        point.y - double(chunk->second.y) * Chunk::SIZE_Y,
        point.z - double(chunk->second.z) * Chunk::SIZE_Z};
    const int cx = std::clamp(int(std::floor(local.x)), 0, Chunk::SIZE_X - 1);
    const int cy = std::clamp(int(std::floor(local.y)), 0, Chunk::SIZE_Y - 1);
    const int cz = std::clamp(int(std::floor(local.z)), 0, Chunk::SIZE_Z - 1);
    for (const auto& cell : cells->second)
        if (cell.first.x == cx && cell.first.y == cy && cell.first.z == cz)
            return {{cell.first.x + int(chunk->second.x) * Chunk::SIZE_X,
                     cell.first.y + int(chunk->second.y) * Chunk::SIZE_Y,
                     cell.first.z + int(chunk->second.z) * Chunk::SIZE_Z},
                    cell.second,
                    true};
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
            for (const auto& cell : cells->second)
                if (cell.first.x == probe[0] && cell.first.y == probe[1] &&
                    cell.first.z == probe[2])
                    return {
                        {cell.first.x + int(chunk->second.x) * Chunk::SIZE_X,
                         cell.first.y + int(chunk->second.y) * Chunk::SIZE_Y,
                         cell.first.z + int(chunk->second.z) * Chunk::SIZE_Z},
                        cell.second,
                        true};
        }
    return {};
}

void VoxelCollision::clear() {
    if (world_)
        for (const auto& body : bodies) world_->removeBody(body.id);
    bodies.clear();
    bodyCells.clear();
    bodyCoords.clear();
    bodyChunkSet.clear();
    built_ = false;
    revision_ = 0;
    world_ = nullptr;
}

void VoxelCollision::refresh(physics::World& world, physics::Vec3 center,
                             int radiusChunks) {
    if (world_ && world_ != &world) clear();
    world_ = &world;
    const int centreX = int(std::floor(center.x / Chunk::SIZE_X));
    const int centreY = int(std::floor(center.y / Chunk::SIZE_Y));
    const int centreZ = int(std::floor(center.z / Chunk::SIZE_Z));
    const auto wrap = chunks.wrap();

    uint64_t revision = 1469598103934665603ull;
    revision = mix(revision, chunks.environmentRevision());
    std::vector<ChunkCoord> window;
    chunks.forEachReady([&](const ChunkCoord& coord, Chunk&) {
        const int64_t dx = wrap.deltaChunk(coord.x, centreX);
        const int64_t dy = int64_t(coord.y) - centreY;
        const int64_t dz = wrap.deltaChunkZ(coord.z, centreZ);
        if (std::abs(dx) > radiusChunks || std::abs(dy) > radiusChunks ||
            std::abs(dz) > radiusChunks)
            return;
        window.push_back(coord);
        revision = mix(revision, chunks.collisionRevision(coord));
        const auto environment = chunks.environmentFor(coord);
        revision =
            mix(revision, reinterpret_cast<uintptr_t>(environment.get()));
        revision = mix(revision, packCoord(coord));
    });
    if (built_ && revision == revision_ && world_ == &world) return;

    clear();
    world_ = &world;
    revision_ = revision;
    for (const auto& coord : window) {
        Chunk* chunk = chunks.getChunk(coord);
        if (!chunk) continue;
        ChunkBuild build;
        build.coord = coord;
        build.originX = uint64_t(coord.x) * Chunk::SIZE_X;
        build.originY = uint64_t(coord.y) * Chunk::SIZE_Y;
        build.originZ = uint64_t(coord.z) * Chunk::SIZE_Z;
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
                    appendCell(*chunk, cell, x, y, z, build);
                    ++x;
                }
            }
        if (build.shapes.empty()) continue;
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
            body.pose.position = {double(build.originX), double(build.originY),
                                  double(build.originZ)};
            const uint64_t key = nextBodyKey++;
            body.userData = key;
            Body created;
            created.id = world.addBody(body);
            if (created.id == 0) continue;
            created.coord = coord;
            created.key = key;
            bodies.push_back(created);
            bodyCoords[key] = coord;
            bodyChunkSet.insert(coord);
            bodyCells[key] = build.cells;
        }
    }
    built_ = true;
}
