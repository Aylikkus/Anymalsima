#include "world/lod/cave_mesh.hpp"

#include "world/flora/cave_flora.hpp"
#include "world/flora/flora_generator.hpp"
#include "world/generation/caves/floor_shapes.hpp"
#include "world/generation/ground_cover_generator.hpp"
#include "world/lighting/block_light_propagator.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/voxels/tile_piece.hpp"

namespace caves {
std::vector<TilePos> visibleCells(const Fields& fields, int cx, int cz,
                                  SurfaceSampler& surface) {
    const auto field = fields.chunk(cx, cz);
    if (field->empty()) return {};
    // Each bit represents a 4x4x4 cell containing at least one air tile.
    // Negative Y encodes an exposed mouth. Conservatively retaining mixed
    // cells keeps a one-tile passage open at this stage.
    constexpr int count = WORLD_HEIGHT_Y / 4;
    std::array<std::bitset<count>, 16> air{}, mouth{};
    for (int z = 0; z < 16; z++)
        for (int x = 0; x < 16; x++) {
            const int i = z / 4 * 4 + x / 4;
            const int wx = cx * 16 + x, wz = cz * 16 + z;
            for (auto a : field->column(wx, wz)) {
                for (int y = a.minY / 4; y <= a.maxY / 4; y++) air[i].set(y);
                if (a.maxY >= SEA_LEVEL_Y && a.maxY == surface.height(wx, wz))
                    mouth[i].set(a.maxY / 4);
            }
        }
    std::vector<TilePos> cells;
    for (int i = 0; i < 16; i++)
        for (int y = field->minY() / 4; y <= field->maxY() / 4; y++)
            if (air[i][y])
                cells.push_back({cx * 16 + i % 4 * 4,
                                 mouth[i][y] ? -y * 4 : y * 4,
                                 cz * 16 + i / 4 * 4});
    return cells;
}

std::unordered_set<ChunkCoord> visibleWalls(
    const SurfaceTopology& topology, Vec3d eye, int radius,
    const std::unordered_map<ChunkCoord, std::vector<TilePos>>& columns,
    const EditMap* edits) {
    // Work in the signed chart. Flood every connected four-tile occupancy
    // cell within the limb so walls around a bend, switchback or diagonal
    // chamber are selected too. A strictly outward-only flood left holes
    // wherever a cave doubled back on the viewer.
    std::unordered_set<TilePos> vacant;
    std::deque<TilePos> queue;
    const TilePos focus{int(std::floor(eye.x / 4)), int(std::floor(eye.y / 4)),
                        int(std::floor(eye.z / 4))};
    const auto add = [&](int x, int y, int z, bool seed) {
        const auto p =
            topology.nearestTileImage({x, y, z}, int(eye.x), int(eye.z))
                .unwrapped;
        TilePos q{int(std::floor(p.x / 4.)), y / 4, int(std::floor(p.z / 4.))};
        int d = std::max({std::abs(q.x - focus.x), std::abs(q.z - focus.z),
                          std::abs(q.y - focus.y)});
        if (d > radius * 4 + 4) return;
        if (vacant.insert(q).second && (seed || d <= 2)) queue.push_back(q);
    };
    for (const auto& [_, cells] : columns)
        for (auto p : cells) add(p.x, std::abs(p.y), p.z, p.y < 0);
    if (edits)
        for (const auto& [key, edit] : *edits)
            for (const auto& [y, cells] : edit->removed)
                for (auto i : cells)
                    add(int(key >> 32) * 16 + i % 16, y * 16 + i / 16 % 16,
                        int(uint32_t(key)) * 16 + i / 256, true);
    std::unordered_set<ChunkCoord> result;
    while (!queue.empty()) {
        const auto p = queue.front();
        queue.pop_front();
        const auto slab = [&](TilePos q) {
            if (q.y < 0 || q.y >= WORLD_HEIGHT_Y / 4) return;
            result.insert(topology
                              .canonicalChunk(int(std::floor(q.x / 4.)),
                                              q.y / 4,
                                              int(std::floor(q.z / 4.)))
                              .canonical);
        };
        slab(p);
        for (const auto& d : voxel_light::Steps) {
            TilePos q{p.x + d[0], p.y + d[1], p.z + d[2]};
            slab(q);
            if (vacant.erase(q)) queue.push_back(q);
        }
    }
    return result;
}
void appendWalls(ChunkMesh& mesh, ChunkCoord coord, const World& world,
                 SurfaceSampler& ground, const EditMap* edits, int spacing,
                 std::span<const LightSource> lights,
                 std::span<const Flora> plants) {
    if (!world.caverns) return;
    const int bx = coord.x * 16, by = coord.y * 16, bz = coord.z * 16;
    const auto topology = world.topology();
    enum Cell : uint8_t { Outside, Rock, Void, Added };
    Cell cells[18][18][18]{};
    std::unordered_map<const Bytes*, std::unique_ptr<Chunk>> decoded;
    // Cache the same light channels as a detailed volume in the proxy's
    // vertex colours. A probe belongs to the air cell across the face, even
    // when it lies outside this slab.
    using Flood = BlockLightPropagator;
    std::unordered_map<TilePos, Flood::Result> lit;
    struct Column {
        int top;
        CaveColumnAir air;
        const ColumnEdit* edit;
        int x, z;
    };
    std::unordered_map<TilePos, Column> columns;
    auto columnAt = [&](int x, int z) -> const Column& {
        const TilePos key{x, 0, z};
        auto [it, inserted] = columns.try_emplace(key);
        auto& col = it->second;
        if (inserted) {
            auto p = topology.canonicalTile(bx + x, bz + z).canonical;
            col.x = p.x;
            col.z = p.z;
            const auto id = editKey(p.x / 16, p.z / 16);
            col.edit =
                edits && edits->contains(id) ? edits->at(id).get() : nullptr;
            col.air = world.caverns->column(p.x, p.z);
            col.top = ground.height(p.x, p.z);
            if (!col.edit && col.air.containsAir(col.top))
                col.top = col.air.intervals[col.air.count - 1].minY - 1;
        }
        return col;
    };
    auto cellAt = [&](int x, int y, int z) -> Cell {
        int wy = y + by;
        if (wy < 0) return Rock;
        if (wy >= WORLD_HEIGHT_Y) return Outside;
        const auto& c = columnAt(x, z);
        if (c.edit) {
            if (auto blob = c.edit->slab(wy / 16)) {
                auto& slab = decoded[blob->get()];
                if (!slab) {
                    slab = std::make_unique<Chunk>();
                    chunk_codec::decode(**blob, *slab);
                }
                if (slab->tiles[c.z % 16][wy % 16][c.x % 16].isSolid())
                    return Added;
            }
            if (wy <= c.top && c.edit->suppresses(c.x % 16, wy, c.z % 16))
                return Void;
        }
        // Check carved cavern air before the surface cut. An open mouth
        // lowers c.top to its floor, but the air column above it is still a
        // cavity whose side walls need inward faces and sky exposure.
        if (c.air.containsAir(wy)) return Void;
        if (wy > c.top) return Outside;
        return Rock;
    };
    for (int z = -1; z <= 16; z++)
        for (int x = -1; x <= 16; x++)
            for (int y = -1; y <= 16; y++)
                cells[x + 1][y + 1][z + 1] = cellAt(x, y, z);

    // Search outward from receiving cells only. Positive sky can travel at
    // most fourteen air steps. Reverse the search from exposed columns to
    // assign all reachable cells their shortest distance to daylight.
    std::unordered_map<TilePos, uint8_t> sky;
    std::deque<TilePos> search, open;
    for (int z = -1; z <= 16; z++)
        for (int x = -1; x <= 16; x++)
            for (int y = -1; y <= 16; y++)
                if (cells[x + 1][y + 1][z + 1] == Void) {
                    search.push_back({x, y, z});
                    sky.emplace(search.back(), 0);
                }
    for (int depth = 0; depth < 14 && !search.empty(); depth++) {
        for (size_t i = search.size(); i; i--) {
            const auto p = search.front();
            search.pop_front();
            for (auto& d : voxel_light::Steps) {
                TilePos q{p.x + d[0], p.y + d[1], p.z + d[2]};
                if (sky.contains(q)) continue;
                const auto cell = cellAt(q.x, q.y, q.z);
                if (cell == Void) {
                    sky[q] = 0;
                    search.push_back(q);
                }
                if (cell == Outside) {
                    const auto& col = columnAt(q.x, q.z);
                    if (col.edit && col.edit->structureTopY() >= by + q.y) {
                        bool covered = false;
                        for (int y = q.y + 1;
                             y + by <= col.edit->structureTopY(); y++)
                            if (cellAt(q.x, y, q.z) == Added) {
                                covered = true;
                                break;
                            }
                        if (covered) continue;
                    }
                    sky[q] = 15;
                    open.push_back(q);
                }
            }
        }
    }
    while (!open.empty()) {
        auto p = open.front();
        open.pop_front();
        const int level = sky.at(p) - 1;
        if (level <= 0) continue;
        for (auto& d : voxel_light::Steps) {
            TilePos q{p.x + d[0], p.y + d[1], p.z + d[2]};
            if (auto it = sky.find(q); it != sky.end() && it->second < level) {
                it->second = level;
                open.push_back(q);
            }
        }
    }
    // Reconstruct only nearby sites, including unseen slabs. Keep these
    // local lights out of the persistent world-wide block source index.
    std::vector<Flood::Emitter> flora;
    for (const auto& f : plants) {
        if (!f.placement.underground || !f.lightning || !f.lightning->emits())
            continue;
        const auto seed = GroundCoverGenerator::nameHash(f.name) ^
                          uint32_t(world.genSettings.feature_seed);
        const int reach = int(std::ceil(f.lightning->radius)) + 1;
        const int height = int(std::ceil(floraHeightEstimate(f)));
        for (int z = -reach; z < 16 + reach; ++z)
            for (int x = -reach; x < 16 + reach; ++x) {
                const auto& col = columnAt(x, z);
                if (!col.air.soil) continue;
                for (auto range : col.air) {
                    int y = range.minY - by;
                    if (y < -reach || y >= 16 + reach ||
                        range.height() < height ||
                        !col.air.soilAt(range.minY - 1))
                        continue;
                    auto h = cave_flora::plantHash(col.x, range.minY - 1, col.z,
                                                   seed);
                    if (!cave_flora::occupied(
                            h, f.placement.density_per_100m2.max) ||
                        cellAt(x, y, z) != Void || cellAt(x, y - 1, z) == Void)
                        continue;
                    flora.push_back({x,
                                     y,
                                     z,
                                     *f.lightning,
                                     {},
                                     Flood::encodeChroma(f.lightning->color)});
                }
            }
    }
    auto lighting = [&](int x, int y, int z) {
        TilePos origin{x & ~15, y & ~15, z & ~15};
        auto [it, inserted] = lit.try_emplace(origin);
        if (inserted) {
            std::vector<Flood::Emitter> sources;
            for (auto e : flora) {
                e.x -= origin.x;
                e.y -= origin.y;
                e.z -= origin.z;
                if (e.x >= -15 && e.x < 31 && e.z >= -15 && e.z < 31 &&
                    e.y >= -15 && e.y < 31)
                    sources.push_back(e);
            }
            for (const auto& s : lights) {
                if (s.sealed() || !s.emission.emits()) continue;
                TilePos p{int(std::floor(s.position[0])),
                          int(std::floor(s.position[1])),
                          int(std::floor(s.position[2]))};
                const auto image = topology.nearestTileImage(
                    p, bx + origin.x + 8, bz + origin.z + 8);
                Flood::Emitter e{image.unwrapped.x - bx - origin.x,
                                 p.y - by - origin.y,
                                 image.unwrapped.z - bz - origin.z,
                                 s.emission,
                                 s.direction,
                                 Flood::encodeChroma(s.emission.color)};
                if (image.turn == SurfaceTurn::Rotate180) {
                    e.forward[0] *= -1;
                    e.forward[2] *= -1;
                }
                if (e.x >= -15 && e.x < 31 && e.z >= -15 && e.z < 31 &&
                    e.y >= -15 && e.y < 31)
                    sources.push_back(e);
            }
            it->second = Flood::sample(sources, [&](int a, int b, int c) {
                const auto cell =
                    cellAt(a + origin.x, b + origin.y, c + origin.z);
                return voxel_light::Cell(cell == Added || cell == Rock ? 15
                                                                       : 0);
            });
        }
        auto& slab = it->second;
        const int i = Flood::index(x & 15, y & 15, z & 15);
        return uint32_t(sky[{x, y, z}] * 17) |
               uint32_t(slab.light[i] * 17) << 8 |
               uint32_t(slab.chroma ? (*slab.chroma)[i * 2] : 128) << 16 |
               uint32_t(slab.chroma ? (*slab.chroma)[i * 2 + 1] : 128) << 24;
    };
    // Slopes keep their exact planes even when neighbouring flat faces
    // merge. Include the halo so a cube bordering a ramp exposes the
    // triangular part of its wall, including across chunk boundaries.
    TileShape shapes[18][18][18]{};
    FloorShapes floors(*world.caverns);
    for (int z = -1; z <= 16; ++z)
        for (int x = -1; x <= 16; ++x) {
            const auto& col = columnAt(x, z);
            for (auto room : col.air) {
                const int y = room.minY - 1 - by;
                if (y < 0 || y >= 16 || cells[x + 1][y + 1][z + 1] != Rock ||
                    cells[x + 1][y + 2][z + 1] != Void)
                    continue;
                shapes[x + 1][y + 1][z + 1] =
                    floors.at(bx + x, room.minY, bz + z);
            }
        }
    auto polygon = [&](int x, int y, int z, std::span<const Vec3> points,
                       Vec3 n, uint32_t light) {
        if (points.size() < 3) return;
        const uint32_t first = mesh.vertices.size();
        const float material = float(ground.materialAt(bx + x, by + y, bz + z));
        for (auto p : points)
            mesh.vertices.push_back({p.x + x, p.y + y, p.z + z, n.x, n.y, n.z,
                                     0, 0, 0, -1, 2, material, light});
        for (unsigned i = 2; i < points.size(); ++i)
            mesh.indices.insert(mesh.indices.end(),
                                {first, first + i - 1, first + i});
    };
    // A coarse face is accepted only for a uniform footprint. Mixed
    // occupancy, openings and layer boundaries refine to individual tiles.
    for (int axis = 0; axis < 3; axis++)
        for (int sign : {-1, 1})
            for (int slice = 0; slice < 16; slice++) {
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                uint64_t mask[16][16]{};
                for (int a = 0; a < 16; a++)
                    for (int b = 0; b < 16; b++) {
                        int p[3];
                        p[axis] = slice + 1;
                        p[u] = a + 1;
                        p[v] = b + 1;
                        if (cells[p[0]][p[1]][p[2]] != Rock) continue;
                        const auto shape = shapes[p[0]][p[1]][p[2]];
                        const int x = p[0] - 1, y = p[1] - 1, z = p[2] - 1;
                        p[axis] += sign;
                        const auto across = shapes[p[0]][p[1]][p[2]];
                        if (axis != 1 && (shape.code() || across.code())) {
                            if (!across.code() &&
                                cells[p[0]][p[1]][p[2]] != Void)
                                continue;
                            const auto face = Face(axis * 2 + (sign < 0));
                            const auto side =
                                tile_geometry::boundaryFace(shape, face);
                            if (!side) continue;
                            const auto points =
                                std::span(side->vertices).first(side->count);
                            const auto n = side->plane.normal;
                            const auto light =
                                lighting(p[0] - 1, y + int(across.code() != 0),
                                         p[2] - 1);
                            if (!across.code()) {
                                polygon(x, y, z, points, n, light);
                                continue;
                            }
                            tile_geometry::CellGeometry neighbour;
                            neighbour.tryAdd({1, 1, across});
                            for (auto opening : neighbour.boundaryOpenings(
                                     Face(uint8_t(face) ^ 1))) {
                                for (auto& point : opening) point = point + n;
                                polygon(x, y, z,
                                        tile_geometry::clipToFace(
                                            points, opening, n * -1),
                                        n, light);
                            }
                            continue;
                        }
                        if (cells[p[0]][p[1]][p[2]] != Void) continue;
                        if (axis == 1 && sign > 0 && shape.code()) {
                            const auto top = tile_geometry::surface(shape);
                            const auto light = lighting(x, y + 1, z);
                            for (unsigned i = 0; i < top.count; ++i) {
                                const auto& face = top.faces[i];
                                if (face.plane.normal.y > 0)
                                    polygon(x, y, z,
                                            std::span(face.vertices)
                                                .first(face.count),
                                            face.plane.normal, light);
                            }
                            continue;
                        }
                        const auto light =
                            lighting(p[0] - 1, p[1] - 1, p[2] - 1);
                        p[axis] -= sign;
                        mask[a][b] =
                            (uint64_t(light) << 32) |
                            (1 + ground.materialAt(bx + p[0] - 1, by + p[1] - 1,
                                                   bz + p[2] - 1));
                    }
                for (int a = 0; a < 16; a++)
                    for (int b = 0; b < 16; b++) {
                        const auto m = mask[a][b];
                        if (!m) continue;
                        int w = 1, h = 1;
                        while (w < spacing && a + w < 16 && mask[a + w][b] == m)
                            ++w;
                        while (h < spacing && b + h < 16) {
                            int i = 0;
                            while (i < w && mask[a + i][b + h] == m) ++i;
                            if (i < w) break;
                            ++h;
                        }
                        for (int i = 0; i < w; i++)
                            for (int j = 0; j < h; j++) mask[a + i][b + j] = 0;
                        const uint32_t first = mesh.vertices.size();
                        for (int corner : {0, 1, 3, 2}) {
                            float p[3], n[3]{};
                            p[axis] = slice + (sign > 0);
                            n[axis] = sign;
                            // Overlap T junctions by a subpixel along the
                            // face only. Keep the solid plane exact.
                            constexpr float pad = .001f;
                            p[u] = a + ((corner & 1) ? w + pad : -pad);
                            p[v] = b + ((corner & 2) ? h + pad : -pad);
                            mesh.vertices.push_back({p[0], p[1], p[2], n[0],
                                                     n[1], n[2], 0, 0, 0, -1, 2,
                                                     float(uint32_t(m) - 1),
                                                     uint32_t(m >> 32)});
                        }
                        for (unsigned i : {0, 1, 2, 0, 2, 3})
                            mesh.indices.push_back(
                                first + (sign > 0 ? i : (4 - i) % 4));
                    }
            }
}
}  // namespace caves
