#include "world/lod/cave_mesh.hpp"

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
                 SurfaceSampler& ground, const EditMap* edits, int spacing) {
    if (!world.caverns) return;
    const int bx = coord.x * 16, by = coord.y * 16, bz = coord.z * 16;
    const auto topology = world.topology();
    enum Cell : uint8_t { Outside, Rock, Void, Added };
    Cell cells[18][18][18]{};
    std::unordered_map<const Bytes*, std::unique_ptr<Chunk>> decoded;
    for (int z = -1; z <= 16; z++)
        for (int x = -1; x <= 16; x++) {
            const auto p = topology.canonicalTile(bx + x, bz + z).canonical;
            const auto air = world.caverns->column(p.x, p.z);
            const auto key = editKey(p.x / 16, p.z / 16);
            const auto* edit =
                edits && edits->contains(key) ? edits->at(key).get() : nullptr;
            int top = ground.height(p.x, p.z);
            if (!edit && air.containsAir(top))
                top = air.intervals[air.count - 1].minY - 1;
            for (int y = -1; y <= 16; y++) {
                const int wy = by + y;
                if (wy < 0 || wy > top) continue;
                auto& cell = cells[x + 1][y + 1][z + 1];
                cell = air.containsAir(wy) ? Void : Rock;
                if (!edit) continue;
                if (edit->suppresses(p.x % 16, wy, p.z % 16)) cell = Void;
                if (auto blob = edit->slab(wy / 16)) {
                    auto& slab = decoded[blob->get()];
                    if (!slab) {
                        slab = std::make_unique<Chunk>();
                        chunk_codec::decode(**blob, *slab);
                    }
                    if (slab->tiles[p.z % 16][wy % 16][p.x % 16].isSolid())
                        cell = Added;
                }
            }
        }
    // A coarse face is accepted only for a uniform footprint. Mixed
    // occupancy, openings and layer boundaries refine to individual tiles.
    for (int axis = 0; axis < 3; axis++)
        for (int sign : {-1, 1})
            for (int slice = 0; slice < 16; slice++) {
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                int mask[16][16]{};
                for (int a = 0; a < 16; a++)
                    for (int b = 0; b < 16; b++) {
                        int p[3];
                        p[axis] = slice + 1;
                        p[u] = a + 1;
                        p[v] = b + 1;
                        if (cells[p[0]][p[1]][p[2]] != Rock) continue;
                        p[axis] += sign;
                        if (cells[p[0]][p[1]][p[2]] != Void) continue;
                        p[axis] -= sign;
                        mask[a][b] =
                            1 + ground.materialAt(bx + p[0] - 1, by + p[1] - 1,
                                                  bz + p[2] - 1);
                    }
                for (int a = 0; a < 16; a++)
                    for (int b = 0; b < 16; b++) {
                        const int m = mask[a][b];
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
                                                     n[1], n[2], 0, 0, 0, -1, 0,
                                                     float(m - 1), 0xffffffff});
                        }
                        for (unsigned i : {0, 1, 2, 0, 2, 3})
                            mesh.indices.push_back(
                                first + (sign > 0 ? i : (4 - i) % 4));
                    }
            }
}
}  // namespace caves
