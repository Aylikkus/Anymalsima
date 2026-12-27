#include "world/sky/sky_height_map.hpp"

#include <algorithm>
#include <climits>
#include <iostream>

#include "core/profiling.hpp"
#include "world/editing/world_editor.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/lighting/diffuse_skylight.hpp"
#include "world/lighting/light_volume.hpp"
#include "world/lighting/sunlight_propagator.hpp"
#include "world/placeables/full_cell_overlay.hpp"

namespace {
// Builds in flight; each is a few milliseconds (an elder's column: one
// skeleton projection per tree overlapping it).
constexpr size_t MaxJobs = 4;

struct BuildInputs {
    std::shared_ptr<const ChunkColumnInputs> terrain;
    structure_voxels::ColumnPtr structures;
    std::shared_ptr<const ColumnEdit> edit;
    std::shared_ptr<const sky::OpacityTable> opacity;
    std::shared_ptr<const anym::placeables::FullCellOverlay> fullCells;
    int32_t chunkX = 0;
    int32_t chunkZ = 0;
};

sky::Tile buildTile(const BuildInputs& in) {
    ANYM_PROFILE_ZONE_NAMED("Worker/Sky tile build");
    sky::TileInputs tile;
    tile.edit = in.edit;
    tile.structures = in.structures.get();
    tile.opacity = in.opacity.get();
    for (size_t i = 0; i < sky::Tile::Size; ++i) {
        tile.surface[i] = in.terrain->columns[i].surface_y;
        tile.water[i] = in.terrain->columns[i].water;
    }
    tile.structureTop =
        in.edit ? in.structures->skyTops(*in.edit) : in.structures->skyTops();
    sky::Tile result = sky::build(tile);
    // A height projection alone turns suspended wood and cliff roofs
    // into pillars. Only certify air up to the first possible wood slab.
    if (!in.edit) {
        int ceiling = WORLD_HEIGHT_Y;
        if (!in.structures->empty())
            for (int cy = 0; cy < Y_CHUNKS; ++cy)
                if (in.structures->mayContain(cy)) {
                    ceiling = cy * Chunk::SIZE_Y;
                    break;
                }
        for (int i = 0; i < sky::Tile::Size; ++i) {
            const auto& terrain = in.terrain->columns[i];
            const int bottom =
                1 + std::max(terrain.waterBedY(), terrain.water.topTile());
            if (result.opaqueTop(i) <= bottom) continue;
            int end = terrain.overhang() ? terrain.roofUnderY : WORLD_HEIGHT_Y;
            if (tile.structureTop[i] >= bottom) end = std::min(end, ceiling);
            end = std::min(end, result.opaqueTop(i));
            if (end <= bottom) continue;
            if (result.gaps.empty()) result.gaps.resize(sky::Tile::Size);
            result.gaps[i] = {int16_t(bottom), int16_t(end)};
        }
    }
    if (in.fullCells && !in.fullCells->empty())
        result = anym::placeables::applyFullCells(result, *in.fullCells,
                                                  in.chunkX, in.chunkZ);
    return result;
}

void keepOpaqueStructureTops(const structure_voxels::Source& source,
                             const TileBox& columns,
                             const sky::OpacityTable& opacity,
                             std::vector<int>& tops) {
    using namespace structure_voxels;
    const auto exact = columns.intersect(source.exactSkyBounds());
    if (exact.empty()) return;
    std::unordered_map<ChunkCoord, std::optional<Slab>> slabs;
    for (int z = exact.z0; z < exact.z1; ++z)
        for (int x = exact.x0; x < exact.x1; ++x) {
            auto& top = tops[size_t(z - columns.z0) * columns.sizeX() +
                             size_t(x - columns.x0)];
            if (top < exact.y0 || top >= exact.y1) continue;
            const int sx = (x - int(WorldWrap::mod(x, Side))) / Side;
            const int highest = top;
            top = INT_MIN;
            for (int y = highest; y >= exact.y0; --y) {
                const ChunkCoord key{unsigned(sx), unsigned(y / Side),
                                     unsigned(z / Side)};
                auto [found, inserted] = slabs.try_emplace(key);
                if (inserted)
                    found->second = source.rasterize(0, sx, y / Side, z / Side);
                const auto& slab = found->second;
                if (!slab) continue;
                const auto cell = uint16_t(cellIndex(
                    int(WorldWrap::mod(x, Side)), y % Side, z % Side));
                if (!slab->bits.test(cell)) continue;
                const auto coverage =
                    slab->pieces.contains(cell)
                        ? voxel_light::Cell(voxel_light::coverPieces(
                              slab->solidCellAt(cell), opacity))
                        : voxel_light::Cell(opacity[slab->tileAt(cell)],
                                            slab->shapeAt(cell));
                if (voxel_light::verticalLoss(coverage) == sky::Opaque) {
                    top = y;
                    break;
                }
            }
            if (top == INT_MIN && exact.y0 > columns.y0) {
                std::vector<int> lower;
                source.skyTops({x, columns.y0, z, x + 1, exact.y0, z + 1},
                               lower);
                if (!lower.empty()) top = lower.front();
            }
        }
}

}  // namespace

SkyHeightMap::SkyHeightMap(ChunkManager& chunks, TerrainEdits& edits,
                           const DataStorage<Block>& blocks, ThreadPool& pool)
    : chunks(chunks), edits(edits), blocks(blocks), pool(pool) {
    if (auto* water = chunks.reservoirs())
        waterConnection =
            water->changed.connect([this](const ReservoirChange& change) {
                for (const auto& [key, entry] : entries) {
                    const int x = int(key >> 32) * Chunk::SIZE_X;
                    const int z = int(uint32_t(key)) * Chunk::SIZE_Z;
                    if (!change.affects(this->chunks.world().hydrology.get(), x,
                                        z, x + Chunk::SIZE_X, z + Chunk::SIZE_Z,
                                        this->chunks.wrap().tiles))
                        continue;
                    invalidate(key);
                    if (const auto saved = overridden.find(key);
                        saved != overridden.end() && !entry.queried)
                        for (const auto& [index, column] : saved->second)
                            observations[key].insert(index);
                }
            });
    auto table = std::make_shared<sky::OpacityTable>();
    table->fill(0);
    for (size_t id = 1; id <= blocks.items.size() && id < table->size(); ++id)
        (*table)[id] = blocks.get(int(id)).properties.opacity;
    opacity = std::move(table);
    editsConnection =
        edits.changed.connect([this](uint64_t key) { invalidate(key); });
    structuresConnection = chunks.columnStructuresChanged.connect(
        [this](uint64_t key) { invalidate(key); });
    releasedConnection = chunks.columnReleased.connect([this](uint64_t key) {
        if (entries.erase(key)) ++revision;
        snowTops.erase(key);
        queue.erase({unsigned(key >> 32), 0, unsigned(key)});
        observations.erase(key);
    });
    // A chunk arriving may hold tiles that changed while it was unloaded
    // (tree catch-up): check the overrides in its column again.
    readyConnection = chunks.becameReady.connect([this](const ChunkCoord& c) {
        const auto key = columnKey(c.x, c.z);
        const auto it = overridden.find(key);
        if (it == overridden.end()) return;
        for (const auto& [index, column] : it->second)
            observations[key].insert(index);
    });
    fullCellConnection = chunks.fullCellsChanged.connect(
        [this](const anym::placeables::FullCellChange& change) {
            for (const anym::placeables::PlacedChunk& chunk : change.chunks) {
                if (chunk.x < 0 || chunk.z < 0) continue;
                const auto key =
                    columnKey(unsigned(chunk.x), unsigned(chunk.z));
                invalidate(key);
            }
        });
}

