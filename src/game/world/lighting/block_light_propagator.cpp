#include "world/lighting/block_light_propagator.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

#include "core/profiling.hpp"
#include "world/lighting/light_volume.hpp"
#include "world/placeables/full_cell_overlay.hpp"

namespace {
constexpr int R = BlockLightPropagator::Range;
constexpr int Side = 2 * R + 1;  // per-emitter search box
constexpr int MaxCost = 63;
// Local emitters without block or flora IDs are molten liquid. Keep it out of
// the persistent block registry and the expensive per-light glare pass.
constexpr LightEmission LavaGlow{.radius = 4.5f,
                                 .falloff = 1.6f,
                                 .intensity = .92f,
                                 .color = {1.f, .29f, .045f},
                                 .cone = {}};
// Opacity of cells outside the loaded area: impassable, never lit.
using voxel_light::Steps;

bool emits(const ChunkManager& chunks, const FloraInstance& plant) {
    if (plant.birthDay > chunks.woodDay()) return false;
    auto* rule = chunks.floraSpecies().find(plant.species);
    return rule && rule->lightning && rule->lightning->emits() &&
           !(plant.flags & FloraInstance::Harvested);
}

float smoothstep(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}
}  // namespace

BlockLightPropagator::BlockLightPropagator(ChunkManager& chunks,
                                           const DataStorage<Block>& blocks,
                                           ThreadPool& pool,
                                           LightSourceRegistry* registry)
    : chunks(chunks), blocks(blocks), pool(pool), registry(registry) {
    for (const auto& block : blocks.items)
        if (block.light && block.light->emits())
            emissions[block.id] = &*block.light;
    floraConnection = chunks.floraChanged.connect([this](const ChunkCoord& c) {
        // Ordinary grass and daily age bookkeeping need no voxel scan.
        auto it = states.find(c);
        if (it == states.end() || !it->second.inputs) return;
        const auto& old = it->second.inputs->emitters;
        auto next = std::ranges::find_if(
            old, [](const auto& e) { return e.flora != 0; });
        if (auto layer = this->chunks.flora(c))
            for (const auto& p : layer->instances) {
                if (!emits(this->chunks, p)) continue;
                if (next == old.end() || next->flora != p.species ||
                    next->cell != index(p.tileX(), p.y, p.tileZ())) {
                    rescans.insert(c);
                    return;
                }
                ++next;
            }
        if (next != old.end() && next->flora) rescans.insert(c);
    });
    waterConnection = chunks.waterChanged.connect(
        [this](const ChunkCoord& coord) { rescans.insert(coord); });
    readyConnection = chunks.becameReady.connect(
        [this](const ChunkCoord& coord) { ready(coord); });
    removedConnection = chunks.removed.connect(
        [this](const ChunkCoord& coord) { removed(coord); });
    fullCellConnection = chunks.fullCellsChanged.connect(
        [this](const anym::placeables::FullCellChange& change) {
            for (const anym::placeables::PlacedChunk& chunk : change.chunks) {
                if (chunk.x < 0 || chunk.y < 0 || chunk.z < 0 ||
                    chunk.y >= Y_CHUNKS)
                    continue;
                const ChunkCoord coord{unsigned(chunk.x), unsigned(chunk.y),
                                       unsigned(chunk.z)};
                // The cached Inputs owns the old overlay cells. Rescan before
                // invalidating neighbouring flood fills.
                rescans.insert(coord);
            }
        });
    if (registry)
        entityConnection = registry->entityChanged.connect(
            [this](const LightSource& source) { entityChanged(source); });
    chunks.forEachReady(
        [this](const ChunkCoord& coord, Chunk&) { ready(coord); });
}

BlockLightPropagator::~BlockLightPropagator() {
    chunks.floraChanged.disconnect(floraConnection);
    chunks.waterChanged.disconnect(waterConnection);
    chunks.becameReady.disconnect(readyConnection);
    chunks.removed.disconnect(removedConnection);
    chunks.fullCellsChanged.disconnect(fullCellConnection);
    if (registry) registry->entityChanged.disconnect(entityConnection);
    if (editor) editor->blockChanged.disconnect(editorConnection);
    for (auto& job : jobs) job.future.wait();
}

void BlockLightPropagator::watch(WorldEditor& value) {
    if (editor) editor->blockChanged.disconnect(editorConnection);
    editor = &value;
    editorConnection =
        editor->blockChanged.connect([this](const BlockChange& change) {
            const auto x = chunks.wrap().wrapTile(change.pos.x);
            if (x < 0 || change.pos.y < 0 || change.pos.z < 0) return;
            rescans.insert({unsigned(x / Chunk::SIZE_X),
                            unsigned(change.pos.y / Chunk::SIZE_Y),
                            unsigned(change.pos.z / Chunk::SIZE_Z)});
        });
}

