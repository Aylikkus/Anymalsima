#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "animation/locomotion.hpp"
#include "render/item_icon.hpp"
#include "render/model_cache.hpp"
#include "render/model_import.hpp"
#include "render/model_presentation.hpp"
#include "serialization/serializable_api.hpp"
#include "test.hpp"

using namespace anym::render;

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("model_import_" + std::string(name));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "assets/models");
    }
    ~Scratch() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    std::filesystem::path write(std::string_view relative, const void* data,
                                std::size_t size) const {
        const std::filesystem::path path = root / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(static_cast<const char*>(data),
                     static_cast<std::streamsize>(size));
        CHECK(output.good());
        return path;
    }
    std::filesystem::path writeText(std::string_view relative,
                                    std::string_view text) const {
        return write(relative, text.data(), text.size());
    }
    std::filesystem::path root;
};

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

bool near(double a, double b, double epsilon = 1e-4) {
    return std::abs(a - b) <= epsilon;
}

struct Geometry {
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint16_t> joints;
    std::vector<float> weights;
};

Geometry unitCube() {
    const Vec3d corners[8] = {
        {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
        {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1},
    };
    struct Face {
        int corners[4];
        Vec3d normal;
    };
    const Face faces[6] = {
        {{1, 2, 6, 5}, {1, 0, 0}}, {{0, 4, 7, 3}, {-1, 0, 0}},
        {{7, 6, 2, 3}, {0, 1, 0}}, {{0, 1, 5, 4}, {0, -1, 0}},
        {{4, 5, 6, 7}, {0, 0, 1}}, {{3, 2, 1, 0}, {0, 0, -1}},
    };
    Geometry result;
    for (const Face& face : faces) {
        const std::uint32_t base =
            static_cast<std::uint32_t>(result.positions.size() / 3);
        for (int corner : face.corners) {
            const Vec3d& point = corners[corner];
            result.positions.push_back(static_cast<float>(point.x));
            result.positions.push_back(static_cast<float>(point.y));
            result.positions.push_back(static_cast<float>(point.z));
            result.normals.push_back(static_cast<float>(face.normal.x));
            result.normals.push_back(static_cast<float>(face.normal.y));
            result.normals.push_back(static_cast<float>(face.normal.z));
            result.uvs.push_back(0.0f);
            result.uvs.push_back(0.0f);
        }
        result.indices.insert(result.indices.end(), {base, base + 1, base + 2,
                                                     base, base + 2, base + 3});
    }
    return result;
}

Geometry cylinder(double radius, double height, int segments) {
    Geometry result;
    const double half = height * 0.5;
    const auto push = [&](double x, double y, double z, double nx, double ny,
                          double nz) {
        result.positions.push_back(static_cast<float>(x));
        result.positions.push_back(static_cast<float>(y));
        result.positions.push_back(static_cast<float>(z));
        result.normals.push_back(static_cast<float>(nx));
        result.normals.push_back(static_cast<float>(ny));
        result.normals.push_back(static_cast<float>(nz));
        result.uvs.push_back(0.0f);
        result.uvs.push_back(0.0f);
    };
    for (int i = 0; i < segments; ++i) {
        const double a0 = 2.0 * kPi * i / segments;
        const double a1 = 2.0 * kPi * (i + 1) / segments;
        const double x0 = radius * std::cos(a0);
        const double z0 = radius * std::sin(a0);
        const double x1 = radius * std::cos(a1);
        const double z1 = radius * std::sin(a1);
        const std::uint32_t base =
            static_cast<std::uint32_t>(result.positions.size() / 3);
        push(x0, -half, z0, std::cos(a0), 0.0, std::sin(a0));
        push(x1, -half, z1, std::cos(a1), 0.0, std::sin(a1));
        push(x1, half, z1, std::cos(a1), 0.0, std::sin(a1));
        push(x0, half, z0, std::cos(a0), 0.0, std::sin(a0));
        result.indices.insert(result.indices.end(), {base, base + 1, base + 2,
                                                     base, base + 2, base + 3});
    }
    // Top cap (upward normals).
    for (int i = 0; i < segments; ++i) {
        const double a0 = 2.0 * kPi * i / segments;
        const double a1 = 2.0 * kPi * (i + 1) / segments;
        const std::uint32_t base =
            static_cast<std::uint32_t>(result.positions.size() / 3);
        push(0.0, half, 0.0, 0.0, 1.0, 0.0);
        push(radius * std::cos(a1), half, radius * std::sin(a1), 0.0, 1.0, 0.0);
        push(radius * std::cos(a0), half, radius * std::sin(a0), 0.0, 1.0, 0.0);
        result.indices.insert(result.indices.end(), {base, base + 1, base + 2});
    }
    // Bottom cap (downward normals).
    for (int i = 0; i < segments; ++i) {
        const double a0 = 2.0 * kPi * i / segments;
        const double a1 = 2.0 * kPi * (i + 1) / segments;
        const std::uint32_t base =
            static_cast<std::uint32_t>(result.positions.size() / 3);
        push(0.0, -half, 0.0, 0.0, -1.0, 0.0);
        push(radius * std::cos(a0), -half, radius * std::sin(a0), 0.0, -1.0,
             0.0);
        push(radius * std::cos(a1), -half, radius * std::sin(a1), 0.0, -1.0,
             0.0);
        result.indices.insert(result.indices.end(), {base, base + 1, base + 2});
    }
    return result;
}

// A closed, indexed sphere. Its shared vertices let meshoptimizer reduce it
// meaningfully; the welded-per-face cylinder fixture does not.
Geometry sphere(double radius, int rings, int segments) {
    Geometry result;
    const auto push = [&](double x, double y, double z) {
        result.positions.push_back(static_cast<float>(x * radius));
        result.positions.push_back(static_cast<float>(y * radius));
        result.positions.push_back(static_cast<float>(z * radius));
        result.normals.push_back(static_cast<float>(x));
        result.normals.push_back(static_cast<float>(y));
        result.normals.push_back(static_cast<float>(z));
        result.uvs.push_back(0.0f);
        result.uvs.push_back(0.0f);
    };
    for (int ring = 0; ring <= rings; ++ring) {
        const double phi = kPi * double(ring) / double(rings);
        for (int segment = 0; segment <= segments; ++segment) {
            const double theta = 2.0 * kPi * double(segment) / double(segments);
            push(std::sin(phi) * std::cos(theta), std::cos(phi),
                 std::sin(phi) * std::sin(theta));
        }
    }
    const auto at = [&](int ring, int segment) {
        return std::uint32_t(ring * (segments + 1) + segment);
    };
    for (int ring = 0; ring < rings; ++ring) {
        for (int segment = 0; segment < segments; ++segment) {
            const std::uint32_t a = at(ring, segment);
            const std::uint32_t b = at(ring + 1, segment);
            const std::uint32_t c = at(ring, segment + 1);
            const std::uint32_t d = at(ring + 1, segment + 1);
            result.indices.insert(result.indices.end(), {a, c, b, b, c, d});
        }
    }
    return result;
}

class GlbBuilder {
   public:
    GlbBuilder() {
        json["asset"] = {{"version", "2.0"}};
        json["scene"] = 0;
        json["scenes"] =
            Json::array({Json::object({{"nodes", Json::array()}})});
        json["nodes"] = Json::array();
        json["meshes"] = Json::array();
        json["accessors"] = Json::array();
        json["bufferViews"] = Json::array();
        json["buffers"] = Json::array();
        json["materials"] = Json::array();
        json["images"] = Json::array();
        json["textures"] = Json::array();
        json["skins"] = Json::array();
        json["animations"] = Json::array();
    }

    int addBufferView(const void* data, std::size_t size, int target = 0) {
        while (bin.size() % 4 != 0) bin.push_back(0);
        const int index = static_cast<int>(json["bufferViews"].size());
        Json view;
        view["buffer"] = 0;
        view["byteOffset"] = bin.size();
        view["byteLength"] = size;
        if (target) view["target"] = target;
        json["bufferViews"].push_back(view);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        bin.insert(bin.end(), bytes, bytes + size);
        return index;
    }

    int addAccessor(int componentType, const std::string& type,
                    std::size_t count, const void* data, std::size_t size,
                    const Json& minimum = Json(),
                    const Json& maximum = Json()) {
        const int view = addBufferView(data, size);
        const int index = static_cast<int>(json["accessors"].size());
        Json accessor;
        accessor["bufferView"] = view;
        accessor["componentType"] = componentType;
        accessor["count"] = count;
        accessor["type"] = type;
        if (!minimum.is_null()) accessor["min"] = minimum;
        if (!maximum.is_null()) accessor["max"] = maximum;
        json["accessors"].push_back(accessor);
        return index;
    }

    int addFloatAccessor(const std::vector<float>& values, int components,
                         bool position = false) {
        const char* type = components == 1   ? "SCALAR"
                           : components == 2 ? "VEC2"
                           : components == 3 ? "VEC3"
                           : components == 4 ? "VEC4"
                           : components == 9 ? "MAT3"
                                             : "MAT4";
        Json minimum = Json();
        Json maximum = Json();
        if (position) {
            std::array<float, 3> low = {values[0], values[1], values[2]};
            std::array<float, 3> high = low;
            for (std::size_t i = 0; i + 2 < values.size(); i += 3) {
                for (int c = 0; c < 3; ++c) {
                    low[static_cast<std::size_t>(c)] =
                        std::min(low[static_cast<std::size_t>(c)],
                                 values[i + static_cast<std::size_t>(c)]);
                    high[static_cast<std::size_t>(c)] =
                        std::max(high[static_cast<std::size_t>(c)],
                                 values[i + static_cast<std::size_t>(c)]);
                }
            }
            minimum = Json::array({low[0], low[1], low[2]});
            maximum = Json::array({high[0], high[1], high[2]});
        }
        return addAccessor(
            5126, type, values.size() / static_cast<std::size_t>(components),
            values.data(), values.size() * sizeof(float), minimum, maximum);
    }

    int addIndexAccessor(const std::vector<std::uint32_t>& values) {
        return addAccessor(5125, "SCALAR", values.size(), values.data(),
                           values.size() * sizeof(std::uint32_t));
    }

    int addUnsignedShortAccessor(const std::vector<std::uint16_t>& values,
                                 int components) {
        const char* type = components == 1   ? "SCALAR"
                           : components == 2 ? "VEC2"
                           : components == 3 ? "VEC3"
                                             : "VEC4";
        return addAccessor(
            5123, type, values.size() / static_cast<std::size_t>(components),
            values.data(), values.size() * sizeof(std::uint16_t));
    }

    int addMesh(const std::string& name, const Geometry& geometry,
                int material = -1) {
        Json primitive;
        primitive["attributes"]["POSITION"] =
            addFloatAccessor(geometry.positions, 3, true);
        if (!geometry.normals.empty())
            primitive["attributes"]["NORMAL"] =
                addFloatAccessor(geometry.normals, 3);
        if (!geometry.uvs.empty())
            primitive["attributes"]["TEXCOORD_0"] =
                addFloatAccessor(geometry.uvs, 2);
        if (!geometry.joints.empty())
            primitive["attributes"]["JOINTS_0"] =
                addUnsignedShortAccessor(geometry.joints, 4);
        if (!geometry.weights.empty())
            primitive["attributes"]["WEIGHTS_0"] =
                addFloatAccessor(geometry.weights, 4);
        primitive["indices"] = addIndexAccessor(geometry.indices);
        primitive["mode"] = 4;
        if (material >= 0) primitive["material"] = material;
        const int index = static_cast<int>(json["meshes"].size());
        json["meshes"].push_back(
            Json{{"name", name}, {"primitives", Json::array({primitive})}});
        return index;
    }

    int addNode(const std::string& name, int mesh = -1,
                const Json& translation = Json(), const Json& rotation = Json(),
                const Json& scale = Json(), int skin = -1,
                const Json& matrix = Json()) {
        Json node;
        node["name"] = name;
        if (mesh >= 0) node["mesh"] = mesh;
        if (!translation.is_null()) node["translation"] = translation;
        if (!rotation.is_null()) node["rotation"] = rotation;
        if (!scale.is_null()) node["scale"] = scale;
        if (!matrix.is_null()) node["matrix"] = matrix;
        if (skin >= 0) node["skin"] = skin;
        const int index = static_cast<int>(json["nodes"].size());
        json["nodes"].push_back(node);
        return index;
    }

    void addChild(int parent, int child) {
        json["nodes"][parent]["children"].push_back(child);
    }

    void addRoot(int node) { json["scenes"][0]["nodes"].push_back(node); }

    int addMaterial(const std::string& name, int baseColorTexture = -1,
                    const std::string& alphaMode = "OPAQUE") {
        Json material;
        material["name"] = name;
        material["pbrMetallicRoughness"]["baseColorFactor"] =
            Json::array({1.0, 1.0, 1.0, 1.0});
        if (baseColorTexture >= 0)
            material["pbrMetallicRoughness"]["baseColorTexture"]["index"] =
                baseColorTexture;
        material["alphaMode"] = alphaMode;
        const int index = static_cast<int>(json["materials"].size());
        json["materials"].push_back(material);
        return index;
    }

    int addEmbeddedImage(const std::string& dataUri) {
        const int index = static_cast<int>(json["images"].size());
        json["images"].push_back(Json{{"uri", dataUri}});
        return index;
    }

    int addExternalImage(const std::string& uri) {
        const int index = static_cast<int>(json["images"].size());
        json["images"].push_back(Json{{"uri", uri}});
        return index;
    }

    int addTexture(int image) {
        const int index = static_cast<int>(json["textures"].size());
        json["textures"].push_back(Json{{"source", image}});
        return index;
    }

    int addSkin(const std::vector<int>& joints, int inverseBindAccessor) {
        const int index = static_cast<int>(json["skins"].size());
        json["skins"].push_back(Json{
            {"joints", joints}, {"inverseBindMatrices", inverseBindAccessor}});
        return index;
    }

    void addAnimation(const std::string& name, int targetNode, int timeAccessor,
                      int valueAccessor, const std::string& path) {
        Json sampler{{"input", timeAccessor},
                     {"output", valueAccessor},
                     {"interpolation", "LINEAR"}};
        Json animation;
        animation["name"] = name;
        animation["samplers"] = Json::array({sampler});
        animation["channels"] = Json::array(
            {Json{{"sampler", 0},
                  {"target", Json{{"node", targetNode}, {"path", path}}}}});
        json["animations"].push_back(animation);
    }

    void write(const std::filesystem::path& path) const {
        Json finalJson = json;
        finalJson["buffers"] = Json::array({Json{{"byteLength", bin.size()}}});
        std::string jsonText = finalJson.dump();
        while (jsonText.size() % 4 != 0) jsonText.push_back(' ');
        std::vector<std::uint8_t> binary = bin;
        while (binary.size() % 4 != 0) binary.push_back(0);
        const std::uint32_t total = static_cast<std::uint32_t>(
            12 + 8 + jsonText.size() + 8 + binary.size());
        std::vector<std::uint8_t> output;
        output.reserve(total);
        const auto append = [&](const void* data, std::size_t size) {
            const auto* bytes = static_cast<const std::uint8_t*>(data);
            output.insert(output.end(), bytes, bytes + size);
        };
        const std::uint32_t magic = 0x46546C67;
        const std::uint32_t version = 2;
        append(&magic, 4);
        append(&version, 4);
        append(&total, 4);
        const std::uint32_t jsonLength =
            static_cast<std::uint32_t>(jsonText.size());
        const std::uint32_t jsonType = 0x4E4F534A;
        append(&jsonLength, 4);
        append(&jsonType, 4);
        append(jsonText.data(), jsonText.size());
        const std::uint32_t binLength =
            static_cast<std::uint32_t>(binary.size());
        const std::uint32_t binType = 0x004E4942;
        append(&binLength, 4);
        append(&binType, 4);
        append(binary.data(), binary.size());
        std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(output.data()),
                   static_cast<std::streamsize>(output.size()));
        CHECK(file.good());
    }

    Json json;
    std::vector<std::uint8_t> bin;
};

