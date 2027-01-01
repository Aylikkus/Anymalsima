#include "world/editing/world_editor.hpp"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

struct WorldEditor::Pending {
    std::unordered_set<ChunkCoord> modified;
    // Plants to remove, by chunk: indices into that chunk's layer.
    std::unordered_map<ChunkCoord, std::vector<size_t>> plants;
    std::unordered_set<ChunkCoord> remesh;
    std::unordered_set<uint64_t> columns;
    std::vector<BlockChange> changes;
};

WorldEditor::WorldEditor(ChunkManager& chunks, SunLightPropagator* sunlight,
                         const DataStorage<Block>& blocks)
    : chunks(chunks), sunlight(sunlight), blocks(blocks) {}

EditStatus WorldEditor::placeBlock(TilePos pos, uint8_t block,
                                   TileShape shape) {
    return apply(EditRequest{
        .pos = pos, .mode = EditMode::Place, .block = block, .shape = shape});
}
EditStatus WorldEditor::removeBlock(TilePos pos, Vec3 struckFace) {
    return apply(EditRequest{
        .pos = pos, .mode = EditMode::Remove, .struckFace = struckFace});
}
EditStatus WorldEditor::setBlock(TilePos pos, uint8_t block, TileShape shape) {
    return apply(EditRequest{
        .pos = pos, .mode = EditMode::Replace, .block = block, .shape = shape});
}

EditStatus WorldEditor::apply(const EditRequest& request) {
    Pending pending;
    const auto status = applyOne(request, pending);
    commit(pending);
    return status;
}

std::vector<EditStatus> WorldEditor::apply(
    std::span<const EditRequest> requests) {
    Pending pending;
    std::vector<EditStatus> result;
    result.reserve(requests.size());
    for (const auto& request : requests)
        result.push_back(applyOne(request, pending));
    commit(pending);
    return result;
}

template <typename F>
void WorldEditor::forPlantsNear(int64_t x, int y, int64_t z, F&& fn) {
    const auto& table = chunks.floraSpecies();
    if (table.empty()) return;
    const auto wrap = chunks.wrap();
    // Footprints reach one chunk sideways at most; plants stand on anchors
    // up to the tallest species below the tile.
    const int64_t cx = x / Chunk::SIZE_X, cz = z / Chunk::SIZE_Z;
    const int lowY = std::max(0, (y - table.maxHeight() - 1) / Chunk::SIZE_Y);
    for (int64_t dz = -1; dz <= 1; ++dz)
        for (int64_t dx = -1; dx <= 1; ++dx) {
            const int64_t nx = wrap.wrapChunk(cx + dx);
            int64_t nz = cz + dz;
            if (wrap.wrapsZ()) nz = wrap.wrapChunkZ(nz);
            if (nx < 0 || nz < 0) continue;
            for (int ny = lowY; ny <= y / Chunk::SIZE_Y; ++ny) {
                const ChunkCoord coord{unsigned(nx), unsigned(ny),
                                       unsigned(nz)};
                const auto layer = chunks.flora(coord);
                if (!layer) continue;
                for (size_t i = 0; i < layer->instances.size(); ++i) {
                    const auto& p = layer->instances[i];
                    const auto* rule = table.find(p.species);
                    if (!rule) continue;
                    auto volume = floraVolume(p, coord, *rule);
                    // Compare in the edited tile's frame across both seams.
                    volume.minX = x + wrap.deltaTile(volume.minX, x);
                    if (wrap.wrapsZ())
                        volume.minZ = z + wrap.deltaTileZ(volume.minZ, z);
                    fn(coord, i, p, volume, *rule);
                }
            }
        }
}