std::array<uint8_t, 2> BlockLightPropagator::encodeChroma(
    std::array<float, 3> color) {
    const float peak = std::max({color[0], color[1], color[2]});
    if (!(peak > 0)) return {128, 128};
    for (auto& c : color) c /= peak;
    const auto [r, g, b] = color;
    // YCoCg relative to luma: white is (0, 0); Co in [-2, 2], Cg in [-1, 1].
    const float y = (r + 2 * g + b) / 4;
    const float co = (r - b) / 2 / y;
    const float cg = (-r + 2 * g - b) / 4 / y;
    auto byte = [](float v) {
        return uint8_t(std::clamp(std::lround(128 + v), 1l, 255l));
    };
    return {byte(co * 63.5f), byte(cg * 127.f)};
}

bool BlockLightPropagator::offset(ChunkCoord coord, int dx, int dy, int dz,
                                  ChunkCoord& out) const {
    const int64_t y = int64_t{coord.y} + dy;
    if (y < 0 || y >= Y_CHUNKS) return false;
    const int64_t z = int64_t{coord.z} + dz;
    if (!chunks.topology().isSphere() && !chunks.topology().wrapsZ() && z < 0)
        return false;
    const ChunkImage image =
        chunks.topology().canonicalChunk(int64_t{coord.x} + dx, y, z);
    out = {image.canonical.x, unsigned(y), image.canonical.z};
    return true;
}

std::shared_ptr<const BlockLightPropagator::Inputs> BlockLightPropagator::scan(
    const ChunkCoord& coord) {
    auto inputs = std::make_shared<Inputs>();
    std::vector<uint8_t> opacity(Cells);
    bool uniform = true;
    // Group adjacent lava into 2x2x2 cells. Prefer the highest sample
    // to illuminate the air over a pool instead of its interior.
    std::array<uint16_t, Cells / 8> lava{};
    const auto fullCells = chunks.fullCells();
    const bool found = chunks.withChunkLocked(coord, [&](const Chunk& chunk) {
        voxel_light::OpacityTable byBlock{};
        for (const auto& block : blocks.items)
            byBlock[block.id] = block.properties.opacity;
        inputs->shapes.capture(chunk, byBlock,
                               chunks.environmentFor(coord).get());
        if (fullCells) {
            const anym::placeables::PlacedChunk bucket{
                int32_t(coord.x), int32_t(coord.y), int32_t(coord.z)};
            const auto cells = fullCells->chunkCells(bucket);
            inputs->fullCells.assign(cells.begin(), cells.end());
        }
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int z = 0; z < Chunk::SIZE_Z; ++z)
                for (int x = 0; x < Chunk::SIZE_X; ++x) {
                    const Tile& tile = chunk.tiles[z][y][x];
                    const int i = index(x, y, z);
                    opacity[i] = tileOpacity(tile, blocks);
                    uniform &= opacity[i] == opacity[0];
                    if (tile.liquid == LiquidType::Lava)
                        lava[((z / 2) * (Chunk::SIZE_Y / 2) + y / 2) *
                                 (Chunk::SIZE_X / 2) +
                             x / 2] = uint16_t(i + 1);
                    if (tile.block_id && emissions[tile.block_id])
                        inputs->emitters.push_back(
                            {uint16_t(i), tile.block_id});
                }
    });
    if (!found) return nullptr;
    if (auto layer = chunks.flora(coord))
        for (const auto& p : layer->instances) {
            if (!emits(chunks, p)) continue;
            inputs->emitters.push_back(
                {uint16_t(index(p.tileX(), p.y, p.tileZ())), 0, p.species});
        }
    for (auto sample : lava)
        if (sample) inputs->emitters.push_back({uint16_t(sample - 1), 0});
    if (uniform)
        inputs->uniform = opacity[0];
    else
        inputs->opacity = std::move(opacity);
    return inputs;
}

bool BlockLightPropagator::hasEmitters(const ChunkCoord& coord) const {
    const auto it = states.find(coord);
    return it != states.end() && it->second.inputs &&
           !it->second.inputs->emitters.empty();
}

