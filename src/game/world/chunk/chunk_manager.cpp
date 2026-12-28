#include "world/chunk/chunk_manager.hpp"

#include <algorithm>
#include <climits>
#include <iostream>
#include <limits>
#include <queue>

#include "core/profiling.hpp"
#include "world/editing/terrain_edits.hpp"
#include "world/editing/world_editor.hpp"
#include "world/generation/ground_cover_climate.hpp"
#include "world/generation/ground_cover_generator.hpp"
#include "world/generation/ice_grave.hpp"
#include "world/generation/landforms.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/placeables/full_cell_overlay.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/save/flora_codec.hpp"
#include "world/save/world_meta.hpp"

namespace {
constexpr int DamSpillRadius = 40;

int64_t floorDivI(int64_t value, int64_t period) {
    int64_t quotient = value / period;
    const int64_t remainder = value % period;
    if (remainder != 0 && ((remainder < 0) != (period < 0))) --quotient;
    return quotient;
}

// A hydraulic survey can cross a slab boundary while the adjacent wall is
// unloaded. Read its saved solid additions once per slab during the survey.
class SavedWaterTerrain {
   public:
    explicit SavedWaterTerrain(const TerrainEdits* source)
        : edits(source ? source->snapshot() : nullptr) {}
    const ColumnEdit* column(int x, int z) const {
        if (!edits || x < 0 || z < 0) return nullptr;
        const auto it =
            edits->find(editKey(x / Chunk::SIZE_X, z / Chunk::SIZE_Z));
        return it == edits->end() ? nullptr : it->second.get();
    }
    const Chunk* slabAt(TilePos p) {
        const auto* edit = column(p.x, p.z);
        if (!edit || p.y < 0 || p.y > edit->structureTopY()) return nullptr;
        const auto* blob = edit->slab(uint16_t(p.y / Chunk::SIZE_Y));
        if (!blob || !*blob) return nullptr;
        auto& slab = slabs[blob->get()];
        if (!slab) {
            slab = std::make_unique<Chunk>();
            chunk_codec::decode(**blob, *slab);
        }
        return slab.get();
    }
    bool addedSolid(TilePos p) {
        const auto* slab = slabAt(p);
        return slab && slab->tiles[p.z % Chunk::SIZE_Z][p.y % Chunk::SIZE_Y]
                                  [p.x % Chunk::SIZE_X]
                                      .isSolid();
    }

   private:
    std::shared_ptr<const EditMap> edits;
    std::unordered_map<const Bytes*, std::unique_ptr<Chunk>> slabs;
};

using StructureSlab = std::shared_ptr<const structure_voxels::Slab>;

StructureSlab structureBaselineFor(std::optional<structure_voxels::Slab> slab,
                                   ChunkCoord coord,
                                   const ChunkColumnInputs* terrain,
                                   const GrownBlockSet& grown) {
    if (!slab) return nullptr;
    using namespace structure_voxels;
    for (int z = 0; z < Side; ++z)
        for (int y = 0; y < Side; ++y)
            for (int x = 0; x < Side; ++x) {
                const auto i = cellIndex(x, y, z);
                if (!slab->bits.test(i)) continue;
                const auto* column =
                    terrain ? &terrain->columns[z * Side + x] : nullptr;
                const int ceiling = column ? std::max(column->water.topTile(),
                                                      column->surface_y)
                                           : WaterSurface::sea(-1).topTile();
                if (int(coord.y) * Side + y <= ceiling ||
                    (grown.test(slab->blockAt(i)) &&
                     !slab->pieces.contains(i))) {
                    slab->erase(uint16_t(i));
                }
            }
    return slab->bits.any() ? std::make_shared<const Slab>(std::move(*slab))
                            : nullptr;
}

StructureSlab decodeStructureBaseline(ByteView blob) {
    if (blob.empty()) return nullptr;
    Chunk chunk;
    chunk_codec::decode(blob, chunk);
    using namespace structure_voxels;
    auto result = std::make_shared<Slab>();
    result->blocks.resize(Cells);
    for (int z = 0; z < Side; ++z)
        for (int y = 0; y < Side; ++y)
            for (int x = 0; x < Side; ++x) {
                const auto block = chunk.tiles[z][y][x].block_id;
                if (!block) continue;
                const auto i = cellIndex(x, y, z);
                result->bits.set(i);
                result->blocks[i] = block;
            }
    chunk.forEachShape(
        [&](uint16_t cell, TileShape shape) { result->setShape(cell, shape); });
    chunk.forEachPieceCell([&](uint16_t cell, const auto& snapshot) {
        result->setPieces(cell, snapshot.pieces());
    });
    return result->bits.any() ? result : nullptr;
}

size_t applyFeatureIce(Chunk& chunk, const ChunkCoord& coord,
                       const Region& region, const ChunkColumnInputs& columns,
                       uint8_t iceBlock, uint8_t snowBlock) {
    if (!iceBlock) return 0;
    const int baseY = int(coord.y) * Chunk::SIZE_Y;
    size_t changed = 0;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const auto& column = columns.columns[z * Chunk::SIZE_X + x];
            const int target = column.iceDepth < 0 ? permanentIceDepth(region)
                                                   : column.iceDepth;
            const int previous = column.legacyIceDepth;
            if ((!target && !previous) || !column.water.wet()) continue;
            const double waterline = column.water.height();
            const int bed = column.waterBedY();
            const double bottom =
                std::max(0., waterline - std::max(target, previous));
            const int first =
                std::max({baseY, bed + 1, int(std::floor(bottom))});
            const int end =
                std::min(baseY + Chunk::SIZE_Y, column.water.topTile() + 2);
            for (int y = first; y < end; ++y) {
                if (column.overhang() && y >= column.roofUnderY &&
                    y <= column.surface_y)
                    continue;
                const int ly = y - baseY;
                const auto index = Chunk::cell(x, ly, z);
                if (chunk.rootEdited(index) || chunk.hasPieceEntry(index))
                    continue;
                auto& tile = chunk.tiles[z][ly][x];
                const bool inWater = column.water.fills(y, bed);
                const bool cap = y == column.water.topTile() + 1;
                const bool wasIce =
                    inWater && previous && y + 1 > waterline - previous;
                const bool wantIce =
                    inWater && target && y + 1 > waterline - target;
                if (!wantIce && ((wasIce && tile.block_id == iceBlock) ||
                                 (cap && previous && !target && snowBlock &&
                                  tile.block_id == snowBlock))) {
                    tile = Tile{};
                    if (inWater &&
                        (!chunk.projectsWater ||
                         (!column.water.body && !column.water.reach))) {
                        tile.liquid = LiquidType::Water;
                        tile.liquidLevel = column.water.fillAt(y, bed);
                    }
                    ++changed;
                    continue;
                }
                if (!wantIce) continue;
                const bool omittedWater =
                    chunk.projectsWater && tile.isAir() &&
                    (column.water.body || column.water.reach);
                if (tile.isSolid() ||
                    (tile.liquid != LiquidType::Water && !omittedWater) ||
                    tile.waterOrigin == WaterOrigin::Local)
                    continue;
                tile.block_id = iceBlock;
                tile.liquid = LiquidType::None;
                tile.liquidLevel = 0;
                tile.waterOrigin = WaterOrigin::Independent;
                ++changed;
            }
            if (snowBlock && target && column.snowDepth == 0) {
                const int snowY = column.water.topTile() + 1;
                const int ly = snowY - baseY;
                if (ly >= 0 && ly < Chunk::SIZE_Y &&
                    !(column.overhang() && snowY >= column.roofUnderY &&
                      snowY <= column.surface_y)) {
                    auto& tile = chunk.tiles[z][ly][x];
                    const auto index = Chunk::cell(x, ly, z);
                    if (!chunk.rootEdited(index) &&
                        !chunk.hasPieceEntry(index) && !tile.isSolid() &&
                        tile.liquid == LiquidType::None) {
                        tile.block_id = snowBlock;
                        ++changed;
                    }
                }
            }
        }
    return changed;
}

uint8_t featureIceBlock(const Region& region,
                        const ColumnGenerationInput& column, int y,
                        uint8_t iceBlock, uint8_t snowBlock) {
    const int bed = column.waterBedY();
    if (!column.water.wet() || y <= bed) return 0;
    if (column.overhang() && y >= column.roofUnderY && y <= column.surface_y)
        return 0;
    const int thickness =
        column.iceDepth < 0 ? permanentIceDepth(region) : column.iceDepth;
    if (!thickness) return 0;
    if (y == column.water.topTile() + 1)
        return column.snowDepth == 0 ? snowBlock : 0;
    return column.water.fills(y, bed) &&
                   y + 1 > column.water.height() - thickness
               ? iceBlock
               : 0;
}

bool differsFromGeneration(const Chunk& chunk, ChunkCoord coord,
                           const ChunkColumnInputs& terrain,
                           const Region& region,
                           const std::vector<RegionLayer>& layers,
                           const structure_voxels::Slab* structures,
                           const GrownBlockSet& grown, uint8_t iceBlock,
                           uint8_t snowBlock) {
    const int baseY = int(coord.y) * Chunk::SIZE_Y;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const auto& column = terrain.columns[z * Chunk::SIZE_X + x];
            for (int y = 0; y < Chunk::SIZE_Y; ++y) {
                const int worldY = baseY + y;
                const auto cell = Chunk::cell(x, y, z);
                const auto actual = chunk.cellAt(x, y, z);
                const auto* root = chunk.rootAt(cell);
                const bool explicitPieces = chunk.hasPieceEntry(cell);
                const uint8_t block =
                    root ? root->block
                    : !explicitPieces && grown.test(actual.tile.block_id)
                        ? 0
                        : actual.tile.block_id;
                const auto shape = root    ? root->shape
                                   : block ? actual.shape
                                           : TileShape{};
                const bool floorGround = worldY <= column.waterBedY();
                const bool roof = column.overhang() &&
                                  worldY >= column.roofUnderY &&
                                  worldY <= column.surface_y;
                const bool ground = floorGround || roof;
                uint8_t expected = ground ? LocationGenerator::columnBlock(
                                                region, layers, column, worldY)
                                   : structures ? structures->tileAt(cell)
                                                : 0;
                if (worldY == column.surface_y &&
                    column.ventY == column.surface_y && column.ventBlockId)
                    expected = column.ventBlockId;
                if (!expected)
                    expected = featureIceBlock(region, column, worldY, iceBlock,
                                               snowBlock);
                const auto expectedShape =
                    ground ? (worldY == column.surface_y ? column.groundShape
                                                         : TileShape{})
                    : structures ? structures->shapeAt(cell)
                                 : TileShape{};
                if (block != expected || shape != expectedShape) return true;
                if (explicitPieces || (!ground && structures &&
                                       structures->pieces.contains(cell))) {
                    const auto solid = chunk.solidCellAt(cell);
                    const auto baseline = !ground && structures
                                              ? structures->solidCellAt(cell)
                                              : SolidCellSnapshot{};
                    if (!std::ranges::equal(solid.pieces(), baseline.pieces()))
                        return true;
                }

                const bool lava = column.lavaTopY >= 0 &&
                                  worldY > column.surface_y &&
                                  worldY <= column.lavaTopY;
                const bool groundWater =
                    expected && column.groundShape.code() &&
                    column.water.wet() &&
                    column.water.height() > double(worldY) &&
                    worldY == column.surface_y;
                const auto liquid =
                    lava ? LiquidType::Lava
                    : (groundWater ||
                       (!expected &&
                        column.water.fills(worldY, column.waterBedY())))
                        ? column.water.kind()
                        : LiquidType::None;
                // Projected water is derived from the separate water ledger.
                if (actual.tile.waterOrigin != WaterOrigin::Independent)
                    continue;
                if (chunk.projectsWater &&
                    (column.water.body || column.water.reach) &&
                    !actual.tile.isLiquid())
                    continue;
                if (!lava && actual.tile.liquid != liquid) return true;
            }
        }
    return false;
}

bool reconcileStructure(Chunk& chunk, const structure_voxels::Slab* previous,
                        const structure_voxels::Slab* current,
                        ChunkCoord coord = {},
                        std::vector<BlockChange>* changes = nullptr) {
    if (!previous && !current) return false;
    using namespace structure_voxels;
    const auto occupied = (previous ? previous->bits : std::bitset<Cells>{}) |
                          (current ? current->bits : std::bitset<Cells>{});
    bool changed = false;
    for (uint16_t cell = 0; cell < Cells; ++cell) {
        if (!occupied.test(cell)) continue;
        const auto old =
            previous ? previous->solidCellAt(cell) : SolidCellSnapshot{};
        const auto next =
            current ? current->solidCellAt(cell) : SolidCellSnapshot{};
        if (std::ranges::equal(old.pieces(), next.pieces())) continue;
        changed = true;  // save the new baseline even if an edit masks it
        const auto actual = chunk.solidCellAt(
            cell,
            old.base.tile.isSolid() &&
                    old.base.tile.block_id == chunk.tileAt(cell).block_id &&
                    old.base.shape == chunk.shapeAt(cell)
                ? PieceProvenance{PieceOrigin::Structure}
                : PieceProvenance{});
        if (actual.base.tile.isLiquid() || chunk.rootAt(cell)) continue;

        if (!chunk.hasPieceEntry(cell) && !old.compound && !next.compound) {
            if (chunk.rootEdited(cell) ||
                chunk.removedStructurePieces().contains({cell, 0, 0}) ||
                !std::ranges::equal(actual.pieces(), old.pieces()))
                continue;
            auto tile = actual.base.tile;
            tile.block_id = next.base.tile.block_id;
            tile.clearCover();
            chunk.setCell(cell, tile, next.base.shape);
        } else {
            const auto sameIdentity = [](const CellPiece& a,
                                         const CellPiece& b) {
                return a.origin == b.origin && a.geometry.id == b.geometry.id;
            };
            std::vector<CellPiece> replacement;
            tile_geometry::CellGeometry geometry;
            for (const auto& piece : actual.pieces()) {
                if (std::ranges::find(old.pieces(), piece) !=
                        old.pieces().end() &&
                    std::ranges::find(next.pieces(), piece) ==
                        next.pieces().end())
                    continue;
                replacement.push_back(piece);
                geometry.tryAdd(piece.geometry);
            }
            for (const auto& piece : next.pieces()) {
                const auto matched = [&](const CellPiece& p) {
                    return sameIdentity(p, piece);
                };
                if ((piece.origin.kind == PieceOrigin::Structure &&
                     chunk.removedStructurePieces().contains(
                         {cell, piece.origin.owner, piece.geometry.id})) ||
                    std::ranges::any_of(replacement, matched) ||
                    (!old.compound && chunk.rootEdited(cell) &&
                     std::ranges::any_of(old.pieces(), matched) &&
                     !std::ranges::any_of(actual.pieces(), matched)) ||
                    replacement.size() == Chunk::MaxPiecesPerCell)
                    continue;
                if (geometry.tryAdd(piece.geometry) ==
                    tile_geometry::PiecePlacement::Added)
                    replacement.push_back(piece);
            }
            std::ranges::sort(replacement, {}, [](const CellPiece& piece) {
                return piece.geometry.id;
            });
            if (std::ranges::equal(actual.pieces(), replacement)) continue;
            const bool explicitNext =
                next.compound &&
                std::ranges::any_of(replacement, [](const auto& p) {
                    return p.origin.kind == PieceOrigin::Structure;
                });
            if (chunk.setPieces(cell, replacement, {PieceOrigin::Structure},
                                explicitNext) != CellPieceEdit::Applied)
                continue;
        }
        if (changes) {
            const TilePos pos{int(coord.x) * Side + cell % Side,
                              int(coord.y) * Side + cell / Side % Side,
                              int(coord.z) * Side + cell / (Side * Side)};
            changes->push_back(
                {pos, actual.base.tile, chunk.tileAt(cell), false,
                 actual.base.shape, chunk.shapeAt(cell),
                 bool(old.compound || next.compound || actual.compound)});
        }
    }
    return changed;
}

std::vector<TileBox> changedStructureBoxes(
    const std::vector<structure_voxels::Kind>& older,
    const std::vector<structure_voxels::Kind>& current) {
    std::unordered_map<uint64_t, structure_voxels::SourcePtr> before;
    for (const auto& kind : older)
        for (const auto& entry : kind.instances())
            before.emplace(entry.source->key, entry.source);
    std::vector<TileBox> changed;
    for (const auto& kind : current)
        for (const auto& entry : kind.instances()) {
            const auto& source = *entry.source;
            const auto old = before.find(source.key);
            if (old == before.end()) {
                changed.push_back(source.bounds);
                continue;
            }
            if (source.revision != old->second->revision ||
                source.bounds != old->second->bounds) {
                if (auto local = source.changedSince(*old->second)) {
                    if (!local->empty()) changed.push_back(*local);
                } else {
                    changed.push_back(old->second->bounds);
                    changed.push_back(source.bounds);
                }
            }
            before.erase(old);
        }
    for (const auto& [key, source] : before) changed.push_back(source->bounds);
    return changed;
}
}  // namespace

// Lazy generated-terrain floor samples shared by every resumable survey in
// one topology update. It owns no references into the live world.
struct ChunkManager::BasinFloorContext {
    explicit BasinFloorContext(const TerrainEdits* edits) : saved(edits) {}
    SavedWaterTerrain saved;
    std::unordered_map<Vec2u, TerrainNeighborhood> neighborhoods;
};

// One basin certified over several updates. The survey keeps its own sample
// cache and partial bowl; the revision protects the result from edits that
// landed while it ran.
struct ChunkManager::PendingBasinSurvey {
    enum class Kind : uint8_t { Valley, SeaRunoff };
    std::optional<Reservoirs::BasinSurvey> survey;
    Kind kind = Kind::Valley;
    TilePos mouth{};
    TilePos intake{};
    uint32_t source = 0;
    std::vector<TilePos> prefix;
    uint64_t revision = 0;
    std::shared_ptr<BasinFloorContext> floor;
};

ChunkManager::ChunkManager(
    const LocationGenerator& gen, ThreadPool& pool, const ChunkMesher* mesher,
    const World& world, IAssets* assets,
    std::optional<std::vector<TreeLandmark>> preparedLandmarks)
    : terrainWorld(world),
      surfaceTopology(world.topology()),
      generator(gen),
      pool(pool),
      mesher(mesher),
      layersGenerator(world.genSettings, assets),
      soilAssets(assets),
      soilSeed(world.genSettings.feature_seed) {
    if (world.reservoirs) {
        world.reservoirs->setTopology(world.topology());
        reservoirConnection = world.reservoirs->changed.connect(
            [this](const ReservoirChange& change) {
                reservoirChanged(change);
            });
        world.reservoirs->setProfileQuery(
            [this](TilePos p) { return fluidProfileAt(p); });
    }
    if (assets) {
        const auto& blocks = assets->getStorage<Block>();
        if (const auto it = blocks.indexByName.find("blocks.ice");
            it != blocks.indexByName.end())
            iceBlockId = blocks.items[it->second].id;
        if (const auto it = blocks.indexByName.find("blocks.basalt");
            it != blocks.indexByName.end())
            basaltBlockId = blocks.items[it->second].id;
        if (const auto it = blocks.indexByName.find("blocks.snow");
            it != blocks.indexByName.end())
            snowBlockId = blocks.items[it->second].id;
    }
    floraTable = assets ? std::make_shared<const FloraSpeciesTable>(*assets)
                        : std::make_shared<const FloraSpeciesTable>();
    floraSeed_ = world.genSettings.feature_seed ^ 0x5f10a7u;
    treeTable = assets ? std::make_shared<const TreeSpeciesTable>(*assets)
                       : std::make_shared<const TreeSpeciesTable>();
    treeSeed = treeGenerationSeed(world);
    landmarks = preparedLandmarks
                    ? std::move(*preparedLandmarks)
                    : placeTreeLandmarks(*treeTable, world, treeSeed);
    for (const auto& site : landmarks)
        landmarkRegions.insert({unsigned(site.x / TerrainTuning::RegionX),
                                unsigned(site.z / TerrainTuning::RegionZ)});
    // A chunk `extent` tiles from an anchor is at most this many regions
    // away (plus a margin for clumps beyond the declared crown).
    landmarkRadius =
        std::max(2, int(std::ceil((treeTable->maxLandmarkExtent() + 16) /
                                  std::min(TerrainTuning::RegionX,
                                           TerrainTuning::RegionZ))));
    const size_t threads = std::max<size_t>(1, pool.get_thread_count());
    maxGenerationJobs = std::clamp<size_t>(threads * 2, 4, 32);
    maxMeshJobs = std::clamp<size_t>(threads, 2, 16);
    maxTreeJobs = std::clamp<size_t>(threads / 2, 2, 8);
}

ChunkManager::~ChunkManager() {
    if (terrainWorld.reservoirs)
        terrainWorld.reservoirs->changed.disconnect(reservoirConnection);
    for (auto& job : generationJobs) job.future.wait();
    for (auto& job : meshJobs) job.future.wait();
    for (auto& job : treeJobs) job.future.wait();
    for (auto& job : structureJobs) job.future.wait();
    for (auto& job : billboardJobs) job.future.wait();
}

void ChunkManager::registerChunk(const ChunkCoord& coord,
                                 const ChunkCoord& origin, const Region* region,
                                 ChunkBlob stored, ChunkBlob storedFlora,
                                 ChunkBlob storedBaseline) {
    if (chunks.contains(coord)) unregister(coord);
    auto& handle = chunks[coord];
    handle.identity = ++nextIdentity;
    handle.regionCoord = region->coord;
    pending[coord] = {origin,
                      region,
                      std::nullopt,
                      std::move(stored),
                      std::move(storedFlora),
                      std::move(storedBaseline)};
    if (!regionLayers.contains(region->coord))
        regionLayers[region->coord] = layersGenerator.get(*region);
    if (!regionSoils.contains(region->coord))
        regionSoils[region->coord] =
            SoilGenerator::select(*region, *soilAssets, soilSeed);
    const uint64_t column = (uint64_t{coord.x} << 32) | coord.z;
    if (!columnTopY.contains(column)) {
        auto [it, inserted] = regionCeilings.try_emplace(region->coord);
        if (inserted) {
            // The surface ceiling blends across region borders
            // (TerrainSampler::surface), so the top bound is the highest
            // ceiling of the region and its neighbours. A landmark summit
            // can stand above its region's macro ceiling.
            const bool landmarks =
                terrainWorld.generatorVersion >= WorldMeta::VolcanoVersion;
            const uint32_t featureSeed = terrainWorld.genSettings.feature_seed;
            int ceiling =
                terrainWorld.regions.empty()
                    ? landforms::regionCeiling(*region, featureSeed, landmarks)
                    : landforms::regionCeiling(terrainWorld, region->coord.x,
                                               region->coord.y, landmarks);
            if (!terrainWorld.regions.empty()) {
                bool glacier = false;
                // The macro ceiling still blends across adjacent regions;
                // the volcano bound above already includes wide footprints
                // reaching in from the surrounding ring.
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const RegionImage image = topology().canonicalRegion(
                            int64_t(region->coord.x) + dx,
                            int64_t(region->coord.y) + dz);
                        const int64_t x = image.canonicalX;
                        const int64_t z = image.canonicalZ;
                        if (x < 0 || z < 0 || x >= terrainWorld.width ||
                            z >= terrainWorld.height)
                            continue;
                        const auto& neighbour =
                            terrainWorld
                                .regions[size_t(z) * terrainWorld.width + x];
                        glacier |= neighbour.hasFeature(FeatureMask::GLACIER);
                        const int neighbourCeiling =
                            TerrainTuning::surfaceCeiling(
                                neighbour.land_height_m);
                        ceiling = std::max(ceiling, neighbourCeiling);
                        // A generator-45 cliff rises above its cell's macro
                        // height; keep the slab bound above the tip.
                        if (terrainWorld.generatorVersion >=
                                WorldMeta::CliffLandmarkVersion &&
                            neighbour.hasFeature(FeatureMask::CLIFF))
                            ceiling = std::max(
                                ceiling,
                                std::min(WORLD_HEIGHT_Y - 1,
                                         neighbourCeiling +
                                             int(TerrainTuning::CliffMaxRise)));
                    }
                if (glacier && terrainWorld.generatorVersion >=
                                   WorldMeta::GlacierLandformVersion)
                    ceiling = std::min(WORLD_HEIGHT_Y - 1,
                                       std::max(ceiling, SEA_LEVEL_Y) +
                                           landforms::GlacierMaxRise);
            }
            if (terrainWorld.hydrology)
                ceiling =
                    std::max(ceiling, terrainWorld.hydrology->ceiling(
                                          region->coord.y * terrainWorld.width +
                                          region->coord.x));
            it->second = ceiling;
        }
        columnTopY.emplace(column, it->second);
    }
    ++columnInputs[column].registrations;
    ++regionRegistrations[region->coord];
}

Chunk* ChunkManager::request(const ChunkCoord& coord) {
    auto it = chunks.find(coord);
    if (it == chunks.end()) return nullptr;
    if (it->second.state == ChunkState::Ready) return it->second.data.get();
    if (it->second.state == ChunkState::Queued) return nullptr;
    it->second.state = ChunkState::Queued;
    generationQueue.insert(coord);
    return nullptr;
}

Chunk* ChunkManager::requestLighting(const ChunkCoord& coord,
                                     ChunkCoord beneficiary) {
    if (auto it = pending.find(coord); it != pending.end())
        it->second.beneficiary = beneficiary;
    return request(coord);
}

bool ChunkManager::isRegistered(const ChunkCoord& coord) const {
    return chunks.contains(coord);
}
bool ChunkManager::isReady(const ChunkCoord& coord) const {
    auto it = chunks.find(coord);
    return it != chunks.end() && it->second.state == ChunkState::Ready;
}
bool ChunkManager::isQueued(const ChunkCoord& coord) const {
    auto it = chunks.find(coord);
    return it != chunks.end() && it->second.state == ChunkState::Queued;
}
bool ChunkManager::isEdited(const ChunkCoord& coord) const {
    const auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready)
        return false;
    auto& handle = it->second;
    if (!handle.edited.has_value()) {
        const auto& column = columnInputs.at(editKey(coord.x, coord.z)).data;
        handle.edited =
            column
                ? differsFromGeneration(
                      *handle.data, coord, *column,
                      terrainWorld
                          .regions[handle.regionCoord.y * terrainWorld.width +
                                   handle.regionCoord.x],
                      regionLayers.at(handle.regionCoord),
                      handle.structureBaseline.get(), grownBlocks(), iceBlockId,
                      snowBlockId)
                : handle.data->hasShapes();
    }
    return *handle.edited;
}

uint8_t ChunkManager::generatedTerrainBlock(unsigned chunkX, unsigned chunkZ,
                                            const ColumnGenerationInput& column,
                                            int y) const {
    if (y < 0 || terrainWorld.regions.empty()) return 0;
    const auto& region =
        terrainWorld.regions[(chunkZ / CHUNKS_PER_REGION) * terrainWorld.width +
                             chunkX / CHUNKS_PER_REGION];
    if (y == column.surface_y && column.ventY == column.surface_y &&
        column.ventBlockId)
        return column.ventBlockId;
    if (const auto block = LocationGenerator::columnBlock(
            region, regionLayers.at(region.coord), column, y))
        return block;
    if (y > column.surface_y)
        return featureIceBlock(region, column, y, iceBlockId, snowBlockId);
    return 0;
}
const structure_voxels::Slab* ChunkManager::structureBaseline(
    const ChunkCoord& coord) const {
    const auto it = chunks.find(coord);
    return it == chunks.end() ? nullptr : it->second.structureBaseline.get();
}
std::optional<ChunkManager::ColumnSources> ChunkManager::columnSources(
    unsigned chunkX, unsigned chunkZ) {
    if (terrainWorld.regions.empty()) return std::nullopt;
    const auto it = chunks.find({chunkX, 0, chunkZ});
    if (it == chunks.end()) return std::nullopt;
    const auto rc = it->second.regionCoord;
    const auto& region = terrainWorld.regions[rc.y * terrainWorld.width + rc.x];
    auto trees = prepareTrees({chunkX, 0, chunkZ}, rc);
    if (!trees) return std::nullopt;
    auto terrain = prepareColumns({chunkX, 0, chunkZ}, region);
    if (const auto* water = reservoirs())
        terrain = projectedColumns(terrain, chunkX, chunkZ, *water->snapshot());
    return ColumnSources{terrain,
                         prepareStructures({chunkX, 0, chunkZ}, *trees),
                         !trees->trees.empty()};
}

