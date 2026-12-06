#include "render/item_icon.hpp"

#include <bimg/bimg.h>
#include <bimg/decode.h>
#include <bx/math.h>
#include <bx/readerwriter.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "serialization/file_io.hpp"
#include "utils/sha256.hpp"

namespace anym::render {
namespace {

Vec3d add(const Vec3d& a, const Vec3d& b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3d subtract(const Vec3d& a, const Vec3d& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3d multiply(const Vec3d& value, double scale) {
    return {value.x * scale, value.y * scale, value.z * scale};
}

double dot(const Vec3d& a, const Vec3d& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3d cross(const Vec3d& a, const Vec3d& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

double length(const Vec3d& value) { return std::sqrt(dot(value, value)); }

Vec3d normalize(const Vec3d& value, const Vec3d& fallback) {
    const double valueLength = length(value);
    if (!(valueLength > 1e-12)) return fallback;
    return multiply(value, 1.0 / valueLength);
}

bx::Vec3 toBx(const Vec3d& value) {
    return {static_cast<float>(value.x), static_cast<float>(value.y),
            static_cast<float>(value.z)};
}

bool validFingerprint(std::string_view fingerprint) {
    if (fingerprint.size() != 64) return false;
    for (char c : fingerprint) {
        const bool digit = c >= '0' && c <= '9';
        const bool lower = c >= 'a' && c <= 'f';
        if (!digit && !lower) return false;
    }
    return true;
}

bool readPng(const std::filesystem::path& path, std::vector<std::uint8_t>& png,
             std::string* error) {
    try {
        const Bytes bytes = FileIO::readBytes(path);
        if (bytes.empty()) {
            if (error) *error = "empty icon PNG";
            return false;
        }
        png.resize(bytes.size());
        std::memcpy(png.data(), bytes.data(), bytes.size());
        return true;
    } catch (const std::exception& failure) {
        if (error) *error = failure.what();
        return false;
    }
}

bool decodePng(const std::vector<std::uint8_t>& png, ItemIconImage& image,
               std::string* error) {
    static const std::uint8_t signature[8] = {0x89, 0x50, 0x4E, 0x47,
                                              0x0D, 0x0A, 0x1A, 0x0A};
    if (png.size() < 24 ||
        std::memcmp(png.data(), signature, sizeof(signature)) != 0 ||
        std::memcmp(png.data() + 12, "IHDR", 4) != 0) {
        if (error) *error = "not a PNG file";
        return false;
    }
    const auto bigEndian32 = [&](std::size_t offset) {
        return (std::uint32_t(png[offset]) << 24) |
               (std::uint32_t(png[offset + 1]) << 16) |
               (std::uint32_t(png[offset + 2]) << 8) |
               std::uint32_t(png[offset + 3]);
    };
    if (bigEndian32(16) == 0 || bigEndian32(20) == 0 ||
        bigEndian32(16) > 4096 || bigEndian32(20) > 4096) {
        if (error) *error = "PNG has an unsupported size";
        return false;
    }
    bx::DefaultAllocator allocator;
    bx::Error bxError;
    bimg::ImageContainer* parsed = bimg::imageParse(
        &allocator, png.data(), static_cast<std::uint32_t>(png.size()),
        bimg::TextureFormat::RGBA8, &bxError);
    if (!parsed || !bxError.isOk()) {
        if (parsed) bimg::imageFree(parsed);
        if (error) *error = "cannot decode PNG";
        return false;
    }
    const std::uint64_t bytes =
        std::uint64_t(parsed->m_width) * parsed->m_height * 4u;
    if (!parsed->m_data || parsed->m_format != bimg::TextureFormat::RGBA8 ||
        parsed->m_width == 0 || parsed->m_height == 0 ||
        parsed->m_size < bytes || bytes > (1u << 28)) {
        bimg::imageFree(parsed);
        if (error) *error = "PNG has an unsupported size";
        return false;
    }
    image.width = parsed->m_width;
    image.height = parsed->m_height;
    image.rgba.resize(static_cast<std::size_t>(bytes));
    std::memcpy(image.rgba.data(), parsed->m_data, image.rgba.size());
    bimg::imageFree(parsed);
    return true;
}

}  // namespace

bool decodeRgbaPng(const std::vector<std::uint8_t>& png, ItemIconImage& image,
                   std::string* error) {
    return decodePng(png, image, error);
}

ItemIconView itemIconView(const ModelBounds& renderBounds,
                          const ItemIconSettings& settings,
                          bool homogeneousDepth) {
    ItemIconView result;
    if (!isValid(renderBounds) || settings.width == 0 || settings.height == 0 ||
        !std::isfinite(settings.yaw) || !std::isfinite(settings.pitch) ||
        !std::isfinite(settings.margin) || !(settings.margin > 0.0)) {
        return result;
    }

    result.center = renderBounds.center();
    const double cosPitch = std::cos(settings.pitch);
    const Vec3d towardsEye =
        normalize({cosPitch * std::sin(settings.yaw), std::sin(settings.pitch),
                   cosPitch * std::cos(settings.yaw)},
                  {0.0, 0.0, 1.0});
    const Vec3d forward = multiply(towardsEye, -1.0);
    Vec3d worldUp{0.0, 1.0, 0.0};
    if (std::abs(dot(forward, worldUp)) > 0.999) worldUp = {0.0, 0.0, 1.0};
    const Vec3d right = normalize(cross(forward, worldUp), {1.0, 0.0, 0.0});
    const Vec3d up = normalize(cross(right, forward), worldUp);
    result.up = up;

    const Vec3d corners[8] = {
        {renderBounds.min.x, renderBounds.min.y, renderBounds.min.z},
        {renderBounds.max.x, renderBounds.min.y, renderBounds.min.z},
        {renderBounds.min.x, renderBounds.max.y, renderBounds.min.z},
        {renderBounds.max.x, renderBounds.max.y, renderBounds.min.z},
        {renderBounds.min.x, renderBounds.min.y, renderBounds.max.z},
        {renderBounds.max.x, renderBounds.min.y, renderBounds.max.z},
        {renderBounds.min.x, renderBounds.max.y, renderBounds.max.z},
        {renderBounds.max.x, renderBounds.max.y, renderBounds.max.z},
    };

    double maxRight = 0.0;
    double maxUp = 0.0;
    double maxForward = 0.0;
    for (const Vec3d& corner : corners) {
        const Vec3d offset = subtract(corner, result.center);
        maxRight = std::max(maxRight, std::abs(dot(offset, right)));
        maxUp = std::max(maxUp, std::abs(dot(offset, up)));
        maxForward = std::max(maxForward, std::abs(dot(offset, forward)));
    }
    if (!(maxRight > 0.0)) maxRight = renderBounds.extentX() * 0.5;
    if (!(maxUp > 0.0)) maxUp = renderBounds.extentY() * 0.5;
    if (!(maxForward > 0.0)) maxForward = renderBounds.extentZ() * 0.5;

    double halfWidth = maxRight * settings.margin;
    double halfHeight = maxUp * settings.margin;
    const double aspect = double(settings.width) / double(settings.height);
    if (aspect >= 1.0)
        halfHeight = std::max(halfHeight, halfWidth / aspect);
    else
        halfWidth = std::max(halfWidth, halfHeight * aspect);
    if (!(halfWidth > 1e-6)) halfWidth = 0.5;
    if (!(halfHeight > 1e-6)) halfHeight = 0.5;

    result.valid = true;
    result.halfWidth = halfWidth;
    result.halfHeight = halfHeight;
    const double distance =
        maxForward + std::max(halfWidth, halfHeight) * 2.0 + 1.0;
    result.eye = add(result.center, multiply(towardsEye, distance));
    result.nearPlane = std::max(0.01, distance - maxForward - 1.0);
    result.farPlane = distance + maxForward + 1.0;

    bx::mtxLookAt(result.view.data(), toBx(result.eye), toBx(result.center),
                  toBx(result.up));
    bx::mtxOrtho(result.projection.data(), static_cast<float>(-halfWidth),
                 static_cast<float>(halfWidth), static_cast<float>(-halfHeight),
                 static_cast<float>(halfHeight),
                 static_cast<float>(result.nearPlane),
                 static_cast<float>(result.farPlane), 0.0f, homogeneousDepth);
    return result;
}

std::string itemIconFingerprint(const ModelAsset& model,
                                const ItemIconSettings& settings,
                                int pipelineVersion) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << "item-icon;" << pipelineVersion << ';' << ItemIconCacheFormatVersion
         << ";model=" << model.content_hash << ";size=" << settings.width << 'x'
         << settings.height << ";yaw=" << std::setprecision(17) << settings.yaw
         << ";pitch=" << settings.pitch << ";margin=" << settings.margin
         << ";light=" << settings.key_light[0] << ',' << settings.key_light[1]
         << ',' << settings.key_light[2] << ";ambient=" << settings.ambient
         << ";fill=" << settings.fill;
    return anym::sha256::hexDigest(text.str());
}

ItemIconSourceKind classifyItemIconSource(std::string_view icon) {
    if (icon.empty()) return ItemIconSourceKind::Generated;
    if (icon.find('/') != std::string_view::npos)
        return ItemIconSourceKind::ExplicitPath;
    return ItemIconSourceKind::ExplicitKey;
}

ItemIconCache::ItemIconCache(std::filesystem::path directory)
    : directory_(directory.empty()
                     ? std::filesystem::path("cache") / "item_icons"
                     : std::move(directory)) {}

std::filesystem::path ItemIconCache::pngPath(
    std::string_view fingerprint) const {
    return directory_ / (std::string(fingerprint) + ".png");
}

std::filesystem::path ItemIconCache::metadataPath(
    std::string_view fingerprint) const {
    return directory_ / (std::string(fingerprint) + ".json");
}

bool ItemIconCache::fetch(const ModelAsset& model,
                          const ItemIconSettings& settings,
                          ItemIconImage& image, std::string* error) const {
    return fetchFingerprint(itemIconFingerprint(model, settings), image, error);
}

bool ItemIconCache::fetchFingerprint(std::string_view fingerprint,
                                     ItemIconImage& image,
                                     std::string* error) const {
    if (error) error->clear();
    image = {};
    if (!validFingerprint(fingerprint)) {
        if (error) *error = "invalid icon fingerprint";
        return false;
    }

    std::vector<std::uint8_t> png;
    if (!readPng(pngPath(fingerprint), png, error)) return false;

    Json metadata;
    try {
        const Bytes bytes = FileIO::readBytes(metadataPath(fingerprint));
        if (bytes.empty()) throw std::runtime_error("empty icon metadata");
        metadata = Json::parse(
            reinterpret_cast<const char*>(bytes.data()),
            reinterpret_cast<const char*>(bytes.data()) + bytes.size());
    } catch (const std::exception& failure) {
        if (error) *error = failure.what();
        return false;
    }

    try {
        if (metadata.at("version").get<int>() != ItemIconCacheFormatVersion)
            throw std::runtime_error("unsupported icon cache version");
        if (metadata.at("pipeline").get<int>() != ItemIconPipelineVersion)
            throw std::runtime_error("unsupported icon pipeline version");
        if (metadata.at("fingerprint").get<std::string>() != fingerprint)
            throw std::runtime_error("icon fingerprint mismatch");
        const auto width = metadata.at("width").get<std::uint32_t>();
        const auto height = metadata.at("height").get<std::uint32_t>();
        const auto bytes = metadata.at("png_bytes").get<std::uint64_t>();
        const auto imageHash = metadata.at("image_sha256").get<std::string>();
        if (width == 0 || height == 0 || bytes != png.size())
            throw std::runtime_error("icon cache size mismatch");
        if (anym::sha256::hexDigest(std::string_view(
                reinterpret_cast<const char*>(png.data()), png.size())) !=
            imageHash)
            throw std::runtime_error("icon cache PNG hash mismatch");
        if (!decodeRgbaPng(png, image, error)) return false;
        if (image.width != width || image.height != height)
            throw std::runtime_error("icon cache PNG dimensions mismatch");
    } catch (const std::exception& failure) {
        if (error) *error = failure.what();
        image = {};
        return false;
    }
    return true;
}

bool ItemIconCache::store(const ModelAsset& model,
                          const ItemIconSettings& settings,
                          const std::uint8_t* rgba, std::uint32_t width,
                          std::uint32_t height, ItemIconImage& image,
                          std::string* error) {
    return storeFingerprint(itemIconFingerprint(model, settings), model,
                            settings, rgba, width, height, image, error);
}

bool ItemIconCache::storeFingerprint(std::string_view fingerprint,
                                     const ModelAsset& model,
                                     const ItemIconSettings& settings,
                                     const std::uint8_t* rgba,
                                     std::uint32_t width, std::uint32_t height,
                                     ItemIconImage& image, std::string* error) {
    if (error) error->clear();
    if (!validFingerprint(fingerprint)) {
        if (error) *error = "invalid icon fingerprint";
        return false;
    }
    if (!rgba || width == 0 || height == 0 || width > 4096 || height > 4096) {
        if (error) *error = "invalid icon image dimensions";
        return false;
    }

    std::vector<std::uint8_t> png;
    if (!encodeRgbaPng(rgba, width, height, png, error)) return false;
    const std::string imageHash = anym::sha256::hexDigest(std::string_view(
        reinterpret_cast<const char*>(png.data()), png.size()));

    try {
        FileIO::writeBytesAtomic(
            pngPath(fingerprint),
            ByteView(reinterpret_cast<const std::byte*>(png.data()),
                     png.size()));
        Json metadata{
            {"version", ItemIconCacheFormatVersion},
            {"fingerprint", std::string(fingerprint)},
            {"model_content_hash", model.content_hash},
            {"source", model.source_path},
            {"width", width},
            {"height", height},
            {"yaw", settings.yaw},
            {"pitch", settings.pitch},
            {"margin", settings.margin},
            {"key_light", settings.key_light},
            {"ambient", settings.ambient},
            {"fill", settings.fill},
            {"pipeline", ItemIconPipelineVersion},
            {"png_bytes", png.size()},
            {"image_sha256", imageHash},
        };
        FileIO::writeJsonAtomic(metadataPath(fingerprint), metadata);
    } catch (const std::exception& failure) {
        if (error) *error = failure.what();
        return false;
    }

    image.width = width;
    image.height = height;
    image.rgba.assign(rgba, rgba + std::size_t(width) * height * 4);
    return true;
}

bool encodeRgbaPng(const std::uint8_t* rgba, std::uint32_t width,
                   std::uint32_t height, std::vector<std::uint8_t>& png,
                   std::string* error) {
    png.clear();
    if (!rgba || width == 0 || height == 0 || width > 4096 || height > 4096) {
        if (error) *error = "invalid icon image dimensions";
        return false;
    }
    bx::DefaultAllocator allocator;
    bx::MemoryBlock block(&allocator);
    bx::MemoryWriter writer(&block);
    bx::Error bxError;
    const int32_t written =
        bimg::imageWritePng(&writer, width, height, width * 4, rgba,
                            bimg::TextureFormat::RGBA8, false, &bxError);
    if (written <= 0 || !bxError.isOk()) {
        if (error) *error = "cannot encode icon PNG";
        return false;
    }
    const auto* data = static_cast<const std::uint8_t*>(block.more(0));
    if (!data || std::size_t(written) > block.getSize()) {
        if (error) *error = "empty encoded icon PNG";
        return false;
    }
    png.assign(data, data + std::size_t(written));
    return true;
}

}  // namespace anym::render