bool BlockLightPropagator::entityLightsNear(const ChunkCoord& coord) const {
    if (!registry) return false;
    bool near = false;
    registry->forEachEntity([&](LightSourceRegistry::Id, const LightSource& s) {
        if (near || !s.emission.emits()) return;
        const TilePos canonical{int(std::floor(s.position[0])),
                                int(std::floor(s.position[1])),
                                int(std::floor(s.position[2]))};
        const TileImage image = chunks.topology().nearestTileImage(
            canonical, int64_t(coord.x) * Chunk::SIZE_X + 8,
            int64_t(coord.z) * Chunk::SIZE_Z + 8);
        const double dx = image.unwrapped.x - coord.x * double(Chunk::SIZE_X);
        const double dy = canonical.y - coord.y * double(Chunk::SIZE_Y);
        const double dz = image.unwrapped.z - coord.z * double(Chunk::SIZE_Z);
        near = dx > -R - 1 && dx < Chunk::SIZE_X + R + 1 && dy > -R - 1 &&
               dy < Chunk::SIZE_Y + R + 1 && dz > -R - 1 &&
               dz < Chunk::SIZE_Z + R + 1;
    });
    return near;
}

void BlockLightPropagator::invalidateChunk(const ChunkCoord& coord) {
    auto it = states.find(coord);
    if (it == states.end()) return;
    it->second.revision = ++nextRevision;
    pending.insert(coord);
}

void BlockLightPropagator::invalidateAround(const ChunkCoord& coord,
                                            bool ownEmitters) {
    // An emitter lights cells within R < 16 tiles, so the light of a chunk
    // depends only on emitters in its 3^3 neighborhood, and those emitters'
    // paths stay inside their own 3^3 neighborhoods. A tile change in coord
    // can therefore affect chunks up to two away, but only around emitters
    // within one chunk of coord.
    invalidateChunk(coord);
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                ChunkCoord e;
                if (!offset(coord, dx, dy, dz, e)) continue;
                const bool source = (dx == 0 && dy == 0 && dz == 0)
                                        ? ownEmitters || hasEmitters(e)
                                        : hasEmitters(e);
                if (!source && !entityLightsNear(e)) {
                    // Light previously spread into this chunk from elsewhere
                    // still needs clearing when its source unloads.
                    if (auto it = states.find(e);
                        it != states.end() && it->second.lit)
                        invalidateChunk(e);
                    continue;
                }
                for (int ez = -1; ez <= 1; ++ez)
                    for (int ey = -1; ey <= 1; ++ey)
                        for (int ex = -1; ex <= 1; ++ex) {
                            ChunkCoord n;
                            if (offset(e, ex, ey, ez, n)) invalidateChunk(n);
                        }
            }
}

void BlockLightPropagator::reconcileRegistry(const ChunkCoord& coord,
                                             const Inputs& inputs) {
    if (!registry) return;
    const TilePos origin{int(coord.x) * Chunk::SIZE_X,
                         int(coord.y) * Chunk::SIZE_Y,
                         int(coord.z) * Chunk::SIZE_Z};
    std::unordered_set<TilePos> present;
    for (const auto& e : inputs.emitters) {
        if (!e.block) continue;
        const auto& emission = *emissions[e.block];
        const int x = e.cell % Chunk::SIZE_X,
                  y = (e.cell / Chunk::SIZE_X) % Chunk::SIZE_Y,
                  z = e.cell / (Chunk::SIZE_X * Chunk::SIZE_Y);
        const TilePos tile{origin.x + x, origin.y + y, origin.z + z};
        present.insert(tile);
        registry->setBlockLight(tile, e.block, emission,
                                openFaces(coord, x, y, z));
    }
    const TilePos end{origin.x + Chunk::SIZE_X, origin.y + Chunk::SIZE_Y,
                      origin.z + Chunk::SIZE_Z};
    for (const auto& tile : registry->blockLightsIn(origin, end))
        if (!present.contains(tile)) registry->removeBlockLight(tile);
}

uint8_t BlockLightPropagator::openFaces(const ChunkCoord& coord, int x, int y,
                                        int z) const {
    uint8_t mask = 0;
    for (int i = 0; i < 6; ++i) {
        int nx = x + Steps[i][0], ny = y + Steps[i][1], nz = z + Steps[i][2];
        const int ox = nx < 0 ? -1 : nx >= Chunk::SIZE_X ? 1 : 0;
        const int oy = ny < 0 ? -1 : ny >= Chunk::SIZE_Y ? 1 : 0;
        const int oz = nz < 0 ? -1 : nz >= Chunk::SIZE_Z ? 1 : 0;
        const int64_t cy = int64_t{coord.y} + oy;
        if (cy < 0 || cy >= Y_CHUNKS) continue;
        const ChunkImage image = chunks.topology().canonicalChunk(
            int64_t{coord.x} + ox, cy, int64_t{coord.z} + oz);
        const ChunkCoord n{image.canonical.x, unsigned(cy), image.canonical.z};
        const auto it = states.find(n);
        // Not loaded: assume open until it arrives and reconciles.
        if (it == states.end() || !it->second.inputs) {
            mask |= uint8_t(1u << i);
            continue;
        }
        const auto& inputs = *it->second.inputs;
        int lx = nx - ox * Chunk::SIZE_X;
        int ly = ny - oy * Chunk::SIZE_Y;
        int lz = nz - oz * Chunk::SIZE_Z;
        if (image.turn == SurfaceTurn::Rotate180) {
            lx = Chunk::SIZE_X - 1 - lx;
            lz = Chunk::SIZE_Z - 1 - lz;
        }
        if (voxel_light::faceLoss({}, inputs.at(index(lx, ly, lz)), Face(i)) <
            voxel_light::Opaque)
            mask |= uint8_t(1u << i);
    }
    return mask;
}

