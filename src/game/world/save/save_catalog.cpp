#include "world/save/save_catalog.hpp"

#include <algorithm>
#include <iostream>

#include "serialization/file_io.hpp"
#include "world/generation/features/context.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/world_map_codec.hpp"
#include "world/weather/snow_settlement.hpp"

namespace save_catalog {
namespace {

constexpr const char* MetaFile = "world.json";
constexpr const char* MapFile = "world_map.dat";
constexpr const char* RiverProfilesFile = "river_profiles.dat";
constexpr uint16_t RiverProfilesVersion = 2;
constexpr const char* EditsFile = "terrain_edits.dat";
constexpr const char* LightsFile = "light_sources.dat";
constexpr const char* ThermalFile = "thermal_sources.dat";
constexpr const char* StructuresFile = "structures.dat";
constexpr const char* SkyFile = "sky.dat";
constexpr const char* SnowFile = "snow.dat";
constexpr const char* ItemsFile = "items.dat";
constexpr const char* ActionsFile = "actions.dat";

uint64_t mapFingerprint(ByteView bytes) {
    uint64_t hash = 14695981039346656037ull;
    for (const auto byte : bytes)
        hash = (hash ^ std::to_integer<uint8_t>(byte)) * 1099511628211ull;
    return hash;
}

Bytes readRiverProfiles(const SaveSlot& slot, ByteView map) {
    const auto path = slot.directory / RiverProfilesFile;
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return {};
    try {
        auto cached = SectionContainer::decode(FileIO::readBytes(path));
        const auto* fingerprint = cached.find("MAPH");
        if (!fingerprint) return {};
        BinaryReader index(fingerprint->data);
        const auto mapHash = index.read<uint64_t>();
        const auto profilesHash = index.read<uint64_t>();
        if (mapHash != mapFingerprint(map)) return {};
        if (fingerprint->version != 3) return {};
        if (WorldShape(index.read<uint8_t>()) != slot.meta.shape ||
            index.read<int32_t>() != slot.meta.projectionVersion)
            return {};
        if (!index.atEnd()) return {};
        for (auto& section : cached.sections)
            if (section.tag == "RCHS" &&
                section.version == RiverProfilesVersion &&
                mapFingerprint(section.data) == profilesHash)
                return std::move(section.data);
    } catch (const std::exception& e) {
        std::cerr << "River profile cache unreadable: " << e.what() << '\n';
    }
    return {};
}

std::string folderName(uint64_t seed, const std::string& createdAt) {
    std::string stamp = createdAt;  // YYYY-MM-DDTHH:MM:SS
    std::replace(stamp.begin(), stamp.end(), 'T', '_');
    std::replace(stamp.begin(), stamp.end(), ':', '-');
    return std::to_string(seed) + "_" + stamp;
}

}  // namespace

std::vector<SaveSlot> list(const std::filesystem::path& root) {
    std::vector<SaveSlot> slots;
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) return slots;
    for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
        if (!entry.is_directory()) continue;
        const auto metaPath = entry.path() / MetaFile;
        if (!std::filesystem::is_regular_file(metaPath)) continue;
        try {
            SaveSlot slot{entry.path(), {}};
            slot.meta.deserialize(FileIO::readJson(metaPath.string()));
            if (slot.meta.supportsWorldLoad() &&
                !std::filesystem::is_regular_file(entry.path() / MapFile))
                throw std::runtime_error("missing world_map.dat");
            slots.push_back(std::move(slot));
        } catch (const std::exception& e) {
            std::cerr << "Skipping save " << entry.path() << ": " << e.what()
                      << '\n';
        }
    }
    std::sort(slots.begin(), slots.end(), [](const auto& a, const auto& b) {
        return a.meta.lastPlayed > b.meta.lastPlayed;
    });
    return slots;
}

void requireSupported(const SaveSlot& slot) {
    if (slot.meta.formatVersion != WorldMeta::FormatVersion)
        throw std::runtime_error("Unsupported world format version " +
                                 std::to_string(slot.meta.formatVersion));
    if (!slot.meta.supportsWorldLoad())
        throw std::runtime_error("Unsupported world generator version " +
                                 std::to_string(slot.meta.generatorVersion));
}

SaveSlot create(const World& world, Vec2u startRegion,
                const std::filesystem::path& root) {
    return create(world, startRegion, std::nullopt, root);
}

