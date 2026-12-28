#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>

#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/generation/ice_grave.hpp"
#include "world/generation/world_generator.hpp"
#include "world/save/save_catalog.hpp"
#include "world/save/world_meta.hpp"
#include "world/topology/surface_topology.hpp"

// Versioned world shape in settings, the save catalogue and world.json
// (docs/handoff/sphere-world.md, step 2).
namespace {

std::filesystem::path scratch(const std::string& name) {
    auto dir = std::filesystem::path(TEST_SCRATCH_DIR) / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

WorldMeta baseMeta(WorldShape shape = WorldShape::Torus, int side = 4) {
    WorldMeta meta;
    meta.seed = 987654321ull;
    meta.width = side;
    meta.height = side;
    meta.shape = shape;
    meta.projectionVersion = defaultProjectionVersion(shape);
    meta.createdAt = "2026-12-10T00:00:00";
    meta.lastPlayed = meta.createdAt;
    return meta;
}

template <typename F>
bool throwsException(F&& fn) {
    try {
        fn();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

}  // namespace

TEST(sphere_world_meta_shape_roundtrip) {
    // A missing shape is the original Torus world, including its projection.
    Json legacy = baseMeta().serialize();
    legacy.erase("shape");
    legacy.erase("projectionVersion");
    WorldMeta loaded;
    loaded.deserialize(legacy);
    CHECK(loaded.shape == WorldShape::Torus);
    EQUAL(loaded.projectionVersion, TorusProjectionVersion,
          "missing projection defaults to zero");
    CHECK(loaded.supportsWorldLoad());

    // Format 5 records the sphere convention exactly and keeps unknown keys.
    WorldMeta sphere = baseMeta(WorldShape::SphereOctahedral, 4);
    sphere.extra["futureKey"] = "kept";
    const Json encoded = sphere.serialize();
    EQUAL(encoded.at("shape").get<std::string>(),
          std::string("sphere_octahedral"), "serialized shape");
    EQUAL(encoded.at("projectionVersion").get<int>(),
          SphereOctahedralProjectionVersion, "serialized projection");
    WorldMeta restored;
    restored.deserialize(encoded);
    CHECK(restored.shape == WorldShape::SphereOctahedral);
    EQUAL(restored.projectionVersion, SphereOctahedralProjectionVersion,
          "sphere projection round trip");
    EQUAL(restored.width, 4, "sphere width");
    EQUAL(restored.height, 4, "sphere height");
    EQUAL(restored.extra.value("futureKey", ""), std::string("kept"),
          "unknown keys preserved");
    CHECK(restored.supportsWorldLoad());
}

TEST(sphere_world_meta_rejects_invalid_shape) {
    Json json = baseMeta(WorldShape::SphereOctahedral, 4).serialize();

    json["shape"] = "peirce";
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
    json["shape"] = 2;
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));

    json = baseMeta(WorldShape::SphereOctahedral, 4).serialize();
    json["projectionVersion"] = -1;
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
    json["projectionVersion"] = 2;
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
    json.erase("projectionVersion");
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));

    // Torus keeps projection 0.
    json = baseMeta(WorldShape::Torus, 4).serialize();
    json["projectionVersion"] = SphereOctahedralProjectionVersion;
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));

    // A non-square or empty sphere atlas is invalid.
    json = baseMeta(WorldShape::SphereOctahedral, 4).serialize();
    json["height"] = 3;
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
    json["height"] = 0;
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
    json["width"] = 0;
    json["height"] = 0;
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));

    // Format 4 predates the shape field and must reject a hand-edited sphere.
    json = baseMeta(WorldShape::SphereOctahedral, 4).serialize();
    json["formatVersion"] = 4;
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
}