void BlockLightPropagator::reconcileAround(const ChunkCoord& coord) {
    // Border emitters of the face neighbors see this chunk's tiles too.
    constexpr int Faces[7][3] = {{0, 0, 0},  {1, 0, 0}, {-1, 0, 0}, {0, 1, 0},
                                 {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const auto& f : Faces) {
        ChunkCoord n;
        if (!offset(coord, f[0], f[1], f[2], n)) continue;
        const auto it = states.find(n);
        if (it != states.end() && it->second.inputs)
            reconcileRegistry(n, *it->second.inputs);
    }
}

void BlockLightPropagator::ready(const ChunkCoord& coord) {
    auto& state = states[coord];
    state.inputs = scan(coord);
    reconcileAround(coord);
    invalidateAround(coord, hasEmitters(coord));
}

void BlockLightPropagator::removed(const ChunkCoord& coord) {
    const bool had = hasEmitters(coord);
    states.erase(coord);
    chromas.erase(coord);
    pending.erase(coord);
    rescans.erase(coord);
    // Neighbors lose its emitters and its open cells.
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                ChunkCoord n;
                if (!offset(coord, dx, dy, dz, n) || !states.contains(n))
                    continue;
                if (had || hasEmitters(n) || states.at(n).lit)
                    invalidateAround(n, false);
            }
}

void BlockLightPropagator::entityChanged(const LightSource& source) {
    const TileImage image =
        chunks.topology().canonicalTile(int(std::floor(source.position[0])),
                                        int(std::floor(source.position[2])),
                                        int(std::floor(source.position[1])));
    const ChunkCoord coord{unsigned(image.canonical.x / Chunk::SIZE_X),
                           unsigned(image.canonical.y / Chunk::SIZE_Y),
                           unsigned(image.canonical.z / Chunk::SIZE_Z)};
    if (image.canonical.x < 0 || image.canonical.y < 0 || image.canonical.z < 0)
        return;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                ChunkCoord n;
                if (offset(coord, dx, dy, dz, n)) invalidateChunk(n);
            }
}

const BlockLightPropagator::Chroma* BlockLightPropagator::chroma(
    const ChunkCoord& coord) const {
    const auto it = chromas.find(coord);
    return it == chromas.end() ? nullptr : it->second.get();
}

bool BlockLightPropagator::isIdle() const {
    return pending.empty() && jobs.empty() && rescans.empty();
}

