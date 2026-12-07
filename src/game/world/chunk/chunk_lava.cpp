#include <algorithm>
#include <cmath>

#include "core/profiling.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/editing/world_editor.hpp"
#include "world/placeables/full_cell_overlay.hpp"

namespace {
// The generated vent lies within 8 m of the summit centre, which is
// jittered by at most 2 m from the centre of its owning region.
constexpr int VentSurveyRadius = 10;
constexpr size_t WorkPerUpdate = 32;
constexpr size_t ProjectionsPerUpdate = 12;

ChunkCoord slabOf(TilePos p) {
    return {unsigned(p.x / Chunk::SIZE_X), unsigned(p.y / Chunk::SIZE_Y),
            unsigned(p.z / Chunk::SIZE_Z)};
}

TilePos centerOf(uint64_t owner) {
    return {
        int(owner >> 32) * TerrainTuning::RegionX + TerrainTuning::RegionX / 2,
        0,
        int(uint32_t(owner)) * TerrainTuning::RegionZ +
            TerrainTuning::RegionZ / 2};
}

int flatFloor(const SolidCellSnapshot& cell) {
    if (!cell.hasSolid()) return 0;
    const auto geometry = cell.geometry();
    const float top = geometry.supportHeight({0, 0}, {1, 1}).value_or(1);
    // A flat foundation can share a tile with lava and support an exact
    // basalt layer. Other terrain shapes bound the front at their faces.
    if (geometry.freeVolumeBelow(top) > 1e-5) return LavaFlow::Full;
    return int(std::ceil(top * LavaFlow::Full - 1e-5f));
}
}  // namespace

TilePos ChunkManager::canonicalLava(TilePos p) const {
    p.x = int(wrap().wrapTile(p.x));
    p.z = canonicalTileZ(p.z);
    return p;
}

uint64_t ChunkManager::generatedLavaOwner(TilePos p) const {
    const auto* c = waterColumnAt(p);
    return c && p.y > c->surface_y && p.y <= c->lavaTopY ? c->lavaOwner : 0;
}

void ChunkManager::defineCrater(uint64_t owner) {
    auto& lava = reservoirs()->lava;
    if (lava.crater(owner) || terrainWorld.regions.empty() || !soilAssets)
        return;
    const auto center = centerOf(owner);
    const int x0 = (center.x - VentSurveyRadius) / Chunk::SIZE_X;
    const int x1 = (center.x + VentSurveyRadius) / Chunk::SIZE_X;
    const int z0 = (center.z - VentSurveyRadius) / Chunk::SIZE_Z;
    const int z1 = (center.z + VentSurveyRadius) / Chunk::SIZE_Z;
    const Vec2u region{unsigned(owner >> 32), unsigned(owner)};
    const TerrainSampler sampler(terrainNeighborhood(region));
    std::map<int, int> area;
    for (int cz = z0; cz <= z1; ++cz)
        for (int cx = x0; cx <= x1; ++cx) {
            const auto it = columnInputs.find((uint64_t(cx) << 32) | cz);
            const auto cached =
                it != columnInputs.end() ? it->second.data : nullptr;
            const auto columns =
                cached ? cached
                       : std::make_shared<const ChunkColumnInputs>(
                             sampler.columns(cx, cz));
            for (const auto& c : columns->columns)
                if (c.lavaOwner == owner && c.lavaTopY >= 0)
                    for (int y = c.surface_y + 1; y <= c.lavaTopY; ++y)
                        ++area[y];
        }
    lava.define(owner, std::move(area));
}

void ChunkManager::queueLavaProjection(ChunkCoord slab) {
    if (queuedLavaProjection.insert(slab).second)
        lavaProjection.push_back(slab);
}

void ChunkManager::dirtyCrater(uint64_t owner) {
    const auto* body = reservoirs()->lava.crater(owner);
    if (!body) return;
    const auto center = centerOf(owner);
    for (int cz = (center.z - VentSurveyRadius) / Chunk::SIZE_Z;
         cz <= (center.z + VentSurveyRadius) / Chunk::SIZE_Z; ++cz)
        for (int cx = (center.x - VentSurveyRadius) / Chunk::SIZE_X;
             cx <= (center.x + VentSurveyRadius) / Chunk::SIZE_X; ++cx)
            for (int cy = body->area.begin()->first / Chunk::SIZE_Y;
                 cy <= body->area.rbegin()->first / Chunk::SIZE_Y; ++cy) {
                const ChunkCoord slab{unsigned(cx), unsigned(cy), unsigned(cz)};
                if (isReady(slab)) queueLavaProjection(slab);
            }
}