SkyHeightMap::~SkyHeightMap() {
    if (auto* water = chunks.reservoirs())
        water->changed.disconnect(waterConnection);
    if (editor) editor->blockChanged.disconnect(editConnection);
    edits.changed.disconnect(editsConnection);
    chunks.columnStructuresChanged.disconnect(structuresConnection);
    chunks.columnReleased.disconnect(releasedConnection);
    chunks.becameReady.disconnect(readyConnection);
    chunks.fullCellsChanged.disconnect(fullCellConnection);
    for (auto& job : jobs) job.future.wait();
    if (occlusionJob) occlusionJob->wait();
}

void SkyHeightMap::unwatch() {
    if (editor) editor->blockChanged.disconnect(editConnection);
    editor = nullptr;
}

void SkyHeightMap::watch(WorldEditor& source) {
    if (editor) editor->blockChanged.disconnect(editConnection);
    editor = &source;
    editConnection = source.blockChanged.connect([this](const BlockChange& c) {
        if (!c.piecesChanged && c.beforeShape == c.afterShape &&
            tileOpacity(c.before, blocks) == tileOpacity(c.after, blocks))
            return;
        const TileImage image =
            chunks.topology().canonicalTile(c.pos.x, c.pos.z, c.pos.y);
        const auto x = unsigned(image.canonical.x);
        const auto z = unsigned(image.canonical.z);
        observations[columnKey(x / Chunk::SIZE_X, z / Chunk::SIZE_Z)].insert(
            sky::Tile::index(int(x % Chunk::SIZE_X), int(z % Chunk::SIZE_Z)));
    });
}

void SkyHeightMap::request(unsigned chunkX, unsigned chunkZ) {
    const auto key = columnKey(chunkX, chunkZ);
    if (!chunks.isRegistered({chunkX, 0, chunkZ})) return;
    auto [it, inserted] = entries.try_emplace(key);
    if (inserted || it->second.queried) invalidate(key);
    it->second.queried = false;
}

void SkyHeightMap::requestUnloaded(int64_t x, int64_t z) {
    constexpr size_t MaxQueried = 64;
    const TileImage image = chunks.topology().canonicalTile(x, z);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || z < 0 ||
        (!chunks.topology().wrapsZ() &&
         z >= int64_t(chunks.worldHeightRegions()) * TerrainTuning::RegionZ))
        return;
    const auto cx = unsigned(x / Chunk::SIZE_X);
    const auto cz = unsigned(z / Chunk::SIZE_Z);
    if (chunks.isRegistered({cx, 0, cz})) {
        request(cx, cz);
        return;
    }
    const auto key = columnKey(cx, cz);
    if (auto it = entries.find(key); it != entries.end()) {
        it->second.lastQuery = ++queryClock;
        return;
    }
    auto oldest = entries.end();
    size_t count = 0;
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        if (!it->second.queried) continue;
        ++count;
        if (oldest == entries.end() ||
            it->second.lastQuery < oldest->second.lastQuery)
            oldest = it;
    }
    if (count >= MaxQueried) {
        queue.erase(
            {unsigned(oldest->first >> 32), 0, unsigned(oldest->first)});
        entries.erase(oldest);
        ++revision;
    }
    auto& entry = entries[key];
    entry.queried = true;
    entry.lastQuery = ++queryClock;
    queue.insert({cx, 0, cz});
}

void SkyHeightMap::invalidate(uint64_t key) {
    const auto entry = entries.find(key);
    if (entry == entries.end()) return;
    entry->second.generation = 0;
    queue.insert({unsigned(key >> 32), 0, unsigned(key)});
}

void SkyHeightMap::setOverrides(Overrides value) {
    overridden = std::move(value);
    ++revision;
    for (auto& [key, entry] : entries) refreshEffective(key, entry);
}

void SkyHeightMap::update() {
    ANYM_PROFILE_ZONE_NAMED("Sky/Height map update");
    // Wood grows with the day the chunks generate for.
    if (const int32_t today = chunks.woodDay(); today != day) {
        day = today;
        for (const auto& [key, entry] : entries)
            if (entry.hasTrees) invalidate(key);
    }
    if (treeRevision != chunks.treeRevision() ||
        structureRevision != chunks.generatedStructureRevision()) {
        treeRevision = chunks.treeRevision();
        structureRevision = chunks.generatedStructureRevision();
        for (const auto& [key, entry] : entries)
            if (entry.queried) invalidate(key);
    }
    collect();
    dispatch();
    observe();
    ANYM_PROFILE_PLOT("Sky/Queued columns", int64_t(queue.size()));
    ANYM_PROFILE_PLOT("Sky/Jobs", int64_t(jobs.size()));
}