BlockLightPropagator::Input BlockLightPropagator::snapshot(
    const ChunkCoord& coord) {
    Input input{coord, states.at(coord).revision, {}, {}, {}};
    constexpr int H = AreaSide / 2;
    for (int dz = -H; dz <= H; ++dz)
        for (int dy = -H; dy <= H; ++dy)
            for (int dx = -H; dx <= H; ++dx) {
                const int64_t y = int64_t{coord.y} + dy;
                if (y < 0 || y >= Y_CHUNKS) continue;
                const ChunkImage image = chunks.topology().canonicalChunk(
                    int64_t{coord.x} + dx, y, int64_t{coord.z} + dz);
                const ChunkCoord n{image.canonical.x, unsigned(y),
                                   image.canonical.z};
                const int slot =
                    ((dz + H) * AreaSide + (dy + H)) * AreaSide + (dx + H);
                input.turn[size_t(slot)] = image.turn;
                const auto it = states.find(n);
                if (it == states.end()) continue;
                input.area[slot] = it->second.inputs;
                if (std::abs(dx) > 1 || std::abs(dy) > 1 || std::abs(dz) > 1 ||
                    !it->second.inputs)
                    continue;
                const bool rotated = image.turn == SurfaceTurn::Rotate180;
                for (const auto& e : it->second.inputs->emitters) {
                    Emitter emitter;
                    int ex = e.cell % Chunk::SIZE_X;
                    int ez = e.cell / (Chunk::SIZE_X * Chunk::SIZE_Y);
                    if (rotated) {
                        ex = Chunk::SIZE_X - 1 - ex;
                        ez = Chunk::SIZE_Z - 1 - ez;
                    }
                    emitter.x = dx * Chunk::SIZE_X + ex;
                    emitter.y = dy * Chunk::SIZE_Y + int(e.flora != 0) +
                                (e.cell / Chunk::SIZE_X) % Chunk::SIZE_Y;
                    emitter.z = dz * Chunk::SIZE_Z + ez;
                    // Only emitters within reach of the target box.
                    auto gap = [](int v, int size) {
                        return std::max({0, -v, v - (size - 1)});
                    };
                    const int gx = gap(emitter.x, Chunk::SIZE_X),
                              gy = gap(emitter.y, Chunk::SIZE_Y),
                              gz = gap(emitter.z, Chunk::SIZE_Z);
                    const auto& source =
                        e.flora
                            ? *chunks.floraSpecies().find(e.flora)->lightning
                        : e.block ? *emissions[e.block]
                                  : LavaGlow;
                    const float radius = std::min(float(R), source.radius);
                    if (gx * gx + gy * gy + gz * gz > radius * radius) continue;
                    emitter.emission = source;
                    if (emitter.emission.cone) {
                        auto forward = emitter.emission.cone->direction;
                        if (rotated) {
                            forward[0] = -forward[0];
                            forward[2] = -forward[2];
                        }
                        emitter.forward = forward;
                    }
                    emitter.chroma = encodeChroma(emitter.emission.color);
                    input.emitters.push_back(std::move(emitter));
                }
            }
    if (registry) {
        registry->forEachEntity(
            [&](LightSourceRegistry::Id, const LightSource& s) {
                if (!s.emission.emits()) return;
                const TilePos canonical{int(std::floor(s.position[0])),
                                        int(std::floor(s.position[1])),
                                        int(std::floor(s.position[2]))};
                const TileImage image = chunks.topology().nearestTileImage(
                    canonical, int64_t(coord.x) * Chunk::SIZE_X + 8,
                    int64_t(coord.z) * Chunk::SIZE_Z + 8);
                Emitter emitter;
                emitter.x = image.unwrapped.x - int(coord.x) * Chunk::SIZE_X;
                emitter.y = canonical.y - int(coord.y) * Chunk::SIZE_Y;
                emitter.z = image.unwrapped.z - int(coord.z) * Chunk::SIZE_Z;
                if (emitter.x < -R || emitter.x >= Chunk::SIZE_X + R ||
                    emitter.y < -R || emitter.y >= Chunk::SIZE_Y + R ||
                    emitter.z < -R || emitter.z >= Chunk::SIZE_Z + R)
                    return;
                emitter.emission = s.emission;
                emitter.forward = s.direction;
                if (image.turn == SurfaceTurn::Rotate180) {
                    emitter.forward[0] = -emitter.forward[0];
                    emitter.forward[2] = -emitter.forward[2];
                }
                emitter.chroma = encodeChroma(s.emission.color);
                input.emitters.push_back(std::move(emitter));
            });
    }
    return input;
}

namespace {
// Far lights keep a straight near field to match their shadow maps. A
// profiled caster blocks this ray only where its actual geometry intersects.
template <typename Opacity>
bool lineOfSight(int ex, int ey, int ez, int dx, int dy, int dz, uint8_t exits,
                 const Opacity& opacity, int& penalty) {
    const int target[3] = {ex + dx, ey + dy, ez + dz};
    int cell[3] = {ex, ey, ez};
    const int d[3] = {dx, dy, dz};
    const Vec3 ray{float(dx), float(dy), float(dz)};
    const auto rayOpacity = [&](const int (&at)[3], float enter, float leave) {
        const auto material = opacity(at[0], at[1], at[2]);
        return voxel_light::rayOpacity(
            material, {ex + .5f - at[0], ey + .5f - at[1], ez + .5f - at[2]},
            ray, enter, leave);
    };
    int step[3];
    double tMax[3], tDelta[3];
    for (int a = 0; a < 3; ++a) {
        step[a] = d[a] > 0 ? 1 : (d[a] < 0 ? -1 : 0);
        tDelta[a] = d[a] ? 1.0 / std::abs(d[a]) : 1e30;
        tMax[a] = d[a] ? 0.5 * tDelta[a] : 1e30;
    }
    bool first = true;
    while (true) {
        const double t = std::min({tMax[0], tMax[1], tMax[2]});
        if (t >= 1.0 - 1e-9) return true;
        bool tied[3];
        int ties = 0;
        uint8_t crossed = 0;
        for (int a = 0; a < 3; ++a) {
            tied[a] = std::abs(tMax[a] - t) < 1e-9;
            if (!tied[a]) continue;
            ++ties;
            crossed |= uint8_t(1u << (2 * a + (step[a] < 0)));
        }
        if (first && !(crossed & exits)) return false;
        first = false;
        if (ties > 1) {
            // At an edge or corner, a single caster only grazes the ray.
            // Keep the existing closed-diagonal rule when all sides block.
            bool all = true;
            for (int a = 0; a < 3 && all; ++a) {
                if (!tied[a]) continue;
                int n[3] = {cell[0], cell[1], cell[2]};
                n[a] += step[a];
                all = rayOpacity(n, float(t), float(t)) >= voxel_light::Opaque;
            }
            if (all) return false;
        }
        for (int a = 0; a < 3; ++a)
            if (tied[a]) {
                cell[a] += step[a];
                tMax[a] += tDelta[a];
            }
        if (cell[0] == target[0] && cell[1] == target[1] &&
            cell[2] == target[2])
            return true;
        const auto o = rayOpacity(cell, float(t),
                                  float(std::min({tMax[0], tMax[1], tMax[2]})));
        if (o >= voxel_light::Opaque) return false;
        penalty += std::max(0, int(o) - 1);
    }
}
}  // namespace

