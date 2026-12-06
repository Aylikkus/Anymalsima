#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "render/item_icon.hpp"
#include "test.hpp"
#include "utils/sha256.hpp"

using namespace anym::render;

namespace {

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("item_icon_" + std::string(name));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
    }
    ~Scratch() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    std::filesystem::path root;
};

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

bool near(double a, double b, double epsilon = 1e-4) {
    return std::abs(a - b) <= epsilon;
}

ModelAsset modelAsset(std::string hash = "model-hash") {
    ModelAsset model;
    model.content_hash = std::move(hash);
    model.source_path = "assets/models/items/fixture.glb";
    model.render_bounds.min = {-0.5, 0.0, -0.25};
    model.render_bounds.max = {0.5, 2.0, 0.25};
    return model;
}

std::array<float, 4> multiply(const std::array<float, 16>& matrix,
                              const std::array<float, 4>& point) {
    return {
        matrix[0] * point[0] + matrix[4] * point[1] + matrix[8] * point[2] +
            matrix[12] * point[3],
        matrix[1] * point[0] + matrix[5] * point[1] + matrix[9] * point[2] +
            matrix[13] * point[3],
        matrix[2] * point[0] + matrix[6] * point[1] + matrix[10] * point[2] +
            matrix[14] * point[3],
        matrix[3] * point[0] + matrix[7] * point[1] + matrix[11] * point[2] +
            matrix[15] * point[3],
    };
}

std::vector<std::uint8_t> testPixels(std::uint32_t width,
                                     std::uint32_t height) {
    std::vector<std::uint8_t> pixels(std::size_t(width) * height * 4);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::size_t index = (std::size_t(y) * width + x) * 4;
            pixels[index] = std::uint8_t(x * 17);
            pixels[index + 1] = std::uint8_t(y * 29);
            pixels[index + 2] = std::uint8_t(x + y);
            pixels[index + 3] = 255;
        }
    }
    return pixels;
}

bool fileExists(const std::filesystem::path& path) {
    return std::filesystem::exists(path);
}

std::string readText(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
}

void writeText(const std::filesystem::path& path, std::string_view text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(text.data(), std::streamsize(text.size()));
}

void writeBytes(const std::filesystem::path& path,
                const std::vector<std::uint8_t>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 std::streamsize(bytes.size()));
}

}  // namespace

TEST(item_icon_sha256_known_vectors) {
    EQUAL(anym::sha256::hexDigest(""),
          std::string("e3b0c44298fc1c149afbf4c8996fb924"
                      "27ae41e4649b934ca495991b7852b855"),
          "empty SHA-256");
    EQUAL(anym::sha256::hexDigest("abc"),
          std::string("ba7816bf8f01cfea414140de5dae2223"
                      "b00361a396177a9cb410ff61f20015ad"),
          "abc SHA-256");
}

TEST(item_icon_camera_fits_visible_bounds) {
    ModelAsset model = modelAsset();
    ItemIconSettings settings;
    const ItemIconView view = itemIconView(model.render_bounds, settings, true);
    CHECK(view.valid);
    CHECK(view.halfWidth > 0.0);
    CHECK(view.halfHeight > 0.0);
    CHECK(view.eye.y > view.center.y);

    const Vec3d corners[8] = {
        {model.render_bounds.min.x, model.render_bounds.min.y,
         model.render_bounds.min.z},
        {model.render_bounds.max.x, model.render_bounds.min.y,
         model.render_bounds.min.z},
        {model.render_bounds.min.x, model.render_bounds.max.y,
         model.render_bounds.min.z},
        {model.render_bounds.max.x, model.render_bounds.max.y,
         model.render_bounds.min.z},
        {model.render_bounds.min.x, model.render_bounds.min.y,
         model.render_bounds.max.z},
        {model.render_bounds.max.x, model.render_bounds.min.y,
         model.render_bounds.max.z},
        {model.render_bounds.min.x, model.render_bounds.max.y,
         model.render_bounds.max.z},
        {model.render_bounds.max.x, model.render_bounds.max.y,
         model.render_bounds.max.z},
    };
    double maxX = 0.0;
    double maxY = 0.0;
    for (const Vec3d& corner : corners) {
        const std::array<float, 4> eyePoint =
            multiply(view.view,
                     {float(corner.x), float(corner.y), float(corner.z), 1.0f});
        const std::array<float, 4> clip = multiply(view.projection, eyePoint);
        CHECK(clip[3] > 0.0f);
        const double x = clip[0] / clip[3];
        const double y = clip[1] / clip[3];
        CHECK(x >= -1.0001 && x <= 1.0001);
        CHECK(y >= -1.0001 && y <= 1.0001);
        maxX = std::max(maxX, std::abs(x));
        maxY = std::max(maxY, std::abs(y));
    }
    CHECK(std::max(maxX, maxY) > 0.75);
    CHECK(near(view.center.x, 0.0));
    CHECK(near(view.center.y, 1.0));
    CHECK(near(view.center.z, 0.0));

    // Degenerate settings fail closed instead of producing a NaN view.
    ItemIconSettings invalid = settings;
    invalid.width = 0;
    const ItemIconView broken =
        itemIconView(model.render_bounds, invalid, true);
    CHECK(!broken.valid);
    CHECK(broken.halfWidth == 1.0);
}