SaveSlot create(const World& world, Vec2u startRegion,
                std::optional<Vec2u> startTile,
                const std::filesystem::path& root) {
    SaveSlot slot;
    slot.meta.generatorVersion = world.generatorVersion;
    requireSupported(slot);
    slot.meta.seed = world.genSettings.seed;
    slot.meta.width = world.width;
    slot.meta.height = world.height;
    // The world settings are the shape authority for a new save.
    slot.meta.shape = world.genSettings.shape;
    slot.meta.projectionVersion = world.genSettings.projectionVersion;
    if (!validWorldDimensions(slot.meta.shape, slot.meta.width,
                              slot.meta.height) ||
        slot.meta.projectionVersion !=
            defaultProjectionVersion(slot.meta.shape))
        throw std::runtime_error("invalid world shape or dimensions");
    slot.meta.createdAt = WorldMeta::now();
    slot.meta.lastPlayed = slot.meta.createdAt;
    slot.meta.startRegion = startRegion;
    if (startTile) slot.meta.setStartTile(*startTile);
    slot.meta.worldDays = NewWorldStartDay;

    auto map = world_map_codec::encode(world);
    const auto base = folderName(slot.meta.seed, slot.meta.createdAt);
    FileIO::ensureDirectory(root);
    for (int attempt = 1;; ++attempt) {
        auto candidate =
            root / (attempt == 1 ? base : base + "_" + std::to_string(attempt));
        // create_directory returns false when the folder already exists.
        if (std::filesystem::create_directory(candidate)) {
            slot.directory = std::move(candidate);
            break;
        }
    }
    FileIO::ensureDirectory(slot.directory / "regions");
    FileIO::writeBytesAtomic(slot.directory / MapFile, map);
    writeMeta(slot);
    return slot;
}

void writeMeta(const SaveSlot& slot) {
    requireSupported(slot);
    FileIO::writeJsonAtomic(slot.directory / MetaFile, slot.meta.serialize());
}

void writeWorldMap(const SaveSlot& slot, const World& world) {
    requireSupported(slot);
    if (slot.meta.seed != world.genSettings.seed ||
        slot.meta.shape != world.shape ||
        slot.meta.projectionVersion != world.projectionVersion ||
        slot.meta.width != world.width || slot.meta.height != world.height ||
        slot.meta.generatorVersion != world.generatorVersion)
        throw SerializationError("world map identity mismatch");
    const auto path = slot.directory / MapFile;
    auto bytes = world_map_codec::encode(world);
    if (std::filesystem::exists(path)) {
        if (FileIO::readBytes(path) != bytes)
            throw SerializationError(
                "cannot replace saved generation snapshot");
        return;
    }
    FileIO::writeBytesAtomic(path, bytes);
}

void writeRiverProfiles(const SaveSlot& slot, const GeneratedHydrology& hydro) {
    requireSupported(slot);
    try {
        const auto mapHash =
            mapFingerprint(FileIO::readBytes(slot.directory / MapFile));
        auto profiles = hydro.encodeRiverProfiles(slot.meta.generatorVersion);
        BinaryWriter fingerprint;
        fingerprint.write(mapHash);
        fingerprint.write(mapFingerprint(profiles));
        // The same map bytes under a different horizontal shape/projection are
        // not the same river geometry. Include both in the cache fingerprint.
        fingerprint.write(uint8_t(slot.meta.shape));
        fingerprint.write(int32_t(slot.meta.projectionVersion));
        SectionContainer cache;
        cache.put("MAPH", 3, fingerprint.take());
        cache.put("RCHS", RiverProfilesVersion, std::move(profiles));
        FileIO::writeBytesAtomic(slot.directory / RiverProfilesFile,
                                 cache.encode());
    } catch (const std::exception& e) {
        std::cerr << "River profile cache could not be saved: " << e.what()
                  << '\n';
    }
}

std::unique_ptr<World> readWorldMap(const SaveSlot& slot,
                                    const IAssets* assets) {
    requireSupported(slot);
    std::unique_ptr<World> world;
    Bytes profiles;
    {
        const auto bytes = FileIO::readBytes(slot.directory / MapFile);
        world = std::make_unique<World>(world_map_codec::decode(bytes, assets));
        profiles = readRiverProfiles(slot, bytes);
    }
    if (world->shape != slot.meta.shape ||
        world->projectionVersion != slot.meta.projectionVersion ||
        world->width != slot.meta.width || world->height != slot.meta.height ||
        world->genSettings.seed != slot.meta.seed)
        throw SerializationError(
            "saved feature snapshot and world metadata disagree");
    world->generatorVersion = slot.meta.generatorVersion;
    world->hydrology =
        GeneratedHydrology::build(*world, {}, true, true, true, true, true,
                                  true, true, nullptr, profiles);
    // Keep the Torus map label tied to the replayed fans.
    if (!world->isSphere()) landforms::relabelDeltas(*world);
    return world;
}