void ChunkManager::trackLavaEdit(TilePos pos) {
    auto& lava = reservoirs()->lava;
    const uint64_t now = std::max(lavaStep, reservoirs()->step());
    lava.wake(pos, now);
    if (const auto owner = generatedLavaOwner(pos)) {
        const auto* tile = tileAt(pos.x, pos.y, pos.z);
        if (tile && tile->isSolid()) {
            defineCrater(owner);
            if (lava.excludeCrater(owner, pos)) dirtyCrater(owner);
        }
    }
    for (const auto d : LavaFlow::Neighbors) {
        const auto source =
            canonicalLava({pos.x + d.x, pos.y + d.y, pos.z + d.z});
        lava.wake(source, now);
        if (d.y < 0) continue;
        auto owner = generatedLavaOwner(source);
        // A cut can touch a column whose slab has not been requested yet.
        // Its generated owner is enough to record the mouth; the solver
        // still waits for real geometry on both sides.
        if (!owner && !waterColumnAt(source) && soilAssets && source.x >= 0 &&
            source.z >= 0 && source.y > 0 && !terrainWorld.regions.empty()) {
            const Vec2u region{unsigned(source.x / TerrainTuning::RegionX),
                               unsigned(source.z / TerrainTuning::RegionZ)};
            if (region.x < unsigned(terrainWorld.width) &&
                region.y < unsigned(terrainWorld.height) &&
                terrainWorld.regions[region.y * terrainWorld.width + region.x]
                    .hasFeature(FeatureMask::VOLCANO)) {
                const TerrainSampler sampler(terrainNeighborhood(region));
                const auto shape = sampler.volcanoAt(source.x, source.z);
                if (shape.lavaTopY >= source.y &&
                    source.y > sampler.sample(source.x, source.z).surface_y)
                    owner = shape.owner;
            }
        }
        if (!owner || !lavaCapacity(pos).value_or(0)) continue;
        defineCrater(owner);
        lava.connect(owner, source, pos, now);
    }
}

void ChunkManager::resumeLava(ChunkCoord coord) {
    if (!reservoirs() || !reservoirs()->lava.revision()) return;
    const TilePos lo{int(coord.x) * Chunk::SIZE_X - 1,
                     int(coord.y) * Chunk::SIZE_Y - 1,
                     int(coord.z) * Chunk::SIZE_Z - 1};
    const TilePos hi{lo.x + Chunk::SIZE_X + 1, lo.y + Chunk::SIZE_Y + 1,
                     lo.z + Chunk::SIZE_Z + 1};
    const auto worldWrap = wrap();
    for (int x : {0, -worldWrap.tiles, worldWrap.tiles}) {
        if (x && (lo.x + x >= worldWrap.tiles || hi.x + x < 0)) continue;
        for (int z : {0, -worldWrap.depth, worldWrap.depth}) {
            if (z && (lo.z + z >= worldWrap.depth || hi.z + z < 0)) continue;
            reservoirs()->lava.wakeBox(
                {lo.x + x, lo.y, lo.z + z}, {hi.x + x, hi.y, hi.z + z},
                std::max(lavaStep, reservoirs()->step()));
            if (!worldWrap.depth) break;
        }
        if (!worldWrap.tiles) break;
    }
}

std::optional<int> ChunkManager::lavaCapacity(TilePos pos) {
    if (pos.x < 0 || pos.z < 0 || pos.y < 0 || pos.y >= WORLD_HEIGHT_Y)
        return 0;
    if (fullCellAt(pos.x, pos.y, pos.z)) return 0;
    const auto* tile = tileAt(pos.x, pos.y, pos.z);
    if (!tile) return std::nullopt;
    const auto environment = environmentFor(slabOf(pos));
    if (environment && environment->contains(Chunk::cell(
                           pos.x % Chunk::SIZE_X, pos.y % Chunk::SIZE_Y,
                           pos.z % Chunk::SIZE_Z)))
        return 0;
    if (!tile->isSolid()) return LavaFlow::Full;
    const auto cell = solidCellAt(pos);
    return cell ? LavaFlow::Full - flatFloor(cell->cell) : 0;
}

