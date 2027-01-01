#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/signal.hpp"
#include "world/chunk/chunk.hpp"
#include "world/hydrology/water_surface.hpp"
#include "world/save/region_file.hpp"
#include "world/structures/structure_voxels.hpp"
#include "world/tile_pos.hpp"

// Differences of one chunk column (16x16 tiles) from generated terrain and
// structure sources.
//
// Distant terrain samples the ground override. Structure proxies draw
// additions and apply suppression masks above the ground.
struct ColumnEdit {
    static constexpr int16_t GeneratedWater = -2;
    static constexpr int Tiles = Chunk::SIZE_X * Chunk::SIZE_Z;
    static constexpr int index(int localX, int localZ) {
        return localZ * Chunk::SIZE_X + localX;
    }
    // Topmost solid world Y at or below the generated surface; -1 = none.
    std::array<int16_t, Tiles> groundY{};
    // Block id at groundY (0 when groundY is -1).
    std::array<uint8_t, Tiles> groundBlock{};
    std::array<TileShape, Tiles> groundShape{};
    // Fixed water boundary, or GeneratedWater where the column inherits
    // the generated profile. A positive cap can coexist with fixed water.
    std::array<int16_t, Tiles> waterY{};
    std::array<int16_t, Tiles> reservoirCeiling{};
    WaterSurface waterAt(int index, WaterSurface generated) const;
    // Added or replacement solids above the generated surface and sparse
    // piece geometry inside the terrain. Blobs carry complete edited cells
    // for any generated structure cell in the suppression list.
    std::vector<std::pair<uint16_t, ChunkBlob>> structure;
    // Generated structure cells suppressed by an edit. Sorted by slab Y
    // and by structure_voxels::cellIndex within a slab.
    std::vector<std::pair<uint16_t, std::vector<uint16_t>>> removed;

    // Highest structure tile in the column, or -1.
    int structureTopY() const { return structureTop; }
    // Recomputes structureTopY from the blobs; call after filling structure.
    void finish();
    const ChunkBlob* slab(uint16_t slabY) const;
    const std::vector<uint16_t>* removals(uint16_t slabY) const;
    bool suppresses(int x, int y, int z) const;

   private:
    int structureTop = -1;
};

inline uint64_t editKey(unsigned chunkX, unsigned chunkZ) {
    return (uint64_t(chunkX) << 32) | chunkZ;
}

// Keyed by editKey(chunk column). World-wide, independent of regions, so a
// structure crossing region borders stays complete when one region unloads.
namespace grass {
enum class State : uint8_t { Cut, Cleared, Planted, PlantedCut, Regrowing };
struct Event {
    State state;
    // Regrowing natural cover uses species 0 when no dense-grass recipe
    // matches its cover; other events name their species.
    uint8_t species, block, cover, density;
    double day;
    bool operator==(const Event&) const = default;
};
// Local X/Z and world Y, sorted for deterministic serialization.
using Column = std::map<uint32_t, Event>;
inline uint32_t index(TilePos p) {
    return uint32_t(p.y) * 256 + (p.z & 15) * 16 + (p.x & 15);
}
inline uint64_t column(TilePos p) {
    return editKey(unsigned(p.x) / 16, unsigned(p.z) / 16);
}
inline TilePos position(uint64_t key, uint32_t cell) {
    return {int(key >> 32) * 16 + int(cell % 16), int(cell / 256),
            int(uint32_t(key)) * 16 + int(cell / 16 % 16)};
}
}  // namespace grass
// Same canonical chunk-column and full-height cell keys as grass events.
using SoilCells = std::map<uint32_t, uint8_t>;
struct EditMap
    : std::unordered_map<uint64_t, std::shared_ptr<const ColumnEdit>> {
    using unordered_map::unordered_map;
    std::map<uint64_t, std::shared_ptr<const grass::Column>> fields;
    std::map<uint64_t, std::shared_ptr<const SoilCells>> soils;
    std::optional<int> soilAt(TilePos p) const {
        auto col = soils.find(grass::column(p));
        if (col == soils.end()) return {};
        auto it = col->second->find(grass::index(p));
        if (it == col->second->end()) return {};
        return it->second;
    }
    double grassDay = 0;
    const grass::Event* grassAt(TilePos p) const {
        auto col = fields.find(grass::column(p));
        if (col == fields.end()) return nullptr;
        auto it = col->second->find(grass::index(p));
        return it == col->second->end() ? nullptr : &it->second;
    }
};

// Main-thread owner of all edits that distant terrain must show. Readers on
// workers receive immutable copy-on-write snapshots.
class TerrainEdits {
   public:
    TerrainEdits() : map(std::make_shared<const EditMap>()) {}
    explicit TerrainEdits(EditMap initial);

    std::shared_ptr<const EditMap> snapshot() const { return map; }
    // Increases on every change.
    uint64_t revision() const { return rev; }
    std::shared_ptr<const ColumnEdit> find(uint64_t key) const;
    bool contains(uint64_t key) const { return map->contains(key); }
    size_t size() const { return map->size(); }

    void set(uint64_t key, std::shared_ptr<const ColumnEdit> edit);
    void erase(uint64_t key);
    // Coalesce many column updates into one copy-on-write snapshot and one
    // emission per key at endBatch(). Used when a large fall dirties many
    // columns in one update.
    void setSoil(TilePos pos, std::optional<int> quality);
    void setGrass(TilePos pos, std::optional<grass::Event> event);
    void growGrass(double day,
                   const std::function<bool(TilePos, const grass::Event&,
                                            double)>& mature);
    void beginBatch();
    void endBatch();
    // Apply the suppression masks to a generated landmark source. Positive
    // edit voxels continue to come from the edit's own slabs.
    structure_voxels::SourcePtr maskStructure(
        const structure_voxels::SourcePtr& source, const WorldWrap& wrap,
        bool keepWounds = false) const;

    // Column key, emitted after each set/erase.
    Signal<uint64_t> changed;
    // Unsaved changes exist; the owner clears it when it writes them.
    bool dirty = false;

   private:
    std::shared_ptr<const EditMap> map;
    size_t columnsWithRemovals = 0;
    struct Masked {
        std::weak_ptr<const structure_voxels::Source> result;
        uint64_t sourceRevision = 0;
        bool keepWounds = false;
    };
    struct BatchOp {
        uint64_t key = 0;
        std::shared_ptr<const ColumnEdit> edit;
        bool erase = false;
    };
    mutable std::unordered_map<uint64_t, Masked> maskedStructures;
    std::vector<BatchOp> batch;
    bool batching = false;
    uint64_t rev = 0;
};