void SkyHeightMap::dispatch() {
    ANYM_PROFILE_ZONE_NAMED("Sky/Dispatch height map jobs");
    if (queue.empty() || jobs.size() >= MaxJobs) return;
    queue.setTopology(chunks.topology());
    queue.setPeriodX(chunks.wrap().tiles);
    for (const auto& coord : queue.ordered(focus, false)) {
        if (jobs.size() >= MaxJobs) break;
        const auto key = columnKey(coord.x, coord.z);
        const auto entry = entries.find(key);
        if (entry == entries.end()) {
            queue.erase(coord);
            continue;
        }
        auto& e = entry->second;
        if (e.queried) {
            // Leave the other slots available for the streamed world.
            if (jobs.size() >= MaxJobs - 1 ||
                std::any_of(jobs.begin(), jobs.end(),
                            [](const Job& job) { return job.unloaded; }))
                continue;
            auto source = chunks.snapshotColumnSources(coord.x, coord.z);
            queue.erase(coord);
            if (!source) continue;
            e.generation = ++nextGeneration;
            e.hasTrees = !chunks.treeSpecies().empty();
            jobs.push_back(
                {key, e.generation,
                 pool.submit_task(
                     [source = std::move(source), edit = edits.find(key),
                      opacity = opacity, fullCells = chunks.fullCells(),
                      cx = int32_t(coord.x), cz = int32_t(coord.z)] {
                         auto inputs = source();
                         return buildTile({inputs.terrain, inputs.structures,
                                           edit, opacity, fullCells, cx, cz});
                     },
                     BS::pr::low),
                 true});
            continue;
        }
        // Waits (stays queued) until terrain and trees are ready.
        const auto sources = chunks.columnSources(coord.x, coord.z);
        if (!sources || !sources->terrain) continue;
        queue.erase(coord);
        e.generation = ++nextGeneration;
        e.hasTrees = sources->hasTrees;
        BuildInputs inputs{
            sources->terrain,   sources->structures, edits.find(key), opacity,
            chunks.fullCells(), int32_t(coord.x),    int32_t(coord.z)};
        jobs.push_back(
            {key, e.generation,
             pool.submit_task(
                 [inputs = std::move(inputs)] { return buildTile(inputs); },
                 // Short, and every sweep of the column waits for it.
                 BS::pr::high)});
    }
}

void SkyHeightMap::collect() {
    ANYM_PROFILE_ZONE_NAMED("Sky/Collect height map jobs");
    using namespace std::chrono_literals;
    for (size_t i = 0; i < jobs.size();) {
        if (jobs[i].future.wait_for(0s) != std::future_status::ready) {
            ++i;
            continue;
        }
        auto job = std::move(jobs[i]);
        jobs.erase(jobs.begin() + ptrdiff_t(i));
        sky::Tile tile;
        try {
            tile = job.future.get();
        } catch (const std::exception& error) {
            std::cerr << "Sky heightmap build failed: " << error.what() << '\n';
            const auto entry = entries.find(job.key);
            if (entry != entries.end() &&
                entry->second.generation == job.generation)
                invalidate(job.key);
            continue;
        }
        const auto entry = entries.find(job.key);
        if (entry == entries.end() ||
            entry->second.generation != job.generation)
            continue;
        entry->second.derived =
            std::make_shared<const sky::Tile>(std::move(tile));
        // Overrides the sources now agree with are dropped.
        if (const auto it = overridden.find(job.key); it != overridden.end()) {
            for (auto o = it->second.begin(); o != it->second.end();)
                if (entry->second.derived->column(o->first) == o->second) {
                    o = it->second.erase(o);
                    dirty = true;
                } else {
                    ++o;
                }
            if (it->second.empty()) overridden.erase(it);
        }
        refreshEffective(job.key, entry->second);
    }
}

void SkyHeightMap::refreshEffective(uint64_t key, Entry& entry) {
    if (!entry.derived) return;
    const auto it = overridden.find(key);
    auto effective = entry.derived;
    if (it != overridden.end()) {
        auto tile = std::make_shared<sky::Tile>(*entry.derived);
        for (const auto& [index, column] : it->second) tile->set(index, column);
        effective = std::move(tile);
    }
    if (entry.effective && *entry.effective == *effective) return;
    entry.effective = std::move(effective);
    applySnow(key, entry);
    ++revision;
    changed.emit(key);
}

sky::Column SkyHeightMap::scanLoaded(unsigned cx, unsigned cz, int lx, int lz,
                                     const sky::Column& known) {
    const auto fullCells = chunks.fullCells();
    const int64_t wx = int64_t(cx) * Chunk::SIZE_X + lx;
    const int64_t wz = int64_t(cz) * Chunk::SIZE_Z + lz;
    int from = std::min(WORLD_HEIGHT_Y - 1,
                        std::max(known.top(), chunks.getColumnTopY(cx, cz)));
    if (fullCells)
        if (const auto top = fullCells->columnTop(wx, wz))
            from = std::max(from,
                            int(std::min<int64_t>(*top, WORLD_HEIGHT_Y - 1)));
    // Opacity of the loaded slab being scanned, top-down; unloaded slabs
    // keep what the map knew there.
    int cachedSlab = -1;
    bool loaded = false;
    std::array<voxel_light::Cell, Chunk::SIZE_Y> slab{};
    return sky::scanColumn(from, 0, [&](int y) {
        if (fullCells && fullCells->contains(wx, y, wz))
            return voxel_light::Cell(sky::Opaque);
        const int s = y / Chunk::SIZE_Y;
        if (s != cachedSlab) {
            cachedSlab = s;
            loaded = chunks.withChunkLocked(
                {cx, unsigned(s), cz}, [&](const Chunk& chunk) {
                    for (int ly = 0; ly < Chunk::SIZE_Y; ++ly) {
                        const auto cell = Chunk::cell(lx, ly, lz);
                        if (chunk.hasCompoundAt(cell)) {
                            slab[size_t(ly)] =
                                voxel_light::Cell(voxel_light::coverPieces(
                                    chunk.solidCellAt(cell), *opacity));
                            continue;
                        }
                        slab[size_t(ly)] = {
                            tileOpacity(chunk.tiles[lz][ly][lx], blocks),
                            chunk.shapeAt(cell)};
                    }
                });
        }
        return loaded ? slab[size_t(y % Chunk::SIZE_Y)] : known.cellAt(y);
    });
}

void SkyHeightMap::observe() {
    for (auto it = observations.begin(); it != observations.end();) {
        const auto key = it->first;
        const auto entry = entries.find(key);
        // Not built yet: observed once it is (the column may also be
        // outside the requested area; then only loaded overrides change).
        if (entry == entries.end() || !entry->second.derived) {
            if (entry == entries.end() &&
                !chunks.isRegistered({unsigned(key >> 32), 0, unsigned(key)}))
                it = observations.erase(it);
            else
                ++it;
            continue;
        }
        const auto cx = unsigned(key >> 32), cz = unsigned(key);
        if (queue.contains({cx, 0, cz}) ||
            std::any_of(jobs.begin(), jobs.end(), [&](const Job& job) {
                return job.key == key &&
                       job.generation == entry->second.generation;
            })) {
            ++it;
            continue;
        }
        bool any = false;
        for (const int index : it->second) {
            const auto& derived = *entry->second.derived;
            const auto before = entry->second.effective->column(index);
            const auto now = scanLoaded(cx, cz, index % Chunk::SIZE_X,
                                        index / Chunk::SIZE_X, before);
            if (now == before) continue;
            auto& columns = overridden[key];
            if (now == derived.column(index))
                columns.erase(index);
            else
                columns[index] = now;
            if (columns.empty()) overridden.erase(key);
            dirty = true;
            any = true;
        }
        if (any) refreshEffective(key, entry->second);
        it = observations.erase(it);
    }
}