void ChunkManager::projectLava(Chunk& chunk, ChunkCoord coord,
                               const ChunkColumnInputs* columns, bool dirty) {
    const auto& lava = reservoirs()->lava;
    const TilePos base{int(coord.x) * Chunk::SIZE_X,
                       int(coord.y) * Chunk::SIZE_Y,
                       int(coord.z) * Chunk::SIZE_Z};
    if (!dirty && !lava.touchesSlab(base) &&
        (!columns || std::ranges::none_of(columns->columns, [&](const auto& c) {
            return c.lavaOwner && c.lavaTopY >= base.y &&
                   c.surface_y + 1 < base.y + Chunk::SIZE_Y;
        })))
        return;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const auto* c =
                columns ? &columns->columns[z * Chunk::SIZE_X + x] : nullptr;
            const auto* body = c ? lava.crater(c->lavaOwner) : nullptr;
            for (int y = 0; y < Chunk::SIZE_Y; ++y) {
                const TilePos pos{base.x + x, base.y + y, base.z + z};
                auto& tile = chunk.tiles[z][y][x];
                int fill = lava.local(pos);
                if (!fill && c && c->lavaOwner && pos.y > c->surface_y &&
                    pos.y <= c->lavaTopY && !tile.isSolid())
                    fill = body ? body->fill(pos) : LavaFlow::Full;
                if (fill && tile.isSolid()) {
                    const int floor =
                        flatFloor(chunk.solidCellAt(Chunk::cell(x, y, z)));
                    fill = floor < LavaFlow::Full
                               ? std::min(LavaFlow::Full, floor + fill)
                               : 0;
                }
                if (tile.liquid == LiquidType::Water) continue;
                if (!fill && tile.liquid != LiquidType::Lava) continue;
                tile.liquid = fill ? LiquidType::Lava : LiquidType::None;
                tile.liquidLevel = uint8_t(fill);
                tile.waterOrigin =
                    fill ? WaterOrigin::Reservoir : WaterOrigin::Independent;
            }
        }
}