void ChunkManager::setGeneratedStructureKinds(StructureKinds kinds) {
    auto effective = std::make_shared<const StructureKinds>(
        structure_voxels::applyOverrides(kinds, savedStructures));
    generatedKinds = std::move(kinds);
    installStructureKinds(std::move(effective));
}

void ChunkManager::setStructureOverrides(structure_voxels::Overrides value) {
    if (savedStructures == value) return;
    auto effective = std::make_shared<const StructureKinds>(
        structure_voxels::applyOverrides(generatedKinds, value));
    savedStructures = std::move(value);
    ++overrideRevision;
    installStructureKinds(std::move(effective));
}

void ChunkManager::installStructureKinds(
    std::shared_ptr<const StructureKinds> kinds) {
    const auto changed = changedStructureBoxes(*structureKinds, *kinds);
    structureKinds = std::move(kinds);
    ++structureRevision;
    if (changed.empty()) return;
    const auto wrapX = wrap();
    const auto overlaps = [&](const TileBox& box, unsigned cx, unsigned cz) {
        const int x = int(cx) * Chunk::SIZE_X, z = int(cz) * Chunk::SIZE_Z;
        if (box.z0 >= z + Chunk::SIZE_Z || box.z1 <= z) return false;
        if (!wrapX.enabled()) return box.x0 < x + Chunk::SIZE_X && box.x1 > x;
        const auto dx = wrapX.wrapTile(int64_t(box.x0) - x);
        return dx < Chunk::SIZE_X || dx + box.sizeX() > wrapX.tiles;
    };
    for (auto& [key, column] : columnInputs) {
        const auto cx = unsigned(key >> 32), cz = unsigned(key);
        bool dirty = false;
        for (const auto& box : changed) {
            if (!overlaps(box, cx, cz)) continue;
            dirty = true;
            const int begin = std::max(0, box.y0 / Chunk::SIZE_Y);
            const int end = std::min(
                Y_CHUNKS, (box.y1 + Chunk::SIZE_Y - 1) / Chunk::SIZE_Y);
            for (int y = begin; y < end; ++y) {
                const ChunkCoord coord{cx, unsigned(y), cz};
                if (isReady(coord)) rebaseQueue.insert(coord);
            }
        }
        if (!dirty) continue;
        column.structures.reset();
        columnStructuresChanged.emit(key);
    }
}

void ChunkManager::appendStructureLandmarks(
    std::vector<structure_voxels::SourcePtr>& sources, const Vec3& eye,
    float range) const {
    for (const auto& kind : *structureKinds)
        kind.appendLandmarks(sources, wrap(), eye, range);
}

std::function<ChunkManager::ColumnSources()>
ChunkManager::snapshotColumnSources(unsigned cx, unsigned cz) {
    const Vec2u region{cx / CHUNKS_PER_REGION, cz / CHUNKS_PER_REGION};
    if (terrainWorld.regions.empty() ||
        region.x >= unsigned(terrainWorld.width) ||
        region.y >= unsigned(terrainWorld.height))
        return {};

    struct TreeInput {
        Vec2u region;
        std::shared_ptr<const TreeSet> set;
        std::vector<TreeLandmark> landmarks;
    };
    std::vector<TreeInput> inputs;
    if (!treeTable->empty())
        for (const auto q : treeRegionsAround(region)) {
            const auto found = treeSets.find(q);
            if (found != treeSets.end())
                inputs.push_back({q, found->second, {}});
            else
                inputs.push_back({q, {}, landmarksNear(q)});
        }
    return [world = &terrainWorld, assets = soilAssets, table = treeTable,
            seed = treeSeed, overrides = overrides, inputs = std::move(inputs),
            kinds = structureKinds, day = floraDay, region, cx, cz,
            water =
                reservoirs() ? reservoirs()->snapshot() : nullptr]() mutable {
        const auto terrain =
            TerrainNeighborhood::capture(*world, region, *assets);
        std::vector<const TreeSet*> sets;
        for (auto& input : inputs) {
            if (!input.set) {
                const auto halo =
                    TerrainNeighborhood::capture(*world, input.region, *assets);
                const RegionTreesInput treeInput{
                    table.get(),      &halo,          input.region, seed,
                    &input.landmarks, overrides.get()};
                input.set = std::make_shared<const TreeSet>(
                    generateRegionTrees(treeInput));
            }
            sets.push_back(input.set.get());
        }
        auto columns = TerrainSampler(terrain).columns(cx, cz);
        if (water)
            for (int z = 0; z < Chunk::SIZE_Z; ++z)
                for (int x = 0; x < Chunk::SIZE_X; ++x) {
                    auto& c = columns.columns[z * Chunk::SIZE_X + x];
                    c.water = water->project(world->hydrology.get(),
                                             int(cx) * Chunk::SIZE_X + x,
                                             int(cz) * Chunk::SIZE_Z + z,
                                             c.waterBedY(), c.mobileWater());
                }
        return ColumnSources{
            std::make_shared<const ChunkColumnInputs>(std::move(columns)),
            tree_wood_lod::columnVoxels(
                cx, cz, makeTreeColumn(cx, cz, sets, world->topology()), *table,
                day, world->wrap(), *kinds)};
    };
}

std::shared_ptr<const ChunkColumnInputs> ChunkManager::generatedColumns(
    unsigned chunkX, unsigned chunkZ) {
    if (terrainWorld.regions.empty()) return {};
    const auto it = chunks.find({chunkX, 0, chunkZ});
    if (it == chunks.end()) return {};
    const auto rc = it->second.regionCoord;
    return prepareColumns(
        {chunkX, 0, chunkZ},
        terrainWorld.regions[rc.y * terrainWorld.width + rc.x]);
}
bool ChunkManager::hasUploadedMesh(const ChunkCoord& coord) const {
    const auto it = chunks.find(coord);
    return it != chunks.end() && it->second.state == ChunkState::Ready &&
           it->second.uploaded;
}
bool ChunkManager::isMeshUploaded(const ChunkCoord& coord) const {
    const auto it = chunks.find(coord);
    return it != chunks.end() && it->second.state == ChunkState::Ready &&
           it->second.uploaded &&
           it->second.uploadedRevision >= it->second.meshTopologyRevision;
}
Chunk* ChunkManager::getChunk(const ChunkCoord& coord) {
    auto it = chunks.find(coord);
    return it != chunks.end() && it->second.state == ChunkState::Ready
               ? it->second.data.get()
               : nullptr;
}
std::shared_ptr<Chunk> ChunkManager::getChunkShared(const ChunkCoord& coord) {
    std::lock_guard<std::mutex> lock(tileAtMutex);
    auto it = chunks.find(coord);
    return it != chunks.end() && it->second.state == ChunkState::Ready
               ? it->second.data
               : nullptr;
}
const Tile* ChunkManager::tileAt(int x, int y, int z) {
    const TileImage image = topology().canonicalTile(x, z, y);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || y < 0 || z < 0) return nullptr;
    std::lock_guard<std::mutex> lock(tileAtMutex);
    auto* chunk = getChunk({static_cast<unsigned>(x / Chunk::SIZE_X),
                            static_cast<unsigned>(y / Chunk::SIZE_Y),
                            static_cast<unsigned>(z / Chunk::SIZE_Z)});
    return chunk ? &chunk->tiles[z % Chunk::SIZE_Z][y % Chunk::SIZE_Y]
                                [x % Chunk::SIZE_X]
                 : nullptr;
}
std::optional<ShapedTile> ChunkManager::cellAt(int x, int y, int z) {
    const TileImage image = topology().canonicalTile(x, z, y);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || y < 0 || z < 0) return std::nullopt;
    std::lock_guard<std::mutex> lock(tileAtMutex);
    const auto* chunk =
        getChunk({unsigned(x / Chunk::SIZE_X), unsigned(y / Chunk::SIZE_Y),
                  unsigned(z / Chunk::SIZE_Z)});
    if (!chunk) return std::nullopt;
    return chunk->cellAt(x % Chunk::SIZE_X, y % Chunk::SIZE_Y,
                         z % Chunk::SIZE_Z);
}
std::optional<VersionedSolidCell> ChunkManager::solidCellAt(TilePos pos) {
    const TileImage image = topology().canonicalTile(pos.x, pos.z, pos.y);
    const int x = image.canonical.x;
    const int y = pos.y, z = image.canonical.z;
    if (x < 0 || y < 0 || z < 0) return std::nullopt;
    const ChunkCoord coord{unsigned(x / Chunk::SIZE_X),
                           unsigned(y / Chunk::SIZE_Y),
                           unsigned(z / Chunk::SIZE_Z)};
    const auto index =
        Chunk::cell(x % Chunk::SIZE_X, y % Chunk::SIZE_Y, z % Chunk::SIZE_Z);
    std::lock_guard<std::mutex> lock(tileAtMutex);
    const auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready)
        return std::nullopt;
    const auto& handle = it->second;
    const ChunkMeshSnapshot view{handle.data, handle.structureBaseline,
                                 grownBlocks(), environmentFor(coord)};
    return VersionedSolidCell{
        view.solidCellAt(index),
        {handle.identity, handle.meshTopologyRevision, index}};
}

std::optional<tile_geometry::CellGeometry> ChunkManager::rawCellGeometryAt(
    TilePos pos) {
    const TileImage image = topology().canonicalTile(pos.x, pos.z, pos.y);
    const int x = image.canonical.x;
    const int y = pos.y, z = image.canonical.z;
    if (x < 0 || y < 0 || z < 0) return std::nullopt;
    const ChunkCoord coord{unsigned(x / Chunk::SIZE_X),
                           unsigned(y / Chunk::SIZE_Y),
                           unsigned(z / Chunk::SIZE_Z)};
    const auto index =
        Chunk::cell(x % Chunk::SIZE_X, y % Chunk::SIZE_Y, z % Chunk::SIZE_Z);
    std::lock_guard<std::mutex> lock(tileAtMutex);
    const auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready)
        return std::nullopt;
    return it->second.data->solidCellAt(index).geometry();
}

std::optional<std::pair<int, WaterSurface>> ChunkManager::projectedWaterAt(
    int x, int z) {
    if (!reservoirs()) return std::nullopt;
    const TileImage image = topology().canonicalTile(x, z);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || z < 0) return std::nullopt;
    const auto* column = waterColumnAt({x, 0, z});
    if (!column) return std::nullopt;
    const int bed = column->waterBedY();
    const auto snapshot = reservoirs()->snapshot();
    auto surface = snapshot->project(
        terrainWorld.hydrology.get(), x, z, bed, column->mobileWater(),
        column->groundShape.code() != 0 &&
            terrainWorld.generatorVersion >= WorldMeta::LandformWetlandVersion);
    if (!surface.wet()) return std::pair{bed, surface};
    const TilePos cell{x, surface.topTile(), z};
    const auto geometry = rawCellGeometryAt(cell);
    if (!geometry) return std::nullopt;
    // Use the raw cell so an existing projected lid does not hide its own
    // source. Generated solid ice and edits that block the water do.
    if (geometry->isFull()) return std::pair{bed, WaterSurface{}};
    if (!geometry->empty()) {
        const auto profile = fluid::Profile::make(*geometry);
        float head = std::min(surface.topFill / 255.f, profile.ceiling);
        if (surface.edited && !surface.body && !surface.reach)
            head = profile.levelForUnits(snapshot->cells.fill(cell));
        surface.topFill = uint8_t(std::lround(head * 255));
        if (profile.unitsAt(head) == 0) surface = {};
    }
    return std::pair{bed, surface};
}

std::optional<std::pair<int, WaterSurface>> ChunkManager::waterSurfaceAt(
    int x, int z) {
    const TileImage image = topology().canonicalTile(x, z);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || z < 0) return std::nullopt;
    const auto* column = waterColumnAt({x, 0, z});
    if (!column) return std::nullopt;
    const int bed = column->waterBedY();
    auto surface = column->mobileWater();
    if (reservoirs())
        surface = reservoirs()->snapshot()->project(
            terrainWorld.hydrology.get(), x, z, bed, surface);
    return std::pair{bed, surface};
}

bool ChunkManager::usesSoilQuality() const {
    return terrainWorld.generatorVersion >= WorldMeta::SoilQualityVersion;
}

GroundCoverProfile ChunkManager::coverProfileAt(int64_t x, int64_t z,
                                                uint8_t soilId,
                                                bool submerged) {
    if (terrainWorld.regions.empty() || !soilAssets ||
        !soilAssets->hasStorage<GroundCover>())
        return {};
    const auto w = wrap();
    const int64_t wx = w.enabled() ? w.wrapTile(x) : x;
    int64_t wz = z;
    if (w.wrapsZ()) {
        wz = w.wrapTileZ(z);
    } else if (terrainWorld.height > 0) {
        wz = std::clamp<int64_t>(
            z, 0, int64_t(terrainWorld.height) * WorldWrap::RegionSize - 1);
    }
    const Vec2u rc{unsigned(wx / TerrainTuning::RegionX),
                   unsigned(wz / TerrainTuning::RegionZ)};
    const auto& terrain = terrainNeighborhood(rc);
    const auto& region = terrain.at(rc.x, rc.y);
    const bool contextual = terrainWorld.generatorVersion >=
                            WorldMeta::GroundCoverWaterColumnVersion;
    if (!soilId || soilId == region.soil.soil_id) {
        if (contextual && submerged) return region.submerged_cover;
        return region.cover;
    }
    // A replaced substrate chooses its own cover from the region's climate
    // and vegetation, while the quality comes from the column.
    return contextual ? GroundCoverGenerator::select(
                            region.region, soilId, *soilAssets,
                            terrainWorld.genSettings.feature_seed, submerged)
                      : GroundCoverGenerator::select(
                            region.region, soilId, *soilAssets,
                            terrainWorld.genSettings.feature_seed);
}

bool ChunkManager::floraHabitatValid(const ChunkCoord& coord,
                                     const FloraInstance& plant,
                                     const FloraSpeciesRule& rule) {
    if (!rule.water.required) return true;
    const int x = int(coord.x) * Chunk::SIZE_X + plant.tileX();
    const int y = int(coord.y) * Chunk::SIZE_Y + plant.y;
    const int z = int(coord.z) * Chunk::SIZE_Z + plant.tileZ();
    const auto water = waterSurfaceAt(x, z);
    if (!water) return true;  // not resolvable yet; rechecked on load
    const auto [ground, surface] = *water;
    (void)ground;
    if (!surface.wet() || surface.reach ||
        surface.body > GeneratedHydrology::Sea)
        return false;
    const int depth = surface.depth(y);
    if (depth < rule.heightTiles ||
        !rule.water.depth_tiles.contains(float(depth)))
        return false;
    // The actual waterline, including a partial top fill, must cover the
    // whole colony.
    if (double(y) + rule.heightTiles > surface.height() + 1e-6) return false;
    // Drained, filled or frozen cells in the loaded slab invalidate the
    // habitat even when the generated water baseline still says wet. Check
    // the whole colony, not just the cell above the anchor.
    for (int h = 1; h <= rule.heightTiles; ++h)
        if (const Tile* above = tileAt(x, y + h, z))
            if (above->isSolid() || above->liquid != LiquidType::Water)
                return false;
    return true;
}

void ChunkManager::setEnvironment(std::shared_ptr<const EnvironmentMap> value) {
    ++environmentRevision_;
    if (!value) value = std::make_shared<const EnvironmentMap>();
    if (value == environment) return;
    auto previous = std::move(environment);
    environment = std::move(value);
    std::unordered_set<ChunkCoord> affected;
    for (const auto& [coord, chunk] : *previous) {
        (void)chunk;
        if (!environment->contains(coord)) affected.insert(coord);
    }
    for (const auto& [coord, chunk] : *environment) {
        (void)chunk;
        if (!previous->contains(coord))
            affected.insert(coord);
        else if (previous->at(coord) != chunk)
            affected.insert(coord);
    }
    const auto wrapX = wrap();
    auto remesh = affected;
    const ChunkEnvironment empty;
    const auto slab = [&](const EnvironmentMap& map,
                          const ChunkCoord& coord) -> const ChunkEnvironment& {
        const auto found = map.find(coord);
        return found == map.end() || !found->second ? empty : *found->second;
    };
    for (const auto& coord : affected) {
        std::bitset<Chunk::SIZE_X * Chunk::SIZE_Z> dirtyWater;
        // Mesh snapshots consult adjacent slabs only across their shared face.
        const auto invalidateBorder = [&](uint16_t index) {
            const int x = index % Chunk::SIZE_X;
            const int y = index / Chunk::SIZE_X % Chunk::SIZE_Y;
            const int z = index / (Chunk::SIZE_X * Chunk::SIZE_Y);
            dirtyWater.set(z * Chunk::SIZE_X + x);
            const auto neighbor = [&](int dx, int dy, int dz) {
                const auto nx = wrapX.wrapChunk(int64_t(coord.x) + dx);
                const auto ny = int64_t(coord.y) + dy;
                const auto nz = wrapX.wrapChunkZ(int64_t(coord.z) + dz);
                if (nx >= 0 && ny >= 0 && nz >= 0)
                    remesh.insert({unsigned(nx), unsigned(ny), unsigned(nz)});
            };
            if (x == 0) neighbor(-1, 0, 0);
            if (x == Chunk::SIZE_X - 1) neighbor(1, 0, 0);
            if (y == 0) neighbor(0, -1, 0);
            if (y == Chunk::SIZE_Y - 1) neighbor(0, 1, 0);
            if (z == 0) neighbor(0, 0, -1);
            if (z == Chunk::SIZE_Z - 1) neighbor(0, 0, 1);
        };
        const auto& before = slab(*previous, coord);
        const auto& after = slab(*environment, coord);
        for (const auto& [index, cell] : before) {
            const auto found = after.find(index);
            if (found == after.end() ||
                (cell != found->second &&
                 (!cell || !found->second || *cell != *found->second)))
                invalidateBorder(index);
        }
        for (const auto& [index, cell] : after) {
            (void)cell;
            if (!before.contains(index)) invalidateBorder(index);
        }
        // Reproject only columns where changed solid geometry can affect water.
        const auto inputs =
            columnInputs.find((uint64_t{coord.x} << 32) | coord.z);
        if (reservoirs() && dirtyWater.any() && inputs != columnInputs.end()) {
            bool changed = false;
            withChunkLocked(coord, [&](Chunk& chunk) {
                changed =
                    reconcileWater(chunk, coord, inputs->second.data.get(),
                                   false, &dirtyWater);
            });
            if (changed) markLightChanged(coord);
        }
    }
    for (const auto& coord : remesh) markDirty(coord, true);
}

std::shared_ptr<const ChunkEnvironment> ChunkManager::environmentFor(
    const ChunkCoord& coord) const {
    if (!environment) return {};
    const auto found = environment->find(coord);
    return found == environment->end() ? nullptr : found->second;
}

CellPieceEdit ChunkManager::setCellPieces(
    TilePos pos, SolidCellRevision expected,
    std::span<const CellPiece> replacement, bool playerEdit) {
    const auto wrapping = wrap();
    const auto x = wrapping.wrapTile(pos.x);
    const int y = pos.y, z = canonicalTileZ(pos.z);
    if (x < 0 || y < 0 || z < 0) return CellPieceEdit::NotLoaded;
    const ChunkCoord coord{unsigned(x / Chunk::SIZE_X),
                           unsigned(y / Chunk::SIZE_Y),
                           unsigned(z / Chunk::SIZE_Z)};
    const int lx = x % Chunk::SIZE_X, ly = y % Chunk::SIZE_Y,
              lz = z % Chunk::SIZE_Z;
    const auto index = Chunk::cell(lx, ly, lz);
    {
        std::lock_guard<std::mutex> lock(tileAtMutex);
        const auto it = chunks.find(coord);
        if (it == chunks.end() || it->second.state != ChunkState::Ready)
            return CellPieceEdit::NotLoaded;
        auto& handle = it->second;
        if (expected != SolidCellRevision{handle.identity,
                                          handle.meshTopologyRevision, index})
            return CellPieceEdit::Stale;
        if (replacement.size() > Chunk::MaxPiecesPerCell)
            return CellPieceEdit::TooMany;
        if (soilAssets) {
            const auto blockCount =
                soilAssets->getStorage<Block>().items.size();
            if (std::ranges::any_of(replacement, [&](const CellPiece& piece) {
                    return piece.geometry.blockId > blockCount;
                }))
                return CellPieceEdit::Invalid;
        }
        std::vector<Chunk::PieceRemoval> removals;
        if (playerEdit && handle.structureBaseline) {
            removals = handle.data->structurePieceRemovals(
                index, handle.structureBaseline->solidCellAt(index),
                replacement);
            if (handle.data->removedStructurePieces().size() + removals.size() >
                Chunk::MaxPieceRemovals)
                return CellPieceEdit::TooMany;
        }
        PieceProvenance origin;
        if (replacement.size() == 1) {
            const auto& piece = replacement.front().geometry;
            if (const auto shape = piece.legacyShape())
                origin = ChunkMeshSnapshot::legacyOrigin(
                    index,
                    {Tile{.block_id = piece.blockId, .lightLevel = {}}, *shape},
                    handle.structureBaseline.get(), grownBlocks());
        }
        const auto result = handle.data->setPieces(
            index, replacement, origin,
            playerEdit && replacement.size() == 1 &&
                replacement.front().origin.kind != PieceOrigin::Player);
        if (result != CellPieceEdit::Applied) return result;
        handle.data->addPieceRemovals(removals);
        // Player edits do not bump meshTopologyRevision here; the cached
        // partial-cell water profile must still go.
        profileCache.erase({int(x), y, z});
        const auto* root = handle.data->rootAt(index);
        if (playerEdit &&
            (!root || std::ranges::none_of(replacement, [&](const auto& p) {
                return p.origin ==
                       PieceProvenance{PieceOrigin::Structure, root->owner};
            })))
            handle.data->markRootEdited(index);
    }
    if (playerEdit) return CellPieceEdit::Applied;
    markDirty(coord, true);
    for (const auto [axis, local, size] :
         {std::array{0, lx, Chunk::SIZE_X}, std::array{1, ly, Chunk::SIZE_Y},
          std::array{2, lz, Chunk::SIZE_Z}}) {
        if (local != 0 && local != size - 1) continue;
        int64_t adjacent[] = {coord.x, coord.y, coord.z};
        adjacent[axis] += local == 0 ? -1 : 1;
        adjacent[0] = wrapping.wrapChunk(adjacent[0]);
        if (adjacent[0] >= 0 && adjacent[1] >= 0 && adjacent[2] >= 0)
            markDirty({unsigned(adjacent[0]), unsigned(adjacent[1]),
                       unsigned(adjacent[2])},
                      true);
    }
    return CellPieceEdit::Applied;
}

const RootVoxel* ChunkManager::rootAt(int x, int y, int z) {
    x = int(wrap().wrapTile(x));
    z = canonicalTileZ(z);
    if (x < 0 || y < 0 || z < 0) return nullptr;
    const auto* chunk =
        getChunk({unsigned(x / Chunk::SIZE_X), unsigned(y / Chunk::SIZE_Y),
                  unsigned(z / Chunk::SIZE_Z)});
    return chunk ? chunk->rootAt(Chunk::cell(
                       x % Chunk::SIZE_X, y % Chunk::SIZE_Y, z % Chunk::SIZE_Z))
                 : nullptr;
}
namespace {
TilePos waterEditPosition(ChunkCoord coord, uint16_t cell) {
    return {
        int(coord.x) * Chunk::SIZE_X + cell % Chunk::SIZE_X,
        int(coord.y) * Chunk::SIZE_Y + (cell / Chunk::SIZE_X) % Chunk::SIZE_Y,
        int(coord.z) * Chunk::SIZE_Z + cell / (Chunk::SIZE_X * Chunk::SIZE_Y)};
}
}  // namespace

void ChunkManager::unregister(const ChunkCoord& coord) {
    const auto found = chunks.find(coord);
    const bool existed = found != chunks.end();
    if (existed) {
        if (const auto& chunk = found->second.data; chunk && chunk->rootTerrain)
            for (auto cell : chunk->rootTerrain->edited) {
                const auto p = waterEditPosition(coord, cell);
                waterEdits.erase(p);
                setWaterDrop(p);
                lastChannelSurvey.erase(p);
            }
        const auto rc = found->second.regionCoord;
        for (const auto body : found->second.waterBodies) {
            auto it = waterChunks.find(body);
            it->second.erase(coord);
            if (it->second.empty()) waterChunks.erase(it);
        }
        for (const auto reach : found->second.waterReaches) {
            auto it = waterReachChunks.find(reach);
            it->second.erase(coord);
            if (it->second.empty()) waterReachChunks.erase(it);
        }
        chunks.erase(found);
        meshed.erase(coord);
        if (--regionRegistrations.at(rc) == 0) {
            regionRegistrations.erase(rc);
            regionTerrain.erase(rc);
            regionLayers.erase(rc);
            regionSoils.erase(rc);
            regionCeilings.erase(rc);
            releaseTreeSets();
        }
        const uint64_t column = (uint64_t{coord.x} << 32) | coord.z;
        if (--columnInputs.at(column).registrations == 0) {
            columnInputs.erase(column);
            columnTopY.erase(column);
            columnReleased.emit(column);
        }
    }
    pending.erase(coord);
    generationQueue.erase(coord);
    rebaseQueue.erase(coord);
    meshQueue.erase(coord);
    liquidMotion.erase(coord);
    // Submitted jobs own all their inputs. Their identities prevent publication
    // into a replacement chunk, and unloading never waits for a worker.
    if (existed) removed.emit(coord);
}
void ChunkManager::markDirty(const ChunkCoord& coord, bool urgent,
                             bool waterOnly) {
    auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready) return;
    auto& handle = it->second;
    handle.dirtyPending = true;
    handle.meshUrgent |= urgent;
    ++handle.meshRevision;
    if (!waterOnly) handle.meshTopologyRevision = handle.meshRevision;
    if (mesher) meshQueue.insert(coord);
}

void ChunkManager::setFullCells(
    std::shared_ptr<const anym::placeables::FullCellOverlay> overlay) {
    if (!overlay)
        overlay = std::make_shared<const anym::placeables::FullCellOverlay>();
    const auto before =
        fullCells_
            ? fullCells_
            : std::make_shared<const anym::placeables::FullCellOverlay>();
    auto changed = anym::placeables::changedFullCellChunks(*before, *overlay);
    fullCells_ = std::move(overlay);
    if (changed.empty()) return;

    const anym::placeables::FullCellChange update{fullCells_->revision(),
                                                  changed};
    for (const anym::placeables::PlacedChunk& chunk : changed) {
        const auto merge =
            [&](const anym::placeables::FullCellOverlay& source,
                std::optional<anym::placeables::WorldAabb>& bounds) {
                const auto next = source.chunkBounds(chunk);
                if (!next) return;
                if (!bounds) {
                    bounds = *next;
                } else {
                    bounds->min.x = std::min(bounds->min.x, next->min.x);
                    bounds->min.y = std::min(bounds->min.y, next->min.y);
                    bounds->min.z = std::min(bounds->min.z, next->min.z);
                    bounds->max.x = std::max(bounds->max.x, next->max.x);
                    bounds->max.y = std::max(bounds->max.y, next->max.y);
                    bounds->max.z = std::max(bounds->max.z, next->max.z);
                }
            };
        std::optional<anym::placeables::WorldAabb> bounds;
        merge(*before, bounds);
        merge(*fullCells_, bounds);
        if (bounds && reservoirs()) {
            const auto cell = [](double value) {
                return int(std::clamp(std::floor(value),
                                      double(std::numeric_limits<int>::min()),
                                      double(std::numeric_limits<int>::max())));
            };
            reservoirs()->wakeLocalBox(
                {cell(bounds->min.x) - 1, cell(bounds->min.y) - 1,
                 cell(bounds->min.z) - 1},
                {cell(bounds->max.x) + 1, cell(bounds->max.y) + 1,
                 cell(bounds->max.z) + 1},
                wrap().tiles);
        }
        if (chunk.y < 0 || chunk.y >= Y_CHUNKS || chunk.x < 0 || chunk.z < 0)
            continue;
        const ChunkCoord coord{unsigned(chunk.x), unsigned(chunk.y),
                               unsigned(chunk.z)};
        markDirty(coord, false, true);
        markLightChanged(coord);
        waterChanged.emit(coord);
    }
    fullCellsChanged.emit(update);
}