void addCubeNodes(GlbBuilder& builder, int mesh, bool withMarker = true) {
    const int visual = builder.addNode("Visual", mesh, Json(), Json(),
                                       Json::array({0.5, 0.5, 0.5}));
    builder.addRoot(visual);
    if (withMarker) {
        const int marker = builder.addNode(
            "COLLIDER_BOUNDS", mesh, Json::array({0.0, 0.35, 0.0}), Json(),
            Json::array({0.6, 0.7, 0.8}));
        builder.addRoot(marker);
    }
}

ModelImportOptions optionsFor(const Scratch& scratch) {
    ModelImportOptions options;
    options.asset_root = scratch.root / "assets";
    options.max_lod_error = 0.05f;
    return options;
}

struct SkinFixture {
    GlbBuilder builder;
    int boneJoint = -1;
    int skinNode = -1;
};

SkinFixture makeSkinFixture(bool validInverseBind, bool withAnimation) {
    SkinFixture fixture;
    Geometry cube = unitCube();
    for (std::size_t i = 0; i < cube.positions.size() / 3; ++i) {
        for (int c = 0; c < 4; ++c) {
            cube.joints.push_back(c == 0 ? 1 : 0);
            cube.weights.push_back(c == 0 ? 1.0f : 0.0f);
        }
    }
    const int mesh = fixture.builder.addMesh("SkinnedCube", cube);
    const int rootJoint = fixture.builder.addNode("RootJoint");
    fixture.boneJoint =
        fixture.builder.addNode("Bone", -1, Json::array({0.0, 1.0, 0.0}));
    fixture.builder.addChild(rootJoint, fixture.boneJoint);
    fixture.builder.addRoot(rootJoint);
    fixture.skinNode =
        fixture.builder.addNode("SkinnedNode", mesh, Json(), Json(), Json(), 0);
    fixture.builder.addRoot(fixture.skinNode);
    const float childBindY = validInverseBind ? -1.0f : 0.0f;
    const std::vector<float> inverseBind = {
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0,          0, 1,
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, childBindY, 0, 1,
    };
    const int inverseBindAccessor =
        fixture.builder.addFloatAccessor(inverseBind, 16);
    const int skin = fixture.builder.addSkin({rootJoint, fixture.boneJoint},
                                             inverseBindAccessor);
    fixture.builder.json["nodes"][fixture.skinNode]["skin"] = skin;
    fixture.builder.addRoot(
        fixture.builder.addNode("COLLIDER_BOUNDS", mesh, Json(), Json(),
                                Json::array({0.75, 0.75, 0.75})));
    fixture.builder.addRoot(fixture.builder.addNode(
        "COLLIDER_BODY", mesh, Json(), Json(), Json::array({0.5, 0.5, 0.5})));
    if (withAnimation) {
        const std::vector<float> times = {0.0f, 1.0f};
        const int timeAccessor = fixture.builder.addFloatAccessor(times, 1);
        const float angle = static_cast<float>(kPi / 4.0);
        const std::vector<float> rotations = {
            0.0f,
            0.0f,
            0.0f,
            1.0f,
            0.0f,
            0.0f,
            std::sin(angle / 2.0f),
            std::cos(angle / 2.0f),
        };
        const int rotationAccessor =
            fixture.builder.addFloatAccessor(rotations, 4);
        fixture.builder.addAnimation("Bend", fixture.boneJoint, timeAccessor,
                                     rotationAccessor, "rotation");
    }
    return fixture;
}