TEST(sphere_world_meta_rejects_invalid_camera) {
    Json json = baseMeta().serialize();
    json["camera"] = Json{{"position", Json::array({1.0, 2.0, 3.0})},
                          {"yaw", 0.5},
                          {"pitch", -1.0},
                          {"distance", 10.0}};
    WorldMeta valid;
    valid.deserialize(json);
    CHECK(valid.camera.has_value());
    EQUAL(valid.camera->distance, 10.f, "valid camera distance");

    json["camera"]["yaw"] = "left";
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
    json = baseMeta().serialize();
    json["camera"] = Json{{"position", Json::array({1.0, 2.0, 3.0})},
                          {"yaw", 0.5},
                          {"pitch", -1.0},
                          {"distance", 10.0}};
    json["camera"]["position"][0] = std::numeric_limits<double>::quiet_NaN();
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
    json = baseMeta().serialize();
    json["camera"] = Json{{"position", Json::array({1.0, 2.0, 3.0})},
                          {"yaw", 0.5},
                          {"pitch", -1.0},
                          {"distance", -1.0}};
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
    json = baseMeta().serialize();
    json["camera"] = Json{{"position", Json::array({1.0, 2.0})}};
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
    json = baseMeta().serialize();
    json["camera"] = 7;
    CHECK(throwsException([&] {
        WorldMeta meta;
        meta.deserialize(json);
    }));
}

TEST(sphere_world_format_four_torus_compatibility) {
    Json json = baseMeta(WorldShape::Torus, 5).serialize();
    json["formatVersion"] = 4;
    json.erase("shape");
    json.erase("projectionVersion");
    json["generatorVersion"] = 0;
    WorldMeta formatFour;
    formatFour.deserialize(json);
    CHECK(formatFour.shape == WorldShape::Torus);
    EQUAL(formatFour.projectionVersion, TorusProjectionVersion, "projection");
    CHECK(formatFour.supportsWorldLoad());

    // The load path reads a real format-4 world.json without shape keys.
    const auto root = scratch("format_four_torus");
    World world{};
    world.genSettings = WorldGenSettings::fromSeed(987654321ull);
    world.width = 3;
    world.height = 2;
    world.genSettings.width = 3;
    world.genSettings.height = 2;
    world.min_temp_c = world.genSettings.min_temp_c;
    world.max_temp_c = world.genSettings.max_temp_c;
    world.regions.resize(6);
    for (int i = 0; i < 6; ++i)
        world.regions[size_t(i)].coord = {unsigned(i % 3), unsigned(i / 3)};
    world.setShape(WorldShape::Torus);
    auto slot = save_catalog::create(world, {0, 0}, root);
    json["width"] = 3;
    json["height"] = 2;
    FileIO::writeJsonAtomic(slot.directory / "world.json", json);
    formatFour.width = 3;
    formatFour.height = 2;
    const SaveSlot legacy{slot.directory, formatFour};
    const auto loaded = save_catalog::readWorldMap(legacy);
    CHECK(loaded->shape == WorldShape::Torus);
    CHECK(loaded->topology().isTorus());
    CHECK(!loaded->wrap().wrapsZ());
    EQUAL(loaded->width, 3, "format-4 width");
    EQUAL(loaded->height, 2, "format-4 height");
    std::filesystem::remove_all(root);

    // Format 3 stays visible in the catalogue but is not loadable.
    json["formatVersion"] = 3;
    WorldMeta retired;
    retired.deserialize(json);
    CHECK(!retired.supportsWorldLoad());
    CHECK(retired.shape == WorldShape::Torus);
}

TEST(sphere_world_topology_selection) {
    World world{};
    world.width = 4;
    world.height = 2;
    world.generatorVersion = WorldWrap::ZWrapGeneratorVersion - 1;
    world.setShape(WorldShape::Torus);
    CHECK(world.topology().isTorus());
    CHECK(!world.topology().wrapsZ());
    world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    CHECK(world.topology().wrapsZ());

    world.setShape(WorldShape::SphereOctahedral);
    EQUAL(world.width, 4, "sphere width unchanged");
    EQUAL(world.height, 4, "sphere height forced");
    const SurfaceTopology topology = world.topology();
    CHECK(topology.isSphere());
    CHECK(topology.valid());
    CHECK(world.wrap().wrapsZ());
}