CellPieceEdit WorldEditor::checkPiecePlacement(TilePos pos,
                                               const SolidCellSnapshot& before,
                                               tile_geometry::TilePiece piece) {
    if (!piece.blockId || piece.blockId > blocks.items.size() ||
        (before.base.tile.isLiquid() &&
         before.base.tile.waterOrigin == WaterOrigin::Local))
        return CellPieceEdit::Invalid;
    if (before.pieces().size() >= Chunk::MaxPiecesPerCell)
        return CellPieceEdit::TooMany;
    auto geometry = before.geometry();
    const auto placement = geometry.tryAdd(piece);
    if (placement == tile_geometry::PiecePlacement::Overlap)
        return CellPieceEdit::Overlap;
    if (placement != tile_geometry::PiecePlacement::Added)
        return CellPieceEdit::Invalid;

    const auto image = chunks.topology().canonicalTile(pos.x, pos.z, pos.y);
    pos.x = image.canonical.x;
    pos.z = image.canonical.z;
    bool blocked = false;
    forPlantsNear(pos.x, pos.y, pos.z,
                  [&](const ChunkCoord&, size_t, const FloraInstance&,
                      const FloraVolume& volume, const FloraSpeciesRule& rule) {
                      blocked |= rule.blocksPlacement &&
                                 volume.contains(pos.x, pos.y, pos.z);
                  });
    return blocked ? CellPieceEdit::Blocked : CellPieceEdit::Applied;
}

CellPieceEdit WorldEditor::placePiece(TilePos pos, SolidCellRevision expected,
                                      tile_geometry::TilePiece piece) {
    return editPiece(pos, expected, piece.id, &piece);
}

CellPieceEdit WorldEditor::removePiece(TilePos pos, SolidCellRevision expected,
                                       tile_geometry::PieceId id,
                                       Vec3 struckFace) {
    return editPiece(pos, expected, id, nullptr, struckFace);
}

CellPieceEdit WorldEditor::editPiece(TilePos pos, SolidCellRevision expected,
                                     tile_geometry::PieceId id,
                                     const tile_geometry::TilePiece* placement,
                                     Vec3 struckFace) {
    const auto image = chunks.topology().canonicalTile(pos.x, pos.z, pos.y);
    pos.x = image.canonical.x;
    pos.z = image.canonical.z;
    const bool rotated = image.turn == SurfaceTurn::Rotate180;
    std::optional<tile_geometry::TilePiece> mirrored;
    if (rotated) {
        if (placement) {
            mirrored = placement->rotated180();
            placement = &*mirrored;
        }
        struckFace = {-struckFace.x, struckFace.y, -struckFace.z};
    }
    const auto before = chunks.solidCellAt(pos);
    if (!before) return CellPieceEdit::NotLoaded;
    if (before->revision != expected) return CellPieceEdit::Stale;
    const auto pieces = before->cell.pieces();
    std::vector<CellPiece> replacement(pieces.begin(), pieces.end());
    if (placement) {
        const auto result = checkPiecePlacement(pos, before->cell, *placement);
        if (result != CellPieceEdit::Applied) return result;
        replacement.push_back({*placement, {PieceOrigin::Player}});
    } else if (!std::erase_if(replacement, [&](const CellPiece& piece) {
                   return piece.geometry.id == id;
               })) {
        return before->cell.environment &&
                       before->cell.environment->hasPiece(id) &&
                       removeEnvironment && removeEnvironment(pos, id)
                   ? CellPieceEdit::Applied
                   : CellPieceEdit::Invalid;
    }
    const bool wasRoot = chunks.rootAt(pos.x, pos.y, pos.z) != nullptr;
    const auto result = chunks.setCellPieces(pos, expected, replacement, true);
    if (result != CellPieceEdit::Applied) return result;
    const auto after = chunks.cellAt(pos.x, pos.y, pos.z).value();
    Pending pending;
    recordChange({pos, before->cell.base.tile, after.tile, wasRoot,
                  before->cell.base.shape, after.shape, true, struckFace},
                 pending);
    commit(pending);
    return result;
}

void WorldEditor::publishStructureChanges(
    std::span<const BlockChange> changes) {
    Pending pending;
    for (const auto& change : changes) recordChange(change, pending);
    commit(pending);
}