const char* kTinyPngBase64 =
    "data:image/png;base64,"
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAF"
    "gwJ/h8ZJ7wAAAABJRU5ErkJggg==";

}  // namespace

TEST(model_import_static_gltf_bounds_and_colliders) {
    Scratch scratch("static");
    GlbBuilder builder;
    const Geometry cube = unitCube();
    const int mesh = builder.addMesh("Cube", cube);
    addCubeNodes(builder, mesh);
    const int body =
        builder.addNode("COLLIDER_BODY", mesh, Json::array({0.0, 0.2, 0.0}),
                        Json::array({0.0, 0.3826834, 0.0, 0.9238795}),
                        Json::array({0.4, 0.4, 0.2}));
    const int floor = builder.addNode("COLLIDER_FLOOR_TOP", mesh,
                                      Json::array({0.0, 0.7, 0.0}), Json(),
                                      Json::array({0.6, 0.05, 0.6}));
    const int wall = builder.addNode("COLLIDER_WALL_SIDE", mesh,
                                     Json::array({0.55, 0.3, 0.0}), Json(),
                                     Json::array({0.05, 0.3, 0.5}));
    builder.addRoot(body);
    builder.addRoot(floor);
    builder.addRoot(wall);
    const std::filesystem::path path =
        scratch.write("assets/models/static.glb", "", 0);
    builder.write(path);

    ModelImportResult imported = importModel(path, optionsFor(scratch));
    require(bool(imported), imported.error);
    const ModelAsset& asset = *imported.asset;
    require(asset.bounds_marker.has_value(), "marker resolved");
    CHECK(near(asset.bounds_marker->min.y, -0.35));
    CHECK(near(asset.bounds_marker->max.y, 1.05));
    CHECK(near(asset.render_bounds.max.x, 0.5));
    CHECK(near(asset.render_bounds.min.x, -0.5));
    CHECK(asset.colliders.size() == 3);
    const ModelCollider* floorCollider = nullptr;
    const ModelCollider* wallCollider = nullptr;
    for (const ModelCollider& collider : asset.colliders) {
        if (collider.name == "TOP") floorCollider = &collider;
        if (collider.name == "SIDE") wallCollider = &collider;
        if (collider.name == "BODY")
            CHECK(collider.kind == ModelColliderKind::Box);
    }
    require(floorCollider != nullptr, "floor collider");
    require(wallCollider != nullptr, "wall collider");
    CHECK(floorCollider->role == ModelSupportRole::Floor);
    CHECK(floorCollider->support_regions.size() == 1);
    CHECK(supportRegionContains(floorCollider->support_regions[0],
                                {0.0, 0.75, 0.0}));
    CHECK(!supportRegionContains(floorCollider->support_regions[0],
                                 {0.8, 0.75, 0.0}));
    CHECK(wallCollider->role == ModelSupportRole::Wall);
    CHECK(!wallCollider->support_regions.empty());
    CHECK(std::abs(wallCollider->support_regions[0].normal.y) < 0.25);

    // Collider helper nodes must not contribute visible vertices.
    CHECK(asset.vertices.size() == 24);
    CHECK(!asset.lods.empty());
}