TEST(sphere_world_settings_shape_dimensions) {
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 8;
    settings.height = 12;
    settings.setShape(WorldShape::Torus);
    EQUAL(settings.height, 12, "torus keeps independent axes");
    EQUAL(settings.projectionVersion, TorusProjectionVersion, "torus version");
    CHECK(validWorldDimensions(WorldShape::Torus, 8, 12));

    settings.setShape(WorldShape::SphereOctahedral);
    EQUAL(settings.width, 8, "sphere keeps width");
    EQUAL(settings.height, 8, "sphere height follows width");
    EQUAL(settings.projectionVersion, SphereOctahedralProjectionVersion,
          "sphere version");
    CHECK(validWorldDimensions(WorldShape::SphereOctahedral, 8, 8));
    CHECK(!validWorldDimensions(WorldShape::SphereOctahedral, 8, 12));
    CHECK(validWorldDimensions(WorldShape::SphereOctahedral, 0, 0) == false);
    // Torus metadata may remain dimensionless until a map exists.
    CHECK(validWorldDimensions(WorldShape::Torus, 0, 0));

    // Applying the shape to a copied generator input forces a square atlas.
    WorldGenSettings atlas = WorldGenSettings::fromSeed(91);
    atlas.width = 5;
    atlas.height = 3;
    atlas.shape = WorldShape::SphereOctahedral;
    atlas.applyShape();
    EQUAL(atlas.width, 5, "atlas width");
    EQUAL(atlas.height, 5, "atlas height forced");
}

TEST(sphere_world_generation_produces_a_map) {
    auto settings = WorldGenSettings::fromSeed(92);
    settings.width = 4;
    settings.height = 2;
    settings.shape = WorldShape::SphereOctahedral;
    settings.applyShape();
    const World world =
        WorldGenerator{}.generate(settings, nullptr, [] { return false; });
    EQUAL(world.width, 4, "sphere atlas width");
    EQUAL(world.height, 4, "sphere atlas is square");
    EQUAL(world.regions.size(), size_t(16), "sphere region count");
    CHECK(world.isSphere());
    CHECK(world.topology().isSphere());
    CHECK(world.topology().valid());
    CHECK(world.previewWater.size() == world.regions.size());
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const auto& region = world.regions[size_t(z) * world.width + x];
            if (region.hasFeature(FeatureMask::ICE_GRAVE)) {
                CHECK(ice_grave::candidateSphereRegion(x, z, world.width));
                CHECK(ice_grave::eligible(region.temperature_c));
            }
        }
}

TEST(sphere_world_save_catalog_shape_authority) {
    const auto root = scratch("sphere_shape_authority");
    World world{};
    world.genSettings = WorldGenSettings::fromSeed(987654321ull);
    world.width = world.height = 4;
    world.genSettings.width = world.genSettings.height = 4;
    world.min_temp_c = world.genSettings.min_temp_c;
    world.max_temp_c = world.genSettings.max_temp_c;
    world.regions.resize(16);
    for (int i = 0; i < 16; ++i) {
        auto& region = world.regions[size_t(i)];
        region.coord = {unsigned(i % 4), unsigned(i / 4)};
        region.temperature_c = 12.f;
        region.land = LandType::PLAINS;
        region.biome = BiomeType::TEMPERATE;
    }
    world.setShape(WorldShape::SphereOctahedral);
    EQUAL(world.height, 4, "world shape keeps the atlas square");
    CHECK(world.genSettings.shape == WorldShape::SphereOctahedral);

    auto slot = save_catalog::create(world, {1, 1}, root);
    CHECK(slot.meta.shape == WorldShape::SphereOctahedral);
    EQUAL(slot.meta.projectionVersion, SphereOctahedralProjectionVersion,
          "catalogue copies the projection");
    CHECK(slot.meta.supportsWorldLoad());

    // Pretend the map came from a pre-hydro generator while world.json still
    // names the sphere. Shape must be installed from metadata before any map
    // query, not inferred from the generator number or a GENS field.
    slot.meta.generatorVersion = 0;
    save_catalog::writeMeta(slot);
    const auto loaded = save_catalog::readWorldMap(slot);
    CHECK(loaded->shape == WorldShape::SphereOctahedral);
    EQUAL(loaded->projectionVersion, SphereOctahedralProjectionVersion,
          "map restores the projection");
    CHECK(loaded->genSettings.shape == WorldShape::SphereOctahedral);
    EQUAL(loaded->generatorVersion, 0, "generator version stays unversioned");
    EQUAL(loaded->width, 4, "map width");
    EQUAL(loaded->height, 4, "map height");
    const SurfaceTopology topology = loaded->topology();
    CHECK(topology.isSphere());
    CHECK(topology.valid());
    EQUAL(topology.wrap().tiles, 4 * WorldWrap::RegionSize, "atlas tiles");
    CHECK(loaded->wrap().wrapsZ());

    std::filesystem::remove_all(root);
}