terrain_edits_codec::File readTerrainEdits(const SaveSlot& slot) {
    const auto path = slot.directory / EditsFile;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return {};
    return terrain_edits_codec::decode(FileIO::readBytes(path));
}

void writeTerrainEdits(const SaveSlot& slot, const EditMap& columns,
                       const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(slot.directory / EditsFile,
                             terrain_edits_codec::encode(columns, extra));
}

light_sources_codec::File readLightSources(const SaveSlot& slot) {
    const auto path = slot.directory / LightsFile;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return {};
    return light_sources_codec::decode(FileIO::readBytes(path));
}

void writeLightSources(const SaveSlot& slot,
                       std::vector<light_sources_codec::Record> lights,
                       const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(
        slot.directory / LightsFile,
        light_sources_codec::encode(std::move(lights), extra));
}

thermal_sources_codec::File readThermalSources(const SaveSlot& slot) {
    const auto path = slot.directory / ThermalFile;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return {};
    return thermal_sources_codec::decode(FileIO::readBytes(path));
}

void writeThermalSources(const SaveSlot& slot,
                         std::vector<thermal_sources_codec::Record> records,
                         const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(
        slot.directory / ThermalFile,
        thermal_sources_codec::encode(std::move(records), extra));
}

void writeThermalSources(const SaveSlot& slot,
                         std::vector<thermal_sources_codec::Record> records,
                         std::vector<thermal_sources_codec::RoomRecord> rooms,
                         const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(slot.directory / ThermalFile,
                             thermal_sources_codec::encode(
                                 std::move(records), std::move(rooms), extra));
}

sky_codec::File readSky(const SaveSlot& slot) {
    const auto path = slot.directory / SkyFile;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return {};
    return sky_codec::decode(FileIO::readBytes(path));
}

void readSnow(const SaveSlot& slot, snow::SnowSettlement& snow) {
    const auto path = slot.directory / SnowFile;
    if (std::filesystem::exists(path) && !snow.restore(FileIO::readBytes(path)))
        throw std::runtime_error("Invalid snow.dat");
}

void writeSnow(const SaveSlot& slot, const snow::SnowSettlement& snow) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(slot.directory / SnowFile, snow.encode());
}

void writeSky(const SaveSlot& slot, const sky::Overrides& overrides,
              const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(slot.directory / SkyFile,
                             sky_codec::encode(overrides, extra));
}

items_codec::File readItems(const SaveSlot& slot) {
    const auto path = slot.directory / ItemsFile;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return {};
    return items_codec::decode(FileIO::readBytes(path));
}

void writeItems(const SaveSlot& slot,
                const anym::items::ItemStoreSnapshot& snapshot,
                const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(slot.directory / ItemsFile,
                             items_codec::encode(snapshot, extra));
}

void writeItems(const SaveSlot& slot,
                const anym::items::ItemStoreSnapshot& snapshot,
                const anym::placeables::PlacedItemSnapshot& placed,
                const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(slot.directory / ItemsFile,
                             items_codec::encode(snapshot, placed, extra));
}

void writeItems(const SaveSlot& slot,
                const anym::items::ItemStoreSnapshot& snapshot,
                const anym::placeables::PlacedItemSnapshot& placed,
                const anym::placeables::LooseDropSnapshot& drops,
                const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(
        slot.directory / ItemsFile,
        items_codec::encode(snapshot, placed, drops, extra));
}

actions_codec::File readActions(const SaveSlot& slot) {
    const auto path = slot.directory / ActionsFile;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return {};
    return actions_codec::decode(FileIO::readBytes(path));
}

void writeActions(const SaveSlot& slot,
                  const anym::actions::ActionSnapshot& snapshot,
                  const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(slot.directory / ActionsFile,
                             actions_codec::encode(snapshot, extra));
}

structures_codec::File readStructures(const SaveSlot& slot) {
    const auto path = slot.directory / StructuresFile;
    if (std::filesystem::exists(path))
        return structures_codec::decode(FileIO::readBytes(path));
    return {};
}

void writeStructures(const SaveSlot& slot, const TreeOverrideMap& trees,
                     const structure_voxels::Overrides& voxels,
                     const SectionContainer& extra) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(slot.directory / StructuresFile,
                             structures_codec::encode(trees, voxels, extra));
}

void readReservoirs(const SaveSlot& slot, Reservoirs& reservoirs) {
    requireSupported(slot);
    const auto path = slot.directory / "water.dat";
    if (std::filesystem::exists(path))
        reservoirs.restore(FileIO::readBytes(path));
}

void writeReservoirs(const SaveSlot& slot, const Reservoirs& reservoirs) {
    requireSupported(slot);
    FileIO::writeBytesAtomic(slot.directory / "water.dat", reservoirs.encode());
}

}  // namespace save_catalog
