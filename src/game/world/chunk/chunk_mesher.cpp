#include "world/chunk/chunk_mesher.hpp"

#include <cmath>
#include <span>
#include <unordered_map>
#include <unordered_set>

#include "core/profiling.hpp"
#include "items/block.hpp"
#include "items/material.hpp"
#include "world/hydrology/lava_surface.hpp"
#include "world/physics/falling_payload.hpp"
#include "world/structures/structure_voxels.hpp"

PieceProvenance ChunkMeshSnapshot::legacyOrigin(
    uint16_t index, ShapedTile cell, const structure_voxels::Slab* structures,
    const GrownBlockSet& grown) {
    if (cell.tile.isSolid() &&
        (grown.test(cell.tile.block_id) ||
         (structures && structures->tileAt(index) == cell.tile.block_id &&
          structures->shapeAt(index) == cell.shape)))
        return {PieceOrigin::Structure};
    return {};
}

SolidCellSnapshot ChunkMeshSnapshot::solidCellAt(uint16_t index) const {
    const auto base = chunk->cellAt(index % Chunk::SIZE_X,
                                    (index / Chunk::SIZE_X) % Chunk::SIZE_Y,
                                    index / (Chunk::SIZE_X * Chunk::SIZE_Y));
    auto result = chunk->solidCellAt(
        index, legacyOrigin(index, base, structures.get(), grown));
    if (environment) {
        const auto found = environment->find(index);
        if (found != environment->end()) result.environment = found->second;
    }
    return result;
}

namespace {

SolidCellSnapshot rotateCell180(SolidCellSnapshot cell) {
    cell.base.shape = cell.base.shape.rotated(2);
    if (cell.simple) cell.simple->geometry = cell.simple->geometry.rotated180();
    if (cell.compound) {
        auto pieces = std::make_shared<std::vector<CellPiece>>(*cell.compound);
        for (auto& piece : *pieces)
            piece.geometry = piece.geometry.rotated180();
        cell.compound = std::move(pieces);
    }
    if (cell.environment)
        cell.environment = std::make_shared<const tile_geometry::CellGeometry>(
            cell.environment->rotated180());
    return cell;
}

}  // namespace

std::optional<SolidCellSnapshot> ChunkMesher::Neighbour::solidCell() const {
    if (snapshot) {
        auto result = snapshot->solidCellAt(index);
        if (turn == SurfaceTurn::Rotate180) result = rotateCell180(result);
        return result;
    }
    if (chunk) {
        auto result = chunk->solidCellAt(index);
        result.environment = environment;
        if (turn == SurfaceTurn::Rotate180) result = rotateCell180(result);
        return result;
    }
    if (!tile) return std::nullopt;
    if (!tile->isSolid() && !environment)
        return SolidCellSnapshot{{*tile, shape}};
    SolidCellSnapshot result{{*tile, shape}};
    result.environment = environment;
    if (tile->isSolid())
        result.simple = CellPiece{{0, tile->block_id, shape}, {}};
    if (turn == SurfaceTurn::Rotate180) result = rotateCell180(result);
    return result;
}

namespace {

float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

Face opposite(Face face) { return Face(uint8_t(face) ^ 1); }

// Intersect a convex polygon with the half planes of its occluder in turn.
// Each rejected piece is visible and disjoint from the other pieces. Keeping
// the intersections in 3D preserves the original winding on every axis.
template <typename Emit>
void subtractCoverage(const tile_geometry::Polygon& face,
                      const tile_geometry::Polygon* occluder, Emit emit) {
    if (!occluder) {
        emit(std::span(face.vertices).first(face.count));
        return;
    }
    // A convex polygon gains at most one vertex per half-plane clip.
    struct Piece {
        std::array<Vec3, 8> points{};
        unsigned size = 0;
        void add(Vec3 point) { points[size++] = point; }
    } remaining;
    for (unsigned i = 0; i < face.count; ++i) remaining.add(face.vertices[i]);
    const auto normal = face.plane.normal;
    constexpr float epsilon = 1e-6f;
    for (unsigned i = 0; i < occluder->count && remaining.size >= 3; ++i) {
        const auto start = occluder->vertices[i];
        const auto end = occluder->vertices[(i + 1) % occluder->count];
        // The neighbour winds in the opposite direction to this face.
        const auto inward = cross(end - start, normal);
        const auto distance = [&](Vec3 point) {
            const float d = dot(point - start, inward);
            return std::abs(d) < epsilon ? 0.f : d;
        };
        Piece inside, outside;
        auto prev = remaining.points[remaining.size - 1];
        float prevDist = distance(prev);
        for (unsigned j = 0; j < remaining.size; ++j) {
            const auto point = remaining.points[j];
            const float dist = distance(point);
            if ((prevDist < 0 && dist > 0) || (prevDist > 0 && dist < 0)) {
                const auto cut =
                    prev + (point - prev) * (prevDist / (prevDist - dist));
                inside.add(cut);
                outside.add(cut);
            }
            if (dist >= 0) inside.add(point);
            if (dist <= 0) outside.add(point);
            prev = point;
            prevDist = dist;
        }
        emit(std::span(outside.points).first(outside.size));
        remaining = inside;
    }
}

}  // namespace

ChunkMesher::ChunkMesher(const IAssets& assets)
    : assets(assets), blocks(assets.getStorage<Block>()) {
    if (!assets.hasStorage<GroundCover>()) return;
    const auto& storage = assets.getStorage<GroundCover>();
    covers.resize(storage.items.size() + 1);
    for (const auto& cover : storage.items) {
        auto& info = covers[cover.id];
        info.valid = true;
        info.top = cover.faces.top;
        info.sides = cover.faces.sides;
        info.layer =
            float(assets.getMaterialAlbedoLayer(cover.overlay_material));
        info.fringe =
            cover.faces.sides ? packFringe(cover.faces.side_fringe_m) : 0;
        info.tint = cover.tint_gradient;
    }
}

float ChunkMesher::packFringe(const ValueRange& metres) {
    const auto cm = [](float m) {
        return std::clamp(std::round(m * 100.f), 0.f, 999.f);
    };
    return cm(metres.min) + 1000.f * cm(metres.max);
}

