#include <algorithm>
#include <array>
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

int flatFloor(const tile_geometry::CellGeometry& geometry) {
    const float top = geometry.supportHeight({0, 0}, {1, 1}).value_or(1);
    // A flat foundation can share a tile with lava and support an exact
    // basalt layer. Other terrain shapes bound the front at their faces.
    if (geometry.freeVolumeBelow(top) > 1e-5) return LavaFlow::Full;
    return int(std::ceil(top * LavaFlow::Full - 1e-5f));
}

int flatFloor(const SolidCellSnapshot& cell) {
    return cell.hasSolid() ? flatFloor(cell.geometry()) : 0;
}
}  // namespace

TilePos ChunkManager::canonicalLava(TilePos p) const {
    return topology().canonicalTile(p.x, p.z, p.y).canonical;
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
                    .hasOperation(TerrainOp::Cone)) {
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

std::optional<int> ChunkManager::lavaCapacity(
    TilePos pos, const tile_geometry::CellGeometry* geometry,
    std::optional<int>* floor) {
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
    if (geometry) {
        if (!floor) return LavaFlow::Full - flatFloor(*geometry);
        if (!*floor) *floor = flatFloor(*geometry);
        return LavaFlow::Full - **floor;
    }
    const auto cell = solidCellAt(pos);
    return cell ? LavaFlow::Full - flatFloor(cell->cell) : 0;
}

bool ChunkManager::projectLava(Chunk& chunk, ChunkCoord coord,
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
        return false;

    // Desired fill per local cell. Generated crater lava is written from
    // the column inputs; mobile deposits and mouths come from the ledger.
    // The old loop probed `lava.local` for every cell of every projected
    // slab, which made a lava front the largest main-thread cost at an
    // accelerated clock.
    std::array<uint8_t, Chunk::SIZE_X * Chunk::SIZE_Y * Chunk::SIZE_Z>
        desired{};
    const auto index = [](int x, int y, int z) {
        return size_t((z * Chunk::SIZE_Y + y) * Chunk::SIZE_X + x);
    };
    if (columns) {
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                const auto& c = columns->columns[z * Chunk::SIZE_X + x];
                if (!c.lavaOwner) continue;
                const int y0 = std::max(0, c.surface_y + 1 - base.y);
                const int y1 = std::min(Chunk::SIZE_Y, c.lavaTopY + 1 - base.y);
                if (y0 >= y1) continue;
                const auto* body = lava.crater(c.lavaOwner);
                // The head is per column, not per cell (fill() used to scan
                // the crater bands for every tile of every projected slab).
                const int head = body ? body->head() : LavaFlow::Full;
                if (head <= 0) continue;
                for (int y = y0; y < y1; ++y) {
                    if (chunk.tiles[z][y][x].isSolid()) continue;
                    const int cellY = base.y + y;
                    if (body && head <= cellY * LavaFlow::Full) continue;
                    const TilePos pos{base.x + x, cellY, base.z + z};
                    const int fill =
                        body ? body->fillAt(pos, head) : LavaFlow::Full;
                    if (fill) desired[index(x, y, z)] = uint8_t(fill);
                }
            }
    }
    const LavaFlow::PosKey slabKey{
        base.x / Chunk::SIZE_X, base.y / Chunk::SIZE_Y, base.z / Chunk::SIZE_Z};
    if (const auto* tracked = lava.trackedInSlab(slabKey))
        for (const auto& key : *tracked) {
            const auto [px, py, pz] = key;
            const int x = px - base.x, y = py - base.y, z = pz - base.z;
            if (x < 0 || y < 0 || z < 0 || x >= Chunk::SIZE_X ||
                y >= Chunk::SIZE_Y || z >= Chunk::SIZE_Z)
                continue;
            const int fill = lava.local({px, py, pz});
            if (fill) desired[index(x, y, z)] = uint8_t(fill);
        }

    bool changed = false;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                auto& tile = chunk.tiles[z][y][x];
                if (tile.liquid == LiquidType::Water) continue;
                int fill = desired[index(x, y, z)];
                if (fill && tile.isSolid()) {
                    const int floor =
                        flatFloor(chunk.solidCellAt(Chunk::cell(x, y, z)));
                    fill = floor < LavaFlow::Full
                               ? std::min(LavaFlow::Full, floor + fill)
                               : 0;
                }
                const bool wasLava = tile.liquid == LiquidType::Lava;
                if (!fill) {
                    if (!wasLava) continue;
                    tile.liquid = LiquidType::None;
                    tile.liquidLevel = 0;
                    tile.waterOrigin = WaterOrigin::Independent;
                    changed = true;
                    continue;
                }
                if (wasLava && tile.liquidLevel == uint8_t(fill)) continue;
                tile.liquid = LiquidType::Lava;
                tile.liquidLevel = uint8_t(fill);
                tile.waterOrigin = WaterOrigin::Reservoir;
                changed = true;
            }
    return changed;
}

