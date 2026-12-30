#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include "world/save/actions_codec.hpp"
#include "world/save/items_codec.hpp"
#include "world/save/light_sources_codec.hpp"
#include "world/save/sky_codec.hpp"
#include "world/save/structures_codec.hpp"
#include "world/save/terrain_edits_codec.hpp"
#include "world/save/thermal_sources_codec.hpp"
#include "world/save/world_meta.hpp"
#include "world/world.hpp"

class IAssets;
// One world folder on disk.
struct SaveSlot {
    std::filesystem::path directory;
    WorldMeta meta;
};

namespace snow {
class SnowSettlement;
}

// Discovers, creates, and reads world folders:
//   saves/<seed>_<YYYY-MM-DD_HH-MM-SS>/
//     world.json      WorldMeta
//     world_map.dat   world_map_codec
//     regions/        region_file per region
//     river_profiles.dat   Optional cache derived from the world map.
namespace save_catalog {

inline constexpr double NewWorldStartDay = 8.0 / 24.0;

inline const std::filesystem::path DefaultRoot = "saves";

// Discoverable slots, most recently played first. Unsupported versions
// remain listed so the load screen can report them.
std::vector<SaveSlot> list(const std::filesystem::path& root = DefaultRoot);
// Reject unsupported metadata before opening any gameplay payload.
void requireSupported(const SaveSlot& slot);
// Creates a unique folder for a new world and fills createdAt/lastPlayed.
SaveSlot create(const World& world, Vec2u startRegion,
                const std::filesystem::path& root = DefaultRoot);
// Creates a new world at the exact preview pin. startRegion is derived from
// startTile so the slot and the prepared entry describe the same start.
SaveSlot create(const World& world, Vec2u startRegion,
                std::optional<Vec2u> startTile,
                const std::filesystem::path& root = DefaultRoot);
void writeMeta(const SaveSlot& slot);
void readReservoirs(const SaveSlot& slot, Reservoirs& reservoirs);
void writeReservoirs(const SaveSlot& slot, const Reservoirs& reservoirs);
void readSnow(const SaveSlot& slot, snow::SnowSettlement& snow);
void writeSnow(const SaveSlot& slot, const snow::SnowSettlement& snow);
void writeWorldMap(const SaveSlot& slot, const World& world);
// The map must already be on disk and correspond to this hydrology.
void writeRiverProfiles(const SaveSlot& slot, const GeneratedHydrology& hydro);
// Loads the world map. Throws on missing or corrupt data.
// Pass the loaded ordinary assets for gameplay. Only dependency-free
// headless fixtures can be restored without them.
std::unique_ptr<World> readWorldMap(const SaveSlot& slot,
                                    const IAssets* assets = nullptr);
// terrain_edits.dat: empty when the file does not exist yet. Throws on
// corrupt data.
terrain_edits_codec::File readTerrainEdits(const SaveSlot& slot);
void writeTerrainEdits(const SaveSlot& slot, const EditMap& columns,
                       const SectionContainer& extra = {});
// light_sources.dat: empty when the file does not exist yet. Throws on
// corrupt data.
light_sources_codec::File readLightSources(const SaveSlot& slot);
void writeLightSources(const SaveSlot& slot,
                       std::vector<light_sources_codec::Record> lights,
                       const SectionContainer& extra = {});
// thermal_sources.dat: movable item sources. Block sources are derived from
// tiles. Empty when the file does not exist yet; throws on corrupt data.
thermal_sources_codec::File readThermalSources(const SaveSlot& slot);
void writeThermalSources(const SaveSlot& slot,
                         std::vector<thermal_sources_codec::Record> records,
                         const SectionContainer& extra = {});
// Also writes the significant room heat stores and their timestamps.
void writeThermalSources(const SaveSlot& slot,
                         std::vector<thermal_sources_codec::Record> records,
                         std::vector<thermal_sources_codec::RoomRecord> rooms,
                         const SectionContainer& extra = {});
// sky.dat (sky heightmap overrides): empty when the file does not exist
// yet. Throws on corrupt data.
sky_codec::File readSky(const SaveSlot& slot);
void writeSky(const SaveSlot& slot, const sky::Overrides& overrides,
              const SectionContainer& extra = {});
// items.dat: empty when the file does not exist yet. Throws on corrupt data.
items_codec::File readItems(const SaveSlot& slot);
// Writes ITEM and an empty PLAC. Use the overload below whenever placed
// records exist so the same file keeps both sections.
void writeItems(const SaveSlot& slot,
                const anym::items::ItemStoreSnapshot& snapshot,
                const SectionContainer& extra = {});
// Writes both the item store and placed-object records into one atomic
// items.dat ("ITEM" and "PLAC").
void writeItems(const SaveSlot& slot,
                const anym::items::ItemStoreSnapshot& snapshot,
                const anym::placeables::PlacedItemSnapshot& placed,
                const SectionContainer& extra = {});
// Writes the item store, placed records and loose drops into one atomic
// items.dat ("ITEM", "PLAC" and "DROP").
void writeItems(const SaveSlot& slot,
                const anym::items::ItemStoreSnapshot& snapshot,
                const anym::placeables::PlacedItemSnapshot& placed,
                const anym::placeables::LooseDropSnapshot& drops,
                const SectionContainer& extra = {});
// actions.dat: persistent mine/chop/cook progress, next deadlines and
// claims. Empty when the file does not exist yet; throws on corrupt data.
actions_codec::File readActions(const SaveSlot& slot);
void writeActions(const SaveSlot& slot,
                  const anym::actions::ActionSnapshot& snapshot,
                  const SectionContainer& extra = {});
structures_codec::File readStructures(const SaveSlot& slot);
void writeStructures(const SaveSlot& slot, const TreeOverrideMap& trees,
                     const structure_voxels::Overrides& voxels,
                     const SectionContainer& extra = {});

}  // namespace save_catalog
