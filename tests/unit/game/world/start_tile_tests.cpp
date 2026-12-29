#include <algorithm>
#include <filesystem>
#include <optional>

#include "flora_assets.hpp"
#include "states/world_entry.hpp"
#include "test.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/save_catalog.hpp"
#include "world/save/world_meta.hpp"

namespace {

std::filesystem::path scratch(const std::string& name) {
    auto dir = std::filesystem::path(TEST_SCRATCH_DIR) / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

World smallWorld() {
    World world{};
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.genSettings = WorldGenSettings::fromSeed(987654321ull);
    world.genSettings.width = world.width = 3;
    world.genSettings.height = world.height = 2;
    world.min_temp_c = world.genSettings.min_temp_c;
    world.max_temp_c = world.genSettings.max_temp_c;
    world.regions.resize(6);
    for (int i = 0; i < 6; ++i) {
        auto& r = world.regions[i];
        r.coord = {unsigned(i % 3), unsigned(i / 3)};
        r.height = 0.1f * i;
        r.land_height_m = 400 + i;
        r.land_height_sea_m = i - 3;
    }
    return world;
}

int expectedStartSurface(const World& world, const IAssets& assets,
                         Vec2u column) {
    const Vec2u region{column.x / WorldWrap::RegionSize,
                       column.y / WorldWrap::RegionSize};
    const auto terrain = TerrainNeighborhood::capture(world, region, assets);
    const TerrainSampler sampler(terrain);
    const int x = int(column.x);
    const int z = int(column.y);
    const int ground = sampler.tileSurface(x, z);
    return std::max(ground, sampler.water(x, z, ground).surfaceY);
}

void checkEntryColumn(const World& world, const IAssets& assets,
                      const WorldMeta& meta, const char* context) {
    const Vec2u column = meta.startColumn();
    const WorldEntry entry = prepareWorldEntry(world, assets, meta);
    CHECK(entry.startSurface.has_value());
    EQUAL(*entry.startSurface, expectedStartSurface(world, assets, column),
          std::string(context) + " surface");
    const Vec2 camera = startCameraXZ(meta);
    // std::equal is exact here: both sides are built from the same integer.
    EQUAL(camera.x, float(column.x) + 0.5f, std::string(context) + " camera X");
    EQUAL(camera.y, float(column.y) + 0.5f, std::string(context) + " camera Z");
}

std::optional<Vec2u> findSeaColumn(const World& world) {
    if (!world.hydrology) return std::nullopt;
    for (int z = 0; z < world.height; ++z) {
        for (int x = 0; x < world.width; ++x) {
            const Region& region =
                world.regions[size_t(z) * size_t(world.width) + size_t(x)];
            if (region.land != LandType::DEEP_WATER &&
                region.land != LandType::WATER)
                continue;
            for (const int offset : {64, 32, 96, 16, 112}) {
                const int tileX = x * WorldWrap::RegionSize + offset;
                const int tileZ = z * WorldWrap::RegionSize + offset;
                if (world.hydrology->waterAt(tileX, tileZ).wet())
                    return Vec2u{uint32_t(tileX), uint32_t(tileZ)};
            }
        }
    }
    return std::nullopt;
}

std::optional<Vec2u> findVolcanoColumn(const World& world) {
    for (int z = 0; z < world.height; ++z) {
        for (int x = 0; x < world.width; ++x) {
            const Region& region =
                world.regions[size_t(z) * size_t(world.width) + size_t(x)];
            if (!region.hasFeature(FeatureMask::VOLCANO) ||
                !landforms::siteEligible(region))
                continue;
            return Vec2u{
                uint32_t(x * WorldWrap::RegionSize + WorldWrap::RegionSize / 2),
                uint32_t(z * WorldWrap::RegionSize +
                         WorldWrap::RegionSize / 2)};
        }
    }
    return std::nullopt;
}

}  // namespace

TEST(start_tile_metadata_roundtrip) {
    WorldMeta meta;
    meta.seed = 90;
    meta.width = WorldGenSettings::MaxRegions;
    meta.height = WorldGenSettings::MaxRegions;
    meta.setStartTile({22465, 35009});  // region 175, 273
    const Vec3d cameraPosition{784383.997, 402.001, 635847.3125 + 0.001};
    meta.camera = WorldMeta::CameraState{cameraPosition, 0.5f, -1.f, 25.f};

    const Json encoded = meta.serialize();
    CHECK(encoded.contains("startTile"));
    EQUAL(encoded.at("startTile").at(0).get<uint32_t>(), 22465u,
          "serialized tile X");
    EQUAL(encoded.at("startRegion").at(0).get<uint32_t>(), 175u,
          "derived region X");

    WorldMeta decoded;
    decoded.deserialize(Json::parse(encoded.dump()));
    CHECK(decoded.startTile.has_value());
    EQUAL(decoded.startTile->x, 22465u, "round-trip tile X");
    EQUAL(decoded.startTile->y, 35009u, "round-trip tile Z");
    EQUAL(decoded.startRegion.x, 175u, "round-trip region X");
    EQUAL(decoded.startRegion.y, 273u, "round-trip region Z");
    EQUAL(decoded.startColumn().x, 22465u, "selected column");
    CHECK(decoded.camera.has_value());
    CHECK(decoded.camera->position == cameraPosition);

    // A legacy region-only file has no startTile; its region survives and the
    // column falls back to the region centre.
    Json legacy = encoded;
    legacy.erase("startTile");
    legacy["camera"]["position"] = {10, 20, 30};
    WorldMeta regionOnly;
    regionOnly.deserialize(legacy);
    CHECK(!regionOnly.startTile.has_value());
    CHECK(regionOnly.camera.has_value());
    EQUAL(regionOnly.camera->position.z, 30.0, "legacy camera Z");
    EQUAL(regionOnly.startRegion.x, 175u, "legacy region X");
    const uint32_t centre =
        175u * uint32_t(WorldWrap::RegionSize) + WorldWrap::RegionSize / 2;
    EQUAL(regionOnly.startColumn().x, centre, "legacy centre column");
    CHECK(!regionOnly.serialize().contains("startTile"));
}

TEST(start_tile_seams_share_the_camera_column) {
    constexpr int RegionsX = 4;
    constexpr int RegionsZ = 2;
    const uint32_t width = RegionsX * WorldWrap::RegionSize;
    const uint32_t depth = RegionsZ * WorldWrap::RegionSize;

    for (const Vec2u tile :
         {Vec2u{0, 0}, Vec2u{width - 1, 0}, Vec2u{0, depth - 1},
          Vec2u{width - 1, depth - 1}, Vec2u{17, 129}}) {
        WorldMeta meta;
        meta.width = RegionsX;
        meta.height = RegionsZ;
        meta.setStartTile(tile);
        EQUAL(meta.startColumn().x, tile.x, "canonical column X");
        EQUAL(meta.startColumn().y, tile.y, "canonical column Z");
        EQUAL(meta.startRegion.x, tile.x / WorldWrap::RegionSize,
              "derived region X");
        EQUAL(meta.startRegion.y, tile.y / WorldWrap::RegionSize,
              "derived region Z");
        const Vec2 camera = startCameraXZ(meta);
        EQUAL(camera.x, float(tile.x) + 0.5f, "camera on the west/east seam");
        EQUAL(camera.y, float(tile.y) + 0.5f, "camera on the north/south seam");
    }

    WorldMeta legacy;
    legacy.width = RegionsX;
    legacy.height = RegionsZ;
    legacy.startRegion = {3, 1};
    const Vec2 camera = startCameraXZ(legacy);
    EQUAL(camera.x,
          float(3 * WorldWrap::RegionSize + WorldWrap::RegionSize / 2) + 0.5f,
          "legacy region centre X");
    EQUAL(camera.y,
          float(1 * WorldWrap::RegionSize + WorldWrap::RegionSize / 2) + 0.5f,
          "legacy region centre Z");
}

TEST(start_tile_save_catalog_keeps_the_pin) {
    const auto root = scratch("start_tile_catalog");
    const World world = smallWorld();

    // The tile is authoritative: create derives the region from it even if the
    // caller passes the region that used to be selected.
    const Vec2u tile{300, 150};  // region 2, 1
    const auto slot = save_catalog::create(world, {1, 1}, tile, root);
    CHECK(slot.meta.startTile.has_value());
    EQUAL(slot.meta.startTile->x, tile.x, "slot tile X");
    EQUAL(slot.meta.startRegion.x, 2u, "slot derived region X");
    EQUAL(slot.meta.startRegion.y, 1u, "slot derived region Z");

    const auto slots = save_catalog::list(root);
    EQUAL(slots.size(), size_t(1), "one slot");
    CHECK(slots[0].meta.startTile.has_value());
    EQUAL(slots[0].meta.startTile->y, 150u, "reloaded tile Z");
    EQUAL(slots[0].meta.startRegion.x, 2u, "reloaded region X");

    const auto legacy = save_catalog::create(world, {1, 0}, root);
    CHECK(!legacy.meta.startTile.has_value());
    EQUAL(legacy.meta.startRegion.x, 1u, "legacy slot region");
    std::filesystem::remove_all(root);
}

TEST(start_tile_generated_entry_samples_the_pin) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 6;
    settings.height = 6;
    const World world =
        WorldGenerator{}.generate(settings, &assets, [] { return false; });
    CHECK(!world.regions.empty());
    CHECK(world.hydrology != nullptr);