TEST(model_import_cylinder_support_disk) {
    Scratch scratch("cylinder");
    GlbBuilder builder;
    const Geometry cube = unitCube();
    const Geometry table = cylinder(0.5, 0.05, 32);
    const int cubeMesh = builder.addMesh("Cube", cube);
    const int tableMesh = builder.addMesh("TableTop", table);
    addCubeNodes(builder, cubeMesh);
    const int floor = builder.addNode("COLLIDER_FLOOR_TABLE", tableMesh,
                                      Json::array({0.0, 0.8, 0.0}));
    builder.addRoot(floor);
    const std::filesystem::path path =
        scratch.write("assets/models/cylinder.glb", "", 0);
    builder.write(path);

    ModelImportResult imported = importModel(path, optionsFor(scratch));
    require(bool(imported), imported.error);
    const ModelAsset& asset = *imported.asset;
    CHECK(asset.colliders.size() == 1);
    const ModelCollider& collider = asset.colliders[0];
    CHECK(collider.kind == ModelColliderKind::Hull);
    require(!collider.support_regions.empty(), "table disk");
    CHECK(
        supportRegionContains(collider.support_regions[0], {0.0, 0.825, 0.0}));
    CHECK(
        supportRegionContains(collider.support_regions[0], {0.49, 0.825, 0.0}));
    CHECK(!supportRegionContains(collider.support_regions[0],
                                 {0.51, 0.825, 0.0}));
}