void SkyHeightMap::applySnow(uint64_t key, Entry& entry) {
    entry.withSnow.reset();
    const auto found = snowTops.find(key);
    if (!entry.effective || found == snowTops.end()) return;
    auto combined = std::make_shared<sky::Tile>(*entry.effective);
    for (int i = 0; i < sky::Tile::Size; ++i) {
        const int snow = found->second[i];
        if (snow <= combined->opaqueTop(i)) continue;
        const auto substrate = combined->column(i);
        combined->set(i, sky::scanColumn(
                             std::max(snow, substrate.top()), snow, [&](int y) {
                                 return y == snow
                                            ? voxel_light::Cell(sky::Opaque)
                                            : substrate.cellAt(y);
                             }));
    }
    entry.withSnow = std::move(combined);
}

void SkyHeightMap::setSnowEnvironment(const EnvironmentMap& environment,
                                      const snow::ChunkColumns& columns,
                                      uint8_t block) {
    std::unordered_map<const tile_geometry::CellGeometry*, bool> opaque;
    for (const auto& [cx, cz] : columns) {
        SnowTops tops;
        tops.fill(sky::None);
        for (int cy = Y_CHUNKS - 1; cy >= 0; --cy) {
            const auto slab = environment.find({cx, unsigned(cy), cz});
            if (slab == environment.end()) continue;
            for (const auto& [cell, geometry] : *slab->second) {
                const int x = cell % Chunk::SIZE_X;
                const int y =
                    cy * Chunk::SIZE_Y + cell / Chunk::SIZE_X % Chunk::SIZE_Y;
                const int z = cell / (Chunk::SIZE_X * Chunk::SIZE_Y);
                auto& top = tops[sky::Tile::index(x, z)];
                if (top >= y) continue;
                auto [it, inserted] = opaque.try_emplace(geometry.get());
                if (inserted)
                    it->second =
                        voxel_light::overheadLoss(
                            *geometry, (*opacity)[block]) == sky::Opaque;
                if (it->second) top = int16_t(y);
            }
        }
        const auto key = columnKey(cx, cz);
        const auto prior = snowTops.find(key);
        if (prior != snowTops.end() && prior->second == tops) continue;
        if (std::ranges::all_of(tops, [](int y) { return y == sky::None; })) {
            if (snowTops.erase(key) == 0) continue;
        } else {
            snowTops.insert_or_assign(key, tops);
        }
        if (const auto entry = entries.find(key); entry != entries.end())
            applySnow(key, entry->second);
        ++revision;
        changed.emit(key);
    }
}

void SkyHeightMap::setSnowSurface(
    std::shared_ptr<const snow::polar::SurfaceSnapshot> value,
    const snow::ChunkColumns& columns) {
    const bool newBaseline = !snowSurface ||
                             snowSurface->initialPacks != value->initialPacks ||
                             snowSurface->fixture != value->fixture;
    const auto heightTile = [](int32_t height) {
        return (height + snow::UnitsPerCubicMetre - 1) /
               snow::UnitsPerCubicMetre;
    };
    const auto differs = [&](const auto& nextMap, const auto& priorMap) {
        return std::ranges::any_of(columns, [&](const auto& key) {
            const auto next = nextMap.find(key);
            const auto prior = priorMap.find(key);
            if (next == nextMap.end()) return prior != priorMap.end();
            if (prior == priorMap.end()) return true;
            return !std::ranges::equal(*next->second, *prior->second,
                                       [&](const auto& a, const auto& b) {
                                           return a.first == b.first &&
                                                  heightTile(a.second) ==
                                                      heightTile(b.second);
                                       });
        });
    };
    const bool editsChanged =
        snowSurface && differs(value->edits, snowSurface->edits);
    const bool looseChanged =
        snowSurface && differs(value->loose, snowSurface->loose);
    if (newBaseline || looseChanged) occlusionTerrain.reset();
    snowSurface = std::move(value);
    if (newBaseline || editsChanged || looseChanged) ++revision;
}

std::optional<int> SkyHeightMap::rawTop(int x, int z) const {
    const TileImage image = chunks.topology().canonicalTile(x, z);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || z < 0) return std::nullopt;
    const auto entry =
        entries.find(columnKey(x / Chunk::SIZE_X, z / Chunk::SIZE_Z));
    if (entry == entries.end() || !entry->second.effective) return std::nullopt;
    return entry->second.effective->top(
        sky::Tile::index(x % Chunk::SIZE_X, z % Chunk::SIZE_Z));
}

int SkyHeightMap::snowOpaqueTop(int x, int z) const {
    const TileImage image = chunks.topology().canonicalTile(x, z);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || z < 0) return sky::None;
    const auto found =
        snowTops.find(columnKey(x / Chunk::SIZE_X, z / Chunk::SIZE_Z));
    if (found == snowTops.end()) return sky::None;
    return found
        ->second[sky::Tile::index(x % Chunk::SIZE_X, z % Chunk::SIZE_Z)];
}

sky::TilePtr SkyHeightMap::tile(unsigned chunkX, unsigned chunkZ) const {
    const auto it = entries.find(columnKey(chunkX, chunkZ));
    if (it == entries.end()) return nullptr;
    return it->second.withSnow ? it->second.withSnow : it->second.effective;
}

std::optional<sky::Column> SkyHeightMap::column(int64_t x, int64_t z) const {
    const TileImage image = chunks.topology().canonicalTile(x, z);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || z < 0) return std::nullopt;
    const auto t =
        tile(unsigned(x / Chunk::SIZE_X), unsigned(z / Chunk::SIZE_Z));
    if (!t) return std::nullopt;
    return t->column(
        sky::Tile::index(int(x % Chunk::SIZE_X), int(z % Chunk::SIZE_Z)));
}