bool ChunkManager::fullCellAt(int x, int y, int z) const {
    if (!fullCells_ || fullCells_->empty()) return false;
    const TileImage image = topology().canonicalTile(x, z, y);
    return fullCells_->contains(image.canonical.x, y, image.canonical.z);
}

void ChunkManager::markModified(const ChunkCoord& coord) {
    auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready) return;
    it->second.persistDirty = true;
    it->second.edited.reset();
    markDirty(coord, true);
    // Edited cells change opacity, which the light volumes encode.
    lightChanged.emit(coord);
}
void ChunkManager::markLightChanged(const ChunkCoord& coord) {
    auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready) return;
    lightChanged.emit(coord);
}
FloraLayer ChunkManager::regenerateFlora(const ChunkCoord& coord,
                                         uint32_t salt) {
    const auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready ||
        floraTable->empty() || terrainWorld.regions.empty())
        return {};
    const auto columns = generatedColumns(coord.x, coord.z);
    if (!columns) return {};
    const auto terrain = terrainShared(it->second.regionCoord);
    const auto tiles = getChunkShared(coord);
    const auto trees = treeColumn(coord.x, coord.z);
    FloraGenerationInput input{
        floraTable.get(),  terrain.get(), columns.get(), coord,
        floraSeed_ ^ salt, tiles.get(),   floraSeed_};
    if (trees) input.treeDiscs = &trees->discs;
    return generateFlora(input);
}

std::shared_ptr<const TreeColumn> ChunkManager::treeColumn(
    unsigned chunkX, unsigned chunkZ) const {
    const auto it = columnInputs.find((uint64_t{chunkX} << 32) | chunkZ);
    return it == columnInputs.end() ? nullptr : it->second.trees;
}
void ChunkManager::setTreeStamp(const ChunkCoord& coord, TreeStamp stamp,
                                bool persist) {
    auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready) return;
    it->second.trees = stamp;
    if (persist) it->second.persistDirty = true;
}

void ChunkManager::setTreeOverrides(TreeOverridesPtr value) {
    overrides =
        value ? std::move(value) : std::make_shared<const TreeOverrideMap>();
    ++treeRevision_;
}

ChunkManager::BillboardSet ChunkManager::billboards(Vec2u region) const {
    const auto it = billboardSets.find(region);
    return it == billboardSets.end() ? nullptr : it->second;
}

void ChunkManager::wantBillboards(std::vector<Vec2u> regions) {
    billboardWishes = std::move(regions);
    billboardWishNext = 0;
}

void ChunkManager::dispatchBillboards() {
    if (treeTable->empty() || terrainWorld.regions.empty()) return;
    while (billboardJobs.size() < MaxBillboardJobs &&
           billboardWishNext < billboardWishes.size()) {
        const Vec2u region = billboardWishes[billboardWishNext++];
        if (billboardSets.contains(region) ||
            std::any_of(
                billboardJobs.begin(), billboardJobs.end(),
                [&](const BillboardJob& j) { return j.region == region; }))
            continue;
        billboardJobs.push_back(
            {region,
             pool.submit_task(
                 [world = &terrainWorld, assets = soilAssets, table = treeTable,
                  region, seed = treeSeed, near = landmarksNear(region),
                  overrides = overrides] {
                     const auto terrain =
                         TerrainNeighborhood::capture(*world, region, *assets);
                     RegionTreesInput input{table.get(), &terrain, region, seed,
                                            &near};
                     input.overrides = overrides.get();
                     return regionBillboards(input);
                 },
                 BS::pr::low),
             overrides});
    }
}

void ChunkManager::releaseBillboards(double x, double z, double range) {
    const auto wrapX = wrap();
    const auto& topo = topology();
    const bool sphere = topo.isSphere();
    const double tiles = TerrainTuning::RegionX;
    const int64_t ex = int64_t(std::floor(x / tiles));
    const int64_t ez = int64_t(std::floor(z / tiles));
    std::erase_if(billboardSets, [&](const auto& entry) {
        double dx = 0, dz = 0;
        if (sphere) {
            const RegionImage image = topo.nearestRegionImage(
                {int(entry.first.x), int(entry.first.y)}, ex, ez);
            dx = (double(image.unwrappedX) + 0.5) * tiles - x;
            dz = (double(image.unwrappedZ) + 0.5) * tiles - z;
        } else {
            const double cx = (entry.first.x + 0.5) * tiles;
            const double cz = (entry.first.y + 0.5) * tiles;
            dx = wrapX.deltaX(cx, x);
            dz = cz - z;
        }
        return dx * dx + dz * dz > (range + tiles) * (range + tiles);
    });
}

std::vector<TreeInstancePtr> ChunkManager::landmarkTrees(double x, double z,
                                                         double range) {
    std::vector<TreeInstancePtr> out;
    const auto wrapX = wrap();
    const auto& topo = topology();
    const bool sphere = topo.isSphere();
    int jobs = 0;
    for (const auto& site : landmarks) {
        double dx = 0, dz = 0;
        if (sphere) {
            const PointImage image = topo.nearestPointImage(
                double(site.x) + 0.5, double(site.z) + 0.5, x, z);
            dx = image.x - x;
            dz = image.z - z;
        } else {
            dx = wrapX.deltaX(double(site.x), x);
            dz = double(site.z) - z;
        }
        if (dx * dx + dz * dz > range * range) continue;
        const uint64_t key = (uint64_t(0xFF) << 56) |
                             (uint64_t(site.x) & 0xFFFFFFF) << 28 |
                             (uint64_t(site.z) & 0xFFFFFFF);
        if (const auto it = landmarkCache.find(key);
            it != landmarkCache.end()) {
            out.push_back(it->second);
            continue;
        }
        // At most a couple of new region jobs per call.
        const Vec2u region{unsigned(site.x / TerrainTuning::RegionX),
                           unsigned(site.z / TerrainTuning::RegionZ)};
        if (jobs >= 2 || landmarkRegionsBuilt.contains(region)) continue;
        if (!treeRequests.contains(region) &&
            std::none_of(
                treeJobs.begin(), treeJobs.end(),
                [&](const TreeJob& j) { return j.region == region; })) {
            ++jobs;
            regionTrees(region);
        }
    }
    return out;
}

void ChunkManager::updateTree(const TreeInstancePtr& tree,
                              const TreeTileBox& oldBounds) {
    if (const auto it = landmarkCache.find(tree->key);
        it != landmarkCache.end())
        it->second = tree;
    const Vec2u region{unsigned(tree->anchor.x / TerrainTuning::RegionX),
                       unsigned(tree->anchor.z / TerrainTuning::RegionZ)};
    if (const auto it = treeSets.find(region); it != treeSets.end()) {
        auto set = std::make_shared<TreeSet>(*it->second);
        const auto at = std::find_if(
            set->begin(), set->end(),
            [&](const TreeInstancePtr& t) { return t->key == tree->key; });
        if (at != set->end())
            *at = tree;
        else
            set->push_back(tree);
        std::sort(set->begin(), set->end(),
                  [](const auto& a, const auto& b) { return a->key < b->key; });
        it->second = std::move(set);
    }
    refreshTreeColumns({&oldBounds, &tree->bounds});
    ++treeRevision_;
}

void ChunkManager::removeTree(const TreeInstancePtr& tree) {
    landmarkCache.erase(tree->key);
    const Vec2u region{unsigned(tree->anchor.x / TerrainTuning::RegionX),
                       unsigned(tree->anchor.z / TerrainTuning::RegionZ)};
    if (const auto it = treeSets.find(region); it != treeSets.end()) {
        auto set = std::make_shared<TreeSet>(*it->second);
        std::erase_if(*set, [&](const TreeInstancePtr& t) {
            return t->key == tree->key;
        });
        it->second = std::move(set);
    }
    // Its billboard goes too (rebuilt on the renderer's next wish).
    billboardSets.erase(region);
    ++billboardRevision_;
    refreshTreeColumns({&tree->bounds});
    ++treeRevision_;
}

void ChunkManager::refreshTreeColumns(
    std::initializer_list<const TreeTileBox*> boxes) {
    // Rebuild the tree lists while their region sets are ready.
    const auto wrapX = wrap();
    for (const auto* box : boxes) {
        if (box->empty()) continue;
        for (int64_t cz = box->z0 / Chunk::SIZE_Z;
             cz <= (box->z1 - 1) / Chunk::SIZE_Z; ++cz)
            for (int64_t cx =
                     int64_t(std::floor(double(box->x0) / Chunk::SIZE_X));
                 cx <= int64_t(std::floor(double(box->x1 - 1) / Chunk::SIZE_X));
                 ++cx) {
                int64_t wz = cz;
                if (wrapX.wrapsZ())
                    wz = wrapX.wrapChunkZ(wz);
                else if (wz < 0)
                    continue;
                const int64_t wx = wrapX.enabled() ? wrapX.wrapChunk(cx) : cx;
                if (wx < 0) continue;
                const uint64_t key = (uint64_t(wx) << 32) | uint64_t(wz);
                const auto column = columnInputs.find(key);
                if (column == columnInputs.end() || !column->second.trees)
                    continue;
                column->second.trees.reset();
                column->second.structures.reset();
                const auto handle =
                    chunks.find({unsigned(wx), 0, unsigned(wz)});
                if (handle != chunks.end())
                    prepareTrees({unsigned(wx), 0, unsigned(wz)},
                                 handle->second.regionCoord);
                columnStructuresChanged.emit(key);
            }
    }
}

TreeStamp ChunkManager::treeStamp(const ChunkCoord& coord) const {
    const auto it = chunks.find(coord);
    return it != chunks.end() && it->second.state == ChunkState::Ready
               ? it->second.trees
               : TreeStamp{};
}

std::optional<float> ChunkManager::floraAnchorHeight(
    const ChunkCoord& coord, const FloraInstance& plant,
    const FloraSpeciesRule& rule) {
    const int x = int(coord.x) * Chunk::SIZE_X + plant.tileX();
    const int y = int(coord.y) * Chunk::SIZE_Y + plant.y;
    const int z = int(coord.z) * Chunk::SIZE_Z + plant.tileZ();
    const auto anchor = solidCellAt({x, y, z});
    if (!anchor) return std::nullopt;
    const auto height = floraCellSupportHeight(rule, anchor->cell,
                                               plant.localX() - plant.tileX(),
                                               plant.localZ() - plant.tileZ());
    if (!height || !rule.large) return height;

    const auto footprint = floraVolume(plant, coord, rule);
    for (int dz = 0; dz < footprint.sizeZ; ++dz)
        for (int dx = 0; dx < footprint.sizeX; ++dx) {
            const int px = int(footprint.minX) + dx;
            const int pz = int(footprint.minZ) + dz;
            if (px == x && pz == z) continue;
            const auto cell = solidCellAt({px, y, pz});
            // Unloaded footprint tiles are rechecked once they are ready.
            if (cell && !floraCellSupportHeight(rule, cell->cell, 0, 0))
                return std::nullopt;
        }
    return height;
}

FloraLayerPtr ChunkManager::flora(const ChunkCoord& coord) const {
    const auto it = chunks.find(coord);
    return it != chunks.end() && it->second.state == ChunkState::Ready
               ? it->second.flora
               : nullptr;
}
void ChunkManager::setFlora(const ChunkCoord& coord, FloraLayerPtr layer,
                            bool persist) {
    auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready) return;
    if (layer && layer->empty()) layer = nullptr;
    it->second.flora = std::move(layer);
    if (persist) it->second.persistDirty = true;
    floraChanged.emit(coord);
}
bool ChunkManager::isPersistDirty(const ChunkCoord& coord) const {
    const auto it = chunks.find(coord);
    return it != chunks.end() && it->second.persistDirty;
}
void ChunkManager::snapshotColumn(unsigned cx, unsigned cz,
                                  RegionSnapshot& out) {
    std::lock_guard<std::mutex> lock(tileAtMutex);
    for (unsigned y = 0; y < Y_CHUNKS; ++y) {
        const ChunkCoord coord{cx, y, cz};
        auto it = chunks.find(coord);
        if (it == chunks.end() || it->second.state != ChunkState::Ready ||
            !it->second.persistDirty)
            continue;
        it->second.persistDirty = false;
        const auto index = RegionData::localIndex(coord);
        out.chunks.emplace_back(
            index, std::make_shared<const Chunk>(*it->second.data));
        out.flora.emplace_back(index, it->second.flora);
        out.trees.emplace_back(index, it->second.trees);
        out.structureBaselines.emplace_back(index,
                                            it->second.structureBaseline);
    }
}

RegionSnapshot ChunkManager::snapshotRegion(Vec2u region) {
    RegionSnapshot snapshot;
    const ChunkCoord origin{region.x * CHUNKS_PER_REGION, 0,
                            region.y * CHUNKS_PER_REGION};
    std::lock_guard<std::mutex> lock(tileAtMutex);
    for (unsigned y = 0; y < Y_CHUNKS; ++y)
        for (unsigned z = 0; z < CHUNKS_PER_REGION; ++z)
            for (unsigned x = 0; x < CHUNKS_PER_REGION; ++x) {
                const ChunkCoord coord{origin.x + x, y, origin.z + z};
                auto it = chunks.find(coord);
                if (it == chunks.end() ||
                    it->second.state != ChunkState::Ready ||
                    !it->second.persistDirty)
                    continue;
                it->second.persistDirty = false;
                const auto index = RegionData::localIndex(coord);
                snapshot.chunks.emplace_back(
                    index, std::make_shared<const Chunk>(*it->second.data));
                // Layers are immutable: sharing is a snapshot.
                snapshot.flora.emplace_back(index, it->second.flora);
                snapshot.trees.emplace_back(index, it->second.trees);
                snapshot.structureBaselines.emplace_back(
                    index, it->second.structureBaseline);
            }
    return snapshot;
}
void ChunkManager::markAllDirty() {
    for (auto& [coord, handle] : chunks)
        if (handle.state == ChunkState::Ready) markDirty(coord);
}
int ChunkManager::getColumnTopY(unsigned x, unsigned z) const {
    auto it = columnTopY.find((uint64_t{x} << 32) | z);
    return it == columnTopY.end()
               ? WORLD_HEIGHT_Y - 1
               : std::max(it->second, getStructureTopY(x, z));
}
int ChunkManager::getStructureTopY(unsigned x, unsigned z) const {
    const auto it = columnInputs.find((uint64_t{x} << 32) | z);
    return it == columnInputs.end() || !it->second.structures
               ? INT_MIN
               : it->second.structures->projectedTop().value_or(INT_MIN);
}
void ChunkManager::raiseColumnTopY(unsigned x, unsigned z, int y) {
    auto& top = columnTopY[(uint64_t{x} << 32) | z];
    top = std::max(top, y);
}

bool ChunkManager::canMesh(ChunkCoord coord) const {
    const auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready ||
        it->second.meshState == MeshState::Queued)
        return false;
    if (it->second.meshState == MeshState::Built) return true;
    constexpr int offsets[6][3] = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                                   {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
    for (const auto& offset : offsets) {
        const int64_t y = int64_t{coord.y} + offset[1];
        if (y < 0 || y >= Y_CHUNKS) continue;  // world edge above/below
        const ChunkImage image = topology().canonicalChunk(
            int64_t{coord.x} + offset[0], y, int64_t{coord.z} + offset[2]);
        // A bounded legacy torus edge needs no neighbor. A sphere has no
        // horizontal edge: every oriented face image must be available.
        if (!topology().isSphere() && terrainWorld.width > 0 &&
            terrainWorld.height > 0 &&
            (image.canonical.z >=
             unsigned(terrainWorld.height * CHUNKS_PER_REGION)))
            continue;
        if (!isReady({image.canonical.x, unsigned(y), image.canonical.z}))
            return false;
    }
    return true;
}

ChunkMesher::WaterDropFn ChunkManager::captureWaterDrops(
    ChunkCoord coord) const {
    if (waterDrops.empty()) return {};
    const auto chart = topology();
    decltype(waterDrops) drops;
    const int y0 = int(coord.y) * Chunk::SIZE_Y;
    for (int z = -1; z <= Chunk::SIZE_Z; ++z)
        for (int x = -1; x <= Chunk::SIZE_X; ++x) {
            const auto p = chart
                               .canonicalTile(int(coord.x) * Chunk::SIZE_X + x,
                                              int(coord.z) * Chunk::SIZE_Z + z)
                               .canonical;
            const auto key = ReservoirSnapshot::columnKey(p.x, p.z);
            if (const auto it = waterDrops.find(key); it != waterDrops.end())
                for (const auto& drop : it->second)
                    if (drop.top >= y0 - 1 && drop.bottom <= y0 + Chunk::SIZE_Y)
                        drops[key].push_back(drop);
        }
    if (drops.empty()) return {};
    return [chart, drops = std::move(drops)](int x, int y, int z) {
        const auto p = chart.canonicalTile(x, z).canonical;
        const auto it = drops.find(ReservoirSnapshot::columnKey(p.x, p.z));
        ChunkMesher::DropSample sample;
        if (it == drops.end()) return sample;
        for (const auto& drop : it->second) {
            if (y < drop.bottom || y > drop.top) continue;
            const float fill = y == drop.top ? drop.entryHeight : 1.f;
            const float lip = drop.top + drop.entryHeight;
            if (fill > sample.height ||
                (fill == sample.height && lip > sample.lip))
                sample = {fill, lip, float(drop.bottom)};
        }
        return sample;
    };
}