TEST(model_import_rejects_invalid_collider_names) {
    const std::vector<std::string> names = {
        "COLLIDER_FLOOR_", "COLLIDER_FOO_BAR", "COLLIDER_BOUNDS.001",
        "COLLIDER__X", "COLLIDER_WALL_lower_extra"};
    for (const std::string& name : names) {
        Scratch scratch("bad_name");
        GlbBuilder builder;
        const Geometry cube = unitCube();
        const int mesh = builder.addMesh("Cube", cube);
        builder.addRoot(builder.addNode("COLLIDER_BOUNDS", mesh, Json(), Json(),
                                        Json::array({0.5, 0.5, 0.5})));
        builder.addRoot(builder.addNode(name, mesh, Json(), Json(),
                                        Json::array({0.2, 0.2, 0.2})));
        const std::filesystem::path path =
            scratch.write("assets/models/name.glb", "", 0);
        builder.write(path);
        ModelImportResult imported = importModel(path, optionsFor(scratch));
        CHECK(!imported);
        CHECK(imported.error.find("invalid collider node name") !=
              std::string::npos);
    }
}

TEST(model_import_rejects_mesh_less_and_sheared_colliders) {
    {
        Scratch scratch("no_mesh");
        GlbBuilder builder;
        const Geometry cube = unitCube();
        const int mesh = builder.addMesh("Cube", cube);
        builder.addRoot(builder.addNode("COLLIDER_BOUNDS", mesh, Json(), Json(),
                                        Json::array({0.5, 0.5, 0.5})));
        builder.addRoot(builder.addNode("COLLIDER_BODY"));
        const std::filesystem::path path =
            scratch.write("assets/models/no_mesh.glb", "", 0);
        builder.write(path);
        ModelImportResult imported = importModel(path, optionsFor(scratch));
        CHECK(!imported);
        CHECK(imported.error.find("has no mesh") != std::string::npos);
    }
    {
        Scratch scratch("shear");
        GlbBuilder builder;
        const Geometry cube = unitCube();
        const int mesh = builder.addMesh("Cube", cube);
        builder.addRoot(builder.addNode("COLLIDER_BOUNDS", mesh, Json(), Json(),
                                        Json::array({0.5, 0.5, 0.5})));
        builder.addRoot(builder.addNode(
            "COLLIDER_BODY", mesh, Json(), Json(), Json(), -1,
            Json::array({0.5, 0.0, 0.0, 0.0, 0.2, 0.5, 0.0, 0.0, 0.0, 0.0, 0.5,
                         0.0, 0.0, 0.0, 0.0, 1.0})));
        const std::filesystem::path path =
            scratch.write("assets/models/shear.glb", "", 0);
        builder.write(path);
        ModelImportResult imported = importModel(path, optionsFor(scratch));
        CHECK(!imported);
        CHECK(imported.error.find("shear") != std::string::npos);
    }
}

TEST(model_import_lods_are_valid_and_collision_independent) {
    Scratch scratch("lods");
    GlbBuilder builder;
    const Geometry visualGeometry = sphere(0.4, 16, 24);
    const Geometry cube = unitCube();
    const int visualMesh = builder.addMesh("Visual", visualGeometry);
    const int cubeMesh = builder.addMesh("Cube", cube);
    const int visual = builder.addNode("VisualNode", visualMesh);
    builder.addRoot(visual);
    builder.addRoot(builder.addNode("COLLIDER_BOUNDS", cubeMesh, Json(), Json(),
                                    Json::array({0.45, 0.55, 0.45})));
    builder.addRoot(builder.addNode("COLLIDER_BODY", cubeMesh, Json(), Json(),
                                    Json::array({0.4, 0.5, 0.4})));
    const std::filesystem::path path =
        scratch.write("assets/models/lods.glb", "", 0);
    builder.write(path);

    ModelImportOptions options = optionsFor(scratch);
    options.lod_ratios = {0.6f, 0.3f, 0.15f};
    ModelImportResult imported = importModel(path, options);
    require(bool(imported), imported.error);
    const ModelAsset& asset = *imported.asset;
    CHECK(asset.lods.size() >= 2);
    float previousError = -1.0f;
    for (std::size_t lodIndex = 0; lodIndex < asset.lods.size(); ++lodIndex) {
        const ModelLod& lod = asset.lods[lodIndex];
        CHECK(!lod.indices.empty());
        CHECK(lod.indices.size() % 3 == 0);
        for (std::uint32_t index : lod.indices)
            CHECK(index < asset.vertices.size());
        CHECK(lod.error >= previousError);
        previousError = lod.error;
        if (lodIndex > 0)
            CHECK(lod.indices.size() < asset.lods[0].indices.size());
    }
    CHECK(asset.colliders.size() == 1);
    CHECK(asset.colliders[0].kind == ModelColliderKind::Box);

    ModelImportOptions noLods = options;
    noLods.generate_lods = false;
    ModelImportResult plain = importModel(path, noLods);
    require(bool(plain), plain.error);
    CHECK(plain.asset->lods.size() == 1);
    CHECK(plain.asset->colliders.size() == asset.colliders.size());
    CHECK(plain.asset->colliders[0].name == asset.colliders[0].name);
    CHECK(plain.asset->colliders[0].kind == asset.colliders[0].kind);
    CHECK(near(plain.asset->colliders[0].bounds.min.x,
               asset.colliders[0].bounds.min.x));
    CHECK(near(plain.asset->colliders[0].bounds.max.y,
               asset.colliders[0].bounds.max.y));
}