// ---------------------------------------------------------------------------
// Face descriptors (identical to the original — geometry is unchanged).
// Normal, tangent, and 4 CCW corners from the outside.
// ---------------------------------------------------------------------------
const std::array<ChunkMesher::FaceDesc, 6> ChunkMesher::FACES = {{
    // PosX
    {1, 0, 0, 0, 0, -1, {{{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}}}},
    // NegX
    {-1, 0, 0, 0, 0, 1, {{{0, 0, 1}, {0, 1, 1}, {0, 1, 0}, {0, 0, 0}}}},
    // PosY
    {0, 1, 0, 1, 0, 0, {{{0, 1, 1}, {1, 1, 1}, {1, 1, 0}, {0, 1, 0}}}},
    // NegY
    {0, -1, 0, 1, 0, 0, {{{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}}}},
    // PosZ
    {0, 0, 1, 1, 0, 0, {{{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}}},
    // NegZ
    {0, 0, -1, -1, 0, 0, {{{1, 0, 0}, {0, 0, 0}, {0, 1, 0}, {1, 1, 0}}}},
}};

// ---------------------------------------------------------------------------
// emitQuad
//
// Emits a single axis-aligned rectangle as two triangles.
//
//  origin (ox,oy,oz)  — world-space position of corner 0
//  du                 — first edge vector  (spans 'width'  of the merged strip)
//  dv                 — second edge vector (spans 'height' of the merged strip)
//
// Winding: 0,1,2, 0,2,3  (counter-clockwise from outside, same as before).
// UV corners are scaled to [0, width] x [0, height] so textures tile
// naturally across merged quads.
// ---------------------------------------------------------------------------
void ChunkMesher::emitQuad(ChunkGeometry& mesh, float ox, float oy, float oz,
                           float dux, float duy, float duz, float dvx,
                           float dvy, float dvz, Face face, const FaceKey& key,
                           const CoverClimate& climate) const {
    const FaceDesc& fd = FACES[static_cast<int>(face)];

    // Derive the UV extents from the edge vector magnitudes so textures
    // tile across multi-block quads (integer steps = 1 tile each).
    float uMax = std::sqrt(dux * dux + duy * duy + duz * duz);
    float vMax = std::sqrt(dvx * dvx + dvy * dvy + dvz * dvz);

    // Liquid tops use the exact tile footprint at the LOD handoff.
    if (key.texLayer != UINT16_MAX) {
        const float e = SeamOverlap;
        const float ux = dux / uMax, uy = duy / uMax, uz = duz / uMax;
        const float vx = dvx / vMax, vy = dvy / vMax, vz = dvz / vMax;
        ox -= e * (ux + vx);
        oy -= e * (uy + vy);
        oz -= e * (uz + vz);
        dux += 2 * e * ux;
        duy += 2 * e * uy;
        duz += 2 * e * uz;
        dvx += 2 * e * vx;
        dvy += 2 * e * vy;
        dvz += 2 * e * vz;
    }

    struct Corner {
        float x, y, z, u, v;
    };
    const Corner corners[4] = {
        {ox, oy, oz, 0.f, 0.f},
        {ox + dux, oy + duy, oz + duz, uMax, 0.f},
        {ox + dux + dvx, oy + duy + dvy, oz + duz + dvz, uMax, vMax},
        {ox + dvx, oy + dvy, oz + dvz, 0.f, vMax},
    };

    uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
    const CoverInfo* cover = coverInfo(key.cover);

    for (const auto& c : corners) {
        BlockVertex v;
        v.x = c.x;
        v.y = c.y;
        v.z = c.z;
        v.nx = fd.nx;
        v.ny = fd.ny;
        v.nz = fd.nz;
        v.tx = fd.tx;
        v.ty = fd.ty;
        v.tz = fd.tz;
        // Shaders texture faces triplanarly from world positions, so u/v
        // carry the ground cover instead of texture coordinates.
        v.u = -1;
        v.v = 0;
        v.layer = key.texLayer == UINT16_MAX ? -2.f : float(key.texLayer);
        v.tint = key.tint;
        if (cover) {
            v.u = cover->layer;
            v.v = face == Face::PosY ? 0.f : cover->fringe;
            const auto [humidity, temperature] =
                climate.at(std::clamp(c.x / Chunk::SIZE_X, 0.f, 1.f),
                           std::clamp(c.z / Chunk::SIZE_Z, 0.f, 1.f));
            v.tint = cover->tint.at(humidity, temperature).packed();
        }
        mesh.vertices.push_back(v);
    }

    mesh.indices.insert(mesh.indices.end(), {base + 0, base + 1, base + 2,
                                             base + 0, base + 2, base + 3});
}

void ChunkMesher::emitSurface(ChunkGeometry& mesh,
                              const tile_geometry::Polygon& face,
                              const tile_geometry::Polygon* occluder, Vec3 cell,
                              TileShape shape, const FaceKey& key,
                              const CoverClimate& climate) const {
    subtractCoverage(face, occluder, [&](std::span<const Vec3> polygon) {
        emitPolygon(mesh, polygon, face.plane.normal,
                    !tile_geometry::boundaryFace(face), cell, shape, key,
                    climate);
    });
}

void ChunkMesher::emitPolygon(ChunkGeometry& mesh,
                              std::span<const Vec3> polygon, Vec3 normal,
                              bool inset, Vec3 cell, TileShape shape,
                              const FaceKey& key,
                              const CoverClimate& climate) const {
    const auto* cover = coverInfo(key.cover);
    static_assert(Chunk::SIZE_X == 16 && Chunk::SIZE_Y == 16 &&
                  Chunk::SIZE_Z == 16);  // block.vert decodes the owner index
    if (polygon.size() < 3) return;
    const auto base = uint32_t(mesh.vertices.size());
    const auto firstIndex = mesh.indices.size();
    for (unsigned i = 1; i + 1 < polygon.size(); ++i) {
        const auto area =
            cross(polygon[i] - polygon[0], polygon[i + 1] - polygon[0]);
        if (dot(area, normal) > 1e-7f)
            mesh.indices.insert(mesh.indices.end(),
                                {base, base + i, base + i + 1});
    }
    if (mesh.indices.size() == firstIndex) return;
    for (const auto point : polygon) {
        const auto pos = cell + point;
        BlockVertex vertex{pos.x,    pos.y,    pos.z, normal.x,
                           normal.y, normal.z, 0,     0,
                           0,        -1,       0,     float(key.texLayer),
                           key.tint};
        // The block shader uses a tagged tangent slot for the owner
        // index and sloping side's rim depth, with no extra vertex bytes.
        vertex.tx = float(BlockVertex::ExplicitCellTag +
                          Chunk::cell(int(cell.x), int(cell.y), int(cell.z)));
        vertex.tz = inset ? 1.f : 0.f;
        if (normal.y == 0) {
            float depth = 10.f;
            if (shape.code()) {
                const auto top = tile_geometry::supportHeight(
                    shape, std::clamp(point.x, 0.f, 1.f),
                    std::clamp(point.z, 0.f, 1.f));
                depth = std::max(0.f, top.value_or(1.f) - point.y);
            }
            if (cover) {
                const auto top = tile_geometry::supportHeight(
                    shape, std::clamp(point.x, 0.f, 1.f),
                    std::clamp(point.z, 0.f, 1.f));
                depth = std::max(0.f, top.value_or(1.f) - point.y);
                vertex.v = cover->fringe;
            }
            vertex.ty = depth;
        }
        if (cover) {
            vertex.u = cover->layer;
            const auto [humidity, temperature] =
                climate.at(pos.x / Chunk::SIZE_X, pos.z / Chunk::SIZE_Z);
            vertex.tint = cover->tint.at(humidity, temperature).packed();
        }
        mesh.vertices.push_back(vertex);
    }
}

ChunkGeometry ChunkMesher::buildLoose(
    std::span<const falling::Cell> cells) const {
    ANYM_PROFILE_ZONE_NAMED("Mesh/Build loose payload");
    ChunkGeometry mesh;
    std::unordered_set<TilePos> occupied;
    occupied.reserve(cells.size());
    for (const auto& cell : cells) occupied.insert({cell.x, cell.y, cell.z});
    for (const auto& cell : cells) {
        if (!cell.block || cell.block > blocks.items.size()) continue;
        const auto& block = blocks.get(cell.block);
        const FaceKey key{&block, assets.getMaterialAlbedoLayer(block.material),
                          NeutralTint};
        for (size_t i = 0; i < FACES.size(); ++i) {
            const auto& face = FACES[i];
            if (occupied.contains({cell.x + int(face.nx), cell.y + int(face.ny),
                                   cell.z + int(face.nz)}))
                continue;
            const auto& a = face.corners[0];
            const auto& b = face.corners[1];
            const auto& d = face.corners[3];
            const auto begin = mesh.vertices.size();
            emitQuad(mesh, float(cell.x) + a[0], float(cell.y) + a[1],
                     float(cell.z) + a[2], b[0] - a[0], b[1] - a[1],
                     b[2] - a[2], d[0] - a[0], d[1] - a[1], d[2] - a[2],
                     Face(i), key, {});
            for (size_t n = begin; n < mesh.vertices.size(); ++n)
                mesh.vertices[n].tz = 2;  // Moving wood tag in block.vert.
        }
    }
    return mesh;
}

// ---------------------------------------------------------------------------
// build  —  greedy meshing
//
// Algorithm overview (per axis, per slab, per face direction):
//
//   The chunk has dimensions [SIZE_XY, SIZE_XY, SIZE_Z] in local (lx,ly,lz).
//   World mapping: wx = originX+lx,  wy = originY+lz,  wz = originZ+ly
//   (same coord remapping as the original mesher).
//
//   We iterate over the 3 axes (d = 0,1,2) and for each axis over all
//   parallel slabs.  For axis d, the two perpendicular axes are u and v.
//   Within a slab we build a 2-D "face mask": each cell stores the FaceKey
//   for the face that should be emitted there (or an invalid key for none).
//
//   Two face directions exist per axis: +d and -d.  We process both in the
//   same slab pass to avoid iterating twice.
//
//   Greedy merge:
//     Scan the mask row by row (along u).  When we find a valid, un-merged
//     cell, extend as far right (u) as possible while keys match, then
//     extend downward (v) for the same width.  Emit one quad for the whole
//     rectangle and mark those cells as consumed (block = nullptr).
// ---------------------------------------------------------------------------
ChunkMesh ChunkMesher::build(
    const Chunk& chunk, const ChunkCoord& coord, const NeighbourFn& neighbour,
    const CoverClimate& climate, const WaterHaloFn& generatedWaterHalo,
    const WaterColumnFn& waterColumn, const ChunkEnvironment* environment,
    const LiquidMotions* motions, const WaterDropFn& waterDrop) const {
    ANYM_PROFILE_ZONE_NAMED("Mesh/Chunk greedy mesher");
    ChunkMesh mesh;

    // World-space origin of this chunk (tile units).
    const int originX = coord.x * Chunk::SIZE_X;
    const int originY = coord.y * Chunk::SIZE_Y;
    const int originZ = coord.z * Chunk::SIZE_Z;

    // Chunk dimensions indexed as [d0][d1][d2].
    // We re-interpret axes below, but we need a way to address tiles by
    // any permutation of (x, y, z).  We work entirely in world tile coords
    // and call neighbour() for adjacency — that handles cross-chunk borders.

    // Axis loop: d = primary (normal) axis; u,v = the two tangent axes.
    // dims[0] = SIZE_XY (x), dims[1] = SIZE_XY (y/z), dims[2] = SIZE_Z (z/y)
    // We express everything in world coordinates to keep the neighbour()
    // call simple.

    // World-space extents
    const int W = Chunk::SIZE_X;
    const int H = Chunk::SIZE_Y;
    const int D = Chunk::SIZE_Z;

    const int dims[3] = {W, H, D};

    const bool hasShapes = chunk.hasShapes();
    const bool hasCompounds = chunk.hasCompounds();
    // A dense cell lookup keeps the greedy sweep and border clipping from
    // binary-searching the sorted sparse table for every visited cell. Only
    // chunks that actually carry shapes pay for it.
    std::array<TileShape, Chunk::SIZE_X * Chunk::SIZE_Y * Chunk::SIZE_Z>
        shapeGrid{};
    if (hasShapes)
        chunk.forEachShape(
            [&](uint16_t index, TileShape shape) { shapeGrid[index] = shape; });
    const auto localShape = [&](int x, int y, int z) {
        return hasShapes ? shapeGrid[Chunk::cell(x, y, z)] : TileShape{};
    };
    const auto localEnvironment = [&](uint16_t index) -> EnvironmentCell {
        if (!environment) return {};
        const auto found = environment->find(index);
        return found == environment->end() ? EnvironmentCell{} : found->second;
    };
    const auto getNeighbour = [&](int x, int y, int z) -> Neighbour {
        // inside current chunk
        if ((unsigned)x < W && (unsigned)y < H && (unsigned)z < D) {
            const auto index = Chunk::cell(x, y, z);
            const auto env = localEnvironment(index);
            if (env || (hasCompounds && chunk.hasCompoundAt(index)))
                return {chunk, x, y, z, env};
            return {&chunk.tiles[z][y][x], localShape(x, y, z)};
        }

        // outside chunk -> fallback
        return neighbour(originX + x, originY + y, originZ + z);
    };

    const auto keyFor = [&](const Tile& tile, const Block& block, float ny) {
        FaceKey key{&block, assets.getMaterialAlbedoLayer(block.material),
                    NeutralTint};
        if (const auto* cover = coverInfo(tile.cover);
            cover && (ny > 0 ? cover->top : ny == 0 && cover->sides))
            key.cover = tile.cover;
        return key;
    };

    // The same compound geometry supplies its own faces and the border
    // clipping of every adjacent tile in this build.
    std::unordered_map<const Tile*, tile_geometry::CellGeometry>
        compoundGeometry;
    const auto geometryOf = [&](const Tile* tile, auto solid) -> const auto& {
        auto [it, inserted] = compoundGeometry.try_emplace(tile);
        if (inserted) it->second = solid().geometry();
        return it->second;
    };
    // Deep packs share the geometry of their whole cells across slabs.
    // Test each shared volume once before clipping faces against it.
    std::unordered_map<const tile_geometry::CellGeometry*, bool>
        fullEnvironments;
    const auto fillsCell = [&](const EnvironmentCell& geometry) {
        if (!geometry) return false;
        auto [it, inserted] = fullEnvironments.try_emplace(geometry.get());
        if (inserted) it->second = geometry->isFull();
        return it->second;
    };

    // Clip a boundary against the actual open polygons of its neighbour.
    const auto emitBoundary = [&](std::span<const Vec3> polygon, Face face,
                                  Neighbour neighbour, Vec3 cell,
                                  TileShape shape, const FaceKey& key) {
        if (!neighbour.tile) return;
        const auto normal = tile_geometry::boundaryFace({}, face)->plane.normal;
        if (!neighbour.hasSolid()) {
            emitPolygon(mesh, polygon, normal, false, cell, shape, key,
                        climate);
            return;
        }
        if (fillsCell(neighbour.environment)) return;
        if (!neighbour.isCompound() && !neighbour.shape.code()) return;
        const auto openings =
            neighbour.isCompound()
                ? geometryOf(neighbour.tile,
                             [&] { return *neighbour.solidCell(); })
                      .boundaryOpenings(opposite(face))
                : neighbour.solidCell()->geometry().boundaryOpenings(
                      opposite(face));
        for (auto opening : openings) {
            for (auto& point : opening) point = point + normal;
            const auto visible =
                tile_geometry::clipToFace(polygon, opening, normal * -1);
            emitPolygon(mesh, visible, normal, false, cell, shape, key,
                        climate);
        }
    };
    std::vector<uint16_t> compoundCells;
    if (hasCompounds)
        chunk.forEachPieceCell(
            [&](uint16_t index, const SolidCellSnapshot& solid) {
                if (solid.compound) compoundCells.push_back(index);
            });
    if (environment)
        for (const auto& [index, geometry] : *environment) {
            (void)geometry;
            compoundCells.push_back(index);
        }
    std::sort(compoundCells.begin(), compoundCells.end());
    compoundCells.erase(std::unique(compoundCells.begin(), compoundCells.end()),
                        compoundCells.end());
    for (const uint16_t index : compoundCells) {
        const int x = index % W, y = (index / W) % H;
        const int z = index / (W * H);
        auto solid = chunk.solidCellAt(index);
        solid.environment = localEnvironment(index);
        if (solid.pieces().empty() && !solid.hasEnvironment()) continue;
        if (fillsCell(solid.environment)) {
            const auto covered = [&](int dx, int dy, int dz) {
                const auto adjacent = getNeighbour(x + dx, y + dy, z + dz);
                return fillsCell(adjacent.environment) ||
                       (adjacent.hasSolid() && !adjacent.isCompound() &&
                        !adjacent.shape.code());
            };
            if (covered(-1, 0, 0) && covered(1, 0, 0) && covered(0, -1, 0) &&
                covered(0, 1, 0) && covered(0, 0, -1) && covered(0, 0, 1))
                continue;
        }
        const Vec3 cell{float(x), float(y), float(z)};
        const tile_geometry::TilePiece* first =
            solid.pieces().empty() ? nullptr : &solid.pieces().front().geometry;
        const auto legacy = first ? first->legacyShape() : std::nullopt;
        for (const auto& polygon : solid.geometry().exteriorFaces()) {
            const auto normal = polygon.plane.normal;
            const auto& block = blocks.get(polygon.blockId);
            const bool covered = first && legacy && polygon.id == first->id;
            const auto key =
                keyFor(covered ? solid.base.tile : Tile{}, block, normal.y);
            const auto shape = covered ? *legacy : TileShape{};
            if (const auto face = tile_geometry::boundaryFace(polygon.plane))
                emitBoundary(polygon.vertices, *face,
                             getNeighbour(x + int(normal.x), y + int(normal.y),
                                          z + int(normal.z)),
                             cell, shape, key);
            else
                emitPolygon(mesh, polygon.vertices, normal, true, cell, shape,
                            key, climate);
        }
    }

    // Emit each shaped cell once. Inset surfaces have no shared boundary;
    // boundary surfaces are clipped by the occupied part of the neighbour.
    chunk.forEachShape([&](uint16_t index, TileShape shape) {
        if (hasCompounds && chunk.hasCompoundAt(index)) return;
        if (localEnvironment(index)) return;
        const int x = index % W, y = (index / W) % H;
        const int z = index / (W * H);
        const auto& tile = chunk.tiles[z][y][x];
        const auto& block = blocks.get(tile.block_id);
        const Vec3 cell{float(x), float(y), float(z)};
        const auto surface = tile_geometry::surface(shape);
        for (const auto& polygon :
             std::span(surface.faces).first(surface.count)) {
            const auto normal = polygon.plane.normal;
            std::optional<tile_geometry::Polygon> occluder;
            if (const auto face = tile_geometry::boundaryFace(polygon)) {
                const int axis = uint8_t(*face) / 2;
                int adjacent[] = {x, y, z};
                const int step = uint8_t(*face) % 2 ? -1 : 1;
                adjacent[axis] += step;
                const auto nbr =
                    getNeighbour(adjacent[0], adjacent[1], adjacent[2]);
                if (!nbr.tile) continue;
                if (nbr.isCompound()) {
                    emitBoundary(
                        std::span(polygon.vertices).first(polygon.count), *face,
                        nbr, cell, shape, keyFor(tile, block, normal.y));
                    continue;
                }
                if (nbr.tile->isSolid()) {
                    if (!nbr.shape.code()) continue;
                    occluder =
                        tile_geometry::boundaryFace(nbr.shape, opposite(*face));
                    Vec3 shift{};
                    if (axis == 0) shift.x = float(step);
                    if (axis == 1) shift.y = float(step);
                    if (axis == 2) shift.z = float(step);
                    if (occluder)
                        for (auto& point : occluder->vertices)
                            point = point + shift;
                }
            }
            emitSurface(mesh, polygon, occluder ? &*occluder : nullptr, cell,
                        shape, keyFor(tile, block, normal.y), climate);
        }
    });

    // For each of the 3 axes we sweep slabs perpendicular to that axis.
    for (int d = 0; d < 3; ++d) {
        // The two tangent axis indices
        const int u = (d + 1) % 3;
        const int v = (d + 2) % 3;

        const int slabCount = dims[d];
        const int uCount = dims[u];
        const int vCount = dims[v];

        // face mask for this slab: [v][u], two sides (+d/-d)
        std::vector<FaceKey> maskPos(uCount * vCount);
        std::vector<FaceKey> maskNeg(uCount * vCount);

        // Helper: world position from (d_val, u_val, v_val) given axis d
        auto worldPos = [&](int dVal, int uVal, int vVal, int out[3]) {
            out[d] = dVal;
            out[u] = uVal;
            out[v] = vVal;
            // out is now [wx_offset, wy_offset, wz_offset] relative to origin
        };

        auto localTile = [&](int x, int y, int z) -> const Tile* {
            if ((unsigned)x >= W || (unsigned)y >= H || (unsigned)z >= D)
                return nullptr;

            return &chunk.tiles[z][y][x];
        };

        for (int s = 0; s < slabCount; ++s) {
            // Build the face masks for this slab
            for (int vi = 0; vi < vCount; ++vi) {
                for (int ui = 0; ui < uCount; ++ui) {
                    // Compute world tile coordinates of the current cell
                    int local[3];
                    worldPos(s, ui, vi, local);

                    // Retrieve the tile at this world position via neighbour()
                    const Tile* tile = localTile(local[0], local[1], local[2]);
                    if (!tile || tile->block_id == 0 ||
                        (hasCompounds && chunk.hasCompoundAt(Chunk::cell(
                                             local[0], local[1], local[2]))) ||
                        (hasShapes &&
                         localShape(local[0], local[1], local[2]).code()) ||
                        localEnvironment(
                            Chunk::cell(local[0], local[1], local[2])))
                        continue;

                    const Block& block = blocks.get(tile->block_id);
                    uint16_t texLayer =
                        assets.getMaterialAlbedoLayer(block.material);

                    // Light is sampled from the chunk's light volume in the
                    // shader, so faces merge regardless of light levels.
                    FaceKey key{&block, texLayer, NeutralTint};
                    // Ground cover shows on the top face and, when enabled,
                    // on side faces; never on the bottom.
                    const CoverInfo* cover = coverInfo(tile->cover);
                    const auto covered = [&](bool posDir) {
                        FaceKey k = key;
                        if (cover &&
                            (d == 1 ? posDir && cover->top : cover->sides))
                            k.cover = tile->cover;
                        return k;
                    };

                    const auto faceKey = [&](bool posDir) -> FaceKey {
                        int nlocal[3] = {local[0], local[1], local[2]};
                        nlocal[d] += posDir ? 1 : -1;
                        const auto nbr =
                            getNeighbour(nlocal[0], nlocal[1], nlocal[2]);
                        if (!nbr.tile) return {};
                        if (!nbr.hasSolid()) return covered(posDir);
                        const auto face = Face(d * 2 + (posDir ? 0 : 1));
                        if (nbr.isCompound()) {
                            const auto square =
                                tile_geometry::boundaryFace({}, face);
                            emitBoundary(square->vertices, face, nbr,
                                         {float(local[0]), float(local[1]),
                                          float(local[2])},
                                         {}, covered(posDir));
                            return {};
                        }
                        if (!nbr.tile->isSolid() || !nbr.shape.code())
                            return {};
                        auto occluder = tile_geometry::boundaryFace(
                            nbr.shape, opposite(face));
                        if (!occluder) return covered(posDir);
                        const auto square =
                            tile_geometry::boundaryFace({}, face);
                        for (auto& point : occluder->vertices)
                            point = point + square->plane.normal;
                        const Vec3 cell{float(local[0]), float(local[1]),
                                        float(local[2])};
                        emitSurface(mesh, *square, &*occluder, cell, {},
                                    covered(posDir), climate);
                        return {};
                    };
                    maskPos[vi * uCount + ui] = faceKey(true);
                    maskNeg[vi * uCount + ui] = faceKey(false);
                }
            }

            // ---------------------------------------------------------------
            // Greedy merge pass — run once for +d, once for -d
            // ---------------------------------------------------------------
            auto greedyPass = [&](std::vector<FaceKey>& mask, bool posDir) {
                // Face enum index: axis d, direction posDir
                // Axis 0: PosX=0, NegX=1 | Axis 1: PosY=2, NegY=3 | Axis 2:
                // PosZ=4, NegZ=5
                Face faceEnum = static_cast<Face>(d * 2 + (posDir ? 0 : 1));

                for (int vi = 0; vi < vCount; ++vi) {
                    for (int ui = 0; ui < uCount;) {
                        const FaceKey& startKey = mask[vi * uCount + ui];
                        if (!startKey.valid()) {
                            ++ui;
                            continue;
                        }

                        // Extend in the u direction
                        int w = 1;
                        while (ui + w < uCount &&
                               mask[vi * uCount + ui + w] == startKey)
                            ++w;

                        // Extend in the v direction
                        int h = 1;
                        bool canExtend = true;
                        while (vi + h < vCount && canExtend) {
                            for (int k = 0; k < w; ++k) {
                                if (!(mask[(vi + h) * uCount + ui + k] ==
                                      startKey)) {
                                    canExtend = false;
                                    break;
                                }
                            }
                            if (canExtend) ++h;
                        }

                        // ------------------------------------------------
                        // Compute world-space origin and edge vectors for
                        // the merged quad.
                        //
                        // The quad lives on the face of the slab at depth s.
                        // For +d face the surface is at s+1; for -d at s.
                        // ------------------------------------------------
                        float qOrigin[3], qDu[3], qDv[3];

                        // Start corner in world space (float)
                        {
                            int cell[3];
                            worldPos(s, ui, vi, cell);
                            // Chunk-local: the draw transform adds the origin.
                            qOrigin[0] = (float)cell[0];
                            qOrigin[1] = (float)cell[1];
                            qOrigin[2] = (float)cell[2];

                            // For the +d face, push the surface out by 1 tile
                            if (posDir) qOrigin[d] += 1.0f;
                        }

                        // Edge vectors: w tiles along u, h tiles along v
                        qDu[0] = qDu[1] = qDu[2] = 0.f;
                        qDu[u] = (float)w;
                        qDv[0] = qDv[1] = qDv[2] = 0.f;
                        qDv[v] = (float)h;

                        // For -d face, flip the u edge so winding stays CCW
                        // when viewed from outside (same convention as FACES).
                        if (!posDir) {
                            qDu[u] = -(float)w;
                            qOrigin[u] += (float)
                                w;  // shift origin to keep quad in bounds
                        }

                        emitQuad(mesh, qOrigin[0], qOrigin[1], qOrigin[2],
                                 qDu[0], qDu[1], qDu[2], qDv[0], qDv[1], qDv[2],
                                 faceEnum, startKey, climate);

                        if (!startKey.cover &&
                            startKey.block->properties.natural_growth) {
                            // On bark the proxy has no filtered air volume.
                            // Store distances to the four edges where wood
                            // steps out in front of the receiving face. The
                            // midpoint represents a whole greedy edge.
                            const auto blocked = [&](int a, int b) {
                                int p[3];
                                worldPos(s + (posDir ? 1 : -1), a, b, p);
                                const auto n = getNeighbour(p[0], p[1], p[2]);
                                return n.tile && n.tile->isSolid() &&
                                       !n.shape.code();
                            };
                            const bool left = blocked(ui - 1, vi + h / 2);
                            const bool right = blocked(ui + w, vi + h / 2);
                            const bool bottom = blocked(ui + w / 2, vi - 1);
                            const bool top = blocked(ui + w / 2, vi + h);
                            for (int corner = 0; corner < 4; ++corner) {
                                auto& vertex =
                                    mesh.vertices[mesh.vertices.size() - 4 +
                                                  corner];
                                const int a =
                                    ((corner == 1 || corner == 2) == posDir)
                                        ? w
                                        : 0;
                                const int b = corner >= 2 ? h : 0;
                                vertex.v = -1;
                                vertex.tint =
                                    uint32_t(left ? a : 255) |
                                    (uint32_t(right ? w - a : 255) << 8) |
                                    (uint32_t(bottom ? b : 255) << 16) |
                                    (uint32_t(top ? h - b : 255) << 24);
                            }
                        }

                        // Mark merged cells as consumed
                        for (int dv = 0; dv < h; ++dv)
                            for (int du = 0; du < w; ++du)
                                mask[(vi + dv) * uCount + ui + du] = {};

                        ui += w;
                    }
                }
            };

            greedyPass(maskPos, true);
            greedyPass(maskNeg, false);

            // Clear masks for next slab
            std::fill(maskPos.begin(), maskPos.end(), FaceKey{});
            std::fill(maskNeg.begin(), maskNeg.end(), FaceKey{});
        }
    }

    const auto emitWater = [&](float x, float y, float z, float ux, float uy,
                               float uz, float vx, float vy, float vz,
                               Face face, Vec2 flow, bool movingRiver = true) {
        const size_t base = mesh.water.vertices.size();
        emitQuad(mesh.water, x, y, z, ux, uy, uz, vx, vy, vz, face,
                 {nullptr, UINT16_MAX, NeutralTint}, climate);
        if (flow.x || flow.y)
            for (size_t i = base; i < mesh.water.vertices.size(); ++i) {
                auto& vertex = mesh.water.vertices[i];
                vertex.layer =
                    movingRiver ? LiquidLayer::River : LiquidLayer::Current;
                vertex.u = flow.x;
                vertex.v = flow.y;
            }
    };
    // General water polygon, clipped against partial solids. Vertices are in
    // chunk-local space, like the quads above.
    const auto emitWaterPolygon = [&](std::span<const Vec3> polygon,
                                      Vec3 normal, Vec2 flow,
                                      bool movingRiver) {
        if (polygon.size() < 3) return;
        const size_t base = mesh.water.vertices.size();
        emitPolygon(mesh.water, polygon, normal, false, {}, TileShape{},
                    {nullptr, UINT16_MAX, NeutralTint}, climate);
        const float layer =
            (flow.x || flow.y)
                ? (movingRiver ? LiquidLayer::River : LiquidLayer::Current)
                : LiquidLayer::Still;
        for (size_t i = base; i < mesh.water.vertices.size(); ++i) {
            auto& vertex = mesh.water.vertices[i];
            vertex.layer = layer;
            vertex.u = flow.x;
            vertex.v = flow.y;
        }
    };
    static constexpr std::array<Vec2i, 4> sides{
        {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
    static constexpr std::array<Face, 4> faces{Face::PosX, Face::NegX,
                                               Face::PosZ, Face::NegZ};
    const auto motionAt = [&](int x, int y, int z, LiquidType kind) -> Vec2 {
        if (!motions) return {};
        const auto it = motions->find(Chunk::cell(x, y, z));
        if (it == motions->end() || it->second.kind != kind) return {};
        const auto& motion = it->second;
        return motion.outgoing.x || motion.outgoing.y ? motion.outgoing
                                                      : motion.incoming;
    };
    struct Ramp {
        std::array<float, 4> rim;
        float center;
    };
    const auto liquidRamp = [&](int x, int y, int z, LiquidType kind,
                                float height, const std::array<float, 4>& rim,
                                float floor, Vec2 flow) {
        Ramp ramp{rim, height};
        const float length = std::hypot(flow.x, flow.y);
        if (length == 0 || height <= floor || height >= 1) return ramp;
        const Vec2 slope{-.24f * flow.x / length, -.24f * flow.y / length};
        const auto wet = [&](int dx, int dz) {
            const auto neighbor = getNeighbour(x + dx, y, z + dz);
            return (neighbor.tile && neighbor.tile->liquid == kind) ||
                   (kind == LiquidType::Water && waterDrop &&
                    waterDrop(originX + x + dx, originY + y, originZ + z + dz)
                            .height > 0);
        };
        std::array<float, 4> delta{};
        float middle = 0;
        float scale = 1;
        const auto fit = [&](float level, float change) {
            if (change > 0) scale = std::min(scale, (1 - level) / change);
            if (change < 0) scale = std::min(scale, (level - floor) / -change);
        };
        for (int i = 0; i < 4; ++i) {
            const int dx = (i & 1) ? 1 : -1, dz = (i & 2) ? 1 : -1;
            if (wet(dx, 0) || wet(0, dz)) continue;
            delta[i] = .5f * (dx * slope.x + dz * slope.y);
            fit(rim[i], delta[i]);
            middle -= delta[i] * .5f;
        }
        // The center compensates for the volume change at the outer corners.
        fit(height, middle);
        if (std::ranges::any_of(delta, [](float n) { return n != 0; }) &&
            scale > 0) {
            for (int i = 0; i < 4; ++i) ramp.rim[i] += delta[i] * scale;
            ramp.center += middle * scale;
        }
        return ramp;
    };
    const auto rampSurface = [&](int x, int y, int z, const Ramp& ramp,
                                 auto emit) {
        const auto triangle = [&](Vec3 a, Vec3 b, Vec3 c) {
            const std::array points{a, b, c};
            const auto n = cross(b - a, c - a);
            emit(points, n * (1 / std::sqrt(dot(n, n))));
        };
        constexpr std::array order{0, 2, 3, 1};
        std::array<Vec3, 4> outer;
        for (int i = 0; i < 4; ++i) {
            const int cx = i & 1, cz = i >> 1;
            outer[i] = {float(x + cx), y + ramp.rim[i], float(z + cz)};
        }
        const Vec3 center{x + .5f, y + ramp.center, z + .5f};
        for (int i = 0; i < 4; ++i) {
            const int a = order[i], b = order[(i + 1) % 4];
            triangle(outer[a], outer[b], center);
        }
    };
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const int wx = originX + x, wz = originZ + z;
            const auto at = [&](int dx, int y, int dz) -> const Tile* {
                const int xx = x + dx, zz = z + dz;
                if (xx >= 0 && xx < Chunk::SIZE_X && zz >= 0 &&
                    zz < Chunk::SIZE_Z && y >= 0 && y < Chunk::SIZE_Y)
                    return &chunk.tiles[zz][y][xx];
                return neighbour(wx + dx, originY + y, wz + dz).tile;
            };
            const auto environmentAt = [&](int y) -> EnvironmentCell {
                if (!environment) return {};
                const auto found = environment->find(Chunk::cell(x, y, z));
                return found == environment->end() ? EnvironmentCell{}
                                                   : found->second;
            };
            std::pair<int, WaterSurface> generated{-1, {}};
            std::array<std::pair<int, WaterSurface>, 4> adjacent;
            if (waterColumn) generated = waterColumn(wx, wz);
            bool sampled = false;
            for (int y = 0; y < Chunk::SIZE_Y; ++y) {
                const auto& tile = chunk.tiles[z][y][x];
                const bool storedWater = tile.liquid == LiquidType::Water;
                DropSample span;
                if (waterDrop && tile.liquid != LiquidType::Lava &&
                    (!tile.block_id || localShape(x, y, z).code() ||
                     chunk.hasCompoundAt(Chunk::cell(x, y, z))))
                    span = waterDrop(wx, originY + y, wz);
                const bool inDrop = span.height > 0;
                const bool fluid = storedWater || inDrop;
                const bool sourcePartial = fluid && tile.block_id != 0;
                const bool iceCovered = bool(environmentAt(y));
                const auto [ground, water] = generated;
                const bool river = !inDrop && water.reach &&
                                   tile.waterOrigin != WaterOrigin::Local;
                const int wy = originY + y;
                // A generated sheet can run down the lip's exposed rock
                // underneath the upstream water cells.
                const bool cliff = !fluid && water.reach && wy <= ground &&
                                   wy < water.surfaceY && tile.block_id;
                if (!fluid && !cliff) continue;
                if (tile.waterOrigin != WaterOrigin::Reservoir || cliff ||
                    inDrop)
                    mesh.lakeSurface.mixed = true;
                else
                    mesh.lakeSurface.include(water, wx, wz);
                if (waterColumn && !sampled) {
                    for (size_t i = 0; i < sides.size(); ++i)
                        adjacent[i] =
                            waterColumn(wx + sides[i].x, wz + sides[i].y);
                    sampled = true;
                }
                const float fill =
                    storedWater ? WaterSurface::cellHeight(tile) : 0.f;
                const float height = fluid ? std::max(fill, span.height) : 1.f;
                const Tile* above = at(0, y + 1, 0);
                if (!above && generatedWaterHalo)
                    above = generatedWaterHalo(wx, originY + y + 1, wz);
                const bool dropAbove =
                    inDrop && waterDrop(wx, originY + y + 1, wz).height > 0;
                // Adjacent free surfaces share corner heights. A thin local
                // film would otherwise draw a grid of vertical faces between
                // cells differing by just one unit.
                const bool localTop =
                    sampled && !inDrop && !tile.block_id && !iceCovered &&
                    tile.waterOrigin == WaterOrigin::Local && above &&
                    above->isAir() && water.topTile() == wy && !water.body &&
                    !water.reach && water.edited;
                const auto joinsLocal = [&](const WaterSurface& s) {
                    return localTop && s.edited && !s.body && !s.reach &&
                           s.topTile() == wy;
                };
                std::array<float, 4> cornerHeight;
                cornerHeight.fill(height);
                std::array<Vec2, 4> currents;
                const bool riverTop = river && water.topTile() == wy && fluid &&
                                      !tile.block_id && !iceCovered;
                if (riverTop) {
                    const auto riverCorners = water.riverCorners(
                        wx, wz,
                        [&](int px, int pz) {
                            return waterColumn(px, pz).second;
                        },
                        &currents);
                    for (int i = 0; i < 4; ++i)
                        cornerHeight[i] = riverCorners[i] - wy;
                }
                if (localTop) {
                    for (int corner = 0; corner < 4; ++corner) {
                        const int dx = (corner & 1) ? 1 : -1;
                        const int dz = (corner & 2) ? 1 : -1;
                        float sum = height;
                        int count = 1;
                        for (const auto& s :
                             {adjacent[dx > 0 ? 0 : 1].second,
                              adjacent[dz > 0 ? 2 : 3].second,
                              waterColumn(wx + dx, wz + dz).second}) {
                            if (joinsLocal(s)) {
                                sum += s.topFill / 255.f;
                                ++count;
                            }
                        }
                        cornerHeight[corner] = sum / count;
                    }
                }
                const auto motion = motionAt(x, y, z, LiquidType::Water);
                const bool lateral = motion.x || motion.y;
                float floor = 0.f;
                if (lateral && tile.block_id) {
                    const auto solid = chunk.solidCellAt(Chunk::cell(x, y, z));
                    floor = solid.geometry()
                                .supportHeight({0, 0}, {1, 1})
                                .value_or(1.f);
                }
                const bool movingTop = fluid && lateral && !river && !inDrop &&
                                       !iceCovered && height > floor &&
                                       height < 1;
                const auto ramp =
                    movingTop ? liquidRamp(x, y, z, LiquidType::Water, height,
                                           cornerHeight, floor, motion)
                              : Ramp{cornerHeight, height};
                const bool sloped = movingTop && ramp.rim != cornerHeight;
                if (sloped) cornerHeight = ramp.rim;
                const auto topAt = [&](const BlockVertex& v) {
                    return y + cornerHeight[int(v.x > x + .5f) +
                                            2 * int(v.z > z + .5f)];
                };
                if (fluid && !dropAbove && above &&
                    above->liquid == LiquidType::None && !above->block_id &&
                    !iceCovered) {
                    const float top = y + height;
                    const auto firstVertex = mesh.water.vertices.size();
                    Vec2 flow = tile.waterOrigin == WaterOrigin::Local
                                    ? Vec2{}
                                    : water.flow;
                    // Carry the last lateral transfer over a ledge even
                    // when the inlet fills a whole cell and has no ramp.
                    if (sloped || (inDrop && lateral && !water.reach)) {
                        const float speed = std::hypot(motion.x, motion.y);
                        flow = {motion.x / speed, motion.y / speed};
                    }
                    if (sloped) {
                        rampSurface(
                            x, y, z, ramp, [&](auto points, Vec3 normal) {
                                emitWaterPolygon(points, normal, flow, false);
                            });
                    } else if (riverTop &&
                               !std::ranges::all_of(cornerHeight, [&](float h) {
                                   return h == cornerHeight.front();
                               })) {
                        const auto point = [&](int i) {
                            return Vec3{float(x + (i & 1)), y + cornerHeight[i],
                                        float(z + (i >> 1))};
                        };
                        for (const auto triangle :
                             {std::array{0, 2, 3}, std::array{0, 3, 1}}) {
                            const std::array points{point(triangle[0]),
                                                    point(triangle[1]),
                                                    point(triangle[2])};
                            const auto n = cross(points[1] - points[0],
                                                 points[2] - points[0]);
                            emitWaterPolygon(points,
                                             n * (1 / std::sqrt(dot(n, n))),
                                             flow, riverTop);
                        }
                    } else if (!tile.block_id) {
                        emitWater(x, top, z, 0, 0, 1, 1, 0, 0, Face::PosY, flow,
                                  river);
                    } else {
                        auto solid = chunk.solidCellAt(Chunk::cell(x, y, z));
                        const auto filled =
                            solid.geometry().freeSpaceBetween(0, height, 1, 1);
                        for (auto face : filled.exteriorFaces()) {
                            if (face.plane.normal.y < .999f ||
                                std::abs(face.plane.offset - height) > 1e-5f)
                                continue;
                            for (auto& vertex : face.vertices)
                                vertex =
                                    vertex + Vec3{float(x), float(y), float(z)};
                            emitWaterPolygon(face.vertices, {0, 1, 0}, flow,
                                             river);
                        }
                    }
                    if (storedWater &&
                        mesh.water.vertices.size() > firstVertex) {
                        if (mesh.waterTops.empty())
                            mesh.waterTops.resize(Chunk::SIZE_X * Chunk::SIZE_Z,
                                                  -1);
                        mesh.waterTops[z * Chunk::SIZE_X + x] = y + fill;
                    }
                    float depth = height;
                    for (int h = y - 1; depth < 6 && h >= -1; --h) {
                        const auto* lower = at(0, h, 0);
                        if (!lower || lower->liquid != LiquidType::Water) break;
                        depth += 1;
                    }
                    // At the bottom of a slab the scan sees only one
                    // neighbour. Generated seas also exist without a live
                    // reservoir ledger. Use the same bed as the LOD mesh.
                    if (tile.waterOrigin != WaterOrigin::Local && water.wet() &&
                        water.topTile() == wy && ground >= 0)
                        depth = wy + height - ground - 1;
                    std::array<bool, 4> impact{};
                    for (size_t i = 0; i < sides.size(); ++i) {
                        const auto [dx, dz] = sides[i];
                        const auto& upstream = adjacent[i].second;
                        impact[i] =
                            sampled &&
                            !(water.gradedRiver && upstream.gradedRiver &&
                              water.reach == upstream.reach) &&
                            upstream.height() >= wy + height + 1 &&
                            upstream.flow.x * dx + upstream.flow.y * dz < 0;
                        if (waterDrop && !inDrop) {
                            const auto nearby =
                                waterDrop(wx + dx, wy + 1, wz + dz);
                            impact[i] |= nearby.lip >= wy + height + 1 &&
                                         nearby.bottom <= wy + 1;
                        }
                    }
                    for (auto& vertex :
                         std::span(mesh.water.vertices).subspan(firstVertex)) {
                        if ((localTop || riverTop) && !sloped)
                            vertex.y = topAt(vertex);
                        if (riverTop) {
                            const auto current =
                                currents[int(vertex.x > x + .5f) +
                                         2 * int(vertex.z > z + .5f)];
                            vertex.u = current.x;
                            vertex.v = current.y;
                            vertex.layer = LiquidLayer::River;
                        }
                        vertex.tint = water.surfaceTint(depth);
                        // Red fades the churn across the landing tile.
                        for (size_t i = 0; i < sides.size(); ++i) {
                            if (!impact[i]) continue;
                            const auto [dx, dz] = sides[i];
                            if ((dx && (vertex.x > x) == (dx > 0)) ||
                                (dz && (vertex.z > z) == (dz > 0)))
                                vertex.tint &= 0xffffff00u;
                        }
                    }
                }

                // A full liquid footprint can overhang the inclined face
                // below it. Close only the opening above the slope.
                if (fluid && !sourcePartial) {
                    const auto support = getNeighbour(x, y - 1, z);
                    if (support.hasSolid() && support.tile &&
                        support.tile->liquid != LiquidType::Water &&
                        (support.shape.code() || support.isCompound())) {
                        if (auto solid = support.solidCell()) {
                            for (auto opening :
                                 solid->geometry().boundaryOpenings(
                                     Face::PosY)) {
                                std::reverse(opening.begin(), opening.end());
                                for (auto& v : opening)
                                    v = v +
                                        Vec3{float(x), float(y - 1), float(z)};
                                emitWaterPolygon(opening, {0, -1, 0}, {},
                                                 false);
                            }
                        }
                    }
                }
                if (!sampled && !inDrop) continue;
                for (size_t i = 0; i < sides.size(); ++i) {
                    const auto [dx, dz] = sides[i];
                    const auto [bank, lower] = adjacent[i];
                    const Tile* other = at(dx, y, dz);
                    const auto nbr = getNeighbour(x + dx, y, z + dz);
                    const bool neighborPartial =
                        other && other->block_id && nbr.tile &&
                        (nbr.isCompound() || nbr.shape.code());
                    const float otherDrop =
                        waterDrop ? waterDrop(wx + dx, wy, wz + dz).height
                                  : 0.f;
                    if (!sourcePartial && !neighborPartial && !inDrop &&
                        !otherDrop && wy == water.topTile() &&
                        (water.joinsPool(lower) || lower.joinsPool(water)))
                        continue;
                    if (!sourcePartial && !neighborPartial && river &&
                        water.gradedRiver && lower.gradedRiver &&
                        lower.reach == water.reach &&
                        std::abs(lower.height() - water.height()) <= 1.01f) {
                        if (other && other->liquid == LiquidType::Water &&
                            other->waterOrigin != WaterOrigin::Local)
                            continue;
                        if (lower.topTile() == wy - 1 &&
                            (!other || other->isAir())) {
                            const auto* below = at(dx, y - 1, dz);
                            if (!below ||
                                (below->liquid == LiquidType::Water &&
                                 below->waterOrigin != WaterOrigin::Local))
                                continue;
                        }
                    }
                    if (otherDrop == 0 && other &&
                        other->waterOrigin == WaterOrigin::Local &&
                        joinsLocal(lower))
                        continue;
                    const bool neighborFullSolid = other && other->block_id &&
                                                   nbr.tile && !neighborPartial;
                    if (neighborFullSolid) continue;
                    // A partial landing can expose water within its ground
                    // tile and above its fractional fill.
                    const bool aboveBank =
                        wy > bank || (neighborPartial && wy == bank);
                    const bool aboveReceiver =
                        wy >= lower.surfaceY ||
                        (wy == lower.topTile() && other &&
                         other->liquid == LiquidType::Water &&
                         WaterSurface::cellHeight(*other) < 1.f);
                    const bool drop = water.wet() && wy < water.surfaceY &&
                                      aboveBank && aboveReceiver;
                    // Any air beside a water cell exposes a face: a lower
                    // lake, a drained neighbor or a dug pocket. Liquid
                    // neighbors only need the part above their own fill.
                    if (cliff && (!drop || !water.fallsToward(lower, dx, dz)))
                        continue;
                    if (!drop && !(fluid && other)) continue;
                    const float bottom =
                        std::max(other && other->isLiquid()
                                     ? WaterSurface::cellHeight(*other)
                                     : 0.f,
                                 otherDrop);
                    if (bottom >= height) continue;
                    float sheetBottom = bottom;
                    float poolLevel = -1.f;
                    if (storedWater && !inDrop && otherDrop == 0 &&
                        tile.waterOrigin == WaterOrigin::Local &&
                        tile.liquidLevel >= 20 && other && other->isAir() &&
                        above && above->isAir()) {
                        // Trace the exposed face beneath a dug spillway until
                        // the neighboring column meets a ledge or tailwater.
                        const auto* support = at(0, y - 1, 0);
                        if (support && support->isSolid()) {
                            for (int h = y - 1; originY + h >= 0; --h) {
                                const auto* falling = at(dx, h, dz);
                                if (!falling || falling->isSolid()) break;
                                sheetBottom = float(h - y);
                                if (falling->isLiquid()) {
                                    sheetBottom +=
                                        WaterSurface::cellHeight(*falling);
                                    if (falling->liquid == LiquidType::Water)
                                        poolLevel = wy + sheetBottom;
                                    break;
                                }
                            }
                        }
                    }
                    const float length = height - sheetBottom;
                    const Vec2 flow = !inDrop && water.reach
                                          ? water.flow
                                          : Vec2(float(dx), float(dz));
                    // Both flowing layers animate the face. Only a river
                    // column shares the river surface's vertex displacement.
                    const bool wave = water.reach && !iceCovered;
                    // Match the outward winding of FACES.
                    // Move the sheet just in front of the solid face.
                    const float offset = cliff && drop ? 2 * SeamOverlap : 0.f;
                    const bool joinsLip =
                        cliff && above && above->liquid == LiquidType::Water;
                    // Interpolate distance from the lip and from tailwater
                    // across every slab of the sheet. Tangents are unused by
                    // liquids. Keep clipped and unclipped sides in one frame.
                    const size_t firstSide = mesh.water.vertices.size();
                    const auto shadeSheet = [&] {
                        const float lip = water.reach ? water.height()
                                          : inDrop    ? span.lip
                                                      : wy + height;
                        float tail = inDrop ? span.bottom : poolLevel;
                        if (lower.wet()) tail = std::max(tail, lower.height());
                        if (other && other->liquid == LiquidType::Water)
                            tail = std::max(tail, wy + bottom);
                        for (auto& v : std::span(mesh.water.vertices)
                                           .subspan(firstSide)) {
                            const float level = originY + v.y;
                            v.tx = lip - level;
                            v.ty = tail >= 0 ? level - tail : 1000.f;
                            v.tz = 0;
                            const float depth =
                                water.reach ? lip - ground - 1 : height;
                            v.tint = WaterSurface::depthTint(depth);
                        }
                    };
                    // At a certified fall the cliff is behind the sheet.
                    // Only a solid sharing the source water clips its face.
                    if (!sourcePartial && !neighborPartial && !joinsLip) {
                        emitWater(x + (dx > 0 || dz > 0) + dx * offset,
                                  y + sheetBottom,
                                  z + (dz > 0 || dx < 0) + dz * offset, 0,
                                  length, 0, -dz, 0, dx, faces[i], flow,
                                  (river || inDrop) && wave);
                        if (localTop || riverTop || movingTop) {
                            auto side = std::span(mesh.water.vertices).last(4);
                            if (riverTop)
                                for (auto& v : side) {
                                    auto current =
                                        currents[int(v.x > x + .5f) +
                                                 2 * int(v.z > z + .5f)];
                                    v.u = current.x;
                                    v.v = current.y;
                                }
                            side[1].y = std::max(side[0].y, topAt(side[1]));
                            side[2].y = std::max(side[3].y, topAt(side[2]));
                        }
                        shadeSheet();
                        continue;
                    }
                    // Clip the exposed sheet against both cells' actual open
                    // area. A partial wall keeps water behind its solid part
                    // while a side gap still shows the sheet.
                    const auto& fd = FACES[uint8_t(faces[i])];
                    const int cornerA =
                        faces[i] == Face::PosX || faces[i] == Face::NegX ? 0
                                                                         : 1;
                    const int cornerB =
                        faces[i] == Face::PosX || faces[i] == Face::NegX ? 3
                                                                         : 0;
                    const auto cellCorner = [&](int corner, float yy) {
                        return Vec3{float(x) + fd.corners[corner][0], yy,
                                    float(z) + fd.corners[corner][2]};
                    };
                    const float low = y + sheetBottom;
                    const float high = y + height;
                    const auto rim = [&](int corner) {
                        if (!riverTop && !movingTop) return high;
                        const auto p = cellCorner(corner, high);
                        const int index = int(p.x > x) + 2 * int(p.z > z);
                        return std::max(low, y + cornerHeight[index]);
                    };
                    std::vector<std::vector<Vec3>> fragments{
                        {cellCorner(cornerA, low),
                         cellCorner(cornerA, rim(cornerA)),
                         cellCorner(cornerB, rim(cornerB)),
                         cellCorner(cornerB, low)}};
                    const auto clipAgainst =
                        [&](const tile_geometry::CellGeometry& geometry,
                            Face side, int ox, int oy, int oz) {
                            // The two openings wind around opposite normals.
                            const auto& openingFace = FACES[uint8_t(side)];
                            const Vec3 openingNormal{
                                openingFace.nx, openingFace.ny, openingFace.nz};
                            const auto openings =
                                geometry.boundaryOpenings(side);
                            std::vector<std::vector<Vec3>> next;
                            for (auto& fragment : fragments) {
                                for (const auto& opening : openings) {
                                    std::vector<Vec3> shifted = opening;
                                    for (auto& point : shifted) {
                                        point.x += ox;
                                        point.y += oy;
                                        point.z += oz;
                                    }
                                    auto clipped = tile_geometry::clipToFace(
                                        fragment, shifted, openingNormal);
                                    if (clipped.size() >= 3)
                                        next.push_back(std::move(clipped));
                                }
                            }
                            fragments = std::move(next);
                        };
                    if (sourcePartial) {
                        const auto solid =
                            chunk.solidCellAt(Chunk::cell(x, y, z));
                        if (solid.usesGeometry())
                            clipAgainst(solid.geometry(), faces[i], x, y, z);
                    }
                    if (neighborPartial)
                        clipAgainst(
                            nbr.isCompound()
                                ? geometryOf(nbr.tile,
                                             [&] { return *nbr.solidCell(); })
                                : nbr.solidCell()->geometry(),
                            opposite(faces[i]), x + dx, y, z + dz);
                    const Vec3 normal{fd.nx, fd.ny, fd.nz};
                    for (auto& fragment : fragments) {
                        if (offset)
                            for (auto& point : fragment) {
                                // Leave the upper edge on the lip's water face.
                                const float separation =
                                    joinsLip
                                        ? offset * std::clamp(y + 1.f - point.y,
                                                              0.f, 1.f)
                                        : offset;
                                point = point + normal * separation;
                            }
                        emitWaterPolygon(fragment, normal, flow,
                                         (river || inDrop) && wave);
                    }
                    shadeSheet();
                }
            }
        }

    // A ledge owns a single sheet down to the landing. Thin parcels in
    // flight must not expand that sheet to a full block every other tick.
    const auto thinParcel = [](const Neighbour& cell) {
        return cell.tile && !cell.hasSolid() &&
               cell.tile->liquid == LiquidType::Lava &&
               WaterSurface::cellHeight(*cell.tile) <= LavaSurface::Film;
    };
    const auto lavaDistance = [&](int x, int y, int z, bool throughFilm) {
        int distance = 0;
        for (int d = 1; d <= Chunk::SIZE_Y; ++d) {
            const auto cell = getNeighbour(x, y - d, z);
            if (!cell.tile) break;
            if (cell.tile->liquid == LiquidType::Lava) {
                distance = d;
                if (throughFilm && thinParcel(cell)) continue;
                break;
            }
            if (cell.hasSolid() || !cell.tile->isAir()) break;
        }
        return distance;
    };
    const auto ledgeAbove = [&](int x, int y, int z, int first, int last) {
        for (int h = first; h <= last; ++h) {
            const auto path = getNeighbour(x, y + h, z);
            if (!path.tile || path.hasSolid() ||
                (!path.tile->isAir() && !thinParcel(path)))
                break;
            for (const auto [dx, dz] : sides) {
                const auto edge = getNeighbour(x + dx, y + h, z + dz);
                if (edge.tile && !edge.hasSolid() &&
                    edge.tile->liquid == LiquidType::Lava &&
                    getNeighbour(x + dx, y + h - 1, z + dz).hasSolid())
                    return true;
            }
        }
        return false;
    };
    const auto ledgeParcel = [&](int x, int y, int z, const Neighbour& lip) {
        if (!thinParcel(lip)) return false;
        const int distance = lavaDistance(x, y, z, true);
        if (!distance) return false;
        const int first =
            distance == 1 && WaterSurface::cellHeight(
                                 *getNeighbour(x, y - 1, z).tile) >= 1.f
                ? 1
                : 0;
        return ledgeAbove(x, y, z, first, Chunk::SIZE_Y - distance);
    };
    const auto moltenPolygon = [&](std::span<const Vec3> polygon, Vec3 normal,
                                   Vec2 flow, bool falling) {
        // Lake-only height correction moves the whole liquid mesh.
        mesh.lakeSurface.mixed = true;
        const size_t first = mesh.water.vertices.size();
        emitWaterPolygon(polygon, normal, flow, false);
        for (auto& vertex : std::span(mesh.water.vertices).subspan(first)) {
            vertex.layer = falling || flow.x || flow.y ? LiquidLayer::LavaFlow
                                                       : LiquidLayer::Lava;
            vertex.tint = NeutralTint;
        }
    };
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                const auto& tile = chunk.tiles[z][y][x];
                if (tile.liquid != LiquidType::Lava) continue;
                const float height = WaterSurface::cellHeight(tile);
                const Vec3 origin{float(x), float(y), float(z)};
                const auto source = getNeighbour(x, y, z);
                const auto sourceSolid = source.solidCell();
                const float floor = source.hasSolid() && sourceSolid
                                        ? sourceSolid->geometry()
                                              .supportHeight({0, 0}, {1, 1})
                                              .value_or(1)
                                        : 0;
                const auto motion = motionAt(x, y, z, LiquidType::Lava);
                const float speed = std::hypot(motion.x, motion.y);
                const Vec2 flow = speed > 0
                                      ? Vec2{motion.x / speed, motion.y / speed}
                                      : Vec2{};
                const auto event = motions ? motions->find(Chunk::cell(x, y, z))
                                           : LiquidMotions::const_iterator{};
                const bool falling = motions && event != motions->end() &&
                                     event->second.kind == LiquidType::Lava &&
                                     event->second.falling;
                const auto above = getNeighbour(x, y + 1, z);
                const auto below = getNeighbour(x, y - 1, z);
                if (ledgeParcel(x, y, z, source)) continue;
                const bool fed = above.tile && !above.hasSolid() &&
                                 above.tile->liquid == LiquidType::Lava &&
                                 !ledgeParcel(x, y + 1, z, above);
                const int descent =
                    source.hasSolid() ? 0 : lavaDistance(x, y, z, false);
                const bool pours =
                    descent > 1 || (descent == 1 && WaterSurface::cellHeight(
                                                        *below.tile) < 1.f);
                // Keep the shape and animation of a connected stream
                // independent of the short-lived transfer directions.
                std::array<float, 4> drops{};
                bool connected = fed || pours;
                Vec2 downhill{};
                for (size_t i = 0; i < sides.size(); ++i) {
                    const auto [dx, dz] = sides[i];
                    const int tx = x + dx, tz = z + dz;
                    const auto next = getNeighbour(tx, y, tz);
                    const bool molten =
                        next.tile && next.tile->liquid == LiquidType::Lava;
                    connected |= molten;
                    if (!next.tile || next.hasSolid() || !below.hasSolid() ||
                        source.hasSolid() || (!next.tile->isAir() && !molten) ||
                        (molten && WaterSurface::cellHeight(*next.tile) >
                                       LavaSurface::Film))
                        continue;
                    const int distance = lavaDistance(tx, y, tz, true);
                    if (!distance) continue;
                    const auto landing = getNeighbour(tx, y - distance, tz);
                    drops[i] =
                        distance -
                        std::max(LavaSurface::Film,
                                 WaterSurface::cellHeight(*landing.tile));
                    if (drops[i] > 0) {
                        connected = true;
                        downhill.x += dx;
                        downhill.y += dz;
                    }
                }
                // Meet the same film thickness at the foot of the fall.
                // Look up the open channel, not through the cliff beside it.
                if (!connected && height <= LavaSurface::Film)
                    connected = ledgeAbove(x, y, z, 1, Chunk::SIZE_Y);
                const float slope = std::hypot(downhill.x, downhill.y);
                const Vec2 current =
                    slope > 0 ? Vec2{downhill.x / slope, downhill.y / slope}
                              : flow;
                const bool trickle =
                    connected && height - floor <= LavaSurface::Film;
                const float surfaceHeight =
                    trickle ? std::min(1.f, floor + LavaSurface::Film) : height;
                const bool stream =
                    falling || pours || (fed && height < 1.f) || trickle ||
                    std::ranges::any_of(drops, [](float d) { return d > 0; });
                const auto emitLava = [&](std::span<const Vec3> points,
                                          Vec3 normal) {
                    moltenPolygon(points, normal, current, stream);
                };
                const bool moving = !stream && height > floor && height < 1 &&
                                    (motion.x || motion.y);
                std::array<float, 4> original;
                original.fill(surfaceHeight);
                const auto ramp =
                    moving ? liquidRamp(x, y, z, LiquidType::Lava, height,
                                        original, floor, motion)
                           : Ramp{original, surfaceHeight};
                const bool covered = fed || (height >= 1 && above.hasSolid());
                if (!covered && moving && ramp.rim != original) {
                    rampSurface(x, y, z, ramp, emitLava);
                } else if (!covered) {
                    const float top = y + surfaceHeight;
                    const std::array<Vec3, 4> surface{
                        {{float(x), top, float(z)},
                         {float(x), top, float(z + 1)},
                         {float(x + 1), top, float(z + 1)},
                         {float(x + 1), top, float(z)}}};
                    emitLava(surface, {0, 1, 0});
                }
                for (size_t i = 0; i < sides.size(); ++i) {
                    const auto [dx, dz] = sides[i];
                    const auto neighbor = getNeighbour(x + dx, y, z + dz);
                    if (drops[i] > 0) {
                        LavaSurface::spill(dx, dz, -drops[i],
                                           fed ? 1.f : surfaceHeight,
                                           [&](auto points, Vec3 n) {
                                               for (auto& p : points)
                                                   p = p + origin;
                                               emitLava(points, n);
                                           });
                        continue;
                    }
                    // Bridge the air between successive vertical
                    // deliveries, including a fall through a shaft.
                    if (descent > 1) {
                        const float base =
                            WaterSurface::cellHeight(
                                *getNeighbour(x, y - descent, z).tile) -
                            descent;
                        const Vec3 start =
                            origin + Vec3{float(dx > 0 || dz > 0), 0,
                                          float(dz > 0 || dx < 0)};
                        const auto end = start + Vec3{float(-dz), 0, float(dx)};
                        const Vec3 drop{0, base, 0};
                        emitLava(
                            std::array{start + drop, start, end, end + drop},
                            {float(dx), 0, float(dz)});
                    }
                    float low = floor;
                    if (neighbor.tile &&
                        neighbor.tile->liquid == LiquidType::Lava)
                        low =
                            std::max(std::max(low, LavaSurface::Film),
                                     WaterSurface::cellHeight(*neighbor.tile));
                    const auto& fd = FACES[uint8_t(faces[i])];
                    const int a = dx ? 0 : 1;
                    const int b = dx ? 3 : 0;
                    const auto corner = [&](int j, float h) {
                        return origin + Vec3{float(fd.corners[j][0]), h,
                                             float(fd.corners[j][2])};
                    };
                    const auto rim = [&](int j) {
                        // A vertical delivery bridges the open interval
                        // down to the real fractional pool, without raising
                        // the top or changing the amount stored there.
                        if (fed) return 1.f;
                        return ramp.rim[int(fd.corners[j][0]) +
                                        2 * int(fd.corners[j][2])];
                    };
                    if (low >= std::max(rim(a), rim(b))) continue;
                    const std::array<Vec3, 4> side{
                        {corner(a, low), corner(a, std::max(low, rim(a))),
                         corner(b, std::max(low, rim(b))), corner(b, low)}};
                    const Vec3 normal{fd.nx, fd.ny, fd.nz};
                    if (!neighbor.hasSolid()) {
                        emitLava(side, normal);
                        continue;
                    }
                    const auto solid = neighbor.solidCell();
                    if (!solid ||
                        (!neighbor.isCompound() && !neighbor.shape.code()))
                        continue;
                    for (auto opening : solid->geometry().boundaryOpenings(
                             opposite(faces[i]))) {
                        for (auto& point : opening)
                            point =
                                point + origin + Vec3{float(dx), 0, float(dz)};
                        const auto clipped =
                            tile_geometry::clipToFace(side, opening, normal);
                        if (clipped.size() >= 3) emitLava(clipped, normal);
                    }
                }
            }

    return mesh;
}