std::optional<int> SkyHeightMap::top(int64_t x, int64_t z) const {
    const TileImage image = chunks.topology().canonicalTile(x, z);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || z < 0) return std::nullopt;
    const auto t =
        tile(unsigned(x / Chunk::SIZE_X), unsigned(z / Chunk::SIZE_Z));
    if (!t) return std::nullopt;
    return t->top(
        sky::Tile::index(int(x % Chunk::SIZE_X), int(z % Chunk::SIZE_Z)));
}

std::optional<uint8_t> SkyHeightMap::directSky(int64_t x, int y,
                                               int64_t z) const {
    const TileImage image = chunks.topology().canonicalTile(x, z);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || z < 0) return std::nullopt;
    const auto t =
        tile(unsigned(x / Chunk::SIZE_X), unsigned(z / Chunk::SIZE_Z));
    if (!t) return std::nullopt;
    return t->direct(
        sky::Tile::index(int(x % Chunk::SIZE_X), int(z % Chunk::SIZE_Z)), y);
}

void SkyHeightMap::requestExposure(TilePos p) {
    constexpr int radius = sky::DiffuseSkylight::Reach + 4;
    constexpr int side = Chunk::SIZE_X;
    // At most 8 x 8 columns, fitting the unloaded query cache.
    for (int z = p.z - radius; z <= p.z + radius + side - 1; z += side)
        for (int x = p.x - radius; x <= p.x + radius + side - 1; x += side)
            requestUnloaded(std::min(x, p.x + radius),
                            std::min(z, p.z + radius));
}

std::optional<SkyHeightMap::Exposure> SkyHeightMap::exposureAt(
    TilePos p) const {
    const auto direct = directSky(p.x, p.y, p.z);
    if (!direct) return std::nullopt;
    constexpr int side = Chunk::SIZE_X;
    bool pending = false;
    std::unordered_map<TilePos, sky::Column> cache;
    const auto lookup = [&](int x, int z) -> const sky::Column* {
        if (x < 0 || z < 0 ||
            (!chunks.topology().wrapsZ() &&
             z >= chunks.worldHeightRegions() * TerrainTuning::RegionZ))
            return nullptr;
        const TilePos key{x, 0, z};
        if (auto it = cache.find(key); it != cache.end()) return &it->second;
        const auto cx = unsigned(x / side), cz = unsigned(z / side);
        const auto column = columnKey(cx, cz);
        const auto t = tile(cx, cz);
        // Rendering may keep the previous revision while it is rebuilt.
        // A gameplay query must wait for the new geometry.
        if (!t || observations.contains(column) ||
            queue.contains({cx, 0, cz}) ||
            std::any_of(jobs.begin(), jobs.end(),
                        [&](const Job& job) { return job.key == column; })) {
            pending = true;
            return nullptr;
        }
        return &cache
                    .emplace(key,
                             t->column(sky::Tile::index(x % side, z % side)))
                    .first->second;
    };
    const auto geometry = [&](TilePos q) -> std::optional<voxel_light::Cell> {
        if (q.x < 0 || q.z < 0 || q.y < 0) return std::nullopt;
        const ChunkCoord c{unsigned(q.x / side), unsigned(q.y / side),
                           unsigned(q.z / side)};
        if (voxelLight) {
            const auto it = voxelLight->states.find(c);
            if (it != voxelLight->states.end()) {
                const auto& state = it->second;
                if (state.opacityStale || !state.opacity)
                    pending = true;
                else
                    return state.opacity->at(
                        Chunk::cell(q.x % side, q.y % side, q.z % side));
            }
        }
        const auto t = tile(c.x, c.z);
        if (t && t->clearAir(sky::Tile::index(q.x % side, q.z % side), q.y))
            return voxel_light::Cell{};
        return std::nullopt;
    };
    sky::DiffuseSkylight field({chunks.topology(), lookup, geometry});
    const auto sample = field.sample(p);
    if (pending) return std::nullopt;
    return Exposure{*direct, sample.exposure()};
}

std::optional<uint8_t> SkyHeightMap::skyAt(int64_t x, int y, int64_t z) const {
    const TileImage image = chunks.topology().canonicalTile(x, z);
    x = image.canonical.x;
    z = image.canonical.z;
    if (x < 0 || z < 0 || x > INT_MAX || z > INT_MAX) return std::nullopt;
    if (y < 0) return 0;
    if (y >= WORLD_HEIGHT_Y) return sky::Opaque;
    const ChunkCoord coord{unsigned(x / Chunk::SIZE_X),
                           unsigned(y / Chunk::SIZE_Y),
                           unsigned(z / Chunk::SIZE_Z)};
    if (voxelLight && !voxelLight->isEstimated(coord))
        if (const auto* voxel = chunks.tileAt(int(x), y, int(z)))
            return voxel->lightLevel.sun_exposure;

    const auto direct = directSky(x, y, z);
    if (!direct || *direct == sky::Opaque) return direct;
    // Find nearby direct sources at this height, tracing the same face
    // losses as a voxel spread in reverse. Below the recorded opaque top
    // the heightmap has no cavity geometry, so assume space for this estimate.
    constexpr int Range = sky::Opaque - 1;
    constexpr int Side = 2 * Range + 1;
    struct Sample {
        voxel_light::Cell cell;
        uint8_t direct = voxel_light::Unknown;
        uint8_t cost = sky::Opaque;
    };
    std::array<Sample, Side * Side> samples;
    const auto index = [](int dx, int dz) {
        return (dz + Range) * Side + dx + Range;
    };
    const auto sample = [&](int dx, int dz) -> Sample& {
        auto& out = samples[index(dx, dz)];
        if (out.direct == voxel_light::Unknown) {
            const auto col = column(x + dx, z + dz);
            out.direct = col ? col->direct(y) : 0;
            if (col && y >= col->opaque) out.cell = col->cellAt(y);
        }
        return out;
    };
    std::array<std::vector<int>, sky::Opaque> queue;
    queue[0].push_back(index(0, 0));
    sample(0, 0).cost = 0;
    int best = *direct;
    for (int cost = 0; cost + best < sky::Opaque; ++cost) {
        for (const int at : queue[cost]) {
            const auto& target = samples[at];
            if (target.cost != cost) continue;
            best = std::max(best, int(target.direct) - cost);
            if (cost + 1 + best >= sky::Opaque) continue;
            const int dx = at % Side - Range, dz = at / Side - Range;
            for (const int face : {0, 1, 4, 5}) {
                const auto& step = voxel_light::Steps[face];
                auto& source = sample(dx + step[0], dz + step[2]);
                if (source.cost <= cost + 1) continue;
                const int next =
                    cost +
                    std::max(1, int(voxel_light::spreadLoss(
                                    source.cell, target.cell, Face(face ^ 1))));
                if (next + best >= sky::Opaque || source.cost <= next) continue;
                source.cost = uint8_t(next);
                queue[next].push_back(index(dx + step[0], dz + step[2]));
            }
        }
    }
    return uint8_t(best);
}