TEST(item_icon_fingerprint_is_stable_and_invalidates) {
    ModelAsset model = modelAsset("content-a");
    ItemIconSettings settings;
    const std::string first = itemIconFingerprint(model, settings);
    CHECK(first.size() == 64);
    EQUAL(itemIconFingerprint(model, settings), first,
          "identical input fingerprint");

    model.content_hash = "content-b";
    const std::string second = itemIconFingerprint(model, settings);
    CHECK(first != second);
    model.content_hash = "content-a";

    ItemIconSettings changed = settings;
    changed.width = 256;
    CHECK(itemIconFingerprint(model, changed) != first);
    changed = settings;
    changed.pitch += 0.01;
    CHECK(itemIconFingerprint(model, changed) != first);
    changed = settings;
    changed.key_light[0] += 0.01;
    CHECK(itemIconFingerprint(model, changed) != first);
    CHECK(itemIconFingerprint(model, settings, ItemIconPipelineVersion + 1) !=
          first);

    // Content addressing: moving or renaming the same imported bytes keeps
    // the icon entry; the content hash (source + every external dependency)
    // is what invalidates an edited asset or texture.
    ModelAsset moved = model;
    moved.source_path = "assets/models/items/moved.glb";
    EQUAL(itemIconFingerprint(moved, settings), first,
          "same content in a renamed file");
}

TEST(item_icon_cache_roundtrip_and_reuse) {
    Scratch scratch("roundtrip");
    ItemIconCache cache(scratch.root / "cache");
    ModelAsset model = modelAsset();
    ItemIconSettings settings;
    settings.width = 4;
    settings.height = 4;
    const std::vector<std::uint8_t> pixels = testPixels(4, 4);

    ItemIconImage stored;
    std::string error;
    require(cache.store(model, settings, pixels.data(), 4, 4, stored, &error),
            error);
    const std::string fingerprint = itemIconFingerprint(model, settings);
    CHECK(fileExists(cache.pngPath(fingerprint)));
    CHECK(fileExists(cache.metadataPath(fingerprint)));
    CHECK(!fileExists(cache.pngPath(fingerprint).string() + ".tmp"));
    CHECK(!fileExists(cache.metadataPath(fingerprint).string() + ".tmp"));
    EQUAL(stored.width, 4u, "stored width");
    EQUAL(stored.height, 4u, "stored height");
    CHECK(stored.rgba == pixels);

    const std::string metadata = readText(cache.metadataPath(fingerprint));
    CHECK(metadata.find("image_sha256") != std::string::npos);
    CHECK(metadata.find(fingerprint) != std::string::npos);

    ItemIconImage first;
    require(cache.fetch(model, settings, first, &error), error);
    EQUAL(first.width, 4u, "fetched width");
    EQUAL(first.height, 4u, "fetched height");
    CHECK(first.rgba == pixels);

    // A second request is served by the cache; no capture is implied.
    ItemIconImage second;
    require(cache.fetch(model, settings, second, &error), error);
    CHECK(second.rgba == pixels);

    // A changed model content hash or camera produces a different entry.
    model.content_hash = "other-model";
    ItemIconImage other;
    CHECK(!cache.fetch(model, settings, other, &error));
    ItemIconSettings otherSettings = settings;
    otherSettings.yaw += 0.2;
    CHECK(!cache.fetch(ModelAsset(modelAsset()), otherSettings, other, &error));
}

TEST(item_icon_cache_rejects_corrupt_and_partial_entries) {
    Scratch scratch("corrupt");
    ItemIconCache cache(scratch.root / "cache");
    ModelAsset model = modelAsset();
    ItemIconSettings settings;
    settings.width = 4;
    settings.height = 4;
    const std::vector<std::uint8_t> pixels = testPixels(4, 4);
    std::string error;
    ItemIconImage image;
    require(cache.store(model, settings, pixels.data(), 4, 4, image, &error),
            error);
    const std::string fingerprint = itemIconFingerprint(model, settings);
    const auto pngPath = cache.pngPath(fingerprint);
    const auto metaPath = cache.metadataPath(fingerprint);
    const std::vector<std::uint8_t> original = [&] {
        std::ifstream input(pngPath, std::ios::binary);
        return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input),
                                         std::istreambuf_iterator<char>());
    }();

    std::vector<std::uint8_t> corrupt = original;
    corrupt[corrupt.size() / 2] ^= 0x40;
    writeBytes(pngPath, corrupt);
    CHECK(!cache.fetch(model, settings, image, &error));

    writeBytes(pngPath, original);
    writeText(metaPath, "{not json");
    CHECK(!cache.fetch(model, settings, image, &error));

    writeText(metaPath, "{}");
    CHECK(!cache.fetch(model, settings, image, &error));

    // A PNG without its sidecar is an orphan, never a valid entry.
    std::filesystem::remove(metaPath);
    CHECK(!cache.fetch(model, settings, image, &error));

    // Rebuilding publishes both files again.
    require(cache.store(model, settings, pixels.data(), 4, 4, image, &error),
            error);
    require(cache.fetch(model, settings, image, &error), error);
    CHECK(image.rgba == pixels);
}

TEST(item_icon_explicit_sources_bypass_generation) {
    CHECK(classifyItemIconSource("") == ItemIconSourceKind::Generated);
    CHECK(classifyItemIconSource("items.raw_berries") ==
          ItemIconSourceKind::ExplicitKey);
    CHECK(classifyItemIconSource("textures/items/raw_berries.png") ==
          ItemIconSourceKind::ExplicitPath);

    Scratch scratch("explicit");
    ItemIconCache cache(scratch.root / "cache");
    // Explicit PNGs never consult the generated cache; a missing cache
    // directory stays absent.
    CHECK(!std::filesystem::exists(cache.directory()));
}