EditStatus WorldEditor::applyOne(const EditRequest& request, Pending& pending) {
    // Both horizontal axes fold through the shape topology: a position just
    // past a seam edits the canonical tile in the caller's image frame.
    auto pos = request.pos;
    const auto image = chunks.topology().canonicalTile(pos.x, pos.z, pos.y);
    const bool rotated = image.turn == SurfaceTurn::Rotate180;
    pos.x = decltype(pos.x)(image.canonical.x);
    pos.z = decltype(pos.z)(image.canonical.z);
    const auto [x, y, z] = pos;
    if (x < 0 || y < 0 || z < 0) return EditStatus::NotLoaded;
    const auto shapeInCanonical = [&](TileShape shape) {
        return rotated ? shape.rotated(2) : shape;
    };
    const Vec3 struckFace =
        rotated ? Vec3{-request.struckFace.x, request.struckFace.y,
                       -request.struckFace.z}
                : request.struckFace;
    const bool placing = request.mode != EditMode::Remove && request.block;
    if (placing && request.block > blocks.items.size())
        return EditStatus::InvalidBlock;
    if (placing && request.mode == EditMode::Place && !request.fallingImpact) {
        bool blocked = false;
        forPlantsNear(
            x, y, z,
            [&](const ChunkCoord& coord, size_t index, const FloraInstance&,
                const FloraVolume& v, const FloraSpeciesRule& r) {
                if (!r.blocksPlacement || !v.contains(x, y, z)) return;
                const auto removed = pending.plants.find(coord);
                blocked |=
                    removed == pending.plants.end() ||
                    std::find(removed->second.begin(), removed->second.end(),
                              index) == removed->second.end();
            });
        if (blocked) return EditStatus::Blocked;
    }

    const ChunkCoord coord{unsigned(x / Chunk::SIZE_X),
                           unsigned(y / Chunk::SIZE_Y),
                           unsigned(z / Chunk::SIZE_Z)};
    const int lx = x % Chunk::SIZE_X, ly = y % Chunk::SIZE_Y,
              lz = z % Chunk::SIZE_Z;
    auto status = EditStatus::NotLoaded;
    BlockChange change{.pos = pos,
                       .struckFace = struckFace,
                       .fallingImpact = request.fallingImpact};
    chunks.withChunkLocked(coord, [&](Chunk& chunk) {
        Tile tile = chunk.tiles[lz][ly][lx];
        const auto cell = Chunk::cell(lx, ly, lz);
        change.before = tile;
        change.beforeShape = chunk.shapeAt(cell);
        change.wasRoot = chunk.rootAt(cell) != nullptr;
        if (request.treeGrowth && chunk.hasPieceEntry(cell)) {
            status = EditStatus::Blocked;
            return;
        }
        change.piecesChanged = chunk.hasPieceEntry(cell);
        switch (request.mode) {
            case EditMode::Place:
                if (tile.isSolid()) {
                    status = EditStatus::Occupied;
                    return;
                }
                break;
            case EditMode::Remove:
                if (!tile.isSolid()) {
                    status = EditStatus::Empty;
                    return;
                }
                break;
            case EditMode::Replace:
                break;
        }
        const uint8_t block =
            request.mode == EditMode::Remove ? 0 : request.block;
        if (request.previousWood &&
            (!request.treeGrowth || tile.block_id != request.previousWood ||
             !chunks.grownBlocks().test(tile.block_id) ||
             !chunks.grownBlocks().test(block) || chunk.rootEdited(cell))) {
            status = EditStatus::Blocked;
            return;
        }
        if (request.previousWood && request.rootOwner) {
            const auto* root = chunk.rootAt(cell);
            if (!root || root->owner != request.rootOwner) {
                status = EditStatus::Blocked;
                return;
            }
        }
        if (request.rootOwner && !request.previousWood &&
            (chunk.rootEdited(cell) || !tile.isSolid() || tile.isLiquid() ||
             chunks.grownBlocks().test(tile.block_id))) {
            status = EditStatus::Blocked;
            return;
        }
        if (request.treeGrowth && change.wasRoot &&
            !(request.rootOwner && request.previousWood)) {
            status = EditStatus::Blocked;
            return;
        }
        const TileShape shape =
            block ? shapeInCanonical(request.shape) : TileShape{};
        if (!chunk.hasCompoundAt(cell) && tile.block_id == block &&
            change.beforeShape == shape &&
            (block == 0 || tile.liquid == LiquidType::None)) {
            if (!request.treeGrowth && tile.isSolid() && !change.wasRoot &&
                chunk.markRootEdited(cell))
                pending.modified.insert(coord);
            status = EditStatus::Unchanged;
            return;
        }
        if (block && tile.waterOrigin == WaterOrigin::Local) {
            status = EditStatus::Blocked;
            return;
        }
        if (!request.treeGrowth) {
            const auto* baseline = chunks.structureBaseline(coord);
            if (baseline && baseline->pieces.contains(cell)) {
                const auto removed = chunk.structurePieceRemovals(
                    cell, baseline->solidCellAt(cell), {});
                if (chunk.removedStructurePieces().size() + removed.size() >
                    Chunk::MaxPieceRemovals) {
                    status = EditStatus::Blocked;
                    return;
                }
                chunk.addPieceRemovals(removed);
            }
        }
        if (request.rootOwner && !request.previousWood)
            chunk.recordRoot(cell, request.rootOwner, tile);
        else if (!request.treeGrowth)
            chunk.markRootEdited(cell);
        tile.block_id = block;
        // A new or removed block never keeps the old block's ground cover.
        tile.clearCover();
        if (block) {
            // A block displaces any liquid in its cell.
            tile.liquid = LiquidType::None;
            tile.liquidLevel = 0;
            tile.waterOrigin = WaterOrigin::Independent;
        }
        // Light stays until sunlight recomputes, so edits never flash dark.
        chunk.setCell(cell, tile, shape);
        change.after = tile;
        change.afterShape = shape;
        status = EditStatus::Applied;
    });
    if (status == EditStatus::Applied) recordChange(change, pending);
    return status;
}