void ChunkManager::submitMesh(ChunkCoord coord) {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Capture mesh snapshot");
    auto& handle = chunks.at(coord);
    ChunkMeshSnapshot data;
    std::unordered_map<ChunkCoord, ChunkMeshSnapshot> neighbors;
    {
        // Copy center and borders together. Sparse tables and structure
        // baselines are immutable while any snapshot owns them.
        std::lock_guard<std::mutex> lock(tileAtMutex);
        const auto capture = [&](const ChunkCoord& at,
                                 const ChunkHandle& source) {
            return ChunkMeshSnapshot{
                std::make_shared<const Chunk>(*source.data),
                source.structureBaseline, grownBlocks(), environmentFor(at)};
        };
        data = capture(coord, handle);
        const int offsets[6][3] = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                                   {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
        for (const auto& offset : offsets) {
            const int64_t y = int64_t{coord.y} + offset[1];
            if (y < 0 || y >= Y_CHUNKS) continue;
            const ChunkImage image = topology().canonicalChunk(
                int64_t{coord.x} + offset[0], y, int64_t{coord.z} + offset[2]);
            const ChunkCoord neighbor{image.canonical.x, unsigned(y),
                                      image.canonical.z};
            if (const auto it = chunks.find(neighbor);
                it != chunks.end() && it->second.state == ChunkState::Ready &&
                !neighbors.contains(neighbor))
                neighbors.emplace(neighbor, capture(neighbor, it->second));
        }
    }
    const auto column = columnInputs.find((uint64_t{coord.x} << 32) | coord.z);
    auto terrain = column == columnInputs.end() ? nullptr : column->second.data;
    const auto water = reservoirs() ? reservoirs()->snapshot() : nullptr;
    if (water) terrain = projectedColumns(terrain, coord.x, coord.z, *water);
    ChunkMesher::LiquidMotions motions;
    if (const auto recent = liquidMotion.find(coord);
        recent != liquidMotion.end())
        for (const auto& [index, event] : recent->second)
            motions.emplace(index, event.motion);
    auto dropHeight = captureWaterDrops(coord);
    const auto structures =
        column == columnInputs.end() ? nullptr : column->second.structures;
    CoverClimate climate;
    if (!terrainWorld.regions.empty())
        for (int corner = 0; corner < 4; ++corner) {
            const auto [humidity, temperature] = ground_cover_climate::at(
                terrainWorld, double(coord.x + (corner & 1)) * Chunk::SIZE_X,
                double(coord.z + (corner >> 1)) * Chunk::SIZE_Z);
            climate.humidity[corner] = humidity;
            climate.temperature_c[corner] = temperature;
        }
    const auto identity = handle.identity, revision = handle.meshRevision;
    const auto priority = handle.meshUrgent ? BS::pr::high : BS::pr::normal;
    auto future = pool.submit_task(
        [coord, data, neighbors = std::move(neighbors), builder = *mesher,
         identity, revision, topology = this->topology(),
         depth = terrainWorld.height * 128, climate, terrain, structures, water,
         hydrology = terrainWorld.hydrology, motions = std::move(motions),
         dropHeight = std::move(dropHeight)]() {
            ANYM_PROFILE_ZONE_NAMED("Worker/Chunk mesh");
            ANYM_PROFILE_ZONE_TEXT_FMT("chunk %u,%u,%u", coord.x, coord.y,
                                       coord.z);
            const unsigned aboveY = coord.y + 1;
            const std::optional<structure_voxels::Slab> above =
                !neighbors.contains({coord.x, aboveY, coord.z}) && structures &&
                        aboveY < Y_CHUNKS && structures->mayContain(aboveY)
                    ? structures->rasterize(aboveY)
                    : std::nullopt;
            auto mesh = builder.build(
                *data.chunk, coord,
                [&](int x, int y, int z) -> ChunkMesher::Neighbour {
                    static const Tile outside{};
                    // Horizontal ownership uses the signed unwrapped cell and
                    // the joint block parity; vertical rows are canonical.
                    if (y < 0 || y >= int(Y_CHUNKS) * Chunk::SIZE_Y)
                        return &outside;
                    const int64_t signedX = floorDivI(x, Chunk::SIZE_X);
                    const int64_t signedZ = floorDivI(z, Chunk::SIZE_Z);
                    const int64_t cy = y / Chunk::SIZE_Y;
                    const ChunkImage image =
                        topology.canonicalChunk(signedX, cy, signedZ);
                    if (!topology.isSphere() && topology.enabled() &&
                        !topology.wrapsZ() && depth > 0) {
                        if (signedZ < 0) return nullptr;
                        if (image.canonical.z >=
                            unsigned(depth / Chunk::SIZE_Z))
                            return &outside;
                    }
                    const ChunkCoord canonical{image.canonical.x, unsigned(cy),
                                               image.canonical.z};
                    auto it = neighbors.find(canonical);
                    if (it == neighbors.end()) return nullptr;
                    const int lx = int(int64_t(x) - signedX * Chunk::SIZE_X);
                    const int lz = int(int64_t(z) - signedZ * Chunk::SIZE_Z);
                    return {it->second, lx, y % Chunk::SIZE_Y, lz, image.turn};
                },
                climate,
                [&](int x, int y, int z) -> const Tile* {
                    if (!terrain) return nullptr;
                    static const Tile solid{.block_id = 1, .lightLevel = {}};
                    static const Tile water{.liquid = LiquidType::Water,
                                            .liquidLevel = 255,
                                            .lightLevel = {}};
                    static const Tile air{};
                    const int lx = x % Chunk::SIZE_X, lz = z % Chunk::SIZE_Z;
                    const auto& column =
                        terrain->columns[lz * Chunk::SIZE_X + lx];
                    if (column.solidAt(y)) return &solid;
                    if (above &&
                        above->tileAt(structure_voxels::cellIndex(lx, 0, lz)))
                        return &solid;
                    return column.water.fills(y, column.waterBedY()) ? &water
                                                                     : &air;
                },
                [&](int x, int z) -> std::pair<int, WaterSurface> {
                    const int lx = x - int(coord.x) * Chunk::SIZE_X;
                    const int lz = z - int(coord.z) * Chunk::SIZE_Z;
                    if (terrain && lx >= 0 && lx < Chunk::SIZE_X && lz >= 0 &&
                        lz < Chunk::SIZE_Z) {
                        const auto& column =
                            terrain->columns[lz * Chunk::SIZE_X + lx];
                        return {column.waterBedY(), column.water};
                    }
                    if (!hydrology) return {-1, {}};
                    const TileImage image = topology.canonicalTile(x, z);
                    x = image.canonical.x;
                    z = image.canonical.z;
                    const auto oriented = [&](WaterSurface surface) {
                        if (image.turn == SurfaceTurn::Rotate180)
                            surface.flow = {-surface.flow.x, -surface.flow.y};
                        return surface;
                    };
                    if (!water ||
                        (water->localTop(x, z) < 0 &&
                         std::none_of(
                             water->levels.begin(), water->levels.end(),
                             [&](const auto& changed) {
                                 return hydrology->mayContainBody(
                                     changed.first, x, z, x + 1, z + 1);
                             }))) {
                        auto [ground, surface] =
                            hydrology->sampleRiverColumn(x, z);
                        if (water)
                            surface = water->project(hydrology.get(), x, z,
                                                     ground, surface);
                        if (ground < 0 && terrain &&
                            terrain
                                ->columns[std::clamp(lz, 0, Chunk::SIZE_Z - 1) *
                                              Chunk::SIZE_X +
                                          std::clamp(lx, 0, Chunk::SIZE_X - 1)]
                                .water.reach) {
                            std::tie(ground, surface) =
                                hydrology->sampleColumn(x, z);
                            if (water)
                                surface = water->project(hydrology.get(), x, z,
                                                         ground, surface);
                        }
                        return {ground, oriented(surface)};
                    }
                    const auto [ground, baseline] =
                        hydrology->sampleColumn(x, z);
                    return {ground,
                            oriented(water->project(hydrology.get(), x, z,
                                                    ground, baseline))};
                },
                data.environment.get(), motions.empty() ? nullptr : &motions,
                dropHeight);
            return FinishedMesh{coord, std::move(mesh), identity, revision};
        },
        priority);
    meshJobs.push_back({coord, identity, std::move(future)});
    handle.meshState = MeshState::Queued;
    handle.dirtyPending = false;
    handle.meshUrgent = false;
    meshQueue.erase(coord);
}

void ChunkManager::collect() {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Collect finished jobs");
    using namespace std::chrono_literals;
    for (size_t i = 0; i < billboardJobs.size();) {
        if (billboardJobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(billboardJobs[i]);
        billboardJobs.erase(billboardJobs.begin() + i);
        // A tree was removed meanwhile: the renderer asks again.
        if (job.overrides != overrides) continue;
        billboardSets[job.region] =
            std::make_shared<const std::vector<TreeBillboard>>(
                job.future.get());
        ++billboardRevision_;
    }
    dispatchBillboards();
    for (size_t i = 0; i < treeJobs.size();) {
        if (treeJobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(treeJobs[i]);
        treeJobs.erase(treeJobs.begin() + i);
        auto set = job.future.get();
        // A tree was cut or planted meanwhile: build the set again.
        if (job.overrides != overrides) {
            regionTrees(job.region);
            continue;
        }
        for (const auto& tree : set)
            if (const auto* rule = treeTable->find(tree->species);
                rule && rule->landmark)
                landmarkCache[tree->key] = tree;
        if (landmarkRegions.contains(job.region))
            landmarkRegionsBuilt.insert(job.region);
        treeSets[job.region] = std::make_shared<const TreeSet>(std::move(set));
        ++treeSetsRevision_;
    }
    for (size_t i = 0; i < generationJobs.size();) {
        if (generationJobs[i].future.wait_for(0s) !=
            std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(generationJobs[i]);
        generationJobs.erase(generationJobs.begin() + i);
        GeneratedChunk data;
        try {
            data = job.future.get();
        } catch (...) {
            if (auto it = chunks.find(job.coord);
                it != chunks.end() && it->second.identity == job.identity)
                generationQueue.insert(job.coord);
            throw;
        }
        publishGenerated(job.coord, job.identity, std::move(data));
    }
    for (size_t i = 0; i < meshJobs.size();) {
        if (meshJobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(meshJobs[i]);
        meshJobs.erase(meshJobs.begin() + i);
        FinishedMesh result;
        try {
            result = job.future.get();
        } catch (...) {
            if (auto it = chunks.find(job.coord);
                it != chunks.end() && it->second.identity == job.identity) {
                it->second.meshState =
                    it->second.uploaded ? MeshState::Built : MeshState::None;
                markDirty(job.coord);
            }
            throw;
        }
        auto it = chunks.find(result.coord);
        if (it == chunks.end() || it->second.identity != result.identity)
            continue;
        auto& handle = it->second;
        handle.meshState = MeshState::Built;
        if (!handle.canPublishMesh(result.revision)) {
            meshQueue.insert(result.coord);
            continue;
        }
        readyMeshes.push_back(std::move(result));
    }
}

void ChunkManager::estimateSkyLight(
    Chunk& chunk, ChunkCoord coord,
    const std::function<std::pair<int, WaterSurface>(int x, int z)>& surface) {
    const int base = int(coord.y) * Chunk::SIZE_Y;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            // Open sky above the chunk: its top is above the column's
            // surface. Water seen from the top keeps the sweep's falloff.
            const auto [ground, water] = surface(x, z);
            const int top = base + Chunk::SIZE_Y - 1;
            if (top <= ground) continue;
            const Tile& first = chunk.tiles[z][Chunk::SIZE_Y - 1][x];
            const int above =
                first.isLiquid() ? std::max(0, water.topTile() - top) : 0;
            int value = above ? std::max(0, 15 - waterOpacity(water.topFill) -
                                                8 * (above - 1))
                              : 15;
            for (int y = Chunk::SIZE_Y - 1; y >= 0 && value > 0; --y) {
                Tile& tile = chunk.tiles[z][y][x];
                if (tile.isSolid()) break;
                if (tile.lightLevel.sun_exposure < value)
                    tile.lightLevel.sun_exposure = uint8_t(value);
                if (tile.liquid == LiquidType::Water)
                    value = std::max(0, value - waterOpacity(tile.liquidLevel));
                else if (tile.isLiquid())
                    value = std::max(0, value - 8);
            }
        }
}

void ChunkManager::publishGenerated(ChunkCoord coord, uint64_t identity,
                                    GeneratedChunk data) {
    auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.identity != identity) return;
    const uint64_t key = (uint64_t{coord.x} << 32) | coord.z;
    const auto column = columnInputs.find(key);
    if (data.structuresUsed) {
        if (column == columnInputs.end() ||
            column->second.structures != data.structuresUsed) {
            generationQueue.insert(coord);
            return;
        }
    }
    const auto inputs =
        column != columnInputs.end() ? column->second.data : nullptr;
    if (data.data && reservoirs() && inputs) {
        if (!data.fromDisk) {
            data.data->projectsWater = true;
            for (int z = 0; z < Chunk::SIZE_Z; ++z)
                for (int x = 0; x < Chunk::SIZE_X; ++x) {
                    const auto baseline =
                        inputs->columns[z * Chunk::SIZE_X + x].water;
                    if (!baseline.body && !baseline.reach) continue;
                    for (auto& row : data.data->tiles[z])
                        if (row[x].liquid == LiquidType::Water)
                            row[x].waterOrigin = WaterOrigin::Reservoir;
                }
        }
        reconcileWater(*data.data, coord, inputs.get());
        if (data.data->projectsWater) indexWater(coord, *inputs);
    }
    if (data.data && reservoirs()) projectLava(*data.data, coord, inputs.get());
    // Start new chunks with estimated sunlight until their sweep arrives.
    if (data.data) {
        auto projected = inputs;
        if (const auto* water = reservoirs())
            projected =
                projectedColumns(inputs, coord.x, coord.z, *water->snapshot());
        const int top = getColumnTopY(coord.x, coord.z);
        estimateSkyLight(*data.data, coord, [&](int x, int z) {
            if (!projected) return std::pair{top, WaterSurface::sea(top)};
            const auto& sample = projected->columns[z * Chunk::SIZE_X + x];
            return std::pair{sample.surface_y, sample.water};
        });
    }
    {
        std::lock_guard<std::mutex> lock(tileAtMutex);
        it->second.data = std::move(data.data);
        it->second.state = ChunkState::Ready;
        it->second.persistDirty = !data.fromDisk || data.floraRegrown ||
                                  data.treesPlaced || data.baselineChanged ||
                                  data.iceApplied;
        it->second.edited = data.edited;
        it->second.structureBaseline = std::move(data.structureBaseline);
        it->second.flora = std::move(data.flora);
        it->second.trees = data.trees;
    }
    pending.erase(coord);
    if (auto* water = reservoirs()) {
        const TilePos base{int(coord.x) * Chunk::SIZE_X,
                           int(coord.y) * Chunk::SIZE_Y,
                           int(coord.z) * Chunk::SIZE_Z};
        // Samples taken while this slab was unknown are superseded now that
        // its voxels exist. Drop the affected frontier rather than resuming
        // a route through geometry that was never verified.
        for (auto it = basinSurveys.begin(); it != basinSurveys.end();) {
            if (it->second->survey &&
                it->second->survey->intersectsBox(base.x - 1, base.z - 1,
                                                  base.x + Chunk::SIZE_X,
                                                  base.z + Chunk::SIZE_Z)) {
                lastChannelSurvey.erase(it->first);
                it = basinSurveys.erase(it);
            } else {
                ++it;
            }
        }
        water->wakeLocalBox({base.x - 1, base.y - 1, base.z - 1},
                            {base.x + Chunk::SIZE_X, base.y + Chunk::SIZE_Y,
                             base.z + Chunk::SIZE_Z},
                            wrap().tiles);
        lakeJoinsPending |= water->snapshot()->poolIntersects(
            base.x - 1, base.z - 1, base.x + Chunk::SIZE_X + 1,
            base.z + Chunk::SIZE_Z + 1, wrap().tiles);
    }
    if (const auto* chunk = getChunk(coord);
        reservoirs() && chunk && chunk->rootTerrain)
        for (auto cell : chunk->rootTerrain->edited) {
            const auto p = waterEditPosition(coord, cell);
            const auto* baseline = waterColumnAt(p);
            if (baseline && !baseline->bedFast() &&
                (baseline->water.reach || baseline->water.body) &&
                baseline->water.fills(p.y, baseline->waterBedY())) {
                if (const auto* tile = tileAt(p.x, p.y, p.z);
                    tile && tile->isSolid())
                    waterTopologyEdits.insert(p);
                if (baseline->water.reach ||
                    baseline->water.body > GeneratedHydrology::Sea) {
                    reservoirs()->clearChannelMouth(p);
                    continue;
                }
            }
            if (reservoirs()->hasBreach(p)) continue;
            if (waterIntakeCandidate(p)) {
                waterEdits.insert(p);
                waterTopologyEdits.insert(p);
            }
        }
    markDirty(coord);
    resumeLava(coord);
    becameReady.emit(coord);
    if (data.baselineChanged) structureRebased.emit(coord);
}

void ChunkManager::dispatchGeneration() {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Dispatch generation");
    if (generationQueue.empty()) return;
    auto started = std::chrono::steady_clock::now();
    const auto anchor = [&](ChunkCoord coord) {
        const auto target = pending.at(coord).beneficiary.value_or(coord);
        // A camera moving into a former sky prerequisite must not demote
        // that chunk to the old beneficiary's distant height.
        return generationQueue.distance(coord, focus) <
                       generationQueue.distance(target, focus)
                   ? coord
                   : target;
    };
    const int focusX = int(std::floor(focus.x)) / Chunk::SIZE_X;
    const int focusY = int(std::floor(focus.y)) / Chunk::SIZE_Y;
    const int focusZ = int(std::floor(focus.z)) / Chunk::SIZE_Z;
    const ChunkCoord focusChunk{unsigned(std::max(0, focusX)),
                                unsigned(std::max(0, focusY)),
                                unsigned(std::max(0, focusZ))};
    ++generationOrderUses;
    const bool focusMoved = !generationOrderValid ||
                            generationOrderFocus != focusChunk ||
                            generationOrderFocusY != focusY;
    // The queue can grow without the camera moving (a region opens and
    // requests a whole column). Refresh then, or periodically so newly
    // requested near chunks are not starved by the cached window.
    const bool queueGrew =
        generationQueue.size() > generationOrderQueueSize + DispatchWindow;
    if (focusMoved || queueGrew || generationOrderUses >= 32) {
        generationOrder =
            generationQueue.nearest(focus, anchor, DispatchWindow);
        generationOrderValid = true;
        generationOrderFocus = focusChunk;
        generationOrderFocusY = focusY;
        generationOrderUses = 0;
        generationOrderQueueSize = generationQueue.size();
    }
    const auto& order = generationOrder;
    started = std::chrono::steady_clock::now();
    // Whether the tree sets around a region are built, once per region and
    // update: with a landmark in the world a chunk reads sets up to
    // landmarkRadius regions away (hundreds of lookups), and the queue
    // holds thousands of chunks of a few regions.
    struct RegionTrees {
        bool ready = false, asked = false;
    };
    std::unordered_map<uint64_t, RegionTrees> regionReady;
    const auto regionState = [&](ChunkCoord c, Vec2u region) -> RegionTrees* {
        const uint64_t column = (uint64_t{c.x} << 32) | c.z;
        if (const auto it = columnInputs.find(column);
            it != columnInputs.end() && it->second.trees)
            return nullptr;  // the column is built
        const auto [it, inserted] =
            regionReady.try_emplace((uint64_t{region.x} << 32) | region.y);
        if (inserted) it->second.ready = treesReady(c, region);
        return &it->second;
    };
    const auto treesReadyMemo = [&](ChunkCoord c, Vec2u region) {
        const auto* state = regionState(c, region);
        return !state || state->ready;
    };
    size_t next = 0;
    int air = 0;
    // The starvation guard picks the oldest chunk at most once per update
    // and only among chunks whose tree sets are built: a chunk waiting for
    // trees would otherwise be picked again and again (generationDispatches
    // only grows on a submit), spending the whole budget without progress.
    uint64_t oldestTriedAt = UINT64_MAX;
    // Past the budget, picks go on until one chunk made progress (while a
    // job slot is free), so an update never ends empty-handed.
    bool progressed = false;
    while (std::chrono::steady_clock::now() - started < dispatchBudget ||
           (!progressed && generationJobs.size() < maxGenerationJobs)) {
        const bool slots = generationJobs.size() < maxGenerationJobs;
        if (!slots && air >= AirChunksPerUpdate) break;
        std::optional<ChunkCoord> picked;
        bool oldest = false;
        if (slots && (generationDispatches + 1) % 16 == 0 &&
            oldestTriedAt != generationDispatches) {
            oldestTriedAt = generationDispatches;
            picked = generationQueue.best(
                focus, true,
                [&](ChunkCoord c) {
                    return treesReadyMemo(c, pending.at(c).region->coord);
                },
                anchor);
            oldest = picked.has_value();
        }
        if (!picked) {
            while (next < order.size() &&
                   !generationQueue.contains(order[next]))
                ++next;
            if (next == order.size()) {
                // The cached window is spent (or every chunk in it is
                // already running): rank the queue again next update.
                generationOrderValid = false;
                break;
            }
            picked = order[next++];
        }
        const auto coord = *picked;
        const auto& info = pending.at(coord);
        const auto identity = chunks.at(coord).identity;
        // Waiting for tree sets: ask for them once per region and move on
        // before computing the column (a whole window of waiting chunks
        // used to sample its terrain every update).
        if (auto* state = regionState(coord, info.region->coord);
            state && !state->ready) {
            if (!state->asked) prepareTrees(coord, info.region->coord);
            state->asked = true;
            continue;
        }
        const auto columns = prepareColumns(coord, *info.region);
        // Trees first: a chunk waits until the tree sets of the regions
        // around it are built (it stays queued meanwhile).
        const auto trees = prepareTrees(coord, info.region->coord);
        if (!trees) continue;
        const auto structures = prepareStructures(coord, *trees);
        const TreeStamp stamp{floraDay, TreeVersion};
        const bool terrainAir =
            columns && generator.isAirChunk(coord, *columns, snowBlockId);
        if (!info.stored && terrainAir && !structures->mayContain(coord.y) &&
            structures->projectedTop()) {
            // The oldest pick always proceeds so the starvation guard cannot
            // spin on an air chunk.
            if (air >= AirChunksPerUpdate && !oldest) continue;
            ++air;
            generationQueue.erase(coord);
            GeneratedChunk empty{std::make_shared<Chunk>(), false, false,
                                 nullptr};
            empty.trees = stamp;
            publishGenerated(coord, identity, std::move(empty));
            progressed = true;
            continue;
        }
        if (!slots) continue;
        // Plants are generated for slabs holding a surface tile.
        std::shared_ptr<const TerrainNeighborhood> terrain;
        if (columns && !floraTable->empty()) {
            int low = INT_MAX, high = INT_MIN;
            for (const auto& c : columns->columns) {
                low = std::min(low, c.surface_y);
                high = std::max(high, c.surface_y);
            }
            const int base = int(coord.y) * Chunk::SIZE_Y;
            if (high >= base && low < base + Chunk::SIZE_Y)
                terrain = terrainShared(info.region->coord);
        }
        auto future = pool.submit_task(
            [generator = generator, coord, columns, origin = info.regionOrigin,
             region = *info.region,
             layers = regionLayers.at(info.region->coord),
             soil = regionSoils.at(info.region->coord), stored = info.stored,
             storedFlora = info.storedFlora,
             savedBaseline = info.storedBaseline, terrain, rules = floraTable,
             seed = floraSeed_, day = floraDay, trees, treeRules = treeTable,
             structures, hasOtherKinds = !structureKinds->empty(), terrainAir,
             stamp, ice = iceBlockId, snow = snowBlockId] {
                ANYM_PROFILE_ZONE_NAMED("Worker/Chunk generation");
                ANYM_PROFILE_ZONE_TEXT_FMT("chunk %u,%u,%u", coord.x, coord.y,
                                           coord.z);
                // The first worker for this column computes its actual top
                // before any chunk is published. Sky jobs share the projection.
                if (!structures->empty()) structures->skyTops();
                auto slab = !stored || hasOtherKinds
                                ? structures->rasterize(coord.y)
                                : std::optional<structure_voxels::Slab>{};
                const auto baseline =
                    hasOtherKinds
                        ? structureBaselineFor(slab, coord, columns.get(),
                                               treeRules->grown())
                        : nullptr;
                const auto plants = [&](const Chunk* tiles) -> FloraLayerPtr {
                    if (!terrain) return nullptr;
                    FloraGenerationInput input{rules.get(),
                                               terrain.get(),
                                               columns.get(),
                                               coord,
                                               seed ^ floraEpochSalt(day),
                                               tiles,
                                               seed};
                    input.treeDiscs = &trees->discs;
                    auto layer = generateFlora(input);
                    for (auto& p : layer.instances) p.birthDay += day;
                    layer.resolvedDay = day;
                    return layer.empty() ? nullptr
                                         : std::make_shared<const FloraLayer>(
                                               std::move(layer));
                };
                auto result = std::make_shared<Chunk>();
                if (stored) {
                    try {
                        chunk_codec::decode(*stored, *result);
                        const auto& grown = treeRules->grown();
                        const bool reshapeRoots = result->legacyRootShape;
                        if (reshapeRoots) result->restoreRootSubstrate(grown);
                        bool baselineChanged = !savedBaseline && baseline;
                        if (savedBaseline) {
                            try {
                                const auto previous =
                                    decodeStructureBaseline(*savedBaseline);
                                baselineChanged = reconcileStructure(
                                    *result, previous.get(), baseline.get());
                            } catch (const SerializationError& e) {
                                std::cerr << "Ignoring unreadable structure "
                                             "baseline: "
                                          << e.what() << '\n';
                                baselineChanged = true;
                            }
                        }
                        const bool iceApplied =
                            columns && applyFeatureIce(*result, coord, region,
                                                       *columns, ice, snow) > 0;
                        const bool edited =
                            columns
                                ? differsFromGeneration(
                                      *result, coord, *columns, region, layers,
                                      baseline.get(), grown, ice, snow)
                                : result->hasShapes();
                        GeneratedChunk out{result, true, edited, nullptr};
                        out.structuresUsed = structures;
                        out.baselineChanged = baselineChanged;
                        out.iceApplied = iceApplied;
                        const auto growRoots = [&](double since,
                                                   bool legacyBark = false) {
                            if (!columns) return false;
                            const auto roots = treeRootChanges(
                                *result, coord, *trees, *treeRules, *columns,
                                since, day, legacyBark);
                            applyTreeWoodChanges(*result, roots);
                            return !roots.empty();
                        };
                        // Chunks saved before trees existed get whole trees
                        // once; later ones catch up on growth and on cuts
                        // made while they were unloaded (only wood of the
                        // same tree generator version).
                        const auto addTrees = [&] {
                            if (reshapeRoots) {
                                growRoots(-INFINITY);
                                out.treesPlaced = true;
                            }
                            if (!out.trees.placed()) {
                                placeTreeWood(*result, coord, *trees,
                                              *treeRules, day);
                                if (!reshapeRoots) growRoots(-INFINITY);
                                out.trees = stamp;
                                out.treesPlaced = true;
                                return;
                            }
                            // The same day still catches up on cuts: the
                            // chunk may have been saved earlier that day,
                            // before the cut (its wood would stay, unseen
                            // high up, and shade the ground below).
                            const bool legacyBark =
                                out.trees.version == TreeBarkOnlyVersion;
                            const bool addRootCollar =
                                out.trees.version ==
                                TreeBeforeRootCollarVersion;
                            if ((!legacyBark && !addRootCollar &&
                                 out.trees.version != TreeVersion) ||
                                out.trees.day > day)
                                return;
                            const auto changes = treeWoodChanges(
                                *result, coord, *trees, *treeRules,
                                out.trees.day, day, legacyBark);
                            applyTreeWoodChanges(*result, changes);
                            const bool backfill = legacyBark || addRootCollar;
                            const bool rootsChanged =
                                !reshapeRoots &&
                                growRoots(backfill ? -INFINITY : out.trees.day,
                                          backfill);
                            out.treesPlaced = reshapeRoots || rootsChanged ||
                                              legacyBark || !changes.empty();
                            out.trees = stamp;
                        };
                        if (storedFlora) {
                            try {
                                auto layer = flora_codec::decode(*storedFlora,
                                                                 &out.trees);
                                if (!layer.empty())
                                    out.flora =
                                        std::make_shared<const FloraLayer>(
                                            std::move(layer));
                                addTrees();
                                out.structureBaseline = baseline;
                                return out;
                            } catch (const std::exception& e) {
                                std::cerr << "Saved plants of chunk " << coord.x
                                          << ',' << coord.y << ',' << coord.z
                                          << " are unreadable (" << e.what()
                                          << "); regrowing\n";
                                out.trees = {};
                            }
                        }
                        addTrees();
                        // Older saves: regrow generated plants where the
                        // ground still allows them.
                        out.flora = plants(result.get());
                        out.floraRegrown = out.flora != nullptr;
                        out.structureBaseline = baseline;
                        return out;
                    } catch (const std::exception& e) {
                        std::cerr << "Saved chunk " << coord.x << ',' << coord.y
                                  << ',' << coord.z << " is unreadable ("
                                  << e.what() << "); regenerating\n";
                    }
                }
                if (!terrainAir)
                    generator.generateChunk(*result, coord, origin, region,
                                            layers, soil, columns.get(), ice,
                                            snow);
                if (columns && !terrainAir)
                    applyTreeWoodChanges(
                        *result,
                        treeRootChanges(*result, coord, *trees, *treeRules,
                                        *columns, -INFINITY, day));
                if (stored && !hasOtherKinds)
                    slab = structures->rasterize(coord.y);
                if (slab) structure_voxels::stamp(*result, *slab);
                GeneratedChunk out{result, false, false, plants(nullptr)};
                out.trees = stamp;
                out.structuresUsed = structures;
                out.structureBaseline = baseline;
                return out;
            },
            info.beneficiary ? BS::pr::high : BS::pr::normal);
        generationJobs.push_back({coord, identity, std::move(future)});
        generationQueue.erase(coord);
        ++generationDispatches;
        progressed = true;
    }
}

void ChunkManager::withdrawOutside(ChunkCoord centre, int radius) {
    const auto inside = [&](ChunkCoord c) {
        const ChunkImage image =
            topology().nearestChunkImage(c, centre.x, centre.z);
        const int64_t dx = image.unwrapped.x - int64_t(centre.x);
        const int64_t dz = image.unwrapped.z - int64_t(centre.z);
        return std::abs(dx) <= radius &&
               std::abs(int64_t(c.y) - int64_t(centre.y)) <= radius &&
               std::abs(dz) <= radius;
    };
    std::vector<ChunkCoord> stale;
    generationQueue.forEach([&](ChunkCoord c) {
        if (inside(c)) return;
        const auto& info = pending.at(c);
        if (info.beneficiary && inside(*info.beneficiary)) return;
        stale.push_back(c);
    });
    for (const auto c : stale) {
        generationQueue.erase(c);
        auto& handle = chunks.at(c);
        if (handle.state == ChunkState::Queued)
            handle.state = ChunkState::Unloaded;
        pending.at(c).beneficiary.reset();
    }
}

bool ChunkManager::hasNoGeometry(ChunkCoord coord) const {
    const auto it = chunks.find(coord);
    if (it == chunks.end() || it->second.state != ChunkState::Ready ||
        !it->second.data)
        return false;
    if (const auto env = environmentFor(coord); env && !env->empty())
        return false;
    const Tile* first = &it->second.data->tiles[0][0][0];
    const Tile* last = first + Chunk::SIZE_X * Chunk::SIZE_Y * Chunk::SIZE_Z;
    if (std::all_of(first, last, [](const Tile& t) { return t.isAir(); }))
        return true;
    if (it->second.data->hasShapes() || it->second.data->hasCompounds() ||
        !std::all_of(first, last, [](const Tile& t) { return t.isSolid(); }))
        return false;
    // A solid chunk has no visible face only when every face neighbour is
    // loaded and its touching layer is solid too. World edges and missing
    // neighbours take the regular mesher path.
    const int offsets[6][3] = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                               {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
    for (const auto& o : offsets) {
        const int64_t y = int64_t{coord.y} + o[1];
        if (y < 0 || y >= Y_CHUNKS) return false;
        const ChunkImage image = topology().canonicalChunk(
            int64_t{coord.x} + o[0], y, int64_t{coord.z} + o[2]);
        const ChunkCoord canonical{image.canonical.x, unsigned(y),
                                   image.canonical.z};
        const auto n = chunks.find(canonical);
        if (n == chunks.end() || n->second.state != ChunkState::Ready ||
            !n->second.data)
            return false;
        if (const auto env = environmentFor(canonical); env && !env->empty())
            return false;
        const auto& neighbor = *n->second.data;
        const bool rotated = image.turn == SurfaceTurn::Rotate180;
        for (int a = 0; a < Chunk::SIZE_X; ++a)
            for (int b = 0; b < Chunk::SIZE_X; ++b) {
                const int lx = o[0] ? (o[0] > 0 ? 0 : Chunk::SIZE_X - 1) : b;
                const int ly =
                    o[1] ? (o[1] > 0 ? 0 : Chunk::SIZE_Y - 1) : (o[0] ? b : a);
                const int lz = o[2] ? (o[2] > 0 ? 0 : Chunk::SIZE_Z - 1) : a;
                const int cx = rotated ? Chunk::SIZE_X - 1 - lx : lx;
                const int cz = rotated ? Chunk::SIZE_Z - 1 - lz : lz;
                const auto cell = neighbor.cellAt(cx, ly, cz);
                if (!cell.tile.isSolid() || cell.shape.code() ||
                    neighbor.hasCompoundAt(Chunk::cell(cx, ly, cz)))
                    return false;
            }
    }
    return true;
}

void ChunkManager::finishEmptyMesh(ChunkCoord coord) {
    auto& handle = chunks.at(coord);
    readyMeshes.push_back(
        FinishedMesh{coord, {}, handle.identity, handle.meshRevision});
    handle.meshState = MeshState::Built;
    handle.dirtyPending = false;
    handle.meshUrgent = false;
    meshQueue.erase(coord);
}

void ChunkManager::dispatchMeshes() {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Dispatch meshes");
    if (!mesher || meshQueue.empty()) return;
    auto started = std::chrono::steady_clock::now();
    const auto eligible = [&](ChunkCoord coord) { return canMesh(coord); };
    const auto order = meshQueue.nearest(
        focus, [](ChunkCoord coord) { return coord; }, DispatchWindow);
    started = std::chrono::steady_clock::now();
    size_t next = 0;
    bool progressed = false;
    while (std::chrono::steady_clock::now() - started < dispatchBudget ||
           (!progressed && meshJobs.size() < maxMeshJobs)) {
        const bool slots = meshJobs.size() < maxMeshJobs;
        std::optional<ChunkCoord> picked;
        if (slots && (meshDispatches + 1) % 16 == 0)
            picked = meshQueue.best(focus, true, eligible,
                                    [](auto coord) { return coord; });
        if (!picked) {
            while (next < order.size() &&
                   (!meshQueue.contains(order[next]) || !canMesh(order[next])))
                ++next;
            if (next == order.size()) break;
            picked = order[next++];
        }
        // Empty results skip the job and the seven chunk copies; they do
        // not occupy a worker slot.
        if (hasNoGeometry(*picked)) {
            finishEmptyMesh(*picked);
            progressed = true;
            continue;
        }
        if (!slots) continue;
        submitMesh(*picked);
        ++meshDispatches;
        progressed = true;
    }
}

void ChunkManager::updateStructureBaselines(WorldEditor* editor) {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Update structure baselines");
    using namespace std::chrono_literals;
    using namespace structure_voxels;
    for (size_t i = 0; i < structureJobs.size();) {
        if (structureJobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(structureJobs[i]);
        structureJobs.erase(structureJobs.begin() + i);
        const auto found = chunks.find(job.coord);
        if (found == chunks.end() || found->second.identity != job.identity)
            continue;
        if (job.revision != structureRevision) {
            rebaseQueue.insert(job.coord);
            continue;
        }
        StructureSlab baseline;
        try {
            baseline = job.future.get();
        } catch (const std::exception& error) {
            std::cerr << "Structure revision failed: " << error.what() << '\n';
            rebaseQueue.insert(job.coord);
            continue;
        }
        const auto& old = found->second.structureBaseline;
        if (!old && !baseline) continue;
        std::vector<BlockChange> changes;
        bool changed = false;
        withChunkLocked(job.coord, [&](Chunk& chunk) {
            changed =
                reconcileStructure(chunk, old.get(), baseline.get(), job.coord,
                                   editor ? &changes : nullptr);
        });
        if (!changed) continue;
        found->second.structureBaseline = std::move(baseline);
        if (editor && !changes.empty())
            editor->publishStructureChanges(changes);
        else
            markModified(job.coord);
        structureRebased.emit(job.coord);
    }

    if (rebaseQueue.empty() || structureJobs.size() >= 2) return;
    rebaseQueue.setTopology(topology());
    rebaseQueue.setPeriodX(wrap().tiles);
    for (const auto& coord : rebaseQueue.ordered(focus, false)) {
        if (structureJobs.size() >= 2) break;
        const auto found = chunks.find(coord);
        if (found == chunks.end() || found->second.state != ChunkState::Ready) {
            rebaseQueue.erase(coord);
            continue;
        }
        const auto trees = prepareTrees(coord, found->second.regionCoord);
        if (!trees) continue;
        const auto column = prepareStructures(coord, *trees);
        const auto terrain =
            columnInputs.at((uint64_t{coord.x} << 32) | coord.z).data;
        rebaseQueue.erase(coord);
        if (!found->second.structureBaseline &&
            (structureKinds->empty() || !column->mayContain(coord.y)))
            continue;
        structureJobs.push_back(
            {coord, found->second.identity, structureRevision,
             pool.submit_task([column, coord, terrain, table = treeTable,
                               hasKinds = !structureKinds->empty()] {
                 return hasKinds ? structureBaselineFor(
                                       column->rasterize(coord.y), coord,
                                       terrain.get(), table->grown())
                                 : nullptr;
             })});
    }
}

void ChunkManager::update(WorldEditor* editor) {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Update");
    generationQueue.setTopology(topology());
    generationQueue.setPeriodX(wrap().tiles);
    meshQueue.setTopology(topology());
    meshQueue.setPeriodX(wrap().tiles);
    collect();
    dispatchGeneration();
    dispatchTreeJobs();
    updateStructureBaselines(editor);
    dispatchMeshes();

    ANYM_PROFILE_PLOT("Chunks/Registered", int64_t(chunks.size()));
    ANYM_PROFILE_PLOT("Chunks/Meshed", int64_t(meshed.size()));
    ANYM_PROFILE_PLOT("Chunks/Generation queue",
                      int64_t(generationQueue.size()));
    ANYM_PROFILE_PLOT("Chunks/Generation jobs", int64_t(generationJobs.size()));
    ANYM_PROFILE_PLOT("Chunks/Tree jobs", int64_t(treeJobs.size()));
    ANYM_PROFILE_PLOT("Chunks/Mesh queue", int64_t(meshQueue.size()));
    ANYM_PROFILE_PLOT("Chunks/Mesh jobs", int64_t(meshJobs.size()));
    ANYM_PROFILE_PLOT("Chunks/Ready meshes", int64_t(readyMeshes.size()));
    ANYM_PROFILE_PLOT("Chunks/Structure jobs", int64_t(structureJobs.size()));
}

MeshHandle* ChunkManager::getWaterMesh(const ChunkCoord& coord) {
    const auto it = chunks.find(coord);
    return it != chunks.end() && it->second.hasWaterGeometry
               ? &it->second.waterMesh
               : nullptr;
}

MeshHandle* ChunkManager::getMesh(const ChunkCoord& coord) {
    auto it = chunks.find(coord);
    // Keep the current uploaded mesh visible while its replacement is built.
    return it == chunks.end() || !it->second.initialised ? nullptr
                                                         : &it->second.mesh;
}

std::shared_ptr<const TerrainNeighborhood> ChunkManager::terrainShared(
    Vec2u region) {
    auto it = regionTerrain.find(region);
    if (it == regionTerrain.end())
        it = regionTerrain
                 .emplace(region, std::make_shared<const TerrainNeighborhood>(
                                      TerrainNeighborhood::capture(
                                          terrainWorld, region, *soilAssets)))
                 .first;
    return it->second;
}

std::shared_ptr<const ChunkColumnInputs> ChunkManager::prepareColumns(
    ChunkCoord coord, const Region& region) {
    // Synthetic/headless fixtures may deliberately omit the world map.
    if (terrainWorld.regions.empty()) return {};
    const uint64_t key = (uint64_t{coord.x} << 32) | coord.z;
    auto& cache = columnInputs.at(key);
    if (!cache.data)
        cache.data = std::make_shared<const ChunkColumnInputs>(
            TerrainSampler(terrainNeighborhood(region.coord))
                .columns(coord.x, coord.z));
    return cache.data;
}

int ChunkManager::generatedSurfaceY(unsigned tileX, unsigned tileZ,
                                    bool includeWaterCover) {
    tileX = unsigned(wrap().wrapTile(tileX));
    const Vec2u rc{tileX / TerrainTuning::RegionX,
                   tileZ / TerrainTuning::RegionZ};
    const TerrainSampler sampler(terrainNeighborhood(rc));
    const int ground = sampler.sample(tileX, tileZ).surface_y;
    // Generated water can also carry a one-block snow cap over feature ice.
    return includeWaterCover
               ? std::max(ground, sampler.water(tileX, tileZ, ground).surfaceY)
               : ground;
}

const TreeSet* ChunkManager::regionTrees(Vec2u region) {
    if (const auto it = treeSets.find(region); it != treeSets.end())
        return it->second.get();
    if (std::none_of(treeJobs.begin(), treeJobs.end(),
                     [&](const TreeJob& job) { return job.region == region; }))
        treeRequests.insert(region);
    return nullptr;
}

void ChunkManager::dispatchTreeJobs() {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Dispatch tree jobs");
    if (treeRequests.empty()) return;
    const auto worldWrap = wrap();
    // Requests no registered region needs any more (the player moved on)
    // are dropped; landmark regions stay, they are wanted from afar.
    std::erase_if(treeRequests, [&](Vec2u q) {
        if (landmarkRegions.contains(q) || treeWishes.contains(q)) return false;
        for (const auto& [rc, count] : regionRegistrations) {
            const int64_t dx = worldWrap.deltaRegion(rc.x, q.x);
            const int64_t dz = worldWrap.deltaRegionZ(rc.y, q.y);
            if (std::abs(dx) <= 2 && std::abs(dz) <= 2) return false;
        }
        return true;
    });
    if (treeJobs.size() >= maxTreeJobs || treeRequests.empty()) return;
    std::vector<std::pair<double, Vec2u>> order;
    order.reserve(treeRequests.size());
    for (const Vec2u q : treeRequests) {
        const double cx = (q.x + 0.5) * TerrainTuning::RegionX;
        const double cz = (q.y + 0.5) * TerrainTuning::RegionZ;
        const double dx = worldWrap.deltaX(cx, focus.x);
        const double dz = worldWrap.deltaZ(cz, focus.z);
        order.push_back({dx * dx + dz * dz, q});
    }
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
        return std::tie(a.first, a.second.x, a.second.y) <
               std::tie(b.first, b.second.x, b.second.y);
    });
    for (const auto& [distance, region] : order) {
        if (treeJobs.size() >= maxTreeJobs) break;
        treeRequests.erase(region);
        // The neighbourhood is captured on the worker: World and assets are
        // read-only while chunks stream.
        treeJobs.push_back(
            {region,
             pool.submit_task(
                 [world = &terrainWorld, assets = soilAssets, table = treeTable,
                  region, seed = treeSeed, near = landmarksNear(region),
                  overrides = overrides] {
                     const auto terrain =
                         TerrainNeighborhood::capture(*world, region, *assets);
                     RegionTreesInput input{table.get(), &terrain, region, seed,
                                            &near};
                     input.overrides = overrides.get();
                     return generateRegionTrees(input);
                 },
                 BS::pr::high),
             overrides});
    }
}

std::vector<TreeLandmark> ChunkManager::landmarksNear(Vec2u region) const {
    std::vector<TreeLandmark> near;
    for (const auto& site : landmarks) {
        const int64_t dx = WorldWrap::delta(site.x / TerrainTuning::RegionX,
                                            region.x, terrainWorld.width);
        const int64_t dz =
            terrainWorld.wrap().wrapsZ()
                ? WorldWrap::delta(site.z / TerrainTuning::RegionZ,
                                   int64_t(region.y), terrainWorld.height)
                : site.z / TerrainTuning::RegionZ - int64_t(region.y);
        if (std::abs(dx) <= landmarkRadius && std::abs(dz) <= landmarkRadius)
            near.push_back(site);
    }
    return near;
}

std::vector<Vec2u> ChunkManager::treeRegionsAround(Vec2u region) const {
    std::vector<Vec2u> out;
    std::unordered_set<Vec2u> seen;
    const auto wrapX = wrap();
    // Ordinary trees reach one region from their anchor, including the
    // plant exclusion margin. Farther sets must hold a landmark.
    constexpr int ordinaryRadius =
        int((TreeMaxReach + TreeDiscMargin + WorldWrap::RegionSize - 1) /
            WorldWrap::RegionSize);
    for (int dz = -landmarkRadius; dz <= landmarkRadius; ++dz)
        for (int dx = -landmarkRadius; dx <= landmarkRadius; ++dx) {
            int64_t z = int64_t(region.y) + dz;
            if (wrapX.wrapsZ())
                z = wrapX.wrapRegionZ(z);
            else if (z < 0 || z >= terrainWorld.height)
                continue;
            if (!wrapX.enabled() &&
                (int64_t(region.x) + dx < 0 ||
                 int64_t(region.x) + dx >= terrainWorld.width))
                continue;
            const Vec2u q{unsigned(wrapX.enabled() ? wrapX.wrapRegion(
                                                         int64_t(region.x) + dx)
                                                   : int64_t(region.x) + dx),
                          unsigned(z)};
            const bool near = std::abs(dx) <= ordinaryRadius &&
                              std::abs(dz) <= ordinaryRadius;
            if (!near && !landmarkRegions.contains(q)) continue;
            if (!seen.insert(q).second) continue;
            out.push_back(q);
        }
    return out;
}

bool ChunkManager::treesReady(ChunkCoord coord, Vec2u region) const {
    if (terrainWorld.regions.empty() || treeTable->empty()) return true;
    const uint64_t key = (uint64_t{coord.x} << 32) | coord.z;
    if (const auto it = columnInputs.find(key);
        it != columnInputs.end() && it->second.trees)
        return true;
    for (const Vec2u q : treeRegionsAround(region))
        if (!treeSets.contains(q)) return false;
    return true;
}

std::shared_ptr<const TreeColumn> ChunkManager::prepareTrees(ChunkCoord coord,
                                                             Vec2u region) {
    static const auto none = std::make_shared<const TreeColumn>();
    if (terrainWorld.regions.empty() || treeTable->empty()) return none;
    const uint64_t key = (uint64_t{coord.x} << 32) | coord.z;
    auto& cache = columnInputs.at(key);
    if (cache.trees) return cache.trees;
    std::vector<const TreeSet*> sets;
    bool ready = true;
    for (const Vec2u q : treeRegionsAround(region)) {
        const auto* set = regionTrees(q);
        if (!set) ready = false;
        sets.push_back(set);
    }
    if (!ready) return nullptr;
    cache.trees = std::make_shared<const TreeColumn>(
        makeTreeColumn(coord.x, coord.z, sets, topology()));
    return cache.trees;
}

structure_voxels::ColumnPtr ChunkManager::prepareStructures(
    ChunkCoord coord, const TreeColumn& trees) {
    auto& cache = columnInputs.at((uint64_t{coord.x} << 32) | coord.z);
    if (!cache.structures || cache.structuresDay != floraDay) {
        cache.structures = tree_wood_lod::columnVoxels(
            coord.x, coord.z, trees, *treeTable, floraDay, wrap(),
            *structureKinds, [this](const tree_wood_lod::Source& tree) {
                auto& cached = treeVoxels[tree.tree->key];
                if (cached.tree == tree.tree.get() && cached.age == tree.age)
                    if (const auto source = cached.source.lock()) return source;
                auto source = tree_wood_lod::voxels(tree);
                cached = {tree.tree.get(), tree.age, source};
                return source;
            });
        cache.structuresDay = floraDay;
    }
    return cache.structures;
}

void ChunkManager::wantTreeSets(const std::vector<Vec2u>& regions) {
    treeWishes = {regions.begin(), regions.end()};
    for (const Vec2u q : regions) regionTrees(q);
    releaseTreeSets();
}

void ChunkManager::releaseTreeSets() {
    const int width = terrainWorld.width;
    const size_t before = treeSets.size();
    std::erase_if(treeSets, [&](const auto& entry) {
        const Vec2u q = entry.first;
        if (treeWishes.contains(q)) return false;
        // Chunks of registered regions read sets two regions around, and
        // landmark sets up to landmarkRadius.
        const int keep = landmarkRegions.contains(q) ? landmarkRadius : 2;
        for (const auto& [rc, count] : regionRegistrations) {
            const int64_t dx = WorldWrap::delta(rc.x, q.x, width);
            const int64_t dz = int64_t(rc.y) - int64_t(q.y);
            if (std::abs(dx) <= keep && std::abs(dz) <= keep) return false;
        }
        return true;
    });
    if (treeSets.size() != before) {
        ++treeSetsRevision_;
        std::erase_if(treeVoxels, [](const auto& entry) {
            return entry.second.source.expired();
        });
    }
}

WaterVolume ChunkManager::transferWater(uint32_t body, WaterVolume amount,
                                        ReservoirExchange reason) {
    if (!terrainWorld.reservoirs) return 0;
    return terrainWorld.reservoirs->transfer(body, amount, reason);
}

WaterVolume ChunkManager::divertWater(uint32_t body, TilePos p,
                                      WaterVolume amount) {
    if (!terrainWorld.reservoirs) return 0;
    p.x = int(wrap().wrapTile(p.x));
    p.z = canonicalTileZ(p.z);
    if (p.x < 0 || p.y < 0 || p.z < 0) return 0;
    const ChunkCoord coord{unsigned(p.x / Chunk::SIZE_X),
                           unsigned(p.y / Chunk::SIZE_Y),
                           unsigned(p.z / Chunk::SIZE_Z)};
    const auto* chunk = getChunk(coord);
    if (!chunk || !chunk->projectsWater) return 0;
    const auto& tile = chunk->tiles[p.z % Chunk::SIZE_Z][p.y % Chunk::SIZE_Y]
                                   [p.x % Chunk::SIZE_X];
    if (tile.isSolid() ||
        (tile.isLiquid() && tile.waterOrigin != WaterOrigin::Local))
        return 0;
    const auto& columns =
        columnInputs.at((uint64_t{coord.x} << 32) | coord.z).data;
    if (!columns) return 0;
    const auto& c = columns->columns[(p.z % Chunk::SIZE_Z) * Chunk::SIZE_X +
                                     p.x % Chunk::SIZE_X];
    if (c.water.fills(p.y, c.waterBedY())) return 0;
    return terrainWorld.reservoirs->divert(body, p, amount);
}

float ChunkManager::aquiferAt(int x, int y, int z) {
    x = int(wrap().wrapTile(x));
    z = canonicalTileZ(z);
    if (x < 0 || y < 0 || z < 0) return 0;
    const auto coord =
        ChunkCoord{unsigned(x / Chunk::SIZE_X), unsigned(y / Chunk::SIZE_Y),
                   unsigned(z / Chunk::SIZE_Z)};
    const auto it = chunks.find(coord);
    if (it == chunks.end() || !it->second.data) return 0;
    const auto layers = regionLayers.find(it->second.regionCoord);
    if (layers == regionLayers.end()) return 0;
    const auto& tile =
        it->second.data
            ->tiles[z % Chunk::SIZE_Z][y % Chunk::SIZE_Y][x % Chunk::SIZE_X];
    if (!tile.isSolid()) return 0;
    const auto& region =
        terrainWorld.regions[it->second.regionCoord.y * terrainWorld.width +
                             it->second.regionCoord.x];
    const auto* column = waterColumnAt({x, y, z});
    const auto* rock = column && column->rock.layers ? &column->rock : nullptr;
    const int depth = (rock ? rock->ceiling : region.land_height_m) - y;
    if (depth < 0) return 0;
    const auto& stack = rock ? *rock->layers : layers->second;
    for (const auto& layer : stack)
        if (layer.type == RegionLayerType::Rock &&
            layer.block_id == tile.block_id) {
            const int top = layer.depth_from_surface_m;
            const int bottom = top + layer.thickness_m;
            if (depth >= top && depth < bottom) return layer.aquifer_saturation;
            if (terrainWorld.generatorVersion <
                WorldMeta::DepressionTerrainVersion)
                break;
        }
    return 0;
}

Reservoirs::CellAccess ChunkManager::waterAccess(TilePos p) {
    using Access = Reservoirs::CellAccess;
    p = topology().canonicalTile(p.x, p.z, p.y).canonical;
    if (p.x < 0 || p.y < 0 || p.y >= WORLD_HEIGHT_Y || p.z < 0 ||
        (terrainWorld.height && !topology().isSphere() && !wrap().wrapsZ() &&
         p.z >= int(terrainWorld.height) * 128))
        return Access::Blocked;
    // A certified full-cell item is a whole-tile fluid barrier even though it
    // is not a terrain tile and never enters a chunk.
    if (fullCells_ && fullCells_->contains(p.x, p.y, p.z))
        return Access::Blocked;
    const ChunkCoord coord{unsigned(p.x / Chunk::SIZE_X),
                           unsigned(p.y / Chunk::SIZE_Y),
                           unsigned(p.z / Chunk::SIZE_Z)};
    const auto* chunk = getChunk(coord);
    if (!chunk) return Access::Unknown;
    const auto& tile = chunk->tiles[p.z % Chunk::SIZE_Z][p.y % Chunk::SIZE_Y]
                                   [p.x % Chunk::SIZE_X];
    // A reservoir- or independent-liquid cell freezes local flow until the
    // owner reconciles it. Local credits may share a partially solid cell.
    if (tile.isLiquid() && tile.waterOrigin != WaterOrigin::Local)
        return Access::Blocked;
    if (tile.isSolid()) {
        if (!reservoirs() || !reservoirs()->partialCellWater())
            return Access::Blocked;
        const auto index = Chunk::cell(p.x % Chunk::SIZE_X, p.y % Chunk::SIZE_Y,
                                       p.z % Chunk::SIZE_Z);
        if (!chunk->hasCompoundAt(index) &&
            chunk->shapeAt(index) == TileShape{})
            return Access::Blocked;
        const auto geometry = chunk->solidCellAt(index).geometry();
        return geometry.isFull() ? Access::Blocked : Access::Open;
    }
    return Access::Open;
}

std::optional<fluid::Profile> ChunkManager::fluidProfileAt(TilePos p) {
    if (!reservoirs()) return std::nullopt;
    p = topology().canonicalTile(p.x, p.z, p.y).canonical;
    if (p.x < 0 || p.z < 0) return std::nullopt;
    if (fullCells_ && fullCells_->contains(p.x, p.y, p.z))
        return fluid::Profile::closed();
    // Open air and liquid-only cells are the overwhelming majority of every
    // local sweep. Avoid the snapshot and geometry path for them; a cell
    // with a partial solid still goes through the exact profile.
    const auto* tile = tileAt(p.x, p.y, p.z);
    if (!tile || !tile->isSolid()) return std::nullopt;
    const auto cell = solidCellAt(p);
    if (!cell) return std::nullopt;
    // An older ledger keeps every partial solid as a whole-cell barrier.
    if (!reservoirs()->partialCellWater())
        return cell->cell.hasSolid()
                   ? std::optional<fluid::Profile>(fluid::Profile::closed())
                   : std::nullopt;
    if (!cell->cell.usesGeometry())
        return cell->cell.hasSolid()
                   ? std::optional<fluid::Profile>(fluid::Profile::closed())
                   : std::nullopt;
    if (const auto it = profileCache.find(p);
        it != profileCache.end() && it->second.revision == cell->revision)
        return it->second.profile;
    auto profile = fluid::Profile::make(cell->cell.geometry());
    if (profileCache.size() >= MaxCachedProfiles) profileCache.clear();
    profileCache.insert_or_assign(p,
                                  CachedFluidProfile{cell->revision, profile});
    return profile;
}

uint8_t ChunkManager::waterOpeningAt(TilePos from, TilePos to,
                                     float sourceFill) {
    static const fluid::Profile open = fluid::Profile::open();
    const auto profile = [&](TilePos p) {
        const auto shape = fluidProfileAt(p);
        return shape ? *shape : open;
    };
    fluid::Profile a = profile(from);
    fluid::Profile b = profile(to);
    int dx = to.x - from.x, dy = to.y - from.y, dz = to.z - from.z;
    SurfaceTurn turn = SurfaceTurn::Identity;
    if (topology().isSphere()) {
        const TileImage image = topology().nearestTileImage(to, from.x, from.z);
        dx = image.unwrapped.x - from.x;
        dz = image.unwrapped.z - from.z;
        turn = image.turn;
    } else {
        if (wrap().tiles > 0)
            dx = int(WorldWrap::delta(to.x, from.x, wrap().tiles));
        dz = int(wrap().deltaTileZ(to.z, from.z));
    }
    if (turn == SurfaceTurn::Rotate180) b = b.rotated180();
    Face face = Face::PosX;
    if (dx)
        face = dx > 0 ? Face::PosX : Face::NegX;
    else if (dy)
        face = dy > 0 ? Face::PosY : Face::NegY;
    else if (dz)
        face = dz > 0 ? Face::PosZ : Face::NegZ;
    else
        return 0;
    if (sourceFill < 1.f) {
        if (sourceFill <= 0.f || dy > 0) return 0;
        if (!dy) {
            const auto sill = fluid::sharedOpening(a, b, face);
            if (!sill || sourceFill <= *sill) return 0;
        }
    }
    return uint8_t(std::clamp(
        int(std::lround(fluid::sharedOpeningArea(a, b, face) * 255.f)), 0,
        255));
}

namespace {
bool shapedWaterFloor(const ColumnGenerationInput& column) {
    return column.surface_y == column.waterBedY() &&
           column.groundShape.code() != 0;
}

bool shallowWater(const Tile* tile) {
    return tile && tile->liquid == LiquidType::Water &&
           WaterSurface::cellHeight(*tile) < 1.f;
}

int firstWaterTile(const ColumnGenerationInput& column, bool partialCells) {
    return column.waterBedY() +
           (partialCells && shapedWaterFloor(column) ? 0 : 1);
}
}  // namespace

WaterSurface ChunkManager::waterSourceAt(TilePos p) {
    p = topology().canonicalTile(p.x, p.z, p.y).canonical;
    if (p.x < 0 || p.y < 0 || p.z < 0 || !reservoirs()) return {};
    const auto* tile = tileAt(p.x, p.y, p.z);
    if (!tile || (tile->isSolid() && !tile->isLiquid()) ||
        (tile->isLiquid() && tile->liquid != LiquidType::Water))
        return {};
    const auto* baseline = waterColumnAt(p);
    if (!baseline) return {};
    // A natural ramp can hold standing water in its own bed tile. The
    // opening keeps that source when the ramp is excavated.
    const bool wetFloor =
        reservoirs()->partialCellWater() && p.y == baseline->waterBedY() &&
        shapedWaterFloor(*baseline) && tile->liquid == LiquidType::Water &&
        tile->waterOrigin == WaterOrigin::Reservoir;
    const auto snapshot = reservoirs()->snapshot();
    const auto* hydrology = terrainWorld.hydrology.get();
    auto surface = snapshot->projectStanding(
        hydrology, p.x, p.z, baseline->waterBedY(), baseline->mobileWater(),
        true,
        baseline->groundShape.code() != 0 &&
            terrainWorld.generatorVersion >= WorldMeta::LandformWetlandVersion);
    int floor = baseline->waterBedY();
    const auto pool = snapshot->projectLocal(p.x, p.z, floor, {}, &floor);
    if (pool.fills(p.y, floor))
        surface = pool;
    else if (!surface.fills(p.y, baseline->waterBedY()) &&
             !(wetFloor && surface.height() > p.y))
        return {};
    else if (const auto stage = snapshot->riverStages.find(surface.reach);
             stage != snapshot->riverStages.end()) {
        uint32_t sourceReach = surface.reach;
        const int head = stage->second.backwaterAt(
            p.x, p.z, (baseline->waterBedY() + 1) * 255,
            baseline->water.topTile() * 255 + baseline->water.topFill,
            &sourceReach);
        if (head > p.y * 255 &&
            (!stage->second.damUpstream ||
             stage->second.belowCut(p.x, p.z, baseline->water.surfaceY))) {
            surface.surfaceY = (head + 254) / 255;
            surface.topFill = uint8_t((head - 1) % 255 + 1);
            surface.reach = sourceReach;
        }
    }
    // Legacy slabs preserve independent water; use a projected face only
    // where the slab participates in projection or actually contains water.
    const auto* chunk =
        getChunk({unsigned(p.x / Chunk::SIZE_X), unsigned(p.y / Chunk::SIZE_Y),
                  unsigned(p.z / Chunk::SIZE_Z)});
    if (chunk && !surface.reach && surface.body <= GeneratedHydrology::Sea &&
        !pool.body && !wetFloor &&
        chunk->rootEdited(Chunk::cell(p.x % Chunk::SIZE_X, p.y % Chunk::SIZE_Y,
                                      p.z % Chunk::SIZE_Z)))
        return {};
    return tile->liquid == LiquidType::Water || (chunk && chunk->projectsWater)
               ? surface
               : WaterSurface{};
}

std::optional<Reservoirs::Sink> ChunkManager::waterSinkAt(TilePos p) {
    const auto surface = waterSourceAt(p);
    if (surface.reach) {
        p = topology().canonicalTile(p.x, p.z, p.y).canonical;
        if (reservoirs()->snapshot()->cells.fill(p)) return {};
    }
    if (!surface.body && !surface.reach) return {};
    return Reservoirs::Sink{surface.reach ? 0 : surface.body, surface.reach,
                            surface.surfaceY};
}

bool ChunkManager::surveyChannel(Reservoirs& water, TilePos mouth,
                                 size_t& cellBudget) {
    const auto canonical = [&](TilePos p) {
        if (terrainWorld.isSphere()) return water.canonicalCell(p);
        p.x = int(wrap().wrapTile(p.x));
        if (wrap().wrapsZ()) p.z = canonicalTileZ(p.z);
        return p;
    };
    const auto faces = [](TilePos p) {
        return std::array<TilePos, 6>{{{p.x, p.y + 1, p.z},
                                       {p.x, p.y - 1, p.z},
                                       {p.x - 1, p.y, p.z},
                                       {p.x + 1, p.y, p.z},
                                       {p.x, p.y, p.z - 1},
                                       {p.x, p.y, p.z + 1}}};
    };
    const auto local = [&](TilePos p) {
        const auto* tile = tileAt(p.x, p.y, p.z);
        return tile && !tile->isSolid() && tile->liquid == LiquidType::Water &&
               tile->waterOrigin == WaterOrigin::Local;
    };
    // The source: a standing body beside or above the mouth.
    std::optional<Reservoirs::Sink> source;
    TilePos intake = mouth;
    float sourceHead = 0.f;
    uint8_t opening = 0;
    for (auto q : faces(mouth)) {
        if (q.y < mouth.y) continue;
        q = canonical(q);
        const auto wet = waterSourceAt(q);
        if (!wet.body || wet.reach || wet.height() <= sourceHead) continue;
        const auto area = waterOpeningAt(q, mouth, wet.height() - q.y);
        if (!area) continue;
        source = Reservoirs::Sink{wet.body, 0, wet.surfaceY};
        sourceHead = wet.height();
        intake = q;
        opening = area;
    }
    // A mouth above the lowered surface no longer feeds; keep its record.
    using Access = Reservoirs::CellAccess;
    if (!source || waterAccess(mouth) != Access::Open) return true;
    if (basinSurveys.contains(mouth)) return true;
    // Trace gravity through loaded cells. A fast-forwarded downspout may
    // have no stored water between its lip and the pool at the bottom.
    std::queue<TilePos> pending;
    std::unordered_map<TilePos, TilePos> parent{{mouth, mouth}};
    pending.push(mouth);
    constexpr size_t Budget = 8192;
    bool unknown = false;
    std::optional<TilePos> runoff;
    const auto pathTo = [&](TilePos end, TilePos previous) {
        std::vector<TilePos> path{end};
        for (auto at = previous; at != mouth; at = parent.at(at))
            path.push_back(at);
        path.push_back(mouth);
        path.push_back(intake);
        return path;
    };
    while (!pending.empty()) {
        if (!cellBudget) return false;  // resume this trace next update
        --cellBudget;
        const auto p = pending.front();
        pending.pop();
        const TilePos below{p.x, p.y - 1, p.z};
        const bool supported =
            waterAccess(below) == Access::Blocked || local(below);
        // A substantial downhill route onto open terrain can discharge into
        // surface runoff even without another mapped water body. Require a
        // loaded natural surface and room to spread; a shaft or a sealed
        // tunnel remains finite storage, not a drain.
        if (!runoff && p.y <= mouth.y - 4 &&
            std::abs(WorldWrap::delta(p.x, mouth.x, wrap().tiles)) +
                    std::abs(p.z - mouth.z) >=
                12) {
            const auto* ground = waterColumnAt(p);
            const auto* floor = tileAt(below.x, below.y, below.z);
            const auto* above = tileAt(p.x, p.y + 1, p.z);
            unsigned sides = 0;
            if (ground && !ground->water.wet() &&
                p.y == ground->surface_y + 1 && floor && floor->isSolid() &&
                above && !above->isSolid())
                for (auto q : faces(p)) {
                    if (q.y != p.y) continue;
                    q = canonical(q);
                    const auto* bank = waterColumnAt(q);
                    if (bank && bank->surface_y < q.y &&
                        waterAccess(q) == Access::Open)
                        ++sides;
                }
            if (sides >= 3) runoff = p;
        }
        for (auto q : faces(p)) {
            q = canonical(q);
            if (q.y < 0 || q.z < 0 || q.y > p.y || (q.y == p.y && !supported) ||
                parent.contains(q))
                continue;
            const auto* tile = tileAt(q.x, q.y, q.z);
            if (!tile) {
                unknown = true;
                continue;
            }
            if (const auto target = waterSinkAt(q);
                target && (target->reach || target->body != source->body) &&
                target->surfaceY < source->surfaceY) {
                // Flow continues while the source stands above the mouth,
                // the path sill and the receiver. The opening is the shared
                // face between the cut and the wet source cell, so a partial
                // solid or a narrow opening limits delivery.
                water.setChannelMouth(source->body, *target, mouth,
                                      std::max(mouth.y, target->surfaceY),
                                      pathTo(q, p));
                water.setChannelOpening(mouth, opening);
                return true;
            }
            if (waterAccess(q) != Access::Open) continue;
            if (parent.size() >= Budget) {
                unknown = true;
                continue;
            }
            parent.emplace(q, p);
            pending.push(q);
        }
    }
    // A tunnel may exit much farther downstream than the original bank.
    // Use the confirmed passage to reach the valley, then survey its bowl
    // incrementally so a broad depression is admitted in bounded sections.
    if (runoff && source->body == GeneratedHydrology::Sea) {
        auto passage = pathTo(*runoff, parent.at(*runoff));
        const uint32_t body = source->body;
        const int head = source->surfaceY;
        const auto sampleFloor = [this, body,
                                  head](Vec2i at) -> std::optional<int> {
            const auto* baseline = waterColumnAt({at.x, 0, at.y});
            if (!baseline) return {};
            if (baseline->water.body == body) return head;
            if (baseline->water.wet()) return {};
            // Read loaded voxels to include dams, excavation and ledges.
            // A missing slab leaves this branch unverified.
            for (int y = head - 1; y >= 0; --y) {
                const auto* tile = tileAt(at.x, y, at.y);
                if (!tile) return {};
                if (tile->isSolid()) return y + 1;
            }
            return {};
        };
        const auto receiver =
            [this](TilePos edge) -> std::optional<Reservoirs::Sink> {
            const auto sink = waterSinkAt(edge);
            if (sink && sink->reach) return sink;
            const auto* column = waterColumnAt(edge);
            if (!column || !column->water.reach ||
                column->water.surfaceY > edge.y)
                return {};
            for (int y = column->water.topTile(); y <= edge.y; ++y) {
                const auto* tile = tileAt(edge.x, y, edge.z);
                if (!tile || tile->isSolid()) return {};
            }
            return Reservoirs::Sink{0, column->water.reach,
                                    column->water.surfaceY};
        };
        auto pending = std::make_shared<PendingBasinSurvey>();
        pending->kind = PendingBasinSurvey::Kind::SeaRunoff;
        pending->mouth = mouth;
        pending->intake = intake;
        pending->source = body;
        pending->prefix.assign(passage.begin(), passage.end() - 2);
        pending->revision = waterTerrainRevision;
        pending->survey.emplace(Vec2i{runoff->x, runoff->z}, head, wrap().tiles,
                                sampleFloor, true, true, receiver,
                                Reservoirs::BasinSurvey::DefaultMaxSamples,
                                topology());
        basinSurveys[mouth] = std::move(pending);
        return true;
    }
    // Fully surveyed without a receiver: a finite lake or pond drains into
    // the receiving hollow through local flow and keeps what it transfers.
    // Only the sea is a boundary source with a surveyed downstream bowl.
    if (!unknown) water.clearChannelMouth(mouth);
    return true;
}

void ChunkManager::surveyChannels(Reservoirs& water, size_t mouths) {
    if (waterEdits.empty() || !terrainWorld.hydrology) return;
    auto it = channelCursor ? waterEdits.upper_bound(*channelCursor)
                            : waterEdits.begin();
    size_t traceBudget = waterWorkLimits.surveyTraceCells;
    size_t used = 0;
    for (size_t i = 0;
         i < std::min(mouths, waterEdits.size()) && traceBudget > 0; ++i) {
        if (it == waterEdits.end()) it = waterEdits.begin();
        const auto p = *it++;
        channelCursor = p;
        if (water.feedsPool(p) || basinSurveys.contains(p)) continue;
        const auto last = lastChannelSurvey.find(p);
        if (last != lastChannelSurvey.end() && water.step() - last->second < 60)
            continue;
        const auto before = traceBudget;
        if (!surveyChannel(water, p, traceBudget)) {
            used += before;
            traceBudget = 0;
            waterWorkStats_.limited = true;
            break;
        }
        used += before - traceBudget;
        lastChannelSurvey[p] = water.step();
    }
    waterWorkStats_.surveyTraceCells += used;
}

const ColumnGenerationInput* ChunkManager::waterColumnAt(TilePos p) const {
    if (terrainWorld.isSphere()) {
        p = topology().canonicalTile(p.x, p.z, p.y).canonical;
    } else {
        p.x = int(wrap().wrapTile(p.x));
        p.z = canonicalTileZ(p.z);
    }
    if (p.x < 0 || p.z < 0) return nullptr;
    const auto key =
        (uint64_t(p.x / Chunk::SIZE_X) << 32) | unsigned(p.z / Chunk::SIZE_Z);
    const auto it = columnInputs.find(key);
    if (it == columnInputs.end() || !it->second.data) return nullptr;
    return &it->second.data->columns[(p.z % Chunk::SIZE_Z) * Chunk::SIZE_X +
                                     p.x % Chunk::SIZE_X];
}

bool ChunkManager::waterIntakeCandidate(TilePos p) {
    if (waterAccess(p) != Reservoirs::CellAccess::Open) return false;
    const auto* hydrology = terrainWorld.hydrology.get();
    if (!hydrology) return false;
    const auto state = reservoirs()->snapshot();
    for (auto q : {TilePos{p.x, p.y + 1, p.z}, TilePos{p.x, p.y - 1, p.z},
                   TilePos{p.x - 1, p.y, p.z}, TilePos{p.x + 1, p.y, p.z},
                   TilePos{p.x, p.y, p.z - 1}, TilePos{p.x, p.y, p.z + 1}}) {
        if (terrainWorld.isSphere()) {
            q = topology().canonicalTile(q.x, q.z, q.y).canonical;
        } else {
            q.x = int(wrap().wrapTile(q.x));
            q.z = canonicalTileZ(q.z);
        }
        if (!hydrology->containsColumn(q.x, q.z)) continue;
        if (q.y > p.y && !state->pools.empty()) {
            const auto projected = waterSourceAt(q);
            const auto pool = state->pools.find(projected.body);
            if (pool != state->pools.end() && !pool->second.parent &&
                projected.height() > p.y)
                return true;
        }
        // Plain wetland tile water is adopted by adoptWetlandWater instead of
        // entering the channel survey; it has no body or reach to drain.
        if (const auto* source = waterColumnAt(q)) {
            if (!source->bedFast() &&
                (source->water.body || source->water.reach) &&
                source->water.height() > p.y &&
                (source->water.fills(q.y, source->waterBedY()) ||
                 (reservoirs()->partialCellWater() &&
                  q.y == source->waterBedY() && shapedWaterFloor(*source) &&
                  source->water.height() > q.y)))
                return true;
        } else if (q.y < hydrology->waterCeilingAt(q.x, q.z) &&
                   ice_grave::weightAt(terrainWorld, q.x, q.z) < 1.f) {
            const auto [ground, water] = hydrology->sampleColumn(q.x, q.z);
            if ((water.body || water.reach) && water.height() > p.y &&
                (water.fills(q.y, ground) ||
                 (reservoirs()->partialCellWater() && q.y == ground &&
                  water.height() > q.y)))
                return true;
        }
    }
    return false;
}

bool ChunkManager::adoptWetlandWater(TilePos p, bool wake) {
    auto* water = reservoirs();
    if (!water || !terrainWorld.hydrology) return false;
    const auto canonical = [&](TilePos q) {
        if (terrainWorld.isSphere()) return water->canonicalCell(q);
        q.x = int(wrap().wrapTile(q.x));
        q.z = canonicalTileZ(q.z);
        return q;
    };
    const auto wetlandWater = [&](TilePos q) {
        q = canonical(q);
        if (q.x < 0 || q.y < 0 || q.y >= WORLD_HEIGHT_Y || q.z < 0)
            return false;
        const auto* tile = tileAt(q.x, q.y, q.z);
        if (!tile || tile->liquid != LiquidType::Water ||
            (tile->waterOrigin != WaterOrigin::Independent &&
             tile->waterOrigin != WaterOrigin::Local))
            return false;
        const auto* baseline = waterColumnAt(q);
        return baseline && terrainWorld.hydrology->needsLocalGround(q.x, q.z) &&
               baseline->water.wet() &&
               baseline->water.fills(q.y, baseline->waterBedY());
    };
    constexpr size_t MaxCells = 2048;
    std::vector<std::pair<TilePos, uint8_t>> cells;
    std::unordered_set<TilePos> seen;
    std::queue<TilePos> pending;
    const auto push = [&](TilePos q) {
        q = canonical(q);
        if (!seen.insert(q).second) return;
        if (!wetlandWater(q)) return;
        // A locally adopted cell still lets the fill reach independent water
        // beyond it, but only plain tiles are collected for adoption.
        if (const auto* tile = tileAt(q.x, q.y, q.z);
            tile && tile->waterOrigin == WaterOrigin::Independent &&
            tile->liquidLevel)
            cells.emplace_back(q, tile->liquidLevel);
        pending.push(q);
    };
    push(p);
    for (const auto d : std::array<TilePos, 6>{
             TilePos{p.x, p.y + 1, p.z}, TilePos{p.x, p.y - 1, p.z},
             TilePos{p.x - 1, p.y, p.z}, TilePos{p.x + 1, p.y, p.z},
             TilePos{p.x, p.y, p.z - 1}, TilePos{p.x, p.y, p.z + 1}})
        push(d);
    while (!pending.empty() && cells.size() < MaxCells) {
        const auto q = pending.front();
        pending.pop();
        for (const auto d : std::array<TilePos, 6>{
                 TilePos{q.x, q.y + 1, q.z}, TilePos{q.x, q.y - 1, q.z},
                 TilePos{q.x - 1, q.y, q.z}, TilePos{q.x + 1, q.y, q.z},
                 TilePos{q.x, q.y, q.z - 1}, TilePos{q.x, q.y, q.z + 1}})
            push(d);
    }
    if (cells.empty()) return false;
    // Remember every adopted cell as an edit. Otherwise a local cell that
    // drains completely would be refilled from the generated baseline on the
    // next reconcile, and the marsh would never dry.
    std::unordered_set<ChunkCoord> touched;
    for (const auto& [cell, fill] : cells) {
        (void)fill;
        const ChunkCoord coord{unsigned(cell.x / Chunk::SIZE_X),
                               unsigned(cell.y / Chunk::SIZE_Y),
                               unsigned(cell.z / Chunk::SIZE_Z)};
        withChunkLocked(coord, [&](Chunk& chunk) {
            if (chunk.markRootEdited(Chunk::cell(cell.x % Chunk::SIZE_X,
                                                 cell.y % Chunk::SIZE_Y,
                                                 cell.z % Chunk::SIZE_Z)))
                touched.insert(coord);
        });
    }
    for (const auto& coord : touched) markModified(coord);
    // The edit itself must wake the adopted puddle; an ice read must not.
    return water->adoptLocal(cells, wake) > 0;
}

void ChunkManager::waterBlockEdited(TilePos p) {
    if (!reservoirs()) return;
    trackLavaEdit(p);
    // Any edit supersedes frontier work that sampled the affected columns.
    cancelBasinSurveys(p);
    adoptWetlandWater(p);
    reservoirs()->wakeLocalBox({p.x - 1, p.y - 1, p.z - 1},
                               {p.x + 1, p.y + 1, p.z + 1}, wrap().tiles);
    waterTopologyEdits.insert(p);
    waterDirectEdits.insert(p);
    const auto* chunk =
        getChunk({unsigned(p.x / Chunk::SIZE_X), unsigned(p.y / Chunk::SIZE_Y),
                  unsigned(p.z / Chunk::SIZE_Z)});
    if (chunk && waterIntakeCandidate(p) &&
        chunk->rootEdited(Chunk::cell(p.x % Chunk::SIZE_X, p.y % Chunk::SIZE_Y,
                                      p.z % Chunk::SIZE_Z)))
        waterEdits.insert(p);
    else if (waterEdits.erase(p)) {
        setWaterDrop(p);
        reservoirs()->clearChannelMouth(p);
    }
}

void ChunkManager::commitWaterEdits() {
    if (auto* water = reservoirs()) updateWaterTopology(*water);
}

void ChunkManager::detectLakeSplit(Reservoirs& water, TilePos outlet) {
    const auto& hydro = *terrainWorld.hydrology;
    constexpr size_t MaxPocketCells = 1024;
    const auto wrapX = wrap();
    const auto canonical = [&](TilePos p) {
        if (terrainWorld.isSphere()) return water.canonicalCell(p);
        p.x = int(wrapX.wrapTile(p.x));
        if (wrapX.wrapsZ()) p.z = canonicalTileZ(p.z);
        return p;
    };
    for (auto seed : {TilePos{outlet.x, outlet.y + 1, outlet.z},
                      TilePos{outlet.x - 1, outlet.y, outlet.z},
                      TilePos{outlet.x + 1, outlet.y, outlet.z},
                      TilePos{outlet.x, outlet.y, outlet.z - 1},
                      TilePos{outlet.x, outlet.y, outlet.z + 1}}) {
        seed = canonical(seed);
        const auto* baseline = waterColumnAt(seed);
        if (!baseline || !baseline->water.body || baseline->water.reach)
            continue;
        const uint32_t parent = baseline->water.body;
        const auto snapshot = water.snapshot();
        const auto surface = snapshot->projectStanding(
            &hydro, seed.x, seed.z, baseline->waterBedY(), baseline->water,
            true,
            baseline->groundShape.code() != 0 &&
                terrainWorld.generatorVersion >=
                    WorldMeta::LandformWetlandVersion);
        if (!surface.fills(seed.y, baseline->waterBedY())) continue;
        const auto* first = tileAt(seed.x, seed.y, seed.z);
        if (!first || first->waterOrigin != WaterOrigin::Reservoir ||
            first->liquid != LiquidType::Water)
            continue;
        const int head = surface.surfaceY;
        const auto fill = snapshot->surfaceFills.find(parent);
        struct Column {
            int floor = WORLD_HEIGHT_Y;
            int cells = 0;
        };
        std::map<std::pair<int, int>, Column> columns;
        std::vector<TilePos> work{seed};
        std::unordered_set<TilePos> seen{seed};
        WaterVolume trapped = 0;
        bool wall = false, verified = true;
        for (size_t i = 0; verified && i < work.size(); ++i) {
            const auto p = work[i];
            const auto* tile = tileAt(p.x, p.y, p.z);
            if (!tile || tile->waterOrigin != WaterOrigin::Reservoir ||
                tile->liquid != LiquidType::Water) {
                verified = false;
                break;
            }
            auto& column = columns[{p.x, p.z}];
            column.floor = std::min(column.floor, p.y);
            ++column.cells;
            trapped += p.y == head - 1 && fill != snapshot->surfaceFills.end()
                           ? fill->second
                           : WaterUnitsPerBlock;
            for (auto q :
                 {TilePos{p.x, p.y + 1, p.z}, TilePos{p.x, p.y - 1, p.z},
                  TilePos{p.x - 1, p.y, p.z}, TilePos{p.x + 1, p.y, p.z},
                  TilePos{p.x, p.y, p.z - 1}, TilePos{p.x, p.y, p.z + 1}}) {
                q = canonical(q);
                if (q == outlet || q.y >= head || q.y < 0 ||
                    !hydro.containsColumn(q.x, q.z) || !seen.insert(q).second)
                    continue;
                const auto* other = tileAt(q.x, q.y, q.z);
                const auto* base = waterColumnAt(q);
                if (!other || !base) {
                    verified = false;
                    break;
                }
                if (other->isSolid()) {
                    wall |= base->water.body == parent &&
                            base->water.fills(q.y, base->waterBedY());
                    continue;
                }
                if (waterEdits.contains(q) &&
                    !base->water.fills(q.y, base->waterBedY()))
                    continue;  // another cut of this outlet bank
                if (work.size() >= MaxPocketCells ||
                    !snapshot
                         ->projectStanding(
                             &hydro, q.x, q.z, base->waterBedY(), base->water,
                             true,
                             base->groundShape.code() != 0 &&
                                 terrainWorld.generatorVersion >=
                                     WorldMeta::LandformWetlandVersion)
                         .fills(q.y, base->waterBedY()) ||
                    base->water.body != parent) {
                    verified = false;
                    break;
                }
                work.push_back(q);
            }
        }
        if (!verified || !wall) continue;
        Reservoirs::BreachSurvey survey{head, {}};
        for (const auto& [pos, column] : columns) {
            if (column.cells != head - column.floor) {
                verified = false;  // no overhang/cavity in this shortcut
                break;
            }
            survey.columns.push_back(
                {{pos.first, pos.second}, column.floor, column.floor});
        }
        if (verified &&
            water.detachLake(parent, seed, std::move(survey), trapped))
            return;
    }
}

void ChunkManager::reconnectLakes(Reservoirs& water) {
    const auto snapshot = water.snapshot();
    for (const auto& [body, pool] : snapshot->pools) {
        if (!pool.parent) continue;
        const auto& columns = pool.footprint->columns;
        int bottom = WORLD_HEIGHT_Y;
        for (const auto& [key, heights] : columns)
            bottom = std::min(bottom, heights.first);

        // Rejoin only through a loaded face at the compartment's floor.
        // A higher notch can leave water trapped below its sill.
        const auto connected = [&](const auto& entry) {
            const auto& [key, heights] = entry;
            if (heights.first != bottom || heights.second != bottom)
                return false;
            const TilePos p{int(key >> 32), bottom, int(uint32_t(key))};
            const auto* base = waterColumnAt(p);
            if (!base || base->water.body != pool.parent || base->water.reach ||
                !base->water.fills(p.y, base->waterBedY()))
                return false;  // Flooded valleys have their own storage.
            const auto* tile = tileAt(p.x, p.y, p.z);
            if (!tile || tile->isSolid() ||
                (tile->isLiquid() && tile->liquid != LiquidType::Water))
                return false;
            for (const auto d :
                 std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
                const TilePos q{int(wrap().wrapTile(p.x + d.x)), p.y,
                                p.z + d.y};
                if (waterSourceAt(q).body == pool.parent) return true;
            }
            return false;
        };
        if (std::any_of(columns.begin(), columns.end(), connected))
            water.rejoinLake(body);
    }
}

std::optional<int> ChunkManager::basinFloorAt(BasinFloorContext& context,
                                              Vec2i column, int head) {
    if (!terrainWorld.hydrology ||
        !terrainWorld.hydrology->containsColumn(column.x, column.y))
        return {};
    if (const auto* edit = context.saved.column(column.x, column.y)) {
        int y = edit->groundY[ColumnEdit::index(column.x % Chunk::SIZE_X,
                                                column.y % Chunk::SIZE_Z)] +
                1;
        while (y < head && context.saved.addedSolid({column.x, y, column.y}))
            ++y;
        return y;
    }
    const Vec2u region{unsigned(column.x / WorldWrap::RegionSize),
                       unsigned(column.y / WorldWrap::RegionSize)};
    auto it = context.neighborhoods.find(region);
    if (it == context.neighborhoods.end())
        it = context.neighborhoods
                 .emplace(region, TerrainNeighborhood::capture(
                                      terrainWorld, region, *soilAssets))
                 .first;
    return int(std::floor(
               TerrainSampler(it->second).surface(column.x, column.y))) +
           1;
}

void ChunkManager::cancelBasinSurveys(TilePos edited) {
    ++waterTerrainRevision;
    for (auto it = basinSurveys.begin(); it != basinSurveys.end();) {
        const auto& pending = *it->second;
        const bool affected =
            it->first == edited ||
            (pending.survey && pending.survey->touches(edited.x, edited.z, 1));
        if (!affected) {
            ++it;
            continue;
        }
        // The superseded mouth is a player edit again: rescan it immediately
        // rather than leaving stale frontier work to deliver a later drop.
        waterEdits.insert(it->first);
        lastChannelSurvey.erase(it->first);
        it = basinSurveys.erase(it);
    }
}

void ChunkManager::stepBasinSurveys(Reservoirs& water, size_t& sampleBudget) {
    waterWorkStats_.pendingSurveys = basinSurveys.size();
    if (basinSurveys.empty()) return;
    std::vector<TilePos> order;
    order.reserve(basinSurveys.size());
    for (const auto& entry : basinSurveys) order.push_back(entry.first);
    // The occupied breach goes first; the rest split what remains so two
    // simultaneous sites both make progress.
    std::stable_sort(order.begin(), order.end(), [&](TilePos a, TilePos b) {
        const bool directA = waterDirectEdits.contains(a);
        const bool directB = waterDirectEdits.contains(b);
        if (directA != directB) return directA;
        return TilePosLess{}(a, b);
    });
    for (size_t i = 0; i < order.size() && sampleBudget > 0; ++i) {
        const auto found = basinSurveys.find(order[i]);
        if (found == basinSurveys.end()) continue;
        auto pending = found->second;
        if (!pending->survey || pending->revision != waterTerrainRevision) {
            basinSurveys.erase(found);
            continue;
        }
        const size_t sitesLeft = order.size() - i;
        size_t share = i == 0 ? (sampleBudget + 1) / 2
                              : sampleBudget / std::max<size_t>(1, sitesLeft);
        share = std::min(share, sampleBudget);
        if (!share) share = 1;
        const auto before = pending->survey->samples();
        const auto status = pending->survey->step(share);
        const auto used = pending->survey->samples() - before;
        sampleBudget -= std::min(sampleBudget, used);
        waterWorkStats_.surveySamples += used;
        if (status == Reservoirs::BasinSurvey::Status::Running) continue;
        if (status == Reservoirs::BasinSurvey::Status::Complete) {
            auto survey = pending->survey->survey();
            std::vector<TilePos> route = pending->prefix;
            const auto& tail = pending->survey->route();
            route.insert(route.end(), tail.begin(), tail.end());
            const auto outlet = pending->survey->outlet();
            water.connectValley(pending->source, pending->mouth,
                                pending->intake, std::move(survey),
                                std::move(route), outlet);
            if (water.hasChannelMouth(pending->mouth))
                water.setChannelOpening(
                    pending->mouth,
                    waterOpeningAt(pending->mouth, pending->intake));
        }
        lastChannelSurvey[pending->mouth] = water.step();
        basinSurveys.erase(found);
    }
    if (sampleBudget == 0 && !basinSurveys.empty())
        waterWorkStats_.limited = true;
    waterWorkStats_.pendingSurveys = basinSurveys.size();
}

size_t ChunkManager::pendingWaterSurveys() const { return basinSurveys.size(); }

void ChunkManager::updateWaterTopology(Reservoirs& water) {
    if (!terrainWorld.hydrology || !soilAssets) return;
    if (waterTopologyEdits.empty()) {
        if (std::exchange(lakeJoinsPending, false)) reconnectLakes(water);
        return;
    }
    const auto& hydro = *terrainWorld.hydrology;
    auto floorContext = std::make_shared<BasinFloorContext>(waterTerrainEdits);
    const int depth = int(terrainWorld.height) * WorldWrap::RegionSize;
    const auto floor = [&](Vec2i v, int head) {
        return basinFloorAt(*floorContext, v, head);
    };
    const auto installDam = [&](uint32_t reach, TilePos wall,
                                Reservoirs::BreachSurvey survey) {
        return water.openDam(reach, wall, std::move(survey), [&](TilePos p) {
            const auto* tile = tileAt(p.x, p.y, p.z);
            return tile ? tile->isSolid() : floorContext->saved.addedSolid(p);
        });
    };
    const auto nearby = [&](TilePos a, TilePos b, int radius) {
        return std::abs(WorldWrap::delta(a.x, b.x, wrap().tiles)) <= radius &&
               std::abs(wrap().deltaTileZ(a.z, b.z)) <= radius;
    };
    std::unordered_set<uint32_t> surveyedMouths;
    std::unordered_set<TilePos> springMouthEdits;
    for (const auto p : waterTopologyEdits) {
        const auto* cell = tileAt(p.x, p.y, p.z);
        if (!cell) continue;
        bool springMouth = false;
        if (hydro.springRockAt(p.x, p.y - 1, p.z))
            for (const auto& reach : hydro.riverReaches()) {
                const auto& spring = reach.spring;
                if (reach.lakeSource || spring.tile != Vec2i{p.x, p.z} ||
                    p.y != spring.rockY + 1)
                    continue;
                water.setSpringOpen(reach.id, !cell->isSolid());
                springMouth = true;
                springMouthEdits.insert(p);
                // Sealing the supply does not open the dam it feeds.
                waterDirectEdits.erase(p);
                // An already built wall may only become certifiable when
                // its nearby spring is unsealed.
                if (!cell->isSolid() && !water.riverControlAt(reach.id))
                    for (const auto q : riverWallCandidates(p, reach.id))
                        if (auto dam = riverDamAt(q);
                            dam &&
                            installDam(reach.id, q, std::move(dam->second)))
                            break;
            }
        const auto* baseline = waterColumnAt(p);
        const bool inRiver = baseline && !baseline->bedFast() &&
                             baseline->water.reach &&
                             baseline->water.fills(p.y, baseline->waterBedY());
        if (cell->isSolid()) {
            water.blockChannelCell(p);
            if (!inRiver || water.riverControlAt(baseline->water.reach) != p)
                water.closeBreach(p);
            if (inRiver) {
                const auto reach = baseline->water.reach;
                if (!springMouth && !water.riverControlAt(reach))
                    if (auto dam = riverDamAt(p))
                        installDam(reach, p, std::move(dam->second));
                waterEdits.erase(p);
                setWaterDrop(p);
            } else if (baseline && !baseline->bedFast() &&
                       baseline->water.body &&
                       baseline->water.fills(p.y, baseline->waterBedY())) {
                const auto body = baseline->water.body;
                const auto surveyMouth = [&](const auto& reach, Vec2i mouth) {
                    if (!nearby(p, {mouth.x, p.y, mouth.y},
                                ReservoirSnapshot::RiverStage::DamRadius) ||
                        water.riverControlAt(reach.id) ||
                        !surveyedMouths.insert(reach.id).second)
                        return;
                    if (const auto anchor = riverMouthAnchor(mouth, reach.id))
                        if (auto dam = riverDamAt(*anchor))
                            installDam(reach.id, *anchor,
                                       std::move(dam->second));
                };
                if (const auto index = water.lakeOutletIndex(body)) {
                    const auto& outlet = hydro.riverReaches()[*index];
                    surveyMouth(outlet, outlet.lakeSource->tile);
                }
                for (const auto& inlet : hydro.riverReaches())
                    if (inlet.end == GeneratedHydrology::RiverEnd::Lake &&
                        inlet.receiver == body)
                        surveyMouth(inlet, inlet.outlet);
            }
            continue;
        }
        if (inRiver || (baseline && !baseline->bedFast() &&
                        baseline->water.body > GeneratedHydrology::Sea &&
                        baseline->water.fills(p.y, baseline->waterBedY()))) {
            water.clearChannelMouth(p);
            // Restoring the generated cross-section is not a new diversion.
            waterEdits.erase(p);
            setWaterDrop(p);
            ReservoirChange change;
            change.local = p;
            reservoirChanged(change);
            continue;
        }
        if (water.hasBreach(p)) {
            waterEdits.erase(p);
            setWaterDrop(p);
            continue;
        }
        if (!baseline) continue;
        if (p.y != baseline->waterBedY() || baseline->water.reach) continue;
        if (const auto* above = tileAt(p.x, p.y + 1, p.z);
            above && above->isSolid())
            continue;
        for (auto q :
             {TilePos{p.x - 1, p.y, p.z}, TilePos{p.x + 1, p.y, p.z},
              TilePos{p.x, p.y, p.z - 1}, TilePos{p.x, p.y, p.z + 1}}) {
            if (terrainWorld.isSphere()) {
                q = water.canonicalCell(q);
            } else {
                q.x = int(wrap().wrapTile(q.x));
                if (wrap().wrapsZ())
                    q.z = canonicalTileZ(q.z);
                else if (q.z < 0 || q.z >= depth)
                    continue;
            }
            const auto* inlet = waterColumnAt(q);
            const auto source =
                inlet ? std::pair{inlet->waterBedY(), inlet->mobileWater()}
                : ice_grave::weightAt(terrainWorld, q.x, q.z) < 1.f
                    ? hydro.sampleColumn(q.x, q.z)
                    : std::pair<int, WaterSurface>{};
            if (!source.second.fills(p.y, source.first)) continue;
            if (!source.second.reach && !source.second.body) continue;
            const auto* neighbor = tileAt(q.x, p.y, q.z);
            if (neighbor && neighbor->isSolid()) continue;
            const int head = source.second.surfaceY;
            if (!source.second.reach) {
                if (basinSurveys.contains(p)) break;
                const Vec2i opening{p.x, p.z};
                const int openingY = p.y;
                const uint32_t body = source.second.body;
                const auto sampleFloor =
                    [this, floorContext, opening, openingY, body, head,
                     depth](Vec2i v) -> std::optional<int> {
                    if (v.y < 0 || v.y >= depth) return {};
                    if (v == opening) return openingY;
                    const auto water =
                        terrainWorld.hydrology->waterAt(v.x, v.y);
                    if (water.body == body) return head;
                    if (water.wet()) return {};
                    return basinFloorAt(*floorContext, v, head);
                };
                const auto receiver =
                    [this, floorContext,
                     head](TilePos edge) -> std::optional<Reservoirs::Sink> {
                    if (!terrainWorld.hydrology->containsColumn(edge.x, edge.z))
                        return {};
                    const auto reach =
                        terrainWorld.hydrology->waterAt(edge.x, edge.z);
                    if (!reach.reach ||
                        basinFloorAt(*floorContext, {edge.x, edge.z}, head) >
                            edge.y)
                        return {};
                    return Reservoirs::Sink{0, reach.reach, reach.surfaceY};
                };
                auto pending = std::make_shared<PendingBasinSurvey>();
                pending->kind = PendingBasinSurvey::Kind::Valley;
                pending->mouth = p;
                pending->intake = q;
                pending->source = body;
                pending->revision = waterTerrainRevision;
                pending->floor = floorContext;
                pending->survey.emplace(
                    opening, head, wrap().tiles, sampleFloor, true, true,
                    receiver, Reservoirs::BasinSurvey::DefaultMaxSamples,
                    topology());
                basinSurveys[p] = std::move(pending);
                break;
            }
            // An open shaft under this bank cut needs a local falling inlet.
            // Its lip is not a floor for a projected impoundment.
            const TilePos below{p.x, p.y - 1, p.z};
            if (waterAccess(below) == Reservoirs::CellAccess::Open &&
                waterOpeningAt(p, below))
                break;
            const auto survey = Reservoirs::surveyBreach(
                {p.x, p.z}, head, wrap().tiles,
                [&](Vec2i v) -> std::optional<int> {
                    if (v.y < 0 || v.y >= depth) return {};
                    if (v == Vec2i{p.x, p.z}) return p.y;
                    const auto water = hydro.waterAt(v.x, v.y);
                    if (water.reach == source.second.reach) return head;
                    if (water.wet()) return {};
                    return floor(v, head);
                },
                nullptr, nullptr, {}, topology());
            if (survey && water.openBreach(source.second.reach, p, *survey)) {
                waterEdits.erase(p);
                setWaterDrop(p);
                break;
            }
        }
    }
    for (const auto& [reach, wall] : water.damSites()) {
        const bool direct = std::any_of(
            waterDirectEdits.begin(), waterDirectEdits.end(),
            [&](TilePos p) { return nearby(p, wall, DamSpillRadius); });
        if (std::none_of(waterTopologyEdits.begin(), waterTopologyEdits.end(),
                         [&](TilePos p) {
                             return !springMouthEdits.contains(p) &&
                                    nearby(p, wall, DamSpillRadius);
                         }))
            continue;
        const auto active = water.riverControlAt(reach);
        if (active && *active != wall) continue;
        if (auto dam = riverDamAt(wall, active.has_value()))
            installDam(reach, wall, std::move(dam->second));
        else if (active && direct)
            water.closeBreach(wall);
    }
    lastChannelSurvey.clear();
    waterTopologyEdits.clear();
    // Keep the directly occupied mouths until this update's surveys get a
    // chance to prioritize them; advanceWater clears them afterwards.
    lakeJoinsPending = false;
    reconnectLakes(water);
    size_t tested = 0;
    for (const auto p : waterEdits) {
        if (tested++ == 64) break;
        detectLakeSplit(water, p);
    }
}

// The mouth station is on the lake shore. Anchor the survey on the
// nearest reach voxel, including when the wall is entirely inside the lake.
std::optional<TilePos> ChunkManager::riverMouthAnchor(Vec2i source,
                                                      uint32_t reach) const {
    constexpr int radius = ReservoirSnapshot::RiverStage::DamRadius;
    const auto& hydro = *terrainWorld.hydrology;
    for (int r = 0; r <= radius; ++r)
        for (int dz = -r; dz <= r; ++dz)
            for (int dx = -r; dx <= r; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                TilePos q{int(wrap().wrapTile(source.x + dx)), 0,
                          int(wrap().wrapTileZ(source.y + dz))};
                if (!hydro.containsColumn(q.x, q.z)) continue;
                const auto* column = waterColumnAt(q);
                const auto surface =
                    column ? column->water : hydro.waterAt(q.x, q.z);
                if (surface.reach == reach) {
                    q.y = surface.topTile();
                    return q;
                }
            }
    return {};
}

std::vector<TilePos> ChunkManager::riverWallCandidates(TilePos source,
                                                       uint32_t reach) {
    std::vector<TilePos> result;
    for (int dz = -16; dz <= 16; ++dz)
        for (int dx = -16; dx <= 16; ++dx) {
            TilePos q{int(wrap().wrapTile(source.x + dx)), 0,
                      int(wrap().wrapTileZ(source.z + dz))};
            const auto* column = waterColumnAt(q);
            if (!column || column->water.reach != reach) continue;
            for (q.y = column->waterBedY() + 1; q.y < column->water.surfaceY;
                 ++q.y)
                if (const auto* tile = tileAt(q.x, q.y, q.z);
                    tile && tile->isSolid()) {
                    result.push_back(q);
                    break;
                }
        }
    return result;
}

std::optional<std::pair<uint32_t, Reservoirs::BreachSurvey>>
ChunkManager::riverDamAt(TilePos p, bool existing) {
    const auto& hydro = *terrainWorld.hydrology;
    const auto sample = [&](int x, int z) -> std::pair<int, WaterSurface> {
        if (const auto* column = waterColumnAt({x, 0, z}))
            return {column->waterBedY(), column->water};
        if (hydro.containsColumn(x, z)) return hydro.sampleColumn(x, z);
        return {-1, {}};
    };
    const auto [ground, water] = sample(p.x, p.z);
    if (!water.reach || !water.fills(p.y, ground)) return {};
    const auto flow = water.flow;
    if (flow.x == 0 && flow.y == 0) return {};
    const auto wrapX = wrap();
    constexpr int Radius = ReservoirSnapshot::RiverStage::DamRadius;
    constexpr float Port = 9;
    const auto along = [&](TilePos q) {
        return WorldWrap::delta(q.x, p.x, wrapX.tiles) * flow.x +
               wrapX.deltaTileZ(q.z, p.z) * flow.y;
    };
    SavedWaterTerrain saved(waterTerrainEdits);
    const auto solid = [&](TilePos q) {
        if (const auto* cell = tileAt(q.x, q.y, q.z)) return cell->isSolid();
        return saved.addedSolid(q);
    };
    std::unordered_map<TilePos, fluid::Profile> profiles;
    const auto& openProfile = fluid::Profile::open();
    const auto& closedProfile = fluid::Profile::closed();
    const auto profile = [&](TilePos q) -> const fluid::Profile& {
        if (fullCells_ && fullCells_->contains(q.x, q.y, q.z))
            return closedProfile;
        if (!solid(q)) return openProfile;
        if (const auto it = profiles.find(q); it != profiles.end())
            return it->second;
        if (auto shape = fluidProfileAt(q))
            return profiles.emplace(q, *shape).first->second;
        if (reservoirs()->partialCellWater())
            if (const auto* slab = saved.slabAt(q)) {
                const auto geometry =
                    slab->solidCellAt(Chunk::cell(q.x % Chunk::SIZE_X,
                                                  q.y % Chunk::SIZE_Y,
                                                  q.z % Chunk::SIZE_Z))
                        .geometry();
                return profiles.emplace(q, fluid::Profile::make(geometry))
                    .first->second;
            }
        return closedProfile;
    };
    const auto passable = [&](TilePos q) { return profile(q).capacity > 0; };
    const auto faceBetween = [&](TilePos a, TilePos b) {
        if (a.y != b.y) return a.y < b.y ? Face::PosY : Face::NegY;
        if (a.z != b.z)
            return wrapX.deltaTileZ(b.z, a.z) > 0 ? Face::PosZ : Face::NegZ;
        return WorldWrap::delta(b.x, a.x, wrapX.tiles) > 0 ? Face::PosX
                                                           : Face::NegX;
    };
    std::unordered_map<uint64_t, std::pair<int, WaterSurface>> columns;
    const auto columnAt = [&](TilePos q) {
        const auto key = ReservoirSnapshot::columnKey(q.x, q.z);
        if (const auto it = columns.find(key); it != columns.end())
            return it->second;
        return columns.emplace(key, sample(q.x, q.z)).first->second;
    };
    std::vector<TilePos> pending;
    std::unordered_set<TilePos> seen;
    // Near a headwater the wet approach can be only one voxel long. Use
    // the actual open spring as a source instead of requiring nine blocks
    // of upstream channel (or inventing a source behind a plugged spring).
    const auto& reaches = hydro.riverReaches();
    const auto route = std::find_if(
        reaches.begin(), reaches.end(),
        [&](const auto& reach) { return reach.id == water.reach; });
    if (route != reaches.end() && !route->lakeSource) {
        const TilePos source{route->spring.tile.x, route->spring.rockY + 1,
                             route->spring.tile.y};
        if (std::abs(WorldWrap::delta(source.x, p.x, wrapX.tiles)) <= Radius &&
            std::abs(wrapX.deltaTileZ(source.z, p.z)) <= Radius &&
            along(source) < Port) {
            const auto [bed, surface] = columnAt(source);
            if (surface.reach == water.reach && surface.fills(source.y, bed) &&
                (existing || passable(source))) {
                seen.insert(source);
                pending.push_back(source);
            }
        }
    }
    // At a lake outlet the upstream port can be in standing water even
    // when there are fewer than nine river tiles before the wall.
    const uint32_t lakeBody = route != reaches.end() && route->lakeSource
                                  ? route->lakeSource->body
                                  : 0;
    const uint32_t receivingLake =
        route != reaches.end() &&
                route->end == GeneratedHydrology::RiverEnd::Lake
            ? route->receiver
            : 0;
    const bool atInlet =
        receivingLake &&
        std::abs(WorldWrap::delta(route->outlet.x, p.x, wrapX.tiles)) <
            Radius &&
        std::abs(wrapX.deltaTileZ(route->outlet.y, p.z)) < Radius;
    const auto perimeter = [&](TilePos q) {
        return std::max<int64_t>(
                   std::abs(WorldWrap::delta(q.x, p.x, wrapX.tiles)),
                   std::abs(wrapX.deltaTileZ(q.z, p.z))) == Radius;
    };
    // A final one-voxel bend can point across the inlet. At the mouth
    // the river and receiving lake identify the two ports directly.
    const auto downstreamPort = [&](TilePos q, WaterSurface surface) {
        if (atInlet) return surface.body == receivingLake && perimeter(q);
        return surface.reach == water.reach && along(q) >= Port;
    };
    // The surveyed lake perimeter supplies the outlet. Starting at every
    // lake/river face would inject water on the dry side of an inland wall.
    if (lakeBody)
        for (int dz = -Radius; dz <= Radius; ++dz)
            for (int dx = -Radius; dx <= Radius; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != Radius) continue;
                TilePos q{int(wrapX.wrapTile(p.x + dx)), 0,
                          int(wrapX.wrapTileZ(p.z + dz))};
                const auto [bed, surface] = columnAt(q);
                if (surface.body != lakeBody) continue;
                for (q.y = bed + 1; q.y < surface.surfaceY; ++q.y)
                    if (passable(q) && seen.insert(q).second)
                        pending.push_back(q);
            }
    bool downstream = false;
    for (int dz = -Radius; dz <= Radius; ++dz)
        for (int dx = -Radius; dx <= Radius; ++dx) {
            TilePos q{int(wrapX.wrapTile(p.x + dx)), 0,
                      int(wrapX.wrapTileZ(p.z + dz))};
            if (!hydro.containsColumn(q.x, q.z)) continue;
            const float distance = along(q);
            if (atInlet ? !perimeter(q) : std::abs(distance) < Port) continue;
            const auto [bed, surface] = columnAt(q);
            const bool target = downstreamPort(q, surface);
            if (!target && (surface.reach != water.reach ||
                            (!atInlet && distance > -Port)))
                continue;
            for (q.y = bed + 1; q.y < surface.surfaceY; ++q.y) {
                if (!passable(q)) continue;
                if (target) {
                    downstream = true;
                    break;
                }
                if (seen.insert(q).second) pending.push_back(q);
            }
        }
    if (pending.empty() || !downstream) return {};

    const auto neighbors = [&](TilePos q) {
        std::array<TilePos, 6> cells{{{q.x - 1, q.y, q.z},
                                      {q.x + 1, q.y, q.z},
                                      {q.x, q.y, q.z - 1},
                                      {q.x, q.y, q.z + 1},
                                      {q.x, q.y - 1, q.z},
                                      {q.x, q.y + 1, q.z}}};
        for (auto& cell : cells) {
            cell.x = int(wrapX.wrapTile(cell.x));
            cell.z = int(wrapX.wrapTileZ(cell.z));
        }
        return cells;
    };
    const auto inside = [&](TilePos q) {
        return std::abs(WorldWrap::delta(q.x, p.x, wrapX.tiles)) <= Radius &&
               std::abs(wrapX.deltaTileZ(q.z, p.z)) <= Radius;
    };
    const auto wetNeighbor = [&](TilePos from,
                                 TilePos to) -> std::optional<TilePos> {
        if (!hydro.containsColumn(to.x, to.z)) return {};
        const auto [bed, surface] = columnAt(to);
        if (inside(to) && to.y >= 0 && to.y < water.surfaceY &&
            to.y >= p.y - GeneratedHydrology::MaxRiverDepth &&
            !surface.fills(to.y, bed)) {
            // Loaded cuts in a bank or floor can open a route around or
            // underneath the wall. Don't invent such openings offscreen.
            const auto* chunk = getChunk({unsigned(to.x / Chunk::SIZE_X),
                                          unsigned(to.y / Chunk::SIZE_Y),
                                          unsigned(to.z / Chunk::SIZE_Z)});
            if (chunk &&
                chunk->rootEdited(Chunk::cell(to.x % Chunk::SIZE_X,
                                              to.y % Chunk::SIZE_Y,
                                              to.z % Chunk::SIZE_Z)) &&
                !solid(to))
                return to;
        }
        if (surface.body &&
            (surface.body == lakeBody || surface.body == receivingLake) &&
            surface.fills(to.y, bed))
            return to;
        if (surface.reach != water.reach) return {};
        if (surface.fills(to.y, bed)) return to;
        if (from.y != to.y || to.y < surface.surfaceY ||
            !surface.fills(surface.topTile(), bed))
            return {};
        // A downhill step connects through air above the lower wet cell.
        // Count that drop only if the edited passage is open.
        for (int y = to.y; y >= surface.surfaceY; --y)
            if (solid({to.x, y, to.z})) return {};
        to.y = surface.topTile();
        return to;
    };
    // Build the connected wet approaches. Reverse edges identify cells
    // with a delivery path to the downstream port, excluding blind pockets.
    bool touchesWall = false;
    std::vector<TilePos> exits;
    std::unordered_map<TilePos, std::vector<TilePos>> predecessors;
    for (size_t i = 0; i < pending.size(); ++i) {
        const auto q = pending[i];
        if (downstreamPort(q, columnAt(q).second)) {
            exits.push_back(q);
            continue;
        }
        for (const auto neighbor : neighbors(q)) {
            const auto adjacent = wetNeighbor(q, neighbor);
            if (!adjacent) continue;
            const auto next = *adjacent;
            const Face face = faceBetween(q, neighbor);
            const auto& fromShape = profile(q);
            const auto& toShape = profile(next);
            const auto low = fluid::sharedOpening(fromShape, toShape, face);
            const auto [bed, base] = columnAt(q);
            const float fill = base.fillAt(q.y, bed) / 255.f;
            const float area =
                low && (q.y != neighbor.y || !fill || *low < fill)
                    ? fluid::sharedOpeningArea(fromShape, toShape, face)
                    : 0;
            if (!inside(next)) {
                if (!atInlet && columnAt(next).second.reach == water.reach &&
                    std::abs(along(next)) < Port && area > 0)
                    return {};
                continue;
            }
            if (neighbor.y == q.y &&
                (atInlet || std::abs(along(next)) < Port) &&
                (solid(next) || solid(q)))
                touchesWall = true;
            if (area <= 0) continue;
            predecessors[next].push_back(q);
            if (seen.insert(next).second) pending.push_back(next);
        }
    }
    if (!touchesWall) return {};

    uint8_t opening = 0;
    if (!exits.empty()) {
        std::unordered_set<TilePos> drains(exits.begin(), exits.end());
        for (size_t i = 0; i < exits.size(); ++i)
            if (const auto it = predecessors.find(exits[i]);
                it != predecessors.end())
                for (const auto q : it->second)
                    if (drains.insert(q).second) exits.push_back(q);

        // Take the smallest open fraction on the nearby cross-sections.
        // Each face contributes only if water can reach it and continue
        // downstream. A side route under the bed also contributes.
        const bool alongX = std::abs(flow.x) >= std::abs(flow.y);
        const int direction = (alongX ? flow.x : flow.y) > 0 ? 1 : -1;
        std::array<float, 13> nominal{}, connected{};
        const auto station = [&](TilePos q) {
            return direction *
                   (alongX ? int(WorldWrap::delta(q.x, p.x, wrapX.tiles))
                           : int(wrapX.deltaTileZ(q.z, p.z)));
        };
        const auto across = [&](TilePos q) {
            if (alongX)
                q.x = int(wrapX.wrapTile(q.x + direction));
            else
                q.z = int(wrapX.wrapTileZ(q.z + direction));
            return q;
        };
        for (int dz = -Radius; dz <= Radius; ++dz)
            for (int dx = -Radius; dx <= Radius; ++dx) {
                TilePos q{int(wrapX.wrapTile(p.x + dx)), 0,
                          int(wrapX.wrapTileZ(p.z + dz))};
                const int section = station(q) + 6;
                if (section < 0 || section >= int(nominal.size())) continue;
                auto to = across(q);
                if (!inside(to)) continue;
                const auto [bed, base] = columnAt(q);
                const auto [otherBed, other] = columnAt(to);
                if (base.reach != water.reach || other.reach != water.reach)
                    continue;
                for (q.y = std::max(bed, otherBed) + 1, to.y = q.y;
                     q.y < std::min(base.surfaceY, other.surfaceY);
                     ++q.y, ++to.y)
                    nominal[section] += std::min(base.fillAt(q.y, bed),
                                                 other.fillAt(to.y, otherBed)) /
                                        255.f;
            }
        for (const auto q : pending) {
            const int section = station(q) + 6;
            if (section < 0 || section >= int(connected.size())) continue;
            const auto faceCell = across(q);
            const auto next = wetNeighbor(q, faceCell);
            if (!next || !drains.contains(*next)) continue;
            connected[section] += fluid::sharedOpeningArea(
                profile(q), profile(*next), faceBetween(q, faceCell));
        }
        float fraction = 1;
        for (size_t i = 0; i < nominal.size(); ++i)
            if (nominal[i] > 0)
                fraction = std::min(fraction, connected[i] / nominal[i]);
        if (fraction >= .999f) return {};
        opening = uint8_t(std::clamp(int(std::lround(255 * fraction)), 1, 254));
        // Keep the approach on the upstream side for the impoundment.
        std::erase_if(pending, [&](TilePos q) { return along(q) >= 0; });
    }

    // Search column saddles across the banks as well as the channel. The
    // upstream flood already checked submerged openings through the wall.
    using Column = std::pair<int, int>;
    using Cost = std::pair<int, int>;  // highest floor crossed, path length
    using Step = std::pair<Cost, Column>;
    std::priority_queue<Step, std::vector<Step>, std::greater<>> spill;
    std::map<Column, Cost> costs;
    std::map<Column, Column> parents;
    std::map<Column, int> floors;
    const auto floorAt = [&](TilePos q) {
        const Column key{q.x, q.z};
        if (const auto it = floors.find(key); it != floors.end())
            return it->second;
        q.y = columnAt(q).first + 1;
        if (const auto* edit = saved.column(q.x, q.z);
            edit && !tileAt(q.x, q.y - 1, q.z))
            q.y = edit->groundY[ColumnEdit::index(q.x % Chunk::SIZE_X,
                                                  q.z % Chunk::SIZE_Z)] +
                  1;
        while (q.y > 0) {
            const auto* below = tileAt(q.x, q.y - 1, q.z);
            if (!below || below->isSolid()) break;
            --q.y;
        }
        // The wet-voxel flood has already ruled out a submerged passage.
        // A blind pocket underneath a wall is not its spill elevation.
        const int waterline = columnAt(q).second.surfaceY;
        for (int y = waterline - 1; y >= q.y; --y) {
            if (solid({q.x, y, q.z})) {
                q.y = y + 1;
                break;
            }
        }
        while (q.y < WORLD_HEIGHT_Y && solid(q)) ++q.y;
        floors.emplace(key, q.y);
        return q.y;
    };
    std::map<Column, Reservoirs::BasinColumn> upstream;
    auto side = std::make_shared<std::vector<uint64_t>>();
    for (const auto q : pending) {
        const Column key{q.x, q.z};
        side->push_back(ReservoirSnapshot::columnKey(q.x, q.z));
        // A submerged pocket can be reachable from upstream without
        // exposing a free surface on top of the wall.
        const int floor = floorAt(q);
        if (q.y < floor || !costs.emplace(key, Cost{0, 0}).second) continue;
        const int initial = opening ? water.surfaceY : 0;
        costs.at(key).first = initial;
        spill.push({{initial, 0}, key});
        const int surface = std::max(floor, columnAt(q).second.surfaceY);
        upstream.emplace(key,
                         Reservoirs::BasinColumn{{q.x, q.z}, surface, surface});
    }
    std::sort(side->begin(), side->end());
    side->erase(std::unique(side->begin(), side->end()), side->end());
    const auto downstreamPockets = [&] {
        // Work back in from the open edge of the surveyed tail. The least
        // high route to that edge is the waterline left in a bed hollow.
        std::map<Column, int> escapes;
        std::priority_queue<Step, std::vector<Step>, std::greater<>> queue;
        const auto allowed = [&](TilePos q) {
            return inside(q) && hydro.containsColumn(q.x, q.z) &&
                   !std::binary_search(side->begin(), side->end(),
                                       ReservoirSnapshot::columnKey(q.x, q.z));
        };
        for (int dz = -Radius; dz <= Radius; ++dz)
            for (int dx = -Radius; dx <= Radius; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != Radius) continue;
                TilePos q{int(wrapX.wrapTile(p.x + dx)), 0,
                          int(wrapX.wrapTileZ(p.z + dz))};
                if (!allowed(q)) continue;
                const int floor = floorAt(q);
                const Column key{q.x, q.z};
                escapes.emplace(key, floor);
                queue.push({{floor, 0}, key});
            }
        std::vector<Reservoirs::BasinColumn> pockets;
        while (!queue.empty()) {
            const auto [cost, key] = queue.top();
            queue.pop();
            const int escape = cost.first;
            if (escapes.at(key) != escape) continue;
            const TilePos q{key.first, 0, key.second};
            const auto surface = columnAt(q).second;
            const int floor = floorAt(q);
            if (surface.reach == water.reach && surface.surfaceY > floor &&
                escape > floor)
                pockets.push_back({{q.x, q.z}, floor, escape});
            for (const auto to : neighbors(q)) {
                if (to.y || !allowed(to)) continue;
                const int sill = std::max(escape, floorAt(to));
                const Column key{to.x, to.z};
                const auto known = escapes.find(key);
                if (known != escapes.end() && known->second <= sill) continue;
                escapes.insert_or_assign(key, sill);
                queue.push({{sill, 0}, key});
            }
        }
        return pockets;
    };
    while (!spill.empty()) {
        const auto [cost, key] = spill.top();
        spill.pop();
        if (costs.at(key) != cost) continue;
        const TilePos q{key.first, 0, key.second};
        const auto [crest, length] = cost;
        if (downstreamPort(q, columnAt(q).second) &&
            floorAt(q) < columnAt(q).second.surfaceY) {
            if (!crest || crest >= WORLD_HEIGHT_Y) return {};
            auto pockets = !opening && !reservoirs()->damAt(water.reach)
                               ? downstreamPockets()
                               : std::vector<Reservoirs::BasinColumn>{};
            Reservoirs::BreachSurvey survey{
                crest + 1, {}, std::move(side), opening, std::move(pockets)};
            // Below the spill saddle, water can occupy every connected
            // low bank, including depressions reached across a lower sill.
            // Dijkstra has settled every cost below crest at this point.
            for (const auto& [bank, cost] : costs) {
                if (cost.first >= crest || upstream.contains(bank)) continue;
                const TilePos tile{bank.first, 0, bank.second};
                const auto base = columnAt(tile).second;
                if (base.wet() && base.reach != water.reach) continue;
                const int floor = std::max(floorAt(tile), base.surfaceY);
                if (floor >= crest) continue;
                upstream.emplace(
                    bank,
                    Reservoirs::BasinColumn{
                        {tile.x, tile.z}, floor, std::max(floor, cost.first)});
            }
            for (auto at = key; parents.contains(at); at = parents.at(at)) {
                const TilePos tile{at.first, 0, at.second};
                const auto [bed, surface] = columnAt(tile);
                const int floor = floorAt(tile);
                if (surface.wet() && floor < surface.surfaceY) continue;
                upstream.insert_or_assign(
                    at,
                    Reservoirs::BasinColumn{{tile.x, tile.z}, floor, crest});
            }
            for (const auto& [pos, c] : upstream)
                if (c.floor <= crest) survey.columns.push_back(c);
            if (!survey.columns.empty())
                return std::pair{water.reach, std::move(survey)};
            return {};
        }
        for (const auto neighbor : neighbors(q)) {
            if (neighbor.y ||
                std::abs(WorldWrap::delta(neighbor.x, p.x, wrapX.tiles)) >
                    DamSpillRadius ||
                std::abs(wrapX.deltaTileZ(neighbor.z, p.z)) > DamSpillRadius ||
                !hydro.containsColumn(neighbor.x, neighbor.z))
                continue;
            const Column target{neighbor.x, neighbor.z};
            const Cost next{std::max(crest, floorAt(neighbor)), length + 1};
            if (const auto it = costs.find(target);
                it != costs.end() && it->second <= next)
                continue;
            costs.insert_or_assign(target, next);
            parents.insert_or_assign(target, key);
            spill.push({next, target});
        }
    }
    return {};
}

void ChunkManager::advanceWater(
    uint64_t targetStep, std::chrono::steady_clock::duration workBudget) {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Advance water");
    auto* water = reservoirs();
    if (!water) return;
    expireLiquidMotion();
    expireWaterDrops(water->step());
    ANYM_PROFILE_PLOT("Water/Tracked edits", int64_t(waterEdits.size()));
    ANYM_PROFILE_PLOT(
        "Water/Clock backlog (s)",
        double(targetStep > water->step() ? targetStep - water->step() : 0));
    waterWorkStats_ = {};
    {
        ANYM_PROFILE_ZONE_NAMED("Chunks/Water topology");
        updateWaterTopology(*water);
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Chunks/Water channel survey");
        surveyChannels(*water, waterWorkLimits.surveySites);
        size_t sampleBudget = waterWorkLimits.surveySamples;
        stepBasinSurveys(*water, sampleBudget);
    }
    waterDirectEdits.clear();
    ANYM_PROFILE_PLOT("Water/Survey samples",
                      int64_t(waterWorkStats_.surveySamples));
    ANYM_PROFILE_PLOT("Water/Pending surveys",
                      int64_t(waterWorkStats_.pendingSurveys));
    size_t flowBudget = waterWorkLimits.flowCells;
    size_t drainBudget = waterWorkLimits.drainCells;
    constexpr int MaxLocalRounds = 4;
    int localRounds = 0;
    const auto start = std::chrono::steady_clock::now();
    const auto sweep = [&] {
        if (!flowBudget || localRounds == MaxLocalRounds) return;
        ANYM_PROFILE_ZONE_NAMED("Chunks/Water local flow");
        const auto visited = flowWater(flowBudget, true);
        flowBudget -= std::min(flowBudget, visited);
        waterWorkStats_.flowCells += visited;
        localRounds += visited != 0;
    };
    sweep();
    for (size_t i = 0; i < MaxWaterStepsPerUpdate && water->step() < targetStep;
         ++i) {
        if ((!flowBudget || localRounds == MaxLocalRounds) &&
            water->hasActiveLocalWater())
            break;
        if (!water->needsFixedSteps()) {
            if (waterEdits.empty() && !water->hasActiveLocalWater()) {
                {
                    ANYM_PROFILE_ZONE_NAMED("Chunks/Water budget");
                    water->advanceTo(targetStep, {}, {}, 0, true);
                }
                sweep();
                return;
            }
            // A surveyed channel has a known sink and a storage curve. Only
            // that case can skip local steps without skipping a flow front.
            if (!water->hasActiveLocalWater() &&
                targetStep - water->step() > MaxWaterStepsPerUpdate &&
                std::all_of(
                    waterEdits.begin(), waterEdits.end(),
                    [&](TilePos p) { return water->hasChannelMouth(p); })) {
                tickWater(*water, targetStep, drainBudget);
                sweep();
                if (flowBudget == 0 || drainBudget == 0)
                    waterWorkStats_.limited = true;
                return;
            }
        }
        tickWater(*water, water->step() + 1, drainBudget);
        sweep();
        if (std::chrono::steady_clock::now() - start >= workBudget) break;
    }
    waterWorkStats_.limited |= water->step() < targetStep;
    ANYM_PROFILE_PLOT("Water/Drain cell budget",
                      int64_t(waterWorkStats_.drainCells));
}

void ChunkManager::setWaterDrop(TilePos mouth, std::optional<WaterDrop> drop) {
    const auto key = ReservoirSnapshot::columnKey(mouth.x, mouth.z);
    auto column = waterDrops.find(key);
    int dirtyBottom = drop ? drop->bottom : mouth.y;
    if (column != waterDrops.end()) {
        auto& drops = column->second;
        const auto old = std::ranges::find(drops, mouth.y, &WaterDrop::top);
        if (old != drops.end()) {
            if (drop && old->bottom == drop->bottom &&
                old->entryHeight == drop->entryHeight) {
                *old = *drop;
                return;
            }
            dirtyBottom = std::min(dirtyBottom, old->bottom);
            drops.erase(old);
        } else if (!drop) {
            return;
        }
        if (drop) drops.push_back(*drop);
        if (drops.empty()) waterDrops.erase(column);
    } else {
        if (!drop) return;
        waterDrops.emplace(key, std::vector{*drop});
    }
    const int cx = mouth.x / Chunk::SIZE_X;
    const int cz = mouth.z / Chunk::SIZE_Z;
    const int lx = mouth.x % Chunk::SIZE_X;
    const int lz = mouth.z % Chunk::SIZE_Z;
    const int bottomSlab = std::max(0, dirtyBottom - 1) / Chunk::SIZE_Y;
    const int topSlab = (mouth.y + 1) / Chunk::SIZE_Y;
    const auto chart = topology();
    for (int y = bottomSlab; y <= topSlab && y < Y_CHUNKS; ++y) {
        markDirty({unsigned(cx), unsigned(y), unsigned(cz)}, true, true);
        if (lx == 0 || lx == Chunk::SIZE_X - 1)
            markDirty(
                chart.canonicalChunk(cx + (lx == 0 ? -1 : 1), y, cz).canonical,
                true, true);
        if (lz == 0 || lz == Chunk::SIZE_Z - 1)
            markDirty(
                chart.canonicalChunk(cx, y, cz + (lz == 0 ? -1 : 1)).canonical,
                true, true);
    }
}

void ChunkManager::recordWaterDrop(TilePos donor, TilePos mouth,
                                   float donorFill) {
    const int fall = donor.y - mouth.y;
    if (fall < 0 || fall > 1) return;
    const auto* tile = tileAt(donor.x, donor.y, donor.z);
    const auto* cell = tileAt(mouth.x, mouth.y, mouth.z);
    if (donorFill <= 0 && tile && tile->liquid == LiquidType::Water)
        donorFill = WaterSurface::cellHeight(*tile);
    if (donorFill <= 0 || !cell) return;
    const bool openMouth = waterAccess(mouth) == Reservoirs::CellAccess::Open;
    if (!openMouth &&
        (!fall || !shallowWater(cell) || !waterOpeningAt(donor, mouth)))
        return;
    const auto step = reservoirs()->step();
    if (fall) {
        // Transfers inside a drop advance parcels through one visual span.
        // The inlet renews that span independently of its moving parcels.
        const auto key = ReservoirSnapshot::columnKey(mouth.x, mouth.z);
        if (const auto it = waterDrops.find(key);
            it != waterDrops.end() &&
            std::ranges::any_of(it->second, [&](const auto& drop) {
                return drop.top >= donor.y && drop.bottom <= mouth.y;
            }))
            return;
    }
    TilePos landing = mouth;
    while (openMouth && landing.y > 0) {
        const TilePos below{mouth.x, landing.y - 1, mouth.z};
        const auto* next = tileAt(below.x, below.y, below.z);
        if (waterAccess(below) != Reservoirs::CellAccess::Open) {
            if (shallowWater(next) && waterOpeningAt(landing, below))
                landing = below;
            break;
        }
        if (!next ||
            (next->liquid == LiquidType::Water &&
             WaterSurface::cellHeight(*next) >= 1.f) ||
            ((cell->isSolid() || next->isSolid()) &&
             !waterOpeningAt(landing, below)))
            break;
        landing = below;
        cell = next;
    }
    // A horizontal transfer needs a drop only when it flows over a ledge.
    if (!fall && landing == mouth) return;
    const float height = fall ? 1.f : std::min(donorFill, 1.f);
    setWaterDrop(mouth, WaterDrop{landing.y, mouth.y, height, donor, step});
}

void ChunkManager::expireWaterDrops(uint64_t step) {
    constexpr uint64_t HoldSteps = 6;
    std::vector<TilePos> expired;
    for (const auto& [key, drops] : waterDrops)
        for (const auto& drop : drops) {
            const TilePos mouth{int(key >> 32), drop.top, int(uint32_t(key))};
            const auto* donor =
                tileAt(drop.donor.x, drop.donor.y, drop.donor.z);
            const bool openMouth =
                waterAccess(mouth) == Reservoirs::CellAccess::Open ||
                (drop.donor.y > mouth.y &&
                 shallowWater(tileAt(mouth.x, mouth.y, mouth.z)) &&
                 waterOpeningAt(drop.donor, mouth));
            if (step - drop.suppliedAt > HoldSteps || !donor ||
                (donor->isSolid() && donor->liquid != LiquidType::Water) ||
                !openMouth)
                expired.push_back(mouth);
        }
    for (const auto mouth : expired) setWaterDrop(mouth);
}

void ChunkManager::tickWater(Reservoirs& water, uint64_t step,
                             size_t& drainCellBudget) {
    const auto elapsed = step - water.step();
    std::vector<Reservoirs::RiverIntake> intakes;
    auto it = waterEditCursor ? waterEdits.upper_bound(*waterEditCursor)
                              : waterEdits.begin();
    const size_t EditBudget = elapsed > 1 ? 8 : 64;
    for (size_t i = 0; i < std::min(EditBudget, waterEdits.size()); ++i) {
        if (it == waterEdits.end()) it = waterEdits.begin();
        const auto p = *it++;
        waterEditCursor = p;
        using Access = Reservoirs::CellAccess;
        if (water.hasBreach(p) || water.feedsPool(p) ||
            waterAccess(p) != Access::Open) {
            continue;
        }
        if (const auto* baseline = waterColumnAt(p);
            baseline && baseline->water.reach &&
            baseline->water.fills(p.y, baseline->waterBedY()) &&
            waterSourceAt(p).wet()) {
            continue;
        }
        // A wet face above or beside a cut is evidence of a connection.
        WaterSurface source;
        std::optional<TilePos> sourceCell;
        uint8_t opening = 0;
        bool belowDam = false;
        const auto state = water.snapshot();
        for (auto q :
             {TilePos{p.x, p.y + 1, p.z}, TilePos{p.x, p.y - 1, p.z},
              TilePos{p.x - 1, p.y, p.z}, TilePos{p.x + 1, p.y, p.z},
              TilePos{p.x, p.y, p.z - 1}, TilePos{p.x, p.y, p.z + 1}}) {
            auto face = waterSourceAt(q);
            if (!face.body && !face.reach) continue;
            if (face.height() <= std::max(source.height(), float(p.y)))
                continue;
            const auto area = waterOpeningAt(q, p, face.height() - q.y);
            if (!area) continue;
            opening = area;
            source = face;
            q = topology().canonicalTile(q.x, q.z, q.y).canonical;
            sourceCell = q;
            const auto stage = state->riverStages.find(face.reach);
            const auto* column = waterColumnAt(q);
            belowDam = column && stage != state->riverStages.end() &&
                       stage->second.damAge &&
                       stage->second.belowCut(q.x, q.z, column->water.surfaceY);
        }
        std::optional<uint8_t> fallingFill;
        if (sourceCell && sourceCell->y > p.y) {
            const auto* donor =
                tileAt(sourceCell->x, sourceCell->y, sourceCell->z);
            if (donor && donor->liquid == LiquidType::Water) {
                const float level = WaterSurface::cellHeight(*donor);
                const auto profile = fluidProfileAt(*sourceCell);
                fallingFill = uint8_t(std::lround(
                    255 * (profile ? profile->volumeAt(level) : level)));
            }
        }
        if (source.reach) {
            intakes.push_back({source.reach, p, false, source, belowDam,
                               opening, sourceCell, fallingFill});
            continue;
        }
        if (const auto pool = state->pools.find(source.body);
            pool != state->pools.end() && !pool->second.parent && sourceCell &&
            sourceCell->y > p.y && !water.hasChannelMouth(p)) {
            // A cut beneath an existing pool receives its water through
            // the opening. The pool is debited only for the accepted fill.
            const float head = std::clamp(source.height() - p.y, 0.f, 1.f);
            const auto profile = fluidProfileAt(p);
            const auto headFill = int(
                std::floor(255 * (profile ? profile->volumeAt(head) : head)));
            const int available =
                std::max(0, headFill - int(state->cells.fill(p)));
            if (water.divert(source.body, p,
                             std::min(int(fallingFill.value_or(0)), available)))
                recordWaterDrop(*sourceCell, p,
                                source.height() - sourceCell->y);
        } else if (source.body && drainCellBudget > 0) {
            const auto limit =
                std::min<size_t>(drainCellBudget, elapsed == 1 ? 512 : 4096);
            size_t visited = 0;
            const auto moved = water.drainCut(
                source.body, p, water.hasChannelMouth(p) ? 1 : elapsed,
                [&](TilePos cell) { return waterAccess(cell); }, wrap().tiles,
                opening, limit, &visited, true,
                water.hasChannelMouth(p) || state->pools.contains(source.body)
                    ? std::nullopt
                    : fallingFill);
            if (moved && sourceCell)
                recordWaterDrop(*sourceCell, p,
                                source.height() - sourceCell->y);
            if (moved && sourceCell && sourceCell->y == p.y) {
                const std::array transfers{ReservoirChange::Transfer{
                    *sourceCell, p,
                    uint8_t(std::min<WaterVolume>(moved, 255))}};
                recordLiquidMotion(transfers, LiquidType::Water);
            }
            drainCellBudget -= std::min(drainCellBudget, visited);
            waterWorkStats_.drainCells += visited;
        }
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Chunks/Water budget");
        water.advanceTo(
            step, intakes, [&](TilePos p) { return waterAccess(p); },
            wrap().tiles, true);
    }
    {
        ANYM_PROFILE_ZONE_NAMED("Chunks/Water reconcile");
        water.reconcile();
    }
}

size_t ChunkManager::flowWater(size_t cellBudget, bool gameTime) {
    if (!reservoirs()) return 0;
    return reservoirs()->flow(
        cellBudget, [&](TilePos p) { return waterAccess(p); }, wrap().tiles,
        [&](TilePos p) { return waterSinkAt(p); }, gameTime);
}

std::shared_ptr<const ChunkColumnInputs> ChunkManager::projectedColumns(
    std::shared_ptr<const ChunkColumnInputs> columns, unsigned cx, unsigned cz,
    const ReservoirSnapshot& snapshot) const {
    if (!columns) return columns;
    if (snapshot.levels.empty() && snapshot.cells.empty() &&
        snapshot.riverStages.empty() && snapshot.pools.empty() &&
        snapshot.streams.empty() &&
        std::ranges::none_of(columns->columns, &ColumnGenerationInput::bedFast))
        return columns;
    auto result = std::make_shared<ChunkColumnInputs>(*columns);
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            auto& c = result->columns[z * Chunk::SIZE_X + x];
            c.water = snapshot.project(
                terrainWorld.hydrology.get(), int(cx) * Chunk::SIZE_X + x,
                int(cz) * Chunk::SIZE_Z + z, c.waterBedY(), c.mobileWater(),
                c.groundShape.code() != 0 &&
                    terrainWorld.generatorVersion >=
                        WorldMeta::LandformWetlandVersion);
        }
    return result;
}