void ChunkManager::advanceLava(uint64_t targetStep, WorldEditor& editor) {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Volcanic flow");
    if (!reservoirs()) return;
    lavaStep = targetStep;
    auto& lava = reservoirs()->lava;
    std::vector<BlockChange> solidified;
    std::unordered_set<ChunkCoord> rockSlabs;
    std::set<TilePos, TilePosLess> inundated;
    LavaFlow::Access access{
        .canonical = [this](TilePos p) { return canonicalLava(p); },
        .capacity = [this](TilePos p) { return lavaCapacity(p); },
        .water =
            [this](TilePos p) {
                const auto* tile = tileAt(p.x, p.y, p.z);
                return tile && tile->liquid == LiquidType::Water;
            },
        .craterCell =
            [this, &lava](TilePos p) {
                const auto owner = generatedLavaOwner(p);
                const auto* body = lava.crater(owner);
                return owner &&
                       (!body || !body->excluded.contains(LavaFlow::key(p)));
            },
        .opening =
            [this](TilePos from, TilePos to) {
                static const auto open = fluid::Profile::open();
                const auto profile =
                    [&](TilePos pos) -> std::optional<fluid::Profile> {
                    const auto* tile = tileAt(pos.x, pos.y, pos.z);
                    if (!tile || !tile->isSolid()) return std::nullopt;
                    const auto cell = solidCellAt(pos);
                    return cell ? std::optional(fluid::Profile::make(
                                      cell->cell.geometry()))
                                : std::nullopt;
                };
                const auto a = profile(from);
                const auto b = profile(to);
                const auto dx =
                    wrap().enabled()
                        ? WorldWrap::delta(to.x, from.x, wrap().tiles)
                        : to.x - from.x;
                const auto dz = wrap().deltaTileZ(to.z, from.z);
                if (std::abs(dx) + std::abs(dz) + std::abs(to.y - from.y) != 1)
                    return LavaFlow::Passage{};
                const auto face = to.y < from.y ? Face::NegY
                                  : dx > 0      ? Face::PosX
                                  : dx < 0      ? Face::NegX
                                  : dz > 0      ? Face::PosZ
                                                : Face::NegZ;
                const auto& source = a ? *a : open;
                const auto& target = b ? *b : open;
                const auto sill = fluid::sharedOpening(source, target, face);
                if (!sill) return LavaFlow::Passage{};
                if (from.y == to.y) {
                    const auto* tile = tileAt(to.x, to.y, to.z);
                    if (tile && tile->liquid == LiquidType::Water &&
                        WaterSurface::cellHeight(*tile) <= *sill)
                        return LavaFlow::Passage{};
                }
                const float area =
                    fluid::sharedOpeningArea(source, target, face);
                return LavaFlow::Passage{
                    int(std::ceil(*sill * LavaFlow::Full)),
                    int(std::lround(area * LavaFlow::Full))};
            },
        .solidify =
            [&](TilePos p, uint8_t volume) {
                if (!basaltBlockId) return false;
                const auto before = solidCellAt(p);
                if (!before || before->cell.environment) return false;
                auto pieces = before->cell.pieces();
                std::vector<CellPiece> replacement(pieces.begin(),
                                                   pieces.end());
                tile_geometry::PieceId id = 1;
                for (const auto& piece : replacement)
                    id = std::max(id, piece.geometry.id + 1);
                const auto floor = flatFloor(before->cell);
                if (floor + volume > LavaFlow::Full) return false;
                replacement.push_back({{id,
                                        basaltBlockId,
                                        {},
                                        {0, float(floor) / LavaFlow::Full, 0},
                                        tile_geometry::PieceFill::BelowProfile,
                                        float(volume) / LavaFlow::Full},
                                       {PieceOrigin::Player}});
                if (setCellPieces(p, before->revision, replacement, true) !=
                    CellPieceEdit::Applied)
                    return false;
                const auto after = cellAt(p.x, p.y, p.z).value();
                solidified.push_back({p, before->cell.base.tile, after.tile,
                                      false, before->cell.base.shape,
                                      after.shape, true});
                rockSlabs.insert(slabOf(p));
                return true;
            },
        .changed =
            [&](TilePos p, bool firstWet) {
                queueLavaProjection(slabOf(p));
                if (firstWet) inundated.insert(p);
            },
        .craterChanged = [this](uint64_t owner) { dirtyCrater(owner); }};
    lava.advance(targetStep, WorkPerUpdate, access);
    editor.publishStructureChanges(solidified);
    std::unordered_set<ChunkCoord> remesh;
    for (size_t i = 0; i < ProjectionsPerUpdate && !lavaProjection.empty();
         ++i) {
        const auto coord = lavaProjection.front();
        lavaProjection.pop_front();
        queuedLavaProjection.erase(coord);
        const auto column =
            columnInputs.find((uint64_t{coord.x} << 32) | coord.z);
        if (!withChunkLocked(coord, [&](Chunk& chunk) {
                projectLava(chunk, coord,
                            column == columnInputs.end()
                                ? nullptr
                                : column->second.data.get(),
                            true);
            }))
            continue;
        if (!rockSlabs.contains(coord)) remesh.insert(coord);
        for (const auto d : LavaFlow::Neighbors) {
            const auto x = wrap().wrapChunk(int64_t(coord.x) + d.x);
            const auto y = int64_t(coord.y) + d.y;
            const auto z = canonicalChunkZ(int64_t(coord.z) + d.z);
            if (x >= 0 && y >= 0 && z >= 0)
                remesh.insert({unsigned(x), unsigned(y), unsigned(z)});
        }
    }
    for (const auto slab : remesh) markDirty(slab, true, true);
    if (!inundated.empty()) {
        const std::vector<TilePos> tiles(inundated.begin(), inundated.end());
        editor.scorchFlora(tiles);
        lavaInundated.emit(tiles);
    }
}
