#include "world/lod/cave_mesh.hpp"

#include "world/lighting/block_light_propagator.hpp"
#include "world/save/chunk_codec.hpp"

namespace caves {
std::vector<ChunkCoord> wallSlabs(const Fields& fields, int cx, int cz) {
    const auto field = fields.chunk(cx, cz);
    if (field->empty()) return {};
    const auto& topology = fields.planner().topology();
    std::array<std::bitset<Y_CHUNKS>, 5> slabs{};
    for (int z = 0; z < 16; z++)
        for (int x = 0; x < 16; x++)
            for (auto a : field->column(cx * 16 + x, cz * 16 + z)) {
                for (int y = (a.minY - 1) / 16;
                     y <= std::min(Y_CHUNKS - 1, (a.maxY + 1) / 16); y++) {
                    slabs[0].set(y);
                    if (x == 0) slabs[1].set(y);
                    if (x == 15) slabs[2].set(y);
                    if (z == 0) slabs[3].set(y);
                    if (z == 15) slabs[4].set(y);
                }
            }
    std::vector<ChunkCoord> result;
    constexpr int dx[] = {0, -1, 1, 0, 0}, dz[] = {0, 0, 0, -1, 1};
    for (int i = 0; i < 5; i++)
        for (int y = 0; y < Y_CHUNKS; y++)
            if (slabs[i].test(y))
                result.push_back(
                    topology.canonicalChunk(cx + dx[i], y, cz + dz[i])
                        .canonical);
    return result;
}

void appendWalls(ChunkMesh& mesh, ChunkCoord coord, const World& world,
                 SurfaceSampler& ground, const EditMap* edits, int spacing,
                 std::span<const LightSource> lights) {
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
        if (wy > c.top) return Outside;
        return c.air.containsAir(wy) ? Void : Rock;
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
    auto lighting = [&](int x, int y, int z) {
        TilePos origin{x & ~15, y & ~15, z & ~15};
        auto [it, inserted] = lit.try_emplace(origin);
        if (inserted) {
            std::vector<Flood::Emitter> sources;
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
                        p[axis] += sign;
                        if (cells[p[0]][p[1]][p[2]] != Void) continue;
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
                            p[u] = a + ((corner & 1) ? w : 0);
                            p[v] = b + ((corner & 2) ? h : 0);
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