void WorldEditor::recordChange(const BlockChange& change, Pending& pending) {
    const auto [x, y, z] = change.pos;
    const ChunkCoord coord{unsigned(x / Chunk::SIZE_X),
                           unsigned(y / Chunk::SIZE_Y),
                           unsigned(z / Chunk::SIZE_Z)};
    const int lx = x % Chunk::SIZE_X, ly = y % Chunk::SIZE_Y,
              lz = z % Chunk::SIZE_Z;
    pending.modified.insert(coord);
    // A shape change can move an anchor without destroying the plant.
    const auto edited =
        change.piecesChanged ? chunks.solidCellAt(change.pos) : std::nullopt;
    forPlantsNear(
        x, y, z,
        [&](const ChunkCoord& c, size_t i, const FloraInstance& p,
            const FloraVolume& v, const FloraSpeciesRule& rule) {
            const bool lostSupport =
                v.supportedBy(x, y, z) &&
                !(edited
                      ? floraCellSupportHeight(rule, edited->cell,
                                               p.localX() - p.tileX(),
                                               p.localZ() - p.tileZ())
                      : floraSupportHeight(
                            rule, ShapedTile{change.after, change.afterShape},
                            p.localX() - p.tileX(), p.localZ() - p.tileZ()));
            if (lostSupport || (change.after.isSolid() && v.contains(x, y, z)))
                pending.plants[c].push_back(i);
        });
    // Face visibility of the six neighbors depends on this tile. Step the
    // canonical chunk through the shape topology so a sphere seam remeshes
    // the oriented canonical neighbor once.
    auto neighbor = [&](int local, int size, int axis) {
        int delta = local == 0 ? -1 : (local == size - 1 ? 1 : 0);
        if (!delta) return;
        int64_t dx = 0, dy = 0, dz = 0;
        if (axis == 0) dx = delta;
        if (axis == 1) dy = delta;
        if (axis == 2) dz = delta;
        const int64_t signedY = int64_t{coord.y} + dy;
        if (signedY < 0 || signedY >= Y_CHUNKS) return;
        const ChunkImage image = chunks.topology().canonicalChunk(
            int64_t{coord.x} + dx, signedY, int64_t{coord.z} + dz);
        pending.remesh.insert(
            {image.canonical.x, unsigned(signedY), image.canonical.z});
    };
    neighbor(lx, Chunk::SIZE_X, 0);
    neighbor(ly, Chunk::SIZE_Y, 1);
    neighbor(lz, Chunk::SIZE_Z, 2);
    if (change.after.block_id) {
        chunks.raiseColumnTopY(coord.x, coord.z, y);
        // Cover needs open sky above it: a block placed on a covered tile
        // smothers that cover (regrowth comes with flora growth).
        if (y > 0) {
            const ChunkCoord below{coord.x, unsigned((y - 1) / Chunk::SIZE_Y),
                                   coord.z};
            bool cleared = false;
            chunks.withChunkLocked(below, [&](Chunk& chunk) {
                Tile& tile = chunk.tiles[lz][(y - 1) % Chunk::SIZE_Y][lx];
                if (!tile.cover) return;
                tile.clearCover();
                cleared = true;
            });
            if (cleared) pending.modified.insert(below);
        }
    }
    pending.columns.insert((uint64_t{coord.x} << 32) | coord.z);
    pending.changes.push_back(change);
}