std::shared_ptr<const SkyHeightMap::TerrainRaster> SkyHeightMap::sampleTerrain(
    int x0, int z0, const World& world, const IAssets& assets, WorldWrap wrap,
    std::shared_ptr<const TerrainRaster> terrain,
    const snow::polar::SurfaceSnapshot* snow) {
    constexpr int Size = SkyOcclusionMap::Size;
    constexpr int Extent = SkyOcclusionMap::Extent;
    constexpr int Cell = SkyOcclusionMap::TilesPerTexel;
    if (terrain && (terrain->initialPacks != bool(snow && snow->initialPacks) ||
                    terrain->fixture != (snow ? snow->fixture : std::nullopt)))
        terrain.reset();
    if (terrain && terrain->x0 == x0 && terrain->z0 == z0) return terrain;
    auto raster = std::make_shared<TerrainRaster>(TerrainRaster{
        x0,
        z0,
        bool(snow && snow->initialPacks),
        snow ? snow->fixture : std::nullopt,
        std::vector<float>(size_t(Size) * Size, SkyOcclusionMap::Open),
        std::vector<float>(size_t(Size) * Size, SkyOcclusionMap::Open),
        {}});
    // Sample generated terrain at texel centres. Reuse
    // the overlap when the camera moves to the next snap.
    std::optional<SurfaceSampler> sampler;
    if (!world.regions.empty()) {
        sampler.emplace(world, assets);
        if (snow) {
            auto baseline = std::make_shared<snow::polar::SurfaceSnapshot>();
            baseline->block = snow->block;
            baseline->initialPacks = snow->initialPacks;
            baseline->fixture = snow->fixture;
            baseline->day = snow::polar::PermanentOnly;
            sampler->setSnow(std::move(baseline));
        }
    }
    if (!world.regions.empty())
        for (int tz = 0; tz < Size; ++tz) {
            const int z = z0 + tz * Cell + Cell / 2;
            if (!wrap.wrapsZ() &&
                (z < 0 || z >= world.height * TerrainTuning::RegionZ))
                continue;
            // A sphere closes both axes with one joint-parity image rule, not
            // independent X/Z modulo: at the South Pole the independent wrap
            // would sample the opposite atlas corner and can invent a huge
            // false occluder. SurfaceSampler canonicalizes the signed pair.
            const bool sphere = world.isSphere();
            const int wz = sphere ? z : int(wrap.wrapTileZ(z));
            for (int tx = 0; tx < Size; ++tx) {
                const int x = x0 + tx * Cell + Cell / 2;
                const int wx = sphere ? x : int(wrap.wrapTile(x));
                int oldX = -1, oldZ = -1;
                if (terrain) {
                    const int64_t dx = int64_t(x) - terrain->x0;
                    const int64_t dz = int64_t(z) - terrain->z0;
                    if (sphere) {
                        // The previous raster stored this same signed column;
                        // a whole-period offset would flip the image parity.
                        if (dx >= 0 && dx < Extent && dz >= 0 && dz < Extent) {
                            oldX = int(dx);
                            oldZ = int(dz);
                        }
                    } else {
                        oldX = int(WorldWrap::mod(dx, wrap.tiles));
                        oldZ = int(WorldWrap::mod(dz, wrap.depth));
                    }
                }
                const auto i = size_t(tz) * Size + tx;
                if (oldX >= 0 && oldX < Extent && oldZ >= 0 && oldZ < Extent) {
                    const auto prior = size_t(oldZ / Cell) * Size + oldX / Cell;
                    raster->heights[i] = terrain->heights[prior];
                    raster->raw[i] = terrain->raw[prior];
                    if (auto it = terrain->roofs.find(prior);
                        it != terrain->roofs.end())
                        raster->roofs.emplace(i, it->second);
                } else {
                    raster->raw[i] = float(sampler->height(wx, wz) + 1);
                    if (sampler->hasCliffRoof(wx, wz)) {
                        const auto column = sampler->column(wx, wz);
                        raster->roofs[i] = {int16_t(column.floorY + 1),
                                            int16_t(column.roofUnderY)};
                    }
                    raster->heights[i] =
                        std::ceil(sampler->exteriorHeight(wx, wz));
                }
            }
        }
    return raster;
}

void SkyHeightMap::updateOcclusion(
    Vec3d eye, std::vector<structure_voxels::SourcePtr> structures,
    const World& world, const IAssets& assets) {
    using namespace std::chrono_literals;
    if (occlusionJob) {
        if (occlusionJob->wait_for(0s) != std::future_status::ready) return;
        try {
            auto result = occlusionJob->get();
            occlusion = std::move(result.map);
            diffuse = std::move(result.diffuse);
            projections = std::move(result.projections);
            occlusionTerrain = std::move(result.terrain);
            diffuseMs += result.traceMs;
            ++occlusionVersionValue;
        } catch (const std::exception& error) {
            std::cerr << "Sky occlusion failed: " << error.what() << '\n';
            occlusionSources.clear();
            occlusionRevision = 0;
        }
        occlusionJob.reset();
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < nextOcclusionBuild) return;
    std::sort(structures.begin(), structures.end(),
              [](const auto& a, const auto& b) { return a->key < b->key; });
    const bool sameSources = std::equal(
        structures.begin(), structures.end(), occlusionSources.begin(),
        occlusionSources.end(), [](const auto& a, const auto& b) {
            return a->key == b->key && a->revision == b->revision;
        });
    if (occlusion && !occlusion->recentres(eye.x, eye.z) && sameSources &&
        occlusionRevision == revision &&
        occlusionEditRevision == edits.revision())
        return;

    std::unordered_map<uint64_t, sky::TilePtr> tiles;
    for (const auto& [key, entry] : entries)
        if (auto effective = tile(unsigned(key >> 32), unsigned(key)))
            tiles.emplace(key, std::move(effective));
    occlusionSources = structures;
    occlusionRevision = revision;
    occlusionEditRevision = edits.revision();
    nextOcclusionBuild = now + 250ms;
    OcclusionInputs inputs{eye,
                           std::move(structures),
                           projections,
                           std::move(tiles),
                           edits.snapshot(),
                           overridden,
                           opacity,
                           chunks.wrap(),
                           occlusionTerrain,
                           snowSurface};
    occlusionJob = pool.submit_task(
        [inputs = std::move(inputs), &world, &assets]() mutable {
            return buildOcclusion(std::move(inputs), world, assets);
        },
        BS::pr::low);
}