template <typename Opacity, typename Contribute>
void BlockLightPropagator::directLight(const Emitter& e, float limit,
                                       const Opacity& opacity,
                                       Contribute&& contribute) {
    uint8_t exits = LightSource::frontFaces(e.emission, e.forward);
    for (int f = 0; f < 6; ++f) {
        const auto& step = Steps[f];
        if (voxel_light::faceLoss(
                {}, opacity(e.x + step[0], e.y + step[1], e.z + step[2]),
                Face(f)) >= voxel_light::Opaque)
            exits &= uint8_t(~(1u << f));
    }
    // Only cells of the target chunk are written.
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                const int dx = x - e.x, dy = y - e.y, dz = z - e.z;
                const float straight =
                    std::sqrt(float(dx * dx + dy * dy + dz * dz));
                if (straight >= limit) continue;
                const bool origin = dx == 0 && dy == 0 && dz == 0;
                // Opaque cells hold no light (LightVolume stores zero); a
                // lamp block's own cell stays dark too.
                if (opacity(x, y, z).solidOpaque()) continue;
                int penalty = 0;
                if (!origin && !lineOfSight(e.x, e.y, e.z, dx, dy, dz, exits,
                                            opacity, penalty))
                    continue;
                const float d = straight + float(penalty);
                if (d >= limit) continue;
                contribute(dx, dy, dz, d, origin);
            }
}

BlockLightPropagator::Result BlockLightPropagator::compute(Input input) {
    ANYM_PROFILE_ZONE_NAMED("Worker/Block light flood");
    Result result{input.coord, input.revision, {}, nullptr};
    if (input.emitters.empty()) return result;

    // Target-relative cell -> opacity; the area spans [-32, 48) per axis.
    auto opacity = [&](int x, int y, int z) -> voxel_light::Cell {
        constexpr int Lo = -(AreaSide / 2) * 16, Hi = Lo + AreaSide * 16;
        if (x < Lo || y < Lo || z < Lo || x >= Hi || y >= Hi || z >= Hi)
            return voxel_light::Unknown;
        const int cx = (x - Lo) >> 4, cy = (y - Lo) >> 4, cz = (z - Lo) >> 4;
        const int slot = (cz * AreaSide + cy) * AreaSide + cx;
        const auto& chunk = input.area[slot];
        if (!chunk) return voxel_light::Unknown;
        int lx = x & 15, lz = z & 15;
        if (input.turn[size_t(slot)] == SurfaceTurn::Rotate180) {
            lx = 15 - lx;
            lz = 15 - lz;
        }
        return chunk->at(index(lx, y & 15, lz));
    };

    result = sample(input.emitters, opacity);
    result.coord = input.coord;
    result.revision = input.revision;
    return result;
}