bool ChunkManager::reconcileWater(
    Chunk& chunk, ChunkCoord coord, const ChunkColumnInputs* columns,
    bool refreshLocal,
    const std::bitset<Chunk::SIZE_X * Chunk::SIZE_Z>* dirty) const {
    if (!columns || !reservoirs()) return false;
    const auto snapshot = reservoirs()->snapshot();
    const bool partialCells = reservoirs()->partialCellWater();
    bool changed = false;
    const int y0 = int(coord.y) * Chunk::SIZE_Y;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            if (dirty && !dirty->test(z * Chunk::SIZE_X + x)) continue;
            const auto& c = columns->columns[z * Chunk::SIZE_X + x];
            const auto baseline = c.mobileWater();
            const int wx = int(coord.x) * Chunk::SIZE_X + x;
            const int wz = int(coord.z) * Chunk::SIZE_Z + z;
            const bool hasReservoir =
                chunk.projectsWater && (baseline.body || baseline.reach) &&
                baseline.surfaceY > y0 &&
                firstWaterTile(c, partialCells) < y0 + Chunk::SIZE_Y;
            // Generator-38 swamp/marsh water has no body. Old saves omitted
            // it as projected water; project the plain tiles back on load so
            // the refactor does not erase those puddles.
            const bool hasIndependent = chunk.projectsWater && !baseline.body &&
                                        !baseline.reach && baseline.wet() &&
                                        baseline.surfaceY > y0 &&
                                        c.waterBedY() + 1 < y0 + Chunk::SIZE_Y;
            int poolGround = c.waterBedY();
            const auto pool = snapshot->pools.empty() || !chunk.projectsWater
                                  ? WaterSurface{}
                                  : snapshot->projectLocal(
                                        wx, wz, c.waterBedY(), {}, &poolGround);
            const auto stream =
                snapshot->streams.find(ReservoirSnapshot::columnKey(wx, wz));
            if (stream == snapshot->streams.end() && !hasReservoir &&
                !hasIndependent && !refreshLocal &&
                snapshot->localTop(wx, wz) <= y0 && pool.surfaceY <= y0)
                continue;
            auto standing = hasReservoir
                                ? snapshot->projectStanding(
                                      terrainWorld.hydrology.get(), wx, wz,
                                      c.waterBedY(), baseline, true,
                                      c.groundShape.code() != 0 &&
                                          terrainWorld.generatorVersion >=
                                              WorldMeta::LandformWetlandVersion)
                            : hasIndependent ? baseline
                                             : WaterSurface{};
            if (hasReservoir && !standing.wet())
                standing = snapshot->projectLakeInflow(
                    terrainWorld.hydrology.get(), wx, wz, c.waterBedY(),
                    baseline.body);
            for (int y = 0; y < Chunk::SIZE_Y; ++y) {
                auto& tile = chunk.tiles[z][y][x];
                const auto index = Chunk::cell(x, y, z);
                EnvironmentCell environmentCell;
                if (environment)
                    if (const auto byChunk = environment->find(coord);
                        byChunk != environment->end())
                        if (const auto cell = byChunk->second->find(index);
                            cell != byChunk->second->end())
                            environmentCell = cell->second;
                const bool partial =
                    bool(environmentCell) ||
                    (tile.isSolid() && (chunk.hasCompoundAt(index) ||
                                        chunk.shapeAt(index) != TileShape{}));
                const bool oldProjectedRiver =
                    hasReservoir && baseline.reach &&
                    baseline.fills(y0 + y, c.waterBedY()) &&
                    tile.liquid == LiquidType::Water &&
                    tile.liquidLevel == 255 && !chunk.rootEdited(index);
                if (tile.liquid == LiquidType::Lava) continue;
                const auto local = snapshot->cells.fill({wx, y0 + y, wz});
                // Older saves baked the first projected pool level into
                // dry-land chunks as independent water. Reclaim only water
                // inside the pool's current certified vertical span.
                const bool poolWater =
                    pool.body && pool.fills(y0 + y, poolGround);
                if (!partial &&
                    (tile.isSolid() ||
                     (tile.isLiquid() &&
                      tile.waterOrigin == WaterOrigin::Independent &&
                      !oldProjectedRiver && !local &&
                      !(poolWater && tile.liquid == LiquidType::Water))))
                    continue;
                float level = 0;
                if (y0 + y == c.surface_y && c.groundShape.code() &&
                    standing.wet())
                    level = float(std::clamp(standing.height() - double(y0 + y),
                                             0.0, 1.0));
                else if (baseline.reach ||
                         baseline.body > GeneratedHydrology::Sea ||
                         !chunk.rootEdited(index))
                    level = standing.fillAt(y0 + y, c.waterBedY()) / 255.f;
                if (pool.body) {
                    // The pool's storage starts above the river's top
                    // voxel. Submerging it also covers its partial top.
                    if (level > 0 && y0 + y == poolGround &&
                        pool.surfaceY > poolGround + 1)
                        level = 1;
                    level = std::max(level,
                                     pool.fillAt(y0 + y, poolGround) / 255.f);
                }
                if (stream != snapshot->streams.end() &&
                    y0 + y >= stream->second.bottom &&
                    y0 + y <= stream->second.top)
                    level = std::max(
                        level,
                        (y0 + y == stream->second.top ? 64 : 255) / 255.f);
                const float localLevel = local ? local / 255.f : 0.f;
                if (level <= 0.f && localLevel <= 0.f) {
                    // Dry partial crust is common and Profile::make samples
                    // 65 volume buckets. No water reaches this cell, so the
                    // exact profile cannot change the (empty) result.
                    if (tile.liquid == LiquidType::Water || tile.liquidLevel) {
                        tile.liquid = LiquidType::None;
                        tile.liquidLevel = 0;
                        tile.waterOrigin = WaterOrigin::Independent;
                        changed = true;
                    }
                    continue;
                }
                std::optional<fluid::Profile> profile;
                if (partial) {
                    if (!reservoirs()->partialCellWater()) continue;
                    auto solid = chunk.solidCellAt(index);
                    solid.environment = environmentCell;
                    profile = fluid::Profile::make(solid.geometry());
                    if (!profile || profile->capacity <= 1e-6f) continue;
                    // Only project river water through a fitted obstruction
                    // when it has open faces on both sides of the flow.
                    if (chunk.rootEdited(index) && !local) {
                        if (!standing.reach) continue;
                        const auto direction = standing.flow;
                        const bool alongX =
                            std::abs(direction.x) >= std::abs(direction.y);
                        if (profile->closed(alongX ? Face::NegX : Face::NegZ) ||
                            profile->closed(alongX ? Face::PosX : Face::PosZ))
                            continue;
                    }
                    // A submerged local credit still belongs to the ledger,
                    // but the voxel's surface is the higher of the two.
                    if (local)
                        level = std::max(level, profile->levelFor(localLevel));
                    level = std::min(level, profile->ceiling);
                    if (profile->volumeAt(level) <= 1e-6f) level = 0;
                } else if (local) {
                    level = std::max(level, localLevel);
                }
                const auto fill = uint8_t(
                    std::clamp<int>(int(std::lround(level * 255)), 0, 255));
                const auto origin = local ? WaterOrigin::Local
                                    : (hasReservoir || poolWater) && fill
                                        ? WaterOrigin::Reservoir
                                        : WaterOrigin::Independent;
                if (origin == tile.waterOrigin && fill == tile.liquidLevel)
                    continue;
                tile.liquid = fill ? LiquidType::Water : LiquidType::None;
                tile.liquidLevel = fill;
                tile.waterOrigin = origin;
                changed = true;
            }
        }
    return changed;
}