    const auto sea = findSeaColumn(world);
    CHECK(sea.has_value());
    if (sea) {
        WorldMeta meta;
        meta.width = world.width;
        meta.height = world.height;
        meta.worldDays = save_catalog::NewWorldStartDay;
        meta.setStartTile(*sea);
        EQUAL(meta.startColumn().x, sea->x, "open-sea column X");
        EQUAL(meta.startColumn().y, sea->y, "open-sea column Z");
        checkEntryColumn(world, assets, meta, "open sea");

        // A region-only world still opens at its region centre column.
        WorldMeta legacy = meta;
        legacy.startTile.reset();
        legacy.startRegion = {sea->x / WorldWrap::RegionSize,
                              sea->y / WorldWrap::RegionSize};
        checkEntryColumn(world, assets, legacy, "region centre");

        // A saved camera keeps priority: no start surface is prepared.
        WorldMeta resumed = meta;
        resumed.camera =
            WorldMeta::CameraState{{1000, 300, 1000}, 0.25f, -1.f, 20.f};
        const WorldEntry entry = prepareWorldEntry(world, assets, resumed);
        CHECK(!entry.startSurface.has_value());
    }

    const auto volcano = findVolcanoColumn(world);
    CHECK(volcano.has_value());
    if (volcano) {
        WorldMeta meta;
        meta.width = world.width;
        meta.height = world.height;
        meta.worldDays = save_catalog::NewWorldStartDay;
        meta.setStartTile(*volcano);
        EQUAL(meta.startColumn().x, volcano->x, "volcano column X");
        EQUAL(meta.startColumn().y, volcano->y, "volcano column Z");
        checkEntryColumn(world, assets, meta, "volcano");

        // The far corner is canonical and shareable across the seam.
        WorldMeta seam;
        seam.width = world.width;
        seam.height = world.height;
        seam.worldDays = save_catalog::NewWorldStartDay;
        seam.setStartTile({uint32_t(world.wrap().tiles - 1),
                           uint32_t(world.wrap().depth - 1)});
        checkEntryColumn(world, assets, seam, "wrapped corner");
    }
}