BlockLightPropagator::Result BlockLightPropagator::sample(
    std::span<const Emitter> emitters,
    const std::function<voxel_light::Cell(int, int, int)>& opacity) {
    Result result{};
    if (emitters.empty()) return result;
    const bool colored =
        std::any_of(emitters.begin(), emitters.end(),
                    [](const Emitter& e) { return !e.emission.isWhite(); });
    // Light adds up across emitters, like the per-pixel far term, so the
    // hand-over between the two never jumps.
    std::vector<float> total(Cells, 0.f);
    std::vector<float> weight, co, cg;
    if (colored) {
        weight.assign(Cells, 0.f);
        co.assign(Cells, 0.f);
        cg.assign(Cells, 0.f);
    }

    std::vector<uint8_t> cost(Side * Side * Side);
    std::array<std::vector<int>, MaxCost + 1> buckets;
    auto box = [](int dx, int dy, int dz) {
        return ((dz + R) * Side + (dy + R)) * Side + (dx + R);
    };

    for (const auto& e : emitters) {
        const auto& emission = e.emission;
        const float limit = std::min<float>(emission.radius, float(R));
        const bool far = emission.isFar();
        // Adds this emitter's light at distance d to a target cell.
        auto contribute = [&](int dx, int dy, int dz, float d, bool origin) {
            float value = emission.attenuation(d);
            if (emission.cone && !origin) {
                const float len = std::sqrt(float(dx * dx + dy * dy + dz * dz));
                value *= emission.coneFactor({dx / len, dy / len, dz / len},
                                             e.forward);
            }
            // Far lights hand over to the per-pixel term (which fades in
            // over the same band) at the near-field edge.
            if (far) value *= 1.f - smoothstep(R - 4.f, float(R), d);
            const int cell = index(e.x + dx, e.y + dy, e.z + dz);
            total[cell] += value;
            if (colored && value > 0) {
                weight[cell] += value;
                co[cell] += value * (e.chroma[0] - 128);
                cg[cell] += value * (e.chroma[1] - 128);
            }
        };
        if (far) {
            // Far lights are direct light, like their shadow maps: a cell is
            // lit when the straight line from the light reaches it, so the
            // near field and the per-pixel term agree where they hand over.
            directLight(e, limit, opacity, contribute);
            continue;
        }
        std::fill(cost.begin(), cost.end(), uint8_t(255));
        // Effective distance: straight line plus the path's excess over the
        // Manhattan distance (detours and translucent penalties). It never
        // decreases along a path, so pruning beyond `limit` is exact.
        auto effective = [](int dx, int dy, int dz, int pathCost) {
            const float straight =
                std::sqrt(float(dx * dx + dy * dy + dz * dz));
            const int manhattan = std::abs(dx) + std::abs(dy) + std::abs(dz);
            return straight + float(pathCost - manhattan);
        };
        cost[box(0, 0, 0)] = 0;
        buckets[0].push_back(box(0, 0, 0));
        for (int k = 0; k <= MaxCost; ++k) {
            auto& bucket = buckets[k];
            for (size_t b = 0; b < bucket.size(); ++b) {
                const int at = bucket[b];
                if (cost[at] != k) continue;
                const int dx = at % Side - R, dy = (at / Side) % Side - R,
                          dz = at / (Side * Side) - R;
                const int x = e.x + dx, y = e.y + dy, z = e.z + dz;
                const bool origin = dx == 0 && dy == 0 && dz == 0;
                const auto own = opacity(x, y, z);
                // A lamp block keeps its own cell dark (it is opaque); an
                // entity light in open air lights its cell fully.
                if ((!origin || !own.solidOpaque()) && x >= 0 && y >= 0 &&
                    z >= 0 && x < Chunk::SIZE_X && y < Chunk::SIZE_Y &&
                    z < Chunk::SIZE_Z) {
                    contribute(dx, dy, dz, effective(dx, dy, dz, k), origin);
                }
                // Opaque tiles receive light on their faces but pass none on.
                if (!origin && own.solidOpaque()) continue;
                for (int f = 0; f < 6; ++f) {
                    const auto& s = Steps[f];
                    // A spotlight leaves its tile only through faces of its
                    // front hemisphere: one facing a wall lights nothing.
                    if (origin && emission.cone &&
                        s[0] * e.forward[0] + s[1] * e.forward[1] +
                                s[2] * e.forward[2] <=
                            1e-4f)
                        continue;
                    const int nx = dx + s[0], ny = dy + s[1], nz = dz + s[2];
                    if (std::abs(nx) > R || std::abs(ny) > R ||
                        std::abs(nz) > R)
                        continue;
                    const int n = box(nx, ny, nz);
                    if (cost[n] <= k + 1) continue;
                    const auto adjacent = opacity(e.x + nx, e.y + ny, e.z + nz);
                    const int loss = voxel_light::spreadLoss(
                        origin ? voxel_light::Cell{} : own, adjacent, Face(f));
                    if (loss >= voxel_light::Opaque) continue;
                    const int next = k + std::max(1, loss);
                    if (next > MaxCost || cost[n] <= next) continue;
                    if (effective(nx, ny, nz, next) >= limit) continue;
                    cost[n] = uint8_t(next);
                    buckets[next].push_back(n);
                }
            }
            bucket.clear();
        }
    }

    for (int i = 0; i < Cells; ++i)
        result.light[i] =
            uint8_t(std::clamp(int(std::lround(total[i] * 15.f)), 0, 15));

    if (colored) {
        bool any = false;
        auto chroma = std::make_unique<Chroma>();
        for (int i = 0; i < Cells; ++i) {
            uint8_t a = 128, b = 128;
            if (weight[i] > 0 && result.light[i] > 0) {
                a = uint8_t(
                    std::clamp(std::lround(128 + co[i] / weight[i]), 1l, 255l));
                b = uint8_t(
                    std::clamp(std::lround(128 + cg[i] / weight[i]), 1l, 255l));
            }
            (*chroma)[i * 2] = a;
            (*chroma)[i * 2 + 1] = b;
            any |= a != 128 || b != 128;
        }
        if (any) result.chroma = std::move(chroma);
    }
    return result;
}