void ChunkManager::advanceLava(uint64_t targetStep, WorldEditor& editor) {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Volcanic flow");
    if (!reservoirs()) return;
    lavaStep = targetStep;
    auto& lava = reservoirs()->lava;
    std::vector<BlockChange> solidified;
    std::unordered_set<ChunkCoord> rockSlabs;
    std::set<TilePos, TilePosLess> inundated;
    std::vector<ReservoirChange::Transfer> transfers;
    // Lava only needs each solid cell's face openings and flat floor. Cache
    // the geometry once per update: the ledger asks for the same crust cell
    // from both `capacity` and `opening`, and Profile::make sampled 65
    // volume buckets per request.
    struct CachedCell {
        std::optional<tile_geometry::CellGeometry> geometry;
        std::array<std::optional<fluid::FaceOpening>, 6> faces;
        std::optional<int> floor;
        std::optional<int> capacity;
        bool capacityCached = false;
    };
    std::unordered_map<TilePos, CachedCell> cells;
    const auto load = [&](TilePos p, CachedCell& entry) {
        const auto cell = solidCellAt(p);
        if (cell && cell->cell.hasSolid())
            entry.geometry = cell->cell.geometry();
    };
    const auto faceOf = [&](TilePos p, Face face) -> fluid::FaceOpening {
        auto [it, inserted] = cells.try_emplace(p);
        auto& entry = it->second;
        if (inserted) load(p, entry);
        auto& slot = entry.faces[size_t(uint8_t(face))];
        if (!slot)
            slot = entry.geometry ? fluid::faceOpening(*entry.geometry, face)
                                  : fluid::openFace();
        return *slot;
    };
    const auto surfaceTopology = topology();
    LavaFlow::Access access{
        .canonical = [this](TilePos p) { return canonicalLava(p); },
        .capacity = [this, &cells, &load](TilePos p) -> std::optional<int> {
            p = canonicalLava(p);
            auto [it, inserted] = cells.try_emplace(p);
            auto& entry = it->second;
            if (!entry.capacityCached) {
                if (inserted) load(p, entry);
                entry.capacity =
                    lavaCapacity(p, entry.geometry ? &*entry.geometry : nullptr,
                                 &entry.floor);
                entry.capacityCached = true;
            }
            return entry.capacity;
        },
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
            [this, &faceOf, &surfaceTopology](TilePos from, TilePos to) {
                const auto image =
                    surfaceTopology.nearestTileImage(to, from.x, from.z);
                const int dx = image.unwrapped.x - from.x;
                const int dz = image.unwrapped.z - from.z;
                const int dy = to.y - from.y;
                if (std::abs(dx) + std::abs(dz) + std::abs(dy) != 1)
                    return LavaFlow::Passage{};
                const auto face = dy < 0   ? Face::NegY
                                  : dy > 0 ? Face::PosY
                                  : dx > 0 ? Face::PosX
                                  : dx < 0 ? Face::NegX
                                  : dz > 0 ? Face::PosZ
                                           : Face::NegZ;
                const auto source = faceOf(canonicalLava(from), face);
                const auto targetFace =
                    !dy && image.turn == SurfaceTurn::Rotate180
                        ? face
                        : fluid::oppositeFace(face);
                const auto target = faceOf(canonicalLava(to), targetFace);
                const auto sill = fluid::sharedOpening(source, target);
                if (!sill) return LavaFlow::Passage{};
                if (from.y == to.y) {
                    const auto* tile = tileAt(to.x, to.y, to.z);
                    if (tile && tile->liquid == LiquidType::Water &&
                        WaterSurface::cellHeight(*tile) <= *sill)
                        return LavaFlow::Passage{};
                }
                const float area = fluid::sharedOpeningArea(source, target);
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
                cells.erase(canonicalLava(p));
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
        .craterChanged = [this](uint64_t owner) { dirtyCrater(owner); },
        .transferred =
            [&](TilePos from, TilePos to, uint8_t units) {
                transfers.push_back({from, to, units});
            }};
    size_t processed = 0;
    {
        ANYM_PROFILE_ZONE_NAMED("Chunks/Lava ledger");
        processed = lava.advance(targetStep, WorkPerUpdate, access);
    }
    recordLiquidMotion(transfers, LiquidType::Lava);
    ANYM_PROFILE_PLOT("Chunks/Lava events", int64_t(processed));
    {
        ANYM_PROFILE_ZONE_NAMED("Chunks/Lava edits");
        editor.publishStructureChanges(solidified);
    }
    std::unordered_set<ChunkCoord> remesh;
    {
        ANYM_PROFILE_ZONE_NAMED("Chunks/Lava projections");
        for (size_t i = 0; i < ProjectionsPerUpdate && !lavaProjection.empty();
             ++i) {
            const auto coord = lavaProjection.front();
            lavaProjection.pop_front();
            queuedLavaProjection.erase(coord);
            const auto column =
                columnInputs.find((uint64_t{coord.x} << 32) | coord.z);
            bool changed = false;
            if (!withChunkLocked(coord, [&](Chunk& chunk) {
                    changed = projectLava(chunk, coord,
                                          column == columnInputs.end()
                                              ? nullptr
                                              : column->second.data.get(),
                                          true);
                }))
                continue;
            if (!changed) continue;
            markLightChanged(coord);
            waterChanged.emit(coord);
            if (!rockSlabs.contains(coord)) remesh.insert(coord);
            for (const auto d : LavaFlow::Neighbors) {
                const auto y = int64_t(coord.y) + d.y;
                if (y < 0 || y >= Y_CHUNKS) continue;
                const auto neighbor = surfaceTopology.canonicalChunk(
                    int64_t(coord.x) + d.x, y, int64_t(coord.z) + d.z);
                if (surfaceTopology.enabled() &&
                    neighbor.canonical.z >= unsigned(surfaceTopology.chunksZ()))
                    continue;
                remesh.insert(neighbor.canonical);
                if (!d.y) {
                    // Ledge and landing may straddle both slab boundaries.
                    for (int dy : {-1, 1}) {
                        if (y + dy < 0 || y + dy >= Y_CHUNKS) continue;
                        auto diagonal = neighbor.canonical;
                        diagonal.y = unsigned(y + dy);
                        remesh.insert(diagonal);
                    }
                }
            }
        }
    }
    for (const auto slab : remesh) markDirty(slab, true, true);
    if (!inundated.empty()) {
        const std::vector<TilePos> tiles(inundated.begin(), inundated.end());
        editor.scorchFlora(tiles);
        lavaInundated.emit(tiles);
    }
}