void ChunkManager::indexWater(ChunkCoord coord,
                              const ChunkColumnInputs& columns) {
    auto& bodies = chunks.at(coord).waterBodies;
    const int y0 = int(coord.y) * Chunk::SIZE_Y;
    const bool partialCells = reservoirs()->partialCellWater();
    for (const auto& c : columns.columns)
        if (!c.bedFast() && c.water.body && !c.water.reach &&
            c.water.surfaceY > y0 &&
            firstWaterTile(c, partialCells) < y0 + Chunk::SIZE_Y &&
            std::find(bodies.begin(), bodies.end(), c.water.body) ==
                bodies.end())
            bodies.push_back(c.water.body);
    for (auto body : bodies) waterChunks[body].insert(coord);
    auto& reaches = chunks.at(coord).waterReaches;
    for (const auto& c : columns.columns)
        if (!c.bedFast() && c.water.reach && c.water.surfaceY > y0 &&
            firstWaterTile(c, partialCells) < y0 + Chunk::SIZE_Y &&
            std::find(reaches.begin(), reaches.end(), c.water.reach) ==
                reaches.end()) {
            reaches.push_back(c.water.reach);
            waterReachChunks[c.water.reach].insert(coord);
        }
}

void ChunkManager::reservoirChanged(const ReservoirChange& change) {
    ANYM_PROFILE_ZONE_NAMED("Chunks/Water chunk reconciliation");
    for (const auto& transfer : change.transfers)
        recordWaterDrop(transfer.from, transfer.to);
    recordLiquidMotion(change.transfers, LiquidType::Water);
    std::unordered_set<ChunkCoord> affected;
    for (const auto body : change.bodies)
        if (const auto it = waterChunks.find(body); it != waterChunks.end())
            affected.insert(it->second.begin(), it->second.end());
    for (const auto reach : change.reaches)
        if (const auto it = waterReachChunks.find(reach);
            it != waterReachChunks.end())
            affected.insert(it->second.begin(), it->second.end());
    std::unordered_set<uint64_t> poolColumns;
    if (change.pools)
        for (const auto body : change.bodies)
            if (const auto it = change.pools->find(body);
                it != change.pools->end())
                for (const auto p : it->second)
                    poolColumns.insert((uint64_t(p.x / Chunk::SIZE_X) << 32) |
                                       unsigned(p.y / Chunk::SIZE_Z));
    for (const auto key : poolColumns)
        if (columnInputs.contains(key))
            for (unsigned y = 0; y < Y_CHUNKS; ++y)
                affected.insert({unsigned(key >> 32), y, unsigned(key)});
    std::unordered_map<ChunkCoord, std::bitset<Chunk::SIZE_X * Chunk::SIZE_Z>>
        dirty;
    const bool localOnly = change.bodies.empty() && change.reaches.empty();
    const auto mark = [&](TilePos p) {
        const ChunkCoord coord{unsigned(p.x / Chunk::SIZE_X),
                               unsigned(p.y / Chunk::SIZE_Y),
                               unsigned(p.z / Chunk::SIZE_Z)};
        affected.insert(coord);
        if (localOnly)
            dirty[coord].set((p.z % Chunk::SIZE_Z) * Chunk::SIZE_X +
                             p.x % Chunk::SIZE_X);
    };
    if (change.local) mark(*change.local);
    for (const auto p : change.locals) mark(p);
    std::unordered_set<uint64_t> columns;
    std::unordered_set<ChunkCoord> remesh;
#ifdef TRACY_PROFILING
    int64_t lightUpdates = 0;
#endif
    for (const auto coord : affected) {
        const auto key = (uint64_t{coord.x} << 32) | coord.z;
        const auto it = columnInputs.find(key);
        if (it == columnInputs.end()) continue;
        bool changed = false;
        withChunkLocked(coord, [&](Chunk& chunk) {
            changed = reconcileWater(chunk, coord, it->second.data.get(),
                                     change.local || !change.locals.empty() ||
                                         poolColumns.contains(key),
                                     localOnly ? &dirty.at(coord) : nullptr);
        });
        if (!changed) continue;
        columns.insert(key);
        remesh.insert(coord);
        if (terrainWorld.generatorVersion >= WorldMeta::ContainedRiverVersion &&
            std::ranges::any_of(it->second.data->columns, [](const auto& c) {
                return c.water.gradedRiver;
            })) {
            // River ramp corners sample the diagonal column across a chunk
            // corner, including when the chart folds at a Sphere seam.
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx)
                    if (dx || dz)
                        remesh.insert(topology()
                                          .canonicalChunk(int64_t(coord.x) + dx,
                                                          coord.y,
                                                          int64_t(coord.z) + dz)
                                          .canonical);
        }
        for (const auto& offset :
             std::array<std::array<int, 3>, 6>{{{-1, 0, 0},
                                                {1, 0, 0},
                                                {0, -1, 0},
                                                {0, 1, 0},
                                                {0, 0, -1},
                                                {0, 0, 1}}}) {
            const auto x = wrap().wrapChunk(int64_t(coord.x) + offset[0]);
            const auto y = int64_t(coord.y) + offset[1];
            const auto z = wrap().wrapChunkZ(int64_t(coord.z) + offset[2]);
            if (x >= 0 && y >= 0 && z >= 0)
                remesh.insert({unsigned(x), unsigned(y), unsigned(z)});
        }
        markLightChanged(coord);
#ifdef TRACY_PROFILING
        ++lightUpdates;
#endif
        resumeLava(coord);
        waterChanged.emit(coord);
    }
    ANYM_PROFILE_PLOT("Water/Remesh requests per publication",
                      int64_t(remesh.size()));
    waterWorkStats_.publications += 1;
    waterWorkStats_.dirtyChunks += remesh.size();
    ANYM_PROFILE_PLOT("Water/Light updates per publication", lightUpdates);
    for (const auto coord : remesh) markDirty(coord, true, true);
    for (const auto key : columns) columnWaterChanged.emit(key);
}