void BlockLightPropagator::publish(const ChunkCoord& coord,
                                   const std::array<uint8_t, Cells>& light,
                                   std::unique_ptr<Chroma> chroma) {
    bool changed = false;
    bool lit = false;
    chunks.withChunkLocked(coord, [&](Chunk& chunk) {
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int y = 0; y < Chunk::SIZE_Y; ++y)
                for (int x = 0; x < Chunk::SIZE_X; ++x) {
                    auto& level = chunk.tiles[z][y][x].lightLevel;
                    const auto value = light[index(x, y, z)];
                    changed |= level.artificial_light != value;
                    level.artificial_light = value;
                    lit |= value != 0;
                }
    });
    const auto it = chromas.find(coord);
    const Chroma* before = it == chromas.end() ? nullptr : it->second.get();
    if (bool(before) != bool(chroma) || (before && *before != *chroma))
        changed = true;
    if (chroma)
        chromas[coord] = std::move(chroma);
    else if (it != chromas.end())
        chromas.erase(it);
    if (auto s = states.find(coord); s != states.end()) s->second.lit = lit;
    // Light reaches the GPU through light volumes; no remesh.
    if (changed) chunks.markLightChanged(coord);
}

void BlockLightPropagator::collect() {
    ANYM_PROFILE_ZONE_NAMED("Block light/Collect jobs");
    using namespace std::chrono_literals;
    for (size_t i = 0; i < jobs.size();) {
        if (jobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto future = std::move(jobs[i].future);
        const auto coord = jobs[i].coord;
        jobs.erase(jobs.begin() + i);
        Result result;
        try {
            result = future.get();
        } catch (...) {
            invalidateChunk(coord);
            throw;
        }
        const auto it = states.find(coord);
        if (it == states.end() || it->second.revision != result.revision)
            continue;
        publish(coord, result.light, std::move(result.chroma));
    }
}

void BlockLightPropagator::update() {
    ANYM_PROFILE_ZONE_NAMED("Block light/Update");
    pending.setTopology(chunks.topology());
    pending.setPeriodX(chunks.wrap().tiles);
    for (const auto& coord : rescans) {
        auto it = states.find(coord);
        if (it == states.end()) continue;
        const bool had = hasEmitters(coord);
        it->second.inputs = scan(coord);
        reconcileAround(coord);
        invalidateAround(coord, had || hasEmitters(coord));
    }
    rescans.clear();
    collect();

    const auto started = std::chrono::steady_clock::now();
    const size_t capacity = std::clamp<size_t>(pool.get_thread_count(), 1, 8);
    for (const auto& coord : pending.ordered(focus, false)) {
        if (jobs.size() >= capacity ||
            std::chrono::steady_clock::now() - started >=
                std::chrono::milliseconds(2))
            break;
        if (std::any_of(jobs.begin(), jobs.end(),
                        [&](const Job& job) { return job.coord == coord; }))
            continue;  // rescheduled after the running job finishes
        auto it = states.find(coord);
        if (it == states.end() || !it->second.inputs) {
            pending.erase(coord);
            continue;
        }
        bool sources = entityLightsNear(coord);
        for (int dz = -1; dz <= 1 && !sources; ++dz)
            for (int dy = -1; dy <= 1 && !sources; ++dy)
                for (int dx = -1; dx <= 1 && !sources; ++dx) {
                    ChunkCoord n;
                    sources = offset(coord, dx, dy, dz, n) && hasEmitters(n);
                }
        pending.erase(coord);
        if (!sources) {
            // Nothing can light it: clear stale light without a job.
            if (it->second.lit || chromas.contains(coord))
                publish(coord, {}, nullptr);
            continue;
        }
        auto input = snapshot(coord);
        // Below meshing and sunlight: block light refines a drawn chunk.
        auto future = pool.submit_task(
            [input = std::move(input)]() mutable {
                return compute(std::move(input));
            },
            BS::pr::normal);
        jobs.push_back({coord, std::move(future)});
    }
    ANYM_PROFILE_PLOT("Block light/Pending chunks", int64_t(pending.size()));
    ANYM_PROFILE_PLOT("Block light/Jobs", int64_t(jobs.size()));
}