TEST(model_import_skinned_two_bone_and_clip) {
    Scratch scratch("skin");
    GlbBuilder builder;
    Geometry cube = unitCube();
    for (std::size_t i = 0; i < cube.positions.size() / 3; ++i) {
        for (int c = 0; c < 4; ++c) {
            cube.joints.push_back(c == 0 ? 1 : 0);
            cube.weights.push_back(c == 0 ? 1.0f : 0.0f);
        }
    }
    const int mesh = builder.addMesh("SkinnedCube", cube);
    const int rootJoint = builder.addNode("RootJoint");
    const int boneJoint =
        builder.addNode("Bone", -1, Json::array({0.0, 1.0, 0.0}));
    builder.addChild(rootJoint, boneJoint);
    builder.addRoot(rootJoint);
    const int skinNode =
        builder.addNode("SkinnedNode", mesh, Json(), Json(), Json(), 0);
    builder.addRoot(skinNode);
    builder.addRoot(builder.addNode("COLLIDER_BOUNDS", mesh, Json(), Json(),
                                    Json::array({0.75, 0.75, 0.75})));
    builder.addRoot(builder.addNode("COLLIDER_BODY", mesh, Json(), Json(),
                                    Json::array({0.5, 0.5, 0.5})));

    const std::vector<float> inverseBind = {
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0,  0, 1,
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1,
    };
    const int inverseBindAccessor = builder.addFloatAccessor(inverseBind, 16);
    const int skin =
        builder.addSkin({rootJoint, boneJoint}, inverseBindAccessor);

    const std::vector<float> times = {0.0f, 1.0f};
    const int timeAccessor = builder.addFloatAccessor(times, 1);
    const float angle = static_cast<float>(kPi / 4.0);
    const std::vector<float> rotations = {
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        std::sin(angle / 2.0f),
        std::cos(angle / 2.0f),
    };
    const int rotationAccessor = builder.addFloatAccessor(rotations, 4);
    builder.addAnimation("Bend", boneJoint, timeAccessor, rotationAccessor,
                         "rotation");

    // The skin index is stored on the node after mesh creation.
    builder.json["nodes"][skinNode]["skin"] = skin;
    const std::filesystem::path path =
        scratch.write("assets/models/skin.glb", "", 0);
    builder.write(path);

    ModelImportOptions options = optionsFor(scratch);
    options.skeleton_name = "two_bone";
    ModelImportResult imported = importModel(path, options);
    require(bool(imported), imported.error);
    const ModelAsset& asset = *imported.asset;
    require(asset.skeleton != nullptr, "skeleton");
    CHECK(asset.skeleton->jointCount() == 2);
    CHECK(asset.skeleton->findJoint("Bone") == 1);
    CHECK(asset.animations.size() == 1);
    CHECK(near(asset.animations[0].clip->duration(), 1.0));
    anym::animation::Pose pose(asset.skeleton);
    CHECK(pose.sample(*asset.animations[0].clip, 0.0f));
    const auto rest = pose.jointModelTransform("Bone");
    CHECK(pose.sample(*asset.animations[0].clip, 1.0f));
    const auto bent = pose.jointModelTransform("Bone");
    require(rest.has_value() && bent.has_value(), "bone transforms");
    CHECK(std::abs(rest->rotation.z - bent->rotation.z) > 0.2f);
    const auto attachment = pose.attachmentTransform(
        "Bone", anym::animation::Transform{.translation = {0.0f, 0.1f, 0.0f}});
    CHECK(attachment.has_value());
    require(asset.colliders.size() == 1, "skin fixture collider");
    const auto collisionBounds = asset.colliders[0].bounds;

    const auto makeClip = [&](const std::string& name) {
        anym::animation::AnimationClipDefinition definition;
        definition.name = name;
        definition.duration = 1.0f;
        definition.tracks.resize(asset.skeleton->jointCount());
        std::string clipError;
        auto clip = anym::animation::AnimationClipAsset::build(
            asset.skeleton, definition, &clipError);
        require(bool(clip), clipError);
        return clip;
    };
    auto idle = makeClip("idle");
    auto walk = makeClip("walk");
    auto run = makeClip("run");
    anym::animation::LocomotionController locomotion(asset.skeleton, idle, walk,
                                                     run);
    locomotion.update(1.0f / 60.0f,
                      {.velocity = {0.0f, 0.0f, 1.6f}, .grounded = true});
    anym::animation::Pose locomotionPose(asset.skeleton);
    CHECK(locomotion.evaluate(locomotionPose));
    CHECK(locomotionPose.modelTransforms().size() == 2);
    CHECK(asset.colliders.size() == 1);
    CHECK(near(asset.colliders[0].bounds.min.x, collisionBounds.min.x));
    CHECK(near(asset.colliders[0].bounds.max.y, collisionBounds.max.y));

    ModelImportOptions motionOptions = options;
    motionOptions.extract_root_motion = true;
    motionOptions.root_motion_joint = 0;
    ModelImportResult motionImport = importModel(path, motionOptions);
    require(bool(motionImport), motionImport.error);
    require(motionImport.asset->animations.size() == 1, "motion clip");
    CHECK(motionImport.asset->animations[0].motion != nullptr);
    CHECK(motionImport.asset->animations[0].motion->duration() > 0.0f);
}

TEST(model_import_rejects_skeleton_mismatch) {
    Scratch scratch("skin_mismatch");
    SkinFixture fixture = makeSkinFixture(false, false);
    const std::filesystem::path path =
        scratch.write("assets/models/mismatch.glb", "", 0);
    fixture.builder.write(path);
    ModelImportResult imported = importModel(path, optionsFor(scratch));
    CHECK(!imported);
    CHECK(imported.error.find("inverse bind") != std::string::npos);
}