SkyHeightMap::OcclusionResult SkyHeightMap::buildOcclusion(
    OcclusionInputs inputs, const World& world, const IAssets& assets) {
    auto& [eye, structures, previous, tiles, edits, overrides, opacity, wrap,
           terrain, snow] = inputs;
    Projections next;
    for (const auto& source : structures) {
        const auto same = std::find_if(
            previous.begin(), previous.end(), [&](const auto& cached) {
                return cached->source->key == source->key &&
                       cached->source->revision == source->revision;
            });
        if (same != previous.end()) {
            next.push_back(*same);
            continue;
        }
        auto projection = std::make_shared<Projection>();
        projection->source = source;
        projection->box = source->bounds;
        projection->box.y0 = std::max(0, projection->box.y0);
        projection->box.y1 = std::min(WORLD_HEIGHT_Y, projection->box.y1);
        if (projection->box.empty()) continue;
        source->skyTops(projection->box, projection->tops);
        keepOpaqueStructureTops(*source, projection->box, *opacity,
                                projection->tops);
        next.push_back(std::move(projection));
    }
    constexpr int FineSize = SkyDiffuseMap::FineSize;
    constexpr int FineWords = SkyDiffuseMap::FineWords;
    constexpr int FineCell = SkyDiffuseMap::FineTilesPerTexel;
    const double centreX =
        std::floor(eye.x / SkyOcclusionMap::Snap) * SkyOcclusionMap::Snap +
        SkyOcclusionMap::Snap / 2.0;
    const double centreZ =
        std::floor(eye.z / SkyOcclusionMap::Snap) * SkyOcclusionMap::Snap +
        SkyOcclusionMap::Snap / 2.0;
    const int diffuseX0 =
        int(centreX - SkyOcclusionMap::Extent / 2.0) / FineCell;
    const int diffuseZ0 =
        int(centreZ - SkyOcclusionMap::Extent / 2.0) / FineCell;
    std::vector<uint64_t> diffuseSolid(size_t(FineSize) * FineSize * FineWords,
                                       0);
    const TileBox diffuseRegion{
        diffuseX0 * FineCell, 0,
        diffuseZ0 * FineCell, (diffuseX0 + FineSize) * FineCell,
        WORLD_HEIGHT_Y,       (diffuseZ0 + FineSize) * FineCell};
    for (const auto& source : structures) {
        if (!source) continue;
        source->coarseSkyCells(diffuseRegion, [&](int cx, int cy, int cz) {
            const int fx = cx - diffuseX0;
            const int fz = cz - diffuseZ0;
            if (fx < 0 || fz < 0 || fx >= FineSize || fz >= FineSize ||
                cy < 0 || cy >= SkyDiffuseMap::FineCellsY)
                return;
            const size_t i =
                (size_t(fz) * FineSize + fx) * FineWords + size_t(cy >> 6);
            diffuseSolid[i] |= uint64_t{1} << (cy & 63);
        });
    }
    std::vector<float> diffuseGround, diffuseTop;
    auto map = std::make_shared<SkyOcclusionMap>();
    map->build(eye.x, eye.z, [&](int x0, int z0, std::vector<float>& heights) {
        constexpr int Size = SkyOcclusionMap::Size;
        constexpr int Extent = SkyOcclusionMap::Extent;
        constexpr int Cell = SkyOcclusionMap::TilesPerTexel;
        terrain = sampleTerrain(x0, z0, world, assets, wrap, std::move(terrain),
                                snow.get());
        heights = terrain->heights;
        diffuseGround = heights;
        // Rasterize every image that falls in this window, including
        // repeats when the world is smaller than the texture.
        const auto eachImage = [&](int x, int z, auto&& write) {
            const int dx = int(WorldWrap::mod(int64_t(x) - x0, wrap.tiles));
            const int dz = int(WorldWrap::mod(int64_t(z) - z0, wrap.depth));
            if (dx < 0 || dz < 0) return;
            for (int lz = dz; lz < Extent;
                 lz += wrap.wrapsZ() ? wrap.depth : Extent)
                for (int lx = dx; lx < Extent;
                     lx += wrap.enabled() ? wrap.tiles : Extent)
                    write(lx, lz);
        };
        const auto index = [](int x, int z) {
            return size_t(z / Cell) * Size + x / Cell;
        };
        for (const auto& [key, edit] : *edits) {
            const int cx = int(key >> 32) * Chunk::SIZE_X;
            const int cz = int(uint32_t(key)) * Chunk::SIZE_Z;
            for (int i = 0; i < ColumnEdit::Tiles; ++i) {
                if (edit->groundY[i] < 0) continue;
                eachImage(cx + i % Chunk::SIZE_X, cz + i / Chunk::SIZE_X,
                          [&](int lx, int lz) {
                              if (lx % FineCell != FineCell / 2 ||
                                  lz % FineCell != FineCell / 2)
                                  return;
                              const auto j = size_t(lz / FineCell) * FineSize +
                                             size_t(lx / FineCell);
                              diffuseGround[j] = float(edit->groundY[i] + 1);
                          });
            }
        }
        if (snow)
            for (const auto& [key, tops] : snow->edits)
                for (const auto& [point, top] : *tops)
                    eachImage(point.first, point.second, [&](int x, int z) {
                        if (x % Cell != Cell / 2 || z % Cell != Cell / 2)
                            return;
                        const auto i = index(x, z);
                        heights[i] = std::max(
                            terrain->raw[i],
                            std::ceil(
                                float(double(top) / snow::UnitsPerCubicMetre)));
                    });

        const auto add = [&](int x, int z, int top) {
            if (top < 0) return;
            eachImage(x, z, [&](int lx, int lz) {
                auto& height = heights[index(lx, lz)];
                height = std::max(height, float(top + 1));
            });
        };
        const auto inView = [&](uint64_t key) {
            const int x = int(unsigned(key >> 32)) * Chunk::SIZE_X;
            const int z = int(unsigned(key)) * Chunk::SIZE_Z;
            const auto dx = WorldWrap::mod(int64_t(x) - x0, wrap.tiles);
            const auto dz = WorldWrap::mod(int64_t(z) - z0, wrap.depth);
            return dx >= 0 && dx < Extent && dz >= 0 && dz < Extent;
        };
        const auto addTile = [&](uint64_t key, const sky::Tile& tile) {
            const int x = int(unsigned(key >> 32)) * Chunk::SIZE_X;
            const int z = int(unsigned(key)) * Chunk::SIZE_Z;
            // Windows and chunks are aligned, so each qualifying image
            // contains the entire tile.
            eachImage(x, z, [&](int lx, int lz) {
                for (int dz = 0; dz < Chunk::SIZE_Z; dz += Cell)
                    for (int dx = 0; dx < Chunk::SIZE_X; dx += Cell)
                        heights[index(lx + dx, lz + dz)] =
                            SkyOcclusionMap::Open;
            });
            for (int i = 0; i < sky::Tile::Size; ++i)
                add(x + i % Chunk::SIZE_X, z + i / Chunk::SIZE_X,
                    tile.opaqueTop(i));
        };
        for (const auto& [key, tile] : tiles)
            if (inView(key)) addTile(key, *tile);
        for (const auto& [key, edit] : *edits) {
            if (tiles.contains(key) || !inView(key)) continue;
            sky::TileInputs inputs;
            inputs.edit = edit;
            inputs.opacity = opacity.get();
            inputs.structureTop.fill(INT_MIN);
            auto tile = sky::build(inputs);
            if (const auto it = overrides.find(key); it != overrides.end())
                for (const auto& [i, column] : it->second) tile.set(i, column);
            addTile(key, tile);
            if (snow) {
                const int x = int(unsigned(key >> 32)) * Chunk::SIZE_X;
                const int z = int(unsigned(key)) * Chunk::SIZE_Z;
                for (int dz = Cell / 2; dz < Chunk::SIZE_Z; dz += Cell)
                    for (int dx = Cell / 2; dx < Chunk::SIZE_X; dx += Cell) {
                        eachImage(x + dx, z + dz, [&](int lx, int lz) {
                            const auto i = index(lx, lz);
                            const auto edited = snow->editedTop(x + dx, z + dz);
                            const float top =
                                edited ? float(double(*edited) /
                                               snow::UnitsPerCubicMetre)
                                : terrain->heights[i] > terrain->raw[i]
                                    ? terrain->heights[i]
                                    : 0.f;
                            if (top > 0) {
                                heights[i] =
                                    std::max(heights[i], std::ceil(top));
                                diffuseGround[i] =
                                    std::max(diffuseGround[i], std::ceil(top));
                            }
                        });
                    }
            }
        }
        for (const auto& [key, columns] : overrides) {
            if (tiles.contains(key) || edits->contains(key) || !inView(key))
                continue;
            for (const auto& [i, column] : columns)
                add(int(unsigned(key >> 32)) * Chunk::SIZE_X +
                        i % Chunk::SIZE_X,
                    int(unsigned(key)) * Chunk::SIZE_Z + i / Chunk::SIZE_X,
                    column.opaque);
        }
        for (const auto& projection : next) {
            const auto& box = projection->box;
            const int width = box.x1 - box.x0;
            // Select the source rows that overlap a wrapped image of the
            // raster window. No need to scan an entire landmark projection.
            const bool repeats = wrap.wrapsZ() && wrap.depth > Extent;
            const bool allRows = wrap.wrapsZ() && !repeats;
            const int firstZ =
                repeats   ? box.z0 - Extent + 1 +
                                int(WorldWrap::mod(
                                    int64_t(z0) - (int64_t(box.z0) - Extent + 1),
                                    wrap.depth))
                : allRows ? box.z0
                          : z0;
            for (int windowZ = firstZ; windowZ < box.z1;
                 windowZ += repeats ? wrap.depth : box.z1 - windowZ) {
                const int endZ =
                    allRows ? box.z1 : std::min(box.z1, windowZ + Extent);
                for (int z = std::max(box.z0, windowZ); z < endZ; ++z) {
                    const int wz = int(wrap.wrapTileZ(z));
                    for (int x = box.x0; x < box.x1; ++x) {
                        const int top =
                            projection->tops[size_t(z - box.z0) * width +
                                             (x - box.x0)];
                        const auto wx = wrap.wrapTile(x);
                        if (top < 0 || wx < 0 || wz < 0) continue;
                        const auto key =
                            columnKey(unsigned(wx / Chunk::SIZE_X),
                                      unsigned(wz / Chunk::SIZE_Z));
                        if (tiles.contains(key)) continue;
                        const auto it = overrides.find(key);
                        if (it != overrides.end() &&
                            it->second.contains(sky::Tile::index(
                                int(wx % Chunk::SIZE_X), wz % Chunk::SIZE_Z)))
                            continue;
                        add(x, wz, top);
                    }
                }
            }
        }
        diffuseTop = heights;
    });
    // Preserve the walkable recess. Direct occlusion still uses the
    // highest roof. An edit that replaced the roof wins over generation.
    for (const auto& [i, roof] : terrain->roofs) {
        if (diffuseGround[i] != terrain->heights[i] ||
            diffuseTop[i] < terrain->raw[i])
            continue;
        diffuseGround[i] = float(roof.floor);
        for (int y = roof.under / FineCell;
             y * FineCell < terrain->heights[i] &&
             y < SkyDiffuseMap::FineCellsY;
             ++y)
            diffuseSolid[i * FineWords + y / 64] |= uint64_t{1} << (y % 64);
    }
    // Unknown structures (edits or loaded tiles without a coarse source)
    // stay conservative: a solid column up to the recorded top.
    for (size_t i = 0; i < diffuseGround.size(); ++i) {
        const float ground = diffuseGround[i], top = diffuseTop[i];
        if (ground <= SkyOcclusionMap::Open + 1 || top <= ground + 0.5f)
            continue;
        uint64_t* words = &diffuseSolid[i * FineWords];
        bool any = false;
        for (int w = 0; w < FineWords; ++w) any |= words[w] != 0;
        if (any) continue;
        const int y0 = std::max(0, int(std::floor(ground / float(FineCell))));
        const int y1 = std::min(SkyDiffuseMap::FineCellsY - 1,
                                int(std::ceil(top / float(FineCell))) - 1);
        for (int cy = y0; cy <= y1; ++cy)
            words[cy >> 6] |= uint64_t{1} << (cy & 63);
    }
    auto diffuse = std::make_shared<SkyDiffuseMap>();
    const auto start = std::chrono::steady_clock::now();
    diffuse->build(eye.x, eye.z, diffuseGround, diffuseTop, diffuseSolid);
    return OcclusionResult{std::move(map), std::move(next), std::move(terrain),
                           std::move(diffuse),
                           std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - start)
                               .count()};
}

bool SkyHeightMap::isIdle() const {
    return queue.empty() && jobs.empty() && observations.empty();
}