void ChunkManager::recordLiquidMotion(
    std::span<const ReservoirChange::Transfer> transfers, LiquidType kind) {
    if (transfers.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    const auto step =
        kind == LiquidType::Lava ? lavaStep : reservoirs()->step();
    const auto chart = topology();
    std::unordered_set<ChunkCoord> dirty;
    const auto record = [&](TilePos at, TilePos other, int units,
                            bool incoming) {
        at = chart.canonicalTile(at.x, at.z, at.y).canonical;
        if (at.x < 0 || at.y < 0 || at.z < 0) return;
        const ChunkCoord slab{unsigned(at.x / Chunk::SIZE_X),
                              unsigned(at.y / Chunk::SIZE_Y),
                              unsigned(at.z / Chunk::SIZE_Z)};
        if (!isReady(slab)) return;
        const auto near = chart.nearestTileImage(other, at.x, at.z).unwrapped;
        const int dx = near.x - at.x, dz = near.z - at.z;
        const bool falling = kind == LiquidType::Lava && other.y == at.y + 1;
        if (!falling && std::abs(dx) + std::abs(dz) != 1) return;
        auto& event = liquidMotion[slab][Chunk::cell(
            at.x % Chunk::SIZE_X, at.y % Chunk::SIZE_Y, at.z % Chunk::SIZE_Z)];
        auto& motion = event.motion;
        if (motion.kind != kind || event.step != step) motion = {};
        motion.kind = kind;
        motion.falling |= falling;
        auto& flow = incoming ? motion.incoming : motion.outgoing;
        const float signedUnits = incoming ? -units : units;
        flow.x = std::clamp(flow.x + dx * signedUnits, -255.f, 255.f);
        flow.y = std::clamp(flow.y + dz * signedUnits, -255.f, 255.f);
        event.updated = now;
        event.step = step;
        dirty.insert(slab);
    };
    for (const auto& [from, to, units] : transfers) {
        if (from.y != to.y) {
            if (kind == LiquidType::Lava && from.y == to.y + 1)
                record(to, from, units, true);
            continue;
        }
        record(from, to, units, false);
        record(to, from, units, true);
    }
    for (const auto slab : dirty) markDirty(slab, false, true);
}

void ChunkManager::expireLiquidMotion() {
    const auto now = std::chrono::steady_clock::now();
    for (auto it = liquidMotion.begin(); it != liquidMotion.end();) {
        if (!isReady(it->first)) {
            it = liquidMotion.erase(it);
            continue;
        }
        if (std::erase_if(it->second, [&](const auto& event) {
                // The lava ledger advances in whole seconds. Keep its
                // sheet between consecutive deliveries at normal speed.
                const auto lifetime =
                    event.second.motion.kind == LiquidType::Lava
                        ? std::chrono::milliseconds(1250)
                        : std::chrono::milliseconds(250);
                return now - event.second.updated > lifetime;
            }))
            markDirty(it->first, false, true);
        if (it->second.empty())
            it = liquidMotion.erase(it);
        else
            ++it;
    }
}