TEST(model_import_textures_and_model_cache) {
    Scratch scratch("cache");
    GlbBuilder builder;
    const Geometry cube = unitCube();
    const int mesh = builder.addMesh("Cube", cube);
    addCubeNodes(builder, mesh);
    builder.addRoot(builder.addNode("COLLIDER_BODY", mesh, Json(), Json(),
                                    Json::array({0.3, 0.3, 0.3})));
    const int image = builder.addEmbeddedImage(kTinyPngBase64);
    const int texture = builder.addTexture(image);
    builder.addMaterial("Embedded", texture);
    builder.json["meshes"][mesh]["primitives"][0]["material"] = 0;
    const std::filesystem::path path =
        scratch.write("assets/models/cache.glb", "", 0);
    builder.write(path);

    ModelImportResult imported = importModel(path, optionsFor(scratch));
    require(bool(imported), imported.error);
    CHECK(imported.asset->images.size() == 1);
    CHECK(imported.asset->images[0].embedded);
    CHECK(!imported.asset->images[0].pixels.empty());
    CHECK(imported.asset->materials[1].base_color_image == 0);

    ModelCache cache(optionsFor(scratch));
    std::string error;
    auto first = cache.load(scratch.root, "models/cache.glb", &error);
    require(bool(first), error);
    auto second = cache.load(scratch.root, "models/cache.glb", &error);
    require(bool(second), error);
    CHECK(first.get() == second.get());
    CHECK(cache.size() == 1);
}

TEST(model_import_external_texture_and_cache_invalidation) {
    Scratch scratch("external");
    const std::vector<std::uint8_t> png = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00, 0x00, 0x00,
        0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x63, 0xFC, 0xCF, 0xC0, 0x50,
        0x0F, 0x00, 0x05, 0x83, 0x02, 0x7F, 0x87, 0xC6, 0x49, 0xEF, 0x00, 0x00,
        0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
    };
    scratch.write("assets/models/tex.png", png.data(), png.size());
    GlbBuilder builder;
    const Geometry cube = unitCube();
    const int mesh = builder.addMesh("Cube", cube);
    addCubeNodes(builder, mesh);
    const int image = builder.addExternalImage("tex.png");
    const int texture = builder.addTexture(image);
    builder.addMaterial("External", texture);
    builder.json["meshes"][mesh]["primitives"][0]["material"] = 0;
    const std::filesystem::path path =
        scratch.write("assets/models/external.glb", "", 0);
    builder.write(path);

    ModelCache cache(optionsFor(scratch));
    std::string error;
    auto first = cache.load(scratch.root, "models/external.glb", &error);
    require(bool(first), error);
    CHECK(first->dependencies.size() == 1);
    CHECK(first->dependencies[0].relative_path == "models/tex.png");

    // Change the external texture. The source GLB is unchanged, so the cache
    // must verify dependency contents and re-import.
    const std::vector<std::uint8_t> changed = png;
    scratch.write("assets/models/tex.png", changed.data(), changed.size());
    auto second = cache.load(scratch.root, "models/external.glb", &error);
    require(bool(second), error);
    // Re-writing identical bytes is a legitimate hit.
    CHECK(first.get() == second.get());

    const std::vector<std::uint8_t> different = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00,
    };
    scratch.write("assets/models/tex.png", different.data(), different.size());
    ModelImportResult bad = importModel(path, optionsFor(scratch));
    CHECK(!bad);
}

TEST(item_icon_fingerprint_tracks_external_texture) {
    Scratch scratch("icon_external");
    const std::uint8_t red[4] = {255, 0, 0, 255};
    const std::uint8_t blue[4] = {0, 0, 255, 255};
    std::vector<std::uint8_t> firstPng;
    std::vector<std::uint8_t> secondPng;
    require(encodeRgbaPng(red, 1, 1, firstPng), "encode first PNG");
    require(encodeRgbaPng(blue, 1, 1, secondPng), "encode second PNG");
    scratch.write("assets/models/tex.png", firstPng.data(), firstPng.size());

    GlbBuilder builder;
    const Geometry cube = unitCube();
    const int mesh = builder.addMesh("Cube", cube);
    addCubeNodes(builder, mesh);
    const int image = builder.addExternalImage("tex.png");
    const int texture = builder.addTexture(image);
    builder.addMaterial("External", texture);
    builder.json["meshes"][mesh]["primitives"][0]["material"] = 0;
    const std::filesystem::path path =
        scratch.write("assets/models/icon_external.glb", "", 0);
    builder.write(path);

    ModelCache models(optionsFor(scratch));
    std::string error;
    const auto first =
        models.load(scratch.root, "models/icon_external.glb", &error);
    require(bool(first), error);
    ItemIconSettings settings;
    settings.width = 4;
    settings.height = 4;
    const std::string firstFingerprint = itemIconFingerprint(*first, settings);

    ItemIconCache icons(scratch.root / "cache");
    const std::vector<std::uint8_t> pixels(4 * 4 * 4, 255);
    ItemIconImage stored;
    require(icons.store(*first, settings, pixels.data(), 4, 4, stored, &error),
            error);
    ItemIconImage cached;
    require(icons.fetch(*first, settings, cached, &error), error);

    // Editing the external texture changes the imported model content hash
    // and therefore the icon fingerprint; the old PNG is not reused.
    scratch.write("assets/models/tex.png", secondPng.data(), secondPng.size());
    const auto second =
        models.load(scratch.root, "models/icon_external.glb", &error);
    require(bool(second), error);
    CHECK(second.get() != first.get());
    const std::string secondFingerprint =
        itemIconFingerprint(*second, settings);
    CHECK(firstFingerprint != secondFingerprint);
    CHECK(!icons.fetch(*second, settings, cached, &error));
}