void WorldEditor::scorchFlora(std::span<const TilePos> inundated) {
    Pending pending;
    for (const auto p : inundated) {
        forPlantsNear(
            p.x, p.y, p.z,
            [&](const ChunkCoord& slab, size_t index, const FloraInstance&,
                const FloraVolume& volume, const FloraSpeciesRule&) {
                if (volume.contains(p.x, p.y, p.z) ||
                    volume.supportedBy(p.x, p.y, p.z))
                    pending.plants[slab].push_back(index);
            });
        if (p.y == 0) continue;
        const ChunkCoord below{unsigned(p.x / Chunk::SIZE_X),
                               unsigned((p.y - 1) / Chunk::SIZE_Y),
                               unsigned(p.z / Chunk::SIZE_Z)};
        chunks.withChunkLocked(below, [&](Chunk& chunk) {
            auto& tile =
                chunk.tiles[p.z % Chunk::SIZE_Z][(p.y - 1) % Chunk::SIZE_Y]
                           [p.x % Chunk::SIZE_X];
            if (!tile.cover) return;
            tile.clearCover();
            pending.modified.insert(below);
        });
    }
    commit(pending);
}

void WorldEditor::commit(Pending& pending) {
    for (auto& [coord, indices] : pending.plants) {
        const auto layer = chunks.flora(coord);
        if (!layer) continue;
        std::sort(indices.begin(), indices.end());
        indices.erase(std::unique(indices.begin(), indices.end()),
                      indices.end());
        // Copy the layer so its header (resolvedDay) survives: a reset day
        // would make FloraSimulation re-sample or re-seed the whole chunk.
        auto kept = std::make_shared<FloraLayer>(*layer);
        kept->instances.clear();
        for (size_t i = 0; i < layer->instances.size(); ++i)
            if (!std::binary_search(indices.begin(), indices.end(), i))
                kept->instances.push_back(layer->instances[i]);
        chunks.setFlora(coord, std::move(kept));
    }
    // Saved, remeshed urgently, and light volumes refreshed.
    for (const auto& coord : pending.modified) chunks.markModified(coord);
    for (const auto& coord : pending.remesh)
        if (!pending.modified.contains(coord)) chunks.markDirty(coord, true);
    // Opacity changed: recompute direct sunlight down each column; indirect
    // light around its chunks follows from the propagator's invalidation.
    if (sunlight)
        for (const auto column : pending.columns)
            sunlight->markColumnDirty(unsigned(column >> 32), unsigned(column));
    for (const auto& change : pending.changes) {
        if (change.before.block_id != change.after.block_id ||
            change.before.liquid != change.after.liquid ||
            change.beforeShape != change.afterShape || change.piecesChanged)
            chunks.waterBlockEdited(change.pos);
        if (change.before.block_id != change.after.block_id)
            chunks.soilBlockChanged(change.pos, change.after.block_id);
        blockChanged.emit(change);
    }
}
