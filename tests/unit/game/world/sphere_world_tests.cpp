#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>

#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/generation/terrain_sampler.hpp"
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

TEST(sphere_world_requires_current_metadata) {
    for (auto key :
         {"shape", "projectionVersion", "formatVersion", "generatorVersion"}) {
        auto json = baseMeta().serialize();
        json.erase(key);
        CHECK(throwsException([&] {
            WorldMeta meta;
            meta.deserialize(json);
        }));
    }
    for (auto key : {"formatVersion", "generatorVersion"}) {
        for (int delta : {-1, 1}) {
            auto json = baseMeta().serialize();
            json[key] = json[key].get<int>() + delta;
            WorldMeta meta;
            meta.deserialize(json);
            CHECK(!meta.supportsWorldLoad());
        }
    }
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
            if (region.hasOperation(TerrainOp::PolarCap)) {
                CHECK(features::polarCap(world).candidateSphereRegion(
                    x, z, world.width));
                CHECK(features::polarCap(world).eligible(region.temperature_c));
            }
        }
}

TEST(sphere_world_save_catalog_shape_authority) {
    const auto root = scratch("sphere_shape_authority");
    World world{};
    world.generatorVersion = WorldMeta::GeneratorVersion;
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

    world.generatorVersion = WorldMeta::GeneratorVersion;
    auto slot = save_catalog::create(world, {1, 1}, root);
    CHECK(slot.meta.shape == WorldShape::SphereOctahedral);
    EQUAL(slot.meta.projectionVersion, SphereOctahedralProjectionVersion,
          "catalogue copies the projection");
    CHECK(slot.meta.supportsWorldLoad());

    const auto catalog = features::compile({});
    const auto loaded = save_catalog::readWorldMap(slot);
    CHECK(loaded->featureContext &&
          loaded->featureContext->catalog->keys == catalog->keys);
    CHECK(loaded->featureContext->shape == WorldShape::SphereOctahedral);
    EQUAL(loaded->featureContext->seed,
          uint32_t(world.genSettings.feature_seed),
          "saved sphere feature seed");
    CHECK(TerrainNeighborhood::baseCapture(*loaded, {0, 0}).featureContext ==
          loaded->featureContext);
    CHECK(loaded->shape == WorldShape::SphereOctahedral);
    EQUAL(loaded->projectionVersion, SphereOctahedralProjectionVersion,
          "map restores the projection");
    CHECK(loaded->genSettings.shape == WorldShape::SphereOctahedral);
    EQUAL(loaded->generatorVersion, WorldMeta::GeneratorVersion,
          "current generator");
    EQUAL(loaded->width, 4, "map width");
    EQUAL(loaded->height, 4, "map height");
    const SurfaceTopology topology = loaded->topology();
    CHECK(topology.isSphere());
    CHECK(topology.valid());
    EQUAL(topology.wrap().tiles, 4 * WorldWrap::RegionSize, "atlas tiles");
    CHECK(loaded->wrap().wrapsZ());

    std::filesystem::remove_all(root);
}