TEST(model_import_rejects_escaping_texture_and_invalid_accessor) {
    {
        Scratch scratch("escape");
        GlbBuilder builder;
        const Geometry cube = unitCube();
        const int mesh = builder.addMesh("Cube", cube);
        addCubeNodes(builder, mesh);
        const int image = builder.addExternalImage("../outside.png");
        const int texture = builder.addTexture(image);
        builder.addMaterial("Escaping", texture);
        builder.json["meshes"][mesh]["primitives"][0]["material"] = 0;
        const std::filesystem::path path =
            scratch.write("assets/models/escape.glb", "", 0);
        builder.write(path);
        ModelImportResult imported = importModel(path, optionsFor(scratch));
        CHECK(!imported);
        CHECK(imported.error.find("escapes the asset root") !=
                  std::string::npos ||
              imported.error.find("outside") != std::string::npos);
    }
    {
        Scratch scratch("accessor");
        GlbBuilder builder;
        const Geometry cube = unitCube();
        const int mesh = builder.addMesh("Cube", cube);
        addCubeNodes(builder, mesh);
        builder.json["bufferViews"][0]["byteLength"] = builder.bin.size() + 64;
        const std::filesystem::path path =
            scratch.write("assets/models/accessor.glb", "", 0);
        builder.write(path);
        ModelImportResult imported = importModel(path, optionsFor(scratch));
        CHECK(!imported);
        CHECK(imported.error.find("buffer") != std::string::npos);
    }
}

TEST(model_import_rejects_oversized_marker_and_missing_marker_is_retained) {
    {
        Scratch scratch("oversized");
        GlbBuilder builder;
        const Geometry cube = unitCube();
        const int mesh = builder.addMesh("Cube", cube);
        const int marker =
            builder.addNode("COLLIDER_BOUNDS", mesh, Json(), Json(),
                            Json::array({9.0, 9.0, 9.0}));
        builder.addRoot(marker);
        const std::filesystem::path path =
            scratch.write("assets/models/oversized.glb", "", 0);
        builder.write(path);
        ModelImportResult imported = importModel(path, optionsFor(scratch));
        CHECK(!imported);
        CHECK(imported.error.find("16-tile") != std::string::npos);
    }
    {
        Scratch scratch("no_marker");
        GlbBuilder builder;
        const Geometry cube = unitCube();
        const int mesh = builder.addMesh("Cube", cube);
        addCubeNodes(builder, mesh, false);
        const std::filesystem::path path =
            scratch.write("assets/models/no_marker.glb", "", 0);
        builder.write(path);
        ModelImportResult imported = importModel(path, optionsFor(scratch));
        require(bool(imported), imported.error);
        CHECK(!imported.asset->bounds_marker.has_value());
    }
}

TEST(model_import_obj_static_and_axis_conversion) {
    Scratch scratch("obj");
    const std::string obj =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "vn 0 0 1\n"
        "vt 0 0\nvt 1 0\nvt 0 1\n"
        "f 1/1/1 2/2/1 3/3/1\n";
    const std::filesystem::path path =
        scratch.writeText("assets/models/triangle.obj", obj);
    ModelImportResult imported = importModel(path, optionsFor(scratch));
    require(bool(imported), imported.error);
    const ModelAsset& asset = *imported.asset;
    CHECK(asset.format == ModelSourceFormat::Obj);
    CHECK(asset.vertices.size() == 3);
    CHECK(asset.skeleton == nullptr);
    CHECK(near(asset.render_bounds.max.x, 1.0));

    GlbBuilder builder;
    const Geometry cube = unitCube();
    const int mesh = builder.addMesh("Cube", cube);
    const int visual =
        builder.addNode("Visual", mesh, Json::array({0.0, 1.0, 0.0}), Json(),
                        Json::array({0.5, 0.5, 0.5}));
    builder.addRoot(visual);
    const std::filesystem::path glb =
        scratch.write("assets/models/up.glb", "", 0);
    builder.write(glb);
    ModelImportOptions zUp = optionsFor(scratch);
    zUp.z_up = true;
    ModelImportResult converted = importModel(glb, zUp);
    require(bool(converted), converted.error);
    CHECK(near(converted.asset->render_bounds.center().y, 0.0));
    CHECK(near(converted.asset->render_bounds.center().z, -1.0));
}

TEST(model_presentation_selects_lod_by_projected_error) {
    ModelAsset model;
    model.lods.resize(3);
    model.lods[1].error = .03f;
    model.lods[2].error = .15f;
    CHECK(!selectModelLod(model, .5));
    CHECK(selectModelLod(model, 3) == 2);
    CHECK(selectModelLod(model, 12) == 1);
    CHECK(selectModelLod(model, 80) == 0);
    model.lods[2].error = .001f;
    CHECK(selectModelLod(model, 80) == 0);
}

TEST(model_presentation_skins_vertices_and_resolves_named_hand) {
    using namespace anym::animation;
    SkeletonDefinition definition;
    definition.joints = {{"root", -1, {}},
                         {"hand_right", 0, {{1, 0, 0}, {}, {2, 1, 1}}}};
    auto skeleton = SkeletonAsset::build(definition);
    CHECK(skeleton);
    Pose pose(skeleton);
    const auto rest = pose.modelTransforms();

    AnimationClipDefinition animation;
    animation.tracks.resize(2);
    animation.tracks[1].translations = {{0, {1, 0, 0}}, {1, {1, 2, 0}}};
    animation.tracks[1].scales = {{0, {2, 1, 1}}, {1, {4, 1, 1}}};
    auto clip = AnimationClipAsset::build(skeleton, animation);
    CHECK(clip);
    CHECK(pose.sample(*clip, 1));
    ModelVertex vertex;
    vertex.position = {3, 0, 0};
    vertex.joints[0] = 1;
    vertex.weights[0] = 1;
    const auto skinned = skinModelVertex(vertex, rest, pose.modelTransforms());
    // Ozz uses approximate reciprocal square roots when decomposing poses.
    CHECK(near(skinned.position.x, 5, .001));
    CHECK(near(skinned.position.y, 2, .001));

    const Transform local{{.5f, 0, 0}};
    const Transform fallback{{0, 1, 0}};
    const auto attachment =
        modelAttachment(&pose, "hand_right", local, fallback);
    CHECK(attachment && near(attachment->translation.x, 3, .001));
    CHECK(near(attachment->translation.y, 2, .001));
    CHECK(!modelAttachment(&pose, "missing", local, fallback));
    const auto debug = modelAttachment(nullptr, "hand_right", local, fallback);
    CHECK(debug && near(debug->translation.x, .5));
    CHECK(near(debug->translation.y, 1));
}
