#include "render/model_import.hpp"

#include <meshoptimizer.h>
#include <tiny_gltf.h>
#include <tiny_obj_loader.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "serialization/file_io.hpp"
#include "utils/stable_hash.hpp"

namespace anym::render {
namespace {

struct ImportFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(const std::string& message) {
    throw ImportFailure(message);
}

bool finite(double value) { return std::isfinite(value); }

bool finite(const Vec3& value) {
    return finite(value.x) && finite(value.y) && finite(value.z);
}

bool finite(const Vec3d& value) {
    return finite(value.x) && finite(value.y) && finite(value.z);
}

bool finite(const animation::Quat& value) {
    return finite(value.x) && finite(value.y) && finite(value.z) &&
           finite(value.w);
}

bool finite(const animation::Transform& value) {
    return finite(value.translation) && finite(value.rotation) &&
           finite(value.scale);
}

// Column-major 4x4 matrix, matching glTF and bgfx conventions.
using Mat4 = std::array<double, 16>;

Mat4 identityMatrix() {
    Mat4 result{};
    result[0] = result[5] = result[10] = result[15] = 1.0;
    return result;
}

Mat4 multiply(const Mat4& a, const Mat4& b) {
    Mat4 result{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k)
                sum += a[static_cast<std::size_t>(k * 4 + row)] *
                       b[static_cast<std::size_t>(column * 4 + k)];
            result[static_cast<std::size_t>(column * 4 + row)] = sum;
        }
    }
    return result;
}

bool invertAffine(const Mat4& matrix, Mat4& result) {
    const double a = matrix[0], b = matrix[4], c = matrix[8];
    const double d = matrix[1], e = matrix[5], f = matrix[9];
    const double g = matrix[2], h = matrix[6], i = matrix[10];
    const double determinant =
        a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12)
        return false;
    const double inverse = 1.0 / determinant;
    result = identityMatrix();
    result[0] = (e * i - f * h) * inverse;
    result[4] = (c * h - b * i) * inverse;
    result[8] = (b * f - c * e) * inverse;
    result[1] = (f * g - d * i) * inverse;
    result[5] = (a * i - c * g) * inverse;
    result[9] = (c * d - a * f) * inverse;
    result[2] = (d * h - e * g) * inverse;
    result[6] = (b * g - a * h) * inverse;
    result[10] = (a * e - b * d) * inverse;
    const double tx = matrix[12];
    const double ty = matrix[13];
    const double tz = matrix[14];
    result[12] = -(result[0] * tx + result[4] * ty + result[8] * tz);
    result[13] = -(result[1] * tx + result[5] * ty + result[9] * tz);
    result[14] = -(result[2] * tx + result[6] * ty + result[10] * tz);
    return true;
}

Vec3d transformPoint(const Mat4& matrix, const Vec3d& point) {
    return {
        matrix[0] * point.x + matrix[4] * point.y + matrix[8] * point.z +
            matrix[12],
        matrix[1] * point.x + matrix[5] * point.y + matrix[9] * point.z +
            matrix[13],
        matrix[2] * point.x + matrix[6] * point.y + matrix[10] * point.z +
            matrix[14],
    };
}

Vec3d transformDirection(const Mat4& matrix, const Vec3d& direction) {
    return {
        matrix[0] * direction.x + matrix[4] * direction.y +
            matrix[8] * direction.z,
        matrix[1] * direction.x + matrix[5] * direction.y +
            matrix[9] * direction.z,
        matrix[2] * direction.x + matrix[6] * direction.y +
            matrix[10] * direction.z,
    };
}

Vec3d normalizedOr(const Vec3d& value, const Vec3d& fallback) {
    const double lengthSquared =
        value.x * value.x + value.y * value.y + value.z * value.z;
    if (!(lengthSquared > 1e-24)) return fallback;
    const double inverse = 1.0 / std::sqrt(lengthSquared);
    return {value.x * inverse, value.y * inverse, value.z * inverse};
}

double dot(const Vec3d& a, const Vec3d& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3d cross(const Vec3d& a, const Vec3d& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

Vec3d subtract(const Vec3d& a, const Vec3d& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3d scale(const Vec3d& value, double factor) {
    return {value.x * factor, value.y * factor, value.z * factor};
}

Mat4 fromQuaternion(double x, double y, double z, double w) {
    const double length = std::sqrt(x * x + y * y + z * z + w * w);
    if (!(length > 1e-12)) return identityMatrix();
    const double inverse = 1.0 / length;
    x *= inverse;
    y *= inverse;
    z *= inverse;
    w *= inverse;
    Mat4 result = identityMatrix();
    result[0] = 1.0 - 2.0 * (y * y + z * z);
    result[1] = 2.0 * (x * y + z * w);
    result[2] = 2.0 * (x * z - y * w);
    result[4] = 2.0 * (x * y - z * w);
    result[5] = 1.0 - 2.0 * (x * x + z * z);
    result[6] = 2.0 * (y * z + x * w);
    result[8] = 2.0 * (x * z + y * w);
    result[9] = 2.0 * (y * z - x * w);
    result[10] = 1.0 - 2.0 * (x * x + y * y);
    return result;
}

Mat4 fromTransform(const animation::Transform& transform) {
    Mat4 result = fromQuaternion(transform.rotation.x, transform.rotation.y,
                                 transform.rotation.z, transform.rotation.w);
    for (int column = 0; column < 3; ++column) {
        const double scaleValue = column == 0   ? transform.scale.x
                                  : column == 1 ? transform.scale.y
                                                : transform.scale.z;
        for (int row = 0; row < 3; ++row)
            result[static_cast<std::size_t>(column * 4 + row)] *= scaleValue;
    }
    result[12] = transform.translation.x;
    result[13] = transform.translation.y;
    result[14] = transform.translation.z;
    return result;
}

animation::Transform decompose(const Mat4& matrix) {
    animation::Transform result;
    result.translation = {static_cast<float>(matrix[12]),
                          static_cast<float>(matrix[13]),
                          static_cast<float>(matrix[14])};
    Vec3d x{matrix[0], matrix[1], matrix[2]};
    Vec3d y{matrix[4], matrix[5], matrix[6]};
    Vec3d z{matrix[8], matrix[9], matrix[10]};
    const double sx = std::sqrt(dot(x, x));
    const double sy = std::sqrt(dot(y, y));
    const double sz = std::sqrt(dot(z, z));
    if (!(sx > 1e-9) || !(sy > 1e-9) || !(sz > 1e-9))
        fail("node transform has a degenerate scale");
    const double determinant = dot(x, cross(y, z));
    if (!(determinant > 0.0)) fail("mirrored node transforms are unsupported");
    result.scale = {static_cast<float>(sx), static_cast<float>(sy),
                    static_cast<float>(sz)};
    x = scale(x, 1.0 / sx);
    y = scale(y, 1.0 / sy);
    z = scale(z, 1.0 / sz);
    const double trace = x.x + y.y + z.z;
    double qx = 0.0, qy = 0.0, qz = 0.0, qw = 1.0;
    if (trace > 0.0) {
        const double s = std::sqrt(trace + 1.0) * 2.0;
        qw = 0.25 * s;
        qx = (y.z - z.y) / s;
        qy = (z.x - x.z) / s;
        qz = (x.y - y.x) / s;
    } else if (x.x > y.y && x.x > z.z) {
        const double s = std::sqrt(1.0 + x.x - y.y - z.z) * 2.0;
        qw = (y.z - z.y) / s;
        qx = 0.25 * s;
        qy = (y.x + x.y) / s;
        qz = (z.x + x.z) / s;
    } else if (y.y > z.z) {
        const double s = std::sqrt(1.0 + y.y - x.x - z.z) * 2.0;
        qw = (z.x - x.z) / s;
        qx = (y.x + x.y) / s;
        qy = 0.25 * s;
        qz = (z.y + y.z) / s;
    } else {
        const double s = std::sqrt(1.0 + z.z - x.x - y.y) * 2.0;
        qw = (x.y - y.x) / s;
        qx = (z.x + x.z) / s;
        qy = (z.y + y.z) / s;
        qz = 0.25 * s;
    }
    result.rotation =
        animation::normalized({static_cast<float>(qx), static_cast<float>(qy),
                               static_cast<float>(qz), static_cast<float>(qw)});
    if (!finite(result)) fail("node transform is not finite");
    return result;
}

struct CoordinateConversion {
    Mat4 forward = identityMatrix();
    Mat4 inverse = identityMatrix();

    Vec3d point(const Vec3d& value) const {
        return transformPoint(forward, value);
    }

    Vec3d direction(const Vec3d& value) const {
        return normalizedOr(transformDirection(forward, value),
                            {0.0, 1.0, 0.0});
    }

    animation::Transform local(const animation::Transform& value) const {
        const Mat4 converted =
            multiply(forward, multiply(fromTransform(value), inverse));
        return decompose(converted);
    }
};

CoordinateConversion makeConversion(const ModelImportOptions& options) {
    if (!(std::isfinite(options.unit_scale) && options.unit_scale > 1e-9))
        fail("unit scale must be finite and positive");
    CoordinateConversion conversion;
    if (!options.z_up && options.unit_scale == 1.0) return conversion;
    const double s = options.unit_scale;
    Mat4 forward{};
    Mat4 inverse{};
    if (options.z_up) {
        // (x, y, z) -> (x, z, -y)
        forward[0] = s;
        forward[6] = -s;
        forward[9] = s;
        forward[15] = 1.0;
        inverse[0] = 1.0 / s;
        inverse[5] = -1.0 / s;
        inverse[10] = 1.0 / s;
        inverse[15] = 1.0;
    } else {
        forward[0] = forward[5] = forward[10] = s;
        forward[15] = 1.0;
        inverse[0] = inverse[5] = inverse[10] = 1.0 / s;
        inverse[15] = 1.0;
    }
    conversion.forward = forward;
    conversion.inverse = inverse;
    return conversion;
}

Mat4 nodeLocalMatrix(const tinygltf::Node& node) {
    const bool hasMatrix = !node.matrix.empty();
    const bool hasTrs = !node.translation.empty() || !node.rotation.empty() ||
                        !node.scale.empty();
    if (hasMatrix && hasTrs)
        fail("node '" + node.name +
             "' defines both a matrix and TRS transforms");
    if (hasMatrix) {
        if (node.matrix.size() != 16)
            fail("node '" + node.name + "' has an invalid matrix");
        Mat4 result{};
        for (std::size_t i = 0; i < 16; ++i) {
            result[i] = node.matrix[i];
            if (!finite(result[i]))
                fail("node '" + node.name + "' has a non-finite matrix");
        }
        return result;
    }
    animation::Transform transform;
    if (!node.translation.empty()) {
        if (node.translation.size() != 3)
            fail("node '" + node.name + "' has an invalid translation");
        transform.translation = {static_cast<float>(node.translation[0]),
                                 static_cast<float>(node.translation[1]),
                                 static_cast<float>(node.translation[2])};
    }
    if (!node.rotation.empty()) {
        if (node.rotation.size() != 4)
            fail("node '" + node.name + "' has an invalid rotation");
        transform.rotation = {static_cast<float>(node.rotation[0]),
                              static_cast<float>(node.rotation[1]),
                              static_cast<float>(node.rotation[2]),
                              static_cast<float>(node.rotation[3])};
    }
    if (!node.scale.empty()) {
        if (node.scale.size() != 3)
            fail("node '" + node.name + "' has an invalid scale");
        transform.scale = {static_cast<float>(node.scale[0]),
                           static_cast<float>(node.scale[1]),
                           static_cast<float>(node.scale[2])};
    }
    if (!finite(transform))
        fail("node '" + node.name + "' has a non-finite transform");
    return fromTransform(transform);
}

std::string normalizedDisplay(const std::filesystem::path& path) {
    return path.lexically_normal().generic_string();
}

bool pathContained(const std::filesystem::path& root,
                   const std::filesystem::path& candidate) {
    std::error_code rootError;
    std::error_code candidateError;
    const std::filesystem::path canonicalRoot =
        std::filesystem::weakly_canonical(root, rootError);
    const std::filesystem::path canonicalCandidate =
        std::filesystem::weakly_canonical(candidate, candidateError);
    if (rootError || candidateError) return false;
    const auto relative = canonicalCandidate.lexically_relative(canonicalRoot);
    if (relative.empty()) return canonicalCandidate == canonicalRoot;
    if (relative == ".") return true;
    const auto first = relative.begin();
    return first != relative.end() && *first != "..";
}

void validateRelativePath(std::string_view path, std::string_view what) {
    if (path.empty()) fail(std::string(what) + " is empty");
    if (path.find('\0') != std::string_view::npos)
        fail(std::string(what) + " contains a NUL byte");
    if (path.find('\\') != std::string_view::npos)
        fail(std::string(what) + " must use POSIX separators");
    if (path.size() >= 2 && path[1] == ':')
        fail(std::string(what) + " must be relative");
    if (path.find("://") != std::string_view::npos)
        fail(std::string(what) + " must not be a network URI");
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end =
            slash == std::string_view::npos ? path.size() : slash;
        const std::string_view segment = path.substr(start, end - start);
        if (segment.empty() || segment == "." || segment == "..")
            fail(std::string(what) +
                 " must not contain empty, . or .. segments");
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
}

struct FsContext {
    std::filesystem::path root;
    std::map<std::string, std::uint64_t> hashes;
    std::string error;
    std::uintmax_t max_bytes = 0;
};

void setFsError(FsContext* context, std::string message) {
    if (context && context->error.empty()) context->error = std::move(message);
}

bool checkedFsPath(const std::string& filename, FsContext* context,
                   std::filesystem::path& resolved) {
    if (!context) return false;
    if (filename.find("://") != std::string::npos) {
        setFsError(context, "network references are not allowed: " + filename);
        return false;
    }
    resolved = std::filesystem::path(filename);
    if (!resolved.is_absolute()) resolved = context->root / resolved;
    if (!pathContained(context->root, resolved)) {
        setFsError(context, "asset path escapes the asset root: " + filename);
        return false;
    }
    return true;
}

bool gltfFileExists(const std::string& filename, void* userData) {
    auto* context = static_cast<FsContext*>(userData);
    std::filesystem::path resolved;
    if (!checkedFsPath(filename, context, resolved)) return false;
    std::error_code error;
    return std::filesystem::is_regular_file(resolved, error);
}

std::string gltfExpandFilePath(const std::string& filename, void*) {
    return filename;
}

bool gltfGetFileSize(std::size_t* size, std::string* error,
                     const std::string& filename, void* userData) {
    auto* context = static_cast<FsContext*>(userData);
    std::filesystem::path resolved;
    if (!checkedFsPath(filename, context, resolved)) {
        if (error) *error = context ? context->error : "invalid path";
        return false;
    }
    std::error_code fileError;
    const std::uintmax_t fileSize =
        std::filesystem::file_size(resolved, fileError);
    if (fileError) {
        if (error) *error = fileError.message();
        return false;
    }
    if (context->max_bytes && fileSize > context->max_bytes) {
        setFsError(context, "asset dependency exceeds the byte limit: " +
                                normalizedDisplay(resolved));
        if (error) *error = context->error;
        return false;
    }
    *size = static_cast<std::size_t>(fileSize);
    return true;
}

bool gltfWriteWholeFile(std::string* error, const std::string& filename,
                        const std::vector<unsigned char>&, void*) {
    if (error) *error = "model import never writes files: " + filename;
    return false;
}

bool gltfReadWholeFile(std::vector<unsigned char>* data, std::string* error,
                       const std::string& filename, void* userData) {
    auto* context = static_cast<FsContext*>(userData);
    std::filesystem::path resolved;
    if (!checkedFsPath(filename, context, resolved)) {
        if (error) *error = context ? context->error : "invalid path";
        return false;
    }
    std::ifstream input(resolved, std::ios::binary);
    if (!input) {
        if (error) *error = "cannot open " + normalizedDisplay(resolved);
        return false;
    }
    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (length < 0) {
        if (error) *error = "cannot size " + normalizedDisplay(resolved);
        return false;
    }
    if (context->max_bytes &&
        static_cast<std::uintmax_t>(length) > context->max_bytes) {
        setFsError(context, "asset dependency exceeds the byte limit: " +
                                normalizedDisplay(resolved));
        if (error) *error = context->error;
        return false;
    }
    input.seekg(0, std::ios::beg);
    data->resize(static_cast<std::size_t>(length));
    if (length > 0) input.read(reinterpret_cast<char*>(data->data()), length);
    if (!input && length > 0) {
        if (error) *error = "cannot read " + normalizedDisplay(resolved);
        return false;
    }
    const std::string_view bytes(reinterpret_cast<const char*>(data->data()),
                                 static_cast<std::size_t>(length));
    context->hashes[normalizedDisplay(resolved)] = stable_hash::fnv1a64(bytes);
    return true;
}

tinygltf::FsCallbacks makeFsCallbacks() {
    tinygltf::FsCallbacks callbacks;
    callbacks.FileExists = &gltfFileExists;
    callbacks.ExpandFilePath = &gltfExpandFilePath;
    callbacks.ReadWholeFile = &gltfReadWholeFile;
    callbacks.WriteWholeFile = &gltfWriteWholeFile;
    callbacks.GetFileSizeInBytes = &gltfGetFileSize;
    callbacks.user_data = nullptr;
    return callbacks;
}

std::uint64_t hashFile(const std::filesystem::path& path,
                       std::uintmax_t maxBytes) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return 0;
    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (length < 0 || static_cast<std::uintmax_t>(length) > maxBytes) return 0;
    input.seekg(0, std::ios::beg);
    std::string bytes(static_cast<std::size_t>(length), '\0');
    if (length > 0) input.read(bytes.data(), length);
    if (!input && length > 0) return 0;
    return stable_hash::fnv1a64(bytes);
}

std::string hexHash(std::uint64_t value) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result(16, '0');
    for (int i = 15; i >= 0; --i) {
        result[static_cast<std::size_t>(i)] = digits[value & 0xf];
        value >>= 4;
    }
    return result;
}

std::string optionsSignature(const ModelImportOptions& options) {
    std::ostringstream stream;
    stream << "pipeline=" << ModelPipelineVersion
           << ";tag=" << options.pipeline_tag << ";scale=" << options.unit_scale
           << ";zup=" << options.z_up << ";lods=" << options.generate_lods
           << ";error=" << options.max_lod_error
           << ";root=" << options.extract_root_motion
           << ";rootjoint=" << options.root_motion_joint
           << ";loop=" << options.root_motion_loop
           << ";skeleton=" << options.skeleton_name;
    for (float ratio : options.lod_ratios) stream << ";ratio=" << ratio;
    return stream.str();
}

// ---------------------------------------------------------------------------
// Collider names

enum class ColliderNameKind { Marker, Physical };

struct ColliderName {
    ColliderNameKind kind = ColliderNameKind::Physical;
    ModelSupportRole role = ModelSupportRole::None;
    std::string token;
};

bool validToken(std::string_view token) {
    if (token.empty() || token.size() > 64) return false;
    for (char c : token) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool digit = c >= '0' && c <= '9';
        if (!letter && !digit && c != '-') return false;
    }
    return true;
}

std::optional<ColliderName> parseColliderName(const std::string& name) {
    if (name == "COLLIDER_BOUNDS")
        return ColliderName{.kind = ColliderNameKind::Marker,
                            .role = ModelSupportRole::None,
                            .token = "BOUNDS"};
    if (!name.starts_with("COLLIDER_")) return std::nullopt;
    const std::string_view rest(name.data() + 9, name.size() - 9);
    ModelSupportRole role = ModelSupportRole::None;
    std::string_view token = rest;
    if (rest.starts_with("FLOOR_")) {
        role = ModelSupportRole::Floor;
        token = rest.substr(6);
    } else if (rest.starts_with("WALL_")) {
        role = ModelSupportRole::Wall;
        token = rest.substr(5);
    }
    if (!validToken(token))
        fail("invalid collider node name '" + name +
             "': expected COLLIDER_BOUNDS, COLLIDER_<name>, "
             "COLLIDER_FLOOR_<name> or COLLIDER_WALL_<name>");
    return ColliderName{.kind = ColliderNameKind::Physical,
                        .role = role,
                        .token = std::string(token)};
}

// ---------------------------------------------------------------------------
// glTF accessors

struct AccessorData {
    std::vector<double> values;  // row-major, `components` per element
    std::size_t count = 0;
    int components = 0;
};

int componentSize(int componentType) {
    switch (componentType) {
        case TINYGLTF_COMPONENT_TYPE_BYTE:
        case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
            return 1;
        case TINYGLTF_COMPONENT_TYPE_SHORT:
        case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
            return 2;
        case TINYGLTF_COMPONENT_TYPE_INT:
        case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT:
        case TINYGLTF_COMPONENT_TYPE_FLOAT:
            return 4;
        case TINYGLTF_COMPONENT_TYPE_DOUBLE:
            return 8;
        default:
            return 0;
    }
}

int typeComponents(int type) {
    switch (type) {
        case TINYGLTF_TYPE_SCALAR:
            return 1;
        case TINYGLTF_TYPE_VEC2:
            return 2;
        case TINYGLTF_TYPE_VEC3:
            return 3;
        case TINYGLTF_TYPE_VEC4:
            return 4;
        case TINYGLTF_TYPE_MAT2:
            return 4;
        case TINYGLTF_TYPE_MAT3:
            return 9;
        case TINYGLTF_TYPE_MAT4:
            return 16;
        default:
            return 0;
    }
}

double readNumber(const unsigned char* pointer, int componentType,
                  bool normalized) {
    switch (componentType) {
        case TINYGLTF_COMPONENT_TYPE_FLOAT: {
            float value = 0.0f;
            std::memcpy(&value, pointer, sizeof(value));
            return value;
        }
        case TINYGLTF_COMPONENT_TYPE_DOUBLE: {
            double value = 0.0;
            std::memcpy(&value, pointer, sizeof(value));
            return value;
        }
        case TINYGLTF_COMPONENT_TYPE_BYTE: {
            std::int8_t value = 0;
            std::memcpy(&value, pointer, sizeof(value));
            return normalized ? std::max(-1.0, value / 127.0)
                              : static_cast<double>(value);
        }
        case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE: {
            const std::uint8_t value = *pointer;
            return normalized ? value / 255.0 : static_cast<double>(value);
        }
        case TINYGLTF_COMPONENT_TYPE_SHORT: {
            std::int16_t value = 0;
            std::memcpy(&value, pointer, sizeof(value));
            return normalized ? std::max(-1.0, value / 32767.0)
                              : static_cast<double>(value);
        }
        case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT: {
            std::uint16_t value = 0;
            std::memcpy(&value, pointer, sizeof(value));
            return normalized ? value / 65535.0 : static_cast<double>(value);
        }
        case TINYGLTF_COMPONENT_TYPE_INT: {
            std::int32_t value = 0;
            std::memcpy(&value, pointer, sizeof(value));
            return static_cast<double>(value);
        }
        case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT: {
            std::uint32_t value = 0;
            std::memcpy(&value, pointer, sizeof(value));
            return static_cast<double>(value);
        }
        default:
            return std::numeric_limits<double>::quiet_NaN();
    }
}

AccessorData readAccessor(const tinygltf::Model& model, int accessorIndex,
                          std::size_t maxElements, std::string_view what) {
    if (accessorIndex < 0 ||
        accessorIndex >= static_cast<int>(model.accessors.size()))
        fail(std::string(what) + ": accessor index out of range");
    const tinygltf::Accessor& accessor =
        model.accessors[static_cast<std::size_t>(accessorIndex)];
    if (accessor.sparse.isSparse)
        fail(std::string(what) + ": sparse accessors are unsupported");
    if (accessor.count > maxElements)
        fail(std::string(what) + ": accessor element limit exceeded");
    if (accessor.bufferView < 0 ||
        accessor.bufferView >= static_cast<int>(model.bufferViews.size()))
        fail(std::string(what) + ": accessor has no buffer view");
    const tinygltf::BufferView& view =
        model.bufferViews[static_cast<std::size_t>(accessor.bufferView)];
    if (view.buffer < 0 ||
        view.buffer >= static_cast<int>(model.buffers.size()))
        fail(std::string(what) + ": buffer view has no buffer");
    const tinygltf::Buffer& buffer =
        model.buffers[static_cast<std::size_t>(view.buffer)];
    const int components = typeComponents(accessor.type);
    const int elementSize = componentSize(accessor.componentType);
    if (components <= 0 || elementSize <= 0)
        fail(std::string(what) + ": unsupported accessor type");
    const std::size_t componentBytes =
        static_cast<std::size_t>(components * elementSize);
    const std::size_t stride =
        view.byteStride ? view.byteStride : componentBytes;
    if (stride < componentBytes ||
        stride % static_cast<std::size_t>(elementSize))
        fail(std::string(what) + ": invalid accessor stride");
    if (accessor.count > 0) {
        const std::size_t lastOffset =
            accessor.byteOffset + (accessor.count - 1) * stride;
        if (lastOffset > view.byteLength ||
            componentBytes > view.byteLength - lastOffset)
            fail(std::string(what) + ": accessor exceeds its buffer view");
    }
    if (view.byteOffset > buffer.data.size() ||
        view.byteLength > buffer.data.size() - view.byteOffset)
        fail(std::string(what) + ": buffer view exceeds its buffer");
    if (accessor.byteOffset > view.byteLength)
        fail(std::string(what) + ": accessor offset exceeds its buffer view");

    AccessorData result;
    result.count = accessor.count;
    result.components = components;
    result.values.resize(accessor.count * static_cast<std::size_t>(components));
    const unsigned char* base =
        buffer.data.data() + view.byteOffset + accessor.byteOffset;
    for (std::size_t i = 0; i < accessor.count; ++i) {
        const unsigned char* element = base + i * stride;
        for (int component = 0; component < components; ++component) {
            const double value =
                readNumber(element + component * elementSize,
                           accessor.componentType, accessor.normalized);
            if (!finite(value))
                fail(std::string(what) + ": non-finite accessor value");
            result.values[i * static_cast<std::size_t>(components) +
                          static_cast<std::size_t>(component)] = value;
        }
    }
    return result;
}

std::vector<std::uint32_t> readIndices(const tinygltf::Model& model,
                                       int accessorIndex,
                                       std::size_t maxIndices) {
    if (accessorIndex < 0) fail("mesh primitive indices are missing");
    AccessorData data =
        readAccessor(model, accessorIndex, maxIndices, "mesh indices");
    if (data.components != 1) fail("mesh indices must be scalar");
    std::vector<std::uint32_t> result;
    result.reserve(data.count);
    for (double value : data.values) {
        if (value < 0.0 ||
            value > double(std::numeric_limits<std::uint32_t>::max()) ||
            std::floor(value) != value)
            fail("mesh indices must be non-negative integers");
        result.push_back(static_cast<std::uint32_t>(value));
    }
    return result;
}

// ---------------------------------------------------------------------------
// Geometry helpers

struct UniquePoints {
    std::vector<Vec3d> points;
    ModelBounds bounds{};
};

UniquePoints uniquePoints(const std::vector<Vec3d>& input) {
    UniquePoints result;
    if (input.empty()) return result;
    result.bounds.min = input.front();
    result.bounds.max = input.front();
    double maxExtent = 0.0;
    for (const Vec3d& point : input) {
        if (!finite(point)) fail("mesh contains a non-finite position");
        result.bounds.min.x = std::min(result.bounds.min.x, point.x);
        result.bounds.min.y = std::min(result.bounds.min.y, point.y);
        result.bounds.min.z = std::min(result.bounds.min.z, point.z);
        result.bounds.max.x = std::max(result.bounds.max.x, point.x);
        result.bounds.max.y = std::max(result.bounds.max.y, point.y);
        result.bounds.max.z = std::max(result.bounds.max.z, point.z);
        maxExtent = std::max({maxExtent, std::abs(point.x), std::abs(point.y),
                              std::abs(point.z)});
    }
    const double epsilon = std::max(1e-7, maxExtent * 1e-7);
    const double epsilonSquared = epsilon * epsilon;
    result.points.reserve(input.size());
    for (const Vec3d& point : input) {
        bool duplicate = false;
        for (const Vec3d& existing : result.points) {
            const Vec3d difference = subtract(point, existing);
            if (dot(difference, difference) <= epsilonSquared) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) result.points.push_back(point);
    }
    return result;
}

ModelBounds boundsOf(const std::vector<Vec3d>& points) {
    ModelBounds bounds{};
    bounds.min = points.front();
    bounds.max = points.front();
    for (const Vec3d& point : points) {
        bounds.min.x = std::min(bounds.min.x, point.x);
        bounds.min.y = std::min(bounds.min.y, point.y);
        bounds.min.z = std::min(bounds.min.z, point.z);
        bounds.max.x = std::max(bounds.max.x, point.x);
        bounds.max.y = std::max(bounds.max.y, point.y);
        bounds.max.z = std::max(bounds.max.z, point.z);
    }
    return bounds;
}

bool meshLocalBox(const std::vector<Vec3d>& points,
                  const std::vector<std::uint32_t>& indices,
                  ModelBounds& boxBounds) {
    if (points.empty() || indices.size() < 12 || indices.size() % 3 != 0)
        return false;
    boxBounds = boundsOf(points);
    if (!(boxBounds.extentX() > 0.0) || !(boxBounds.extentY() > 0.0) ||
        !(boxBounds.extentZ() > 0.0))
        return false;
    const double extent = std::max(
        {boxBounds.extentX(), boxBounds.extentY(), boxBounds.extentZ()});
    const double tolerance = std::max(1e-6, extent * 1e-4);
    const auto nearValue = [&](double value, double plane) {
        return std::abs(value - plane) <= tolerance;
    };
    const auto onSurface = [&](const Vec3d& point) {
        return nearValue(point.x, boxBounds.min.x) ||
               nearValue(point.x, boxBounds.max.x) ||
               nearValue(point.y, boxBounds.min.y) ||
               nearValue(point.y, boxBounds.max.y) ||
               nearValue(point.z, boxBounds.min.z) ||
               nearValue(point.z, boxBounds.max.z);
    };
    // A real box mesh consists only of axis-aligned faces that lie on the
    // AABB. A cylinder's side triangles have radial normals and a sphere is
    // not planar, so both stay convex hulls even though their vertices touch
    // the AABB's top or bottom planes.
    std::array<bool, 6> faces{};
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        if (indices[i] >= points.size() || indices[i + 1] >= points.size() ||
            indices[i + 2] >= points.size())
            return false;
        const Vec3d& a = points[indices[i]];
        const Vec3d& b = points[indices[i + 1]];
        const Vec3d& c = points[indices[i + 2]];
        if (!onSurface(a) || !onSurface(b) || !onSurface(c)) return false;
        const Vec3d normal = cross(subtract(b, a), subtract(c, a));
        const double length = std::sqrt(dot(normal, normal));
        if (!(length > 1e-12)) continue;
        const Vec3d unit = scale(normal, 1.0 / length);
        int axis = -1;
        int side = -1;
        if (std::abs(unit.x) > 0.999) {
            axis = 0;
            side = unit.x > 0.0 ? 1 : 0;
        } else if (std::abs(unit.y) > 0.999) {
            axis = 1;
            side = unit.y > 0.0 ? 1 : 0;
        } else if (std::abs(unit.z) > 0.999) {
            axis = 2;
            side = unit.z > 0.0 ? 1 : 0;
        } else {
            return false;
        }
        const double plane = side == 1 ? (axis == 0   ? boxBounds.max.x
                                          : axis == 1 ? boxBounds.max.y
                                                      : boxBounds.max.z)
                                       : (axis == 0   ? boxBounds.min.x
                                          : axis == 1 ? boxBounds.min.y
                                                      : boxBounds.min.z);
        for (const Vec3d& point : {a, b, c}) {
            const double value = axis == 0   ? point.x
                                 : axis == 1 ? point.y
                                             : point.z;
            if (!nearValue(value, plane)) return false;
        }
        faces[static_cast<std::size_t>(axis * 2 + side)] = true;
    }
    return std::all_of(faces.begin(), faces.end(),
                       [](bool value) { return value; });
}

void requireOrthogonalBox(const Mat4& matrix) {
    const Vec3d axes[3] = {
        {matrix[0], matrix[1], matrix[2]},
        {matrix[4], matrix[5], matrix[6]},
        {matrix[8], matrix[9], matrix[10]},
    };
    double lengths[3] = {};
    for (int i = 0; i < 3; ++i) {
        lengths[i] = std::sqrt(dot(axes[i], axes[i]));
        if (!(lengths[i] > 1e-9)) fail("collider transform is degenerate");
    }
    for (int i = 0; i < 3; ++i) {
        for (int j = i + 1; j < 3; ++j) {
            const double cosine =
                dot(axes[i], axes[j]) / (lengths[i] * lengths[j]);
            if (std::abs(cosine) > 1e-4)
                fail("sheared transforms are unsupported");
        }
    }
}

struct RegionBuild {
    Vec3d normal{};
    double offset = 0.0;
    std::vector<Vec3d> points;
};

std::vector<Vec3d> convexHullOnPlane(const std::vector<Vec3d>& points,
                                     const Vec3d& normal) {
    if (points.empty()) return {};
    const Vec3d helper =
        std::abs(normal.y) < 0.9 ? Vec3d{0.0, 1.0, 0.0} : Vec3d{1.0, 0.0, 0.0};
    const Vec3d u = normalizedOr(cross(normal, helper), {1.0, 0.0, 0.0});
    const Vec3d v = normalizedOr(cross(normal, u), {0.0, 0.0, 1.0});
    struct Point2 {
        double x;
        double y;
        Vec3d source;
    };
    std::vector<Point2> projected;
    projected.reserve(points.size());
    for (const Vec3d& point : points)
        projected.push_back({dot(point, u), dot(point, v), point});
    std::sort(projected.begin(), projected.end(),
              [](const Point2& a, const Point2& b) {
                  if (a.x != b.x) return a.x < b.x;
                  if (a.y != b.y) return a.y < b.y;
                  return false;
              });
    projected.erase(std::unique(projected.begin(), projected.end(),
                                [](const Point2& a, const Point2& b) {
                                    return std::abs(a.x - b.x) < 1e-7 &&
                                           std::abs(a.y - b.y) < 1e-7;
                                }),
                    projected.end());
    if (projected.size() < 3) return {};
    const auto orientation = [](const Point2& a, const Point2& b,
                                const Point2& c) {
        return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    };
    std::vector<Point2> hull;
    for (const Point2& point : projected) {
        while (hull.size() >= 2 &&
               orientation(hull[hull.size() - 2], hull.back(), point) <= 1e-12)
            hull.pop_back();
        hull.push_back(point);
    }
    const std::size_t lowerSize = hull.size();
    for (std::size_t i = projected.size() - 1; i > 0; --i) {
        const Point2& point = projected[i - 1];
        while (hull.size() > lowerSize &&
               orientation(hull[hull.size() - 2], hull.back(), point) <= 1e-12)
            hull.pop_back();
        hull.push_back(point);
    }
    if (!hull.empty()) hull.pop_back();
    std::vector<Vec3d> result;
    result.reserve(hull.size());
    for (const Point2& point : hull) result.push_back(point.source);
    return result;
}

std::vector<ModelSupportRegion> buildSupportRegions(
    const std::vector<Vec3d>& positions,
    const std::vector<std::uint32_t>& indices, ModelSupportRole role,
    std::size_t maxRegions) {
    std::vector<RegionBuild> regions;
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        const std::uint32_t ia = indices[i];
        const std::uint32_t ib = indices[i + 1];
        const std::uint32_t ic = indices[i + 2];
        if (ia >= positions.size() || ib >= positions.size() ||
            ic >= positions.size())
            fail("collider index is out of range");
        const Vec3d& a = positions[ia];
        const Vec3d& b = positions[ib];
        const Vec3d& c = positions[ic];
        const Vec3d rawNormal = cross(subtract(b, a), subtract(c, a));
        const double length = std::sqrt(dot(rawNormal, rawNormal));
        if (!(length > 1e-10)) continue;
        const Vec3d normal = scale(rawNormal, 1.0 / length);
        if (role == ModelSupportRole::Floor && normal.y < 0.95) continue;
        if (role == ModelSupportRole::Wall && std::abs(normal.y) > 0.25)
            continue;
        const double offset = dot(normal, a);
        RegionBuild* region = nullptr;
        for (RegionBuild& candidate : regions) {
            if (dot(candidate.normal, normal) > 0.999 &&
                std::abs(candidate.offset - offset) < 1e-4) {
                region = &candidate;
                break;
            }
        }
        if (!region) {
            if (regions.size() >= maxRegions)
                fail("collider exposes too many support regions");
            regions.push_back({normal, offset, {}});
            region = &regions.back();
        }
        for (const Vec3d& point : {a, b, c}) {
            bool duplicate = false;
            for (const Vec3d& existing : region->points) {
                const Vec3d difference = subtract(point, existing);
                if (dot(difference, difference) < 1e-14) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) region->points.push_back(point);
        }
    }

    std::vector<ModelSupportRegion> result;
    for (RegionBuild& region : regions) {
        std::vector<Vec3d> boundary =
            convexHullOnPlane(region.points, region.normal);
        if (boundary.size() < 3) continue;
        double area = 0.0;
        for (std::size_t i = 1; i + 1 < boundary.size(); ++i) {
            const Vec3d a = subtract(boundary[i], boundary[0]);
            const Vec3d b = subtract(boundary[i + 1], boundary[0]);
            area += 0.5 * std::sqrt(dot(cross(a, b), cross(a, b)));
        }
        if (!(area > 1e-10)) continue;
        result.push_back(
            {role, region.normal, region.offset, std::move(boundary)});
    }
    return result;
}

// ---------------------------------------------------------------------------
// Materials and images

ModelMaterial defaultMaterial() {
    ModelMaterial material;
    material.name = "default";
    return material;
}

ModelAlphaMode alphaMode(const std::string& mode) {
    if (mode.empty() || mode == "OPAQUE") return ModelAlphaMode::Opaque;
    if (mode == "MASK") return ModelAlphaMode::Mask;
    if (mode == "BLEND") return ModelAlphaMode::Blend;
    fail("unsupported material alphaMode '" + mode + "'");
}

ModelMaterial convertMaterial(const tinygltf::Material& source,
                              const tinygltf::Model& model,
                              std::size_t materialIndex) {
    ModelMaterial result;
    result.name = source.name.empty()
                      ? "material_" + std::to_string(materialIndex)
                      : source.name;
    for (std::size_t i = 0; i < result.base_color.size(); ++i) {
        const double value = source.pbrMetallicRoughness.baseColorFactor[i];
        if (!finite(value) || value < 0.0 || value > 1.0)
            fail("material '" + result.name + "' has an invalid base colour");
        result.base_color[i] = static_cast<float>(value);
    }
    if (!finite(source.pbrMetallicRoughness.metallicFactor) ||
        !finite(source.pbrMetallicRoughness.roughnessFactor))
        fail("material '" + result.name + "' has an invalid PBR factor");
    result.metallic = static_cast<float>(
        std::clamp(source.pbrMetallicRoughness.metallicFactor, 0.0, 1.0));
    result.roughness = static_cast<float>(
        std::clamp(source.pbrMetallicRoughness.roughnessFactor, 0.0, 1.0));
    for (std::size_t i = 0; i < result.emissive.size(); ++i) {
        const double value = source.emissiveFactor[i];
        if (!finite(value) || value < 0.0)
            fail("material '" + result.name + "' has an invalid emissive");
        result.emissive[i] = static_cast<float>(value);
    }
    result.alpha_mode = alphaMode(source.alphaMode);
    if (!finite(source.alphaCutoff) || source.alphaCutoff < 0.0 ||
        source.alphaCutoff > 1.0)
        fail("material '" + result.name + "' has an invalid alpha cutoff");
    result.alpha_cutoff = static_cast<float>(source.alphaCutoff);
    result.double_sided = source.doubleSided;

    const auto textureImage = [&](const auto& info, int& destination,
                                  std::string_view roleName) {
        if (info.index < 0) return;
        if (info.index >= static_cast<int>(model.textures.size()))
            fail("material '" + result.name + "' names a missing " +
                 std::string(roleName) + " texture");
        const tinygltf::Texture& texture =
            model.textures[static_cast<std::size_t>(info.index)];
        if (texture.source < 0 ||
            texture.source >= static_cast<int>(model.images.size()))
            fail("material '" + result.name + "' texture has no image");
        destination = texture.source;
    };
    textureImage(source.pbrMetallicRoughness.baseColorTexture,
                 result.base_color_image, "base colour");
    textureImage(source.normalTexture, result.normal_image, "normal");
    textureImage(source.emissiveTexture, result.emissive_image, "emissive");
    return result;
}

std::vector<ModelImage> convertImages(const tinygltf::Model& model,
                                      const ModelImportLimits& limits) {
    if (model.images.size() > limits.max_images)
        fail("model exposes too many textures");
    std::vector<ModelImage> result;
    result.reserve(model.images.size());
    std::size_t index = 0;
    for (const tinygltf::Image& image : model.images) {
        ModelImage converted;
        converted.uri = image.uri;
        converted.embedded = image.uri.empty();
        converted.cache_key = converted.embedded
                                  ? "embedded:" + std::to_string(index)
                                  : image.uri;
        converted.width = image.width;
        converted.height = image.height;
        converted.components = image.component;
        if (image.image.empty() || image.width <= 0 || image.height <= 0)
            fail("texture '" + converted.cache_key + "' could not be decoded");
        if (image.width > 8192 || image.height > 8192)
            fail("texture '" + converted.cache_key + "' exceeds 8192 pixels");
        if (image.image.size() > limits.max_image_bytes)
            fail("texture '" + converted.cache_key +
                 "' exceeds the byte limit");
        converted.pixels = image.image;
        result.push_back(std::move(converted));
        ++index;
    }
    return result;
}

// ---------------------------------------------------------------------------
// Skeleton and animation conversion

struct JointMap {
    std::vector<int> nodeToJoint;
    std::vector<int> jointToNode;
    std::vector<int> jointParent;
    std::vector<animation::Transform> restLocal;
    std::string skeletonName;
    std::shared_ptr<const animation::SkeletonAsset> skeleton;
};

JointMap buildSkeleton(const tinygltf::Model& model, const tinygltf::Skin& skin,
                       const std::vector<Mat4>& sourceWorld,
                       const std::vector<Mat4>& convertedWorld,
                       const std::vector<bool>& activeNodes,
                       const CoordinateConversion& conversion,
                       const ModelImportOptions& options) {
    (void)conversion;
    JointMap result;
    if (skin.joints.empty()) fail("skin has no joints");
    if (skin.joints.size() > options.limits.max_joints)
        fail("skin exceeds the joint limit");
    if (skin.joints.size() >
        static_cast<std::size_t>(std::numeric_limits<std::uint16_t>::max()))
        fail("skin has too many joints for 16-bit indices");

    std::set<int> jointNodes(skin.joints.begin(), skin.joints.end());
    if (jointNodes.size() != skin.joints.size())
        fail("skin lists a joint node more than once");
    std::vector<int> parentOf(model.nodes.size(), -1);
    for (int node = 0; node < static_cast<int>(model.nodes.size()); ++node) {
        for (int child : model.nodes[static_cast<std::size_t>(node)].children) {
            if (child < 0 || child >= static_cast<int>(model.nodes.size()))
                fail("node hierarchy references an invalid child");
            parentOf[static_cast<std::size_t>(child)] = node;
        }
    }
    for (int jointNode : skin.joints) {
        if (jointNode < 0 || jointNode >= static_cast<int>(model.nodes.size()))
            fail("skin references an invalid joint node");
        if (jointNode >= static_cast<int>(activeNodes.size()) ||
            !activeNodes[static_cast<std::size_t>(jointNode)])
            fail("skin joint is outside the active model scene");
    }

    // Build a parent-before-child order.
    std::vector<int> order;
    order.reserve(skin.joints.size());
    std::set<int> placed;
    bool progress = true;
    while (order.size() < skin.joints.size() && progress) {
        progress = false;
        for (int jointNode : skin.joints) {
            if (placed.contains(jointNode)) continue;
            int parentNode = parentOf[static_cast<std::size_t>(jointNode)];
            bool parentReady = true;
            while (parentNode >= 0) {
                if (jointNodes.contains(parentNode)) {
                    parentReady = placed.contains(parentNode);
                    break;
                }
                parentNode = parentOf[static_cast<std::size_t>(parentNode)];
            }
            if (!parentReady) continue;
            placed.insert(jointNode);
            order.push_back(jointNode);
            progress = true;
        }
    }
    if (order.size() != skin.joints.size()) fail("skin joints contain a cycle");

    result.nodeToJoint.assign(model.nodes.size(), -1);
    result.jointToNode = order;
    result.jointParent.resize(order.size());
    result.restLocal.resize(order.size());
    for (std::size_t joint = 0; joint < order.size(); ++joint) {
        result.nodeToJoint[static_cast<std::size_t>(order[joint])] =
            static_cast<int>(joint);
    }

    for (std::size_t joint = 0; joint < order.size(); ++joint) {
        const int node = order[joint];
        int parentNode = parentOf[static_cast<std::size_t>(node)];
        int parentJoint = -1;
        while (parentNode >= 0) {
            if (jointNodes.contains(parentNode)) {
                parentJoint =
                    result.nodeToJoint[static_cast<std::size_t>(parentNode)];
                break;
            }
            parentNode = parentOf[static_cast<std::size_t>(parentNode)];
        }
        result.jointParent[joint] = parentJoint;
        const Mat4 parentWorld =
            parentJoint >= 0
                ? convertedWorld[static_cast<std::size_t>(
                      result
                          .jointToNode[static_cast<std::size_t>(parentJoint)])]
                : identityMatrix();
        Mat4 inverseParent;
        if (!invertAffine(parentWorld, inverseParent))
            fail("skin joint parent transform is not invertible");
        const Mat4 local = multiply(
            inverseParent, convertedWorld[static_cast<std::size_t>(node)]);
        result.restLocal[joint] = decompose(local);
    }

    // Validate glTF inverse bind matrices against the bind-time world pose.
    if (skin.inverseBindMatrices >= 0) {
        AccessorData bind = readAccessor(model, skin.inverseBindMatrices,
                                         options.limits.max_joints * 16,
                                         "inverse bind matrices");
        if (bind.components != 16 || bind.count < skin.joints.size())
            fail("skin inverse bind matrices do not match its joints");
        for (std::size_t joint = 0; joint < order.size(); ++joint) {
            Mat4 inverseBind{};
            for (std::size_t i = 0; i < 16; ++i)
                inverseBind[i] = bind.values[joint * 16 + i];
            const Mat4 bindWorld =
                multiply(inverseBind,
                         sourceWorld[static_cast<std::size_t>(order[joint])]);
            for (int column = 0; column < 4; ++column) {
                for (int row = 0; row < 4; ++row) {
                    const double expected = row == column ? 1.0 : 0.0;
                    if (std::abs(bindWorld[static_cast<std::size_t>(column * 4 +
                                                                    row)] -
                                 expected) > 1e-3)
                        fail(
                            "skin inverse bind matrices do not match the "
                            "joint rest pose");
                }
            }
        }
    }

    animation::SkeletonDefinition definition;
    definition.name = options.skeleton_name.empty()
                          ? (skin.name.empty() ? "model_skeleton" : skin.name)
                          : options.skeleton_name;
    definition.joints.resize(order.size());
    std::set<std::string> names;
    for (std::size_t joint = 0; joint < order.size(); ++joint) {
        const int node = order[joint];
        std::string name = model.nodes[static_cast<std::size_t>(node)].name;
        if (name.empty()) name = "joint_" + std::to_string(joint);
        if (!names.insert(name).second)
            fail("duplicate joint name '" + name + "'");
        definition.joints[joint].name = std::move(name);
        definition.joints[joint].parent = result.jointParent[joint];
        definition.joints[joint].rest_pose = result.restLocal[joint];
    }
    std::string error;
    result.skeleton = animation::SkeletonAsset::build(definition, &error);
    if (!result.skeleton) fail("cannot build skeleton: " + error);
    result.skeletonName = definition.name;
    return result;
}

animation::Transform convertAnimationValue(
    const animation::Transform& source,
    const CoordinateConversion& conversion) {
    return conversion.local(source);
}

std::vector<ModelAnimation> buildAnimations(
    const tinygltf::Model& model, const JointMap& joints,
    const CoordinateConversion& conversion, const ModelImportOptions& options) {
    if (!joints.skeleton) return {};
    if (model.animations.size() > options.limits.max_clips)
        fail("model exposes too many animation clips");
    std::vector<ModelAnimation> result;
    result.reserve(model.animations.size());
    for (std::size_t clipIndex = 0; clipIndex < model.animations.size();
         ++clipIndex) {
        const tinygltf::Animation& source = model.animations[clipIndex];
        if (source.channels.size() > options.limits.max_clip_tracks)
            fail("animation clip exceeds the track limit");
        animation::AnimationClipDefinition definition;
        definition.name = source.name.empty()
                              ? "clip_" + std::to_string(clipIndex)
                              : source.name;
        definition.tracks.resize(joints.jointToNode.size());
        float duration = 0.0f;
        bool targetedJoint = false;
        for (const tinygltf::AnimationChannel& channel : source.channels) {
            if (channel.target_node < 0 ||
                channel.target_node >= static_cast<int>(model.nodes.size()))
                fail("animation channel targets an invalid node");
            const int joint =
                joints
                    .nodeToJoint[static_cast<std::size_t>(channel.target_node)];
            if (joint < 0) continue;
            if (channel.sampler < 0 ||
                channel.sampler >= static_cast<int>(source.samplers.size()))
                fail("animation channel references a missing sampler");
            const tinygltf::AnimationSampler& sampler =
                source.samplers[static_cast<std::size_t>(channel.sampler)];
            if (sampler.interpolation == "CUBICSPLINE" ||
                sampler.interpolation == "STEP")
                fail("animation interpolation '" + sampler.interpolation +
                     "' is unsupported");
            if (!sampler.interpolation.empty() &&
                sampler.interpolation != "LINEAR")
                fail("animation interpolation '" + sampler.interpolation +
                     "' is unsupported");
            AccessorData times = readAccessor(
                model, sampler.input, options.limits.max_clip_tracks * 8,
                "animation times");
            if (times.components != 1 || times.count == 0)
                fail("animation sampler has invalid times");
            for (std::size_t i = 1; i < times.count; ++i)
                if (times.values[i] <= times.values[i - 1])
                    fail("animation times must be strictly increasing");
            AccessorData values = readAccessor(
                model, sampler.output, options.limits.max_clip_tracks * 16,
                "animation values");
            if (values.count != times.count)
                fail("animation sampler time/value counts differ");

            animation::JointTrackDefinition& track =
                definition.tracks[static_cast<std::size_t>(joint)];
            const std::string& path = channel.target_path;
            if (path == "translation") {
                if (values.components != 3)
                    fail("translation animation values must be VEC3");
                track.translations.clear();
                for (std::size_t i = 0; i < values.count; ++i) {
                    animation::Transform value;
                    value.translation = {
                        static_cast<float>(values.values[i * 3 + 0]),
                        static_cast<float>(values.values[i * 3 + 1]),
                        static_cast<float>(values.values[i * 3 + 2])};
                    value = convertAnimationValue(value, conversion);
                    track.translations.push_back(
                        {static_cast<float>(times.values[i]),
                         value.translation});
                    duration =
                        std::max(duration, static_cast<float>(times.values[i]));
                }
            } else if (path == "rotation") {
                if (values.components != 4)
                    fail("rotation animation values must be VEC4");
                track.rotations.clear();
                for (std::size_t i = 0; i < values.count; ++i) {
                    animation::Transform value;
                    value.rotation = {
                        static_cast<float>(values.values[i * 4 + 0]),
                        static_cast<float>(values.values[i * 4 + 1]),
                        static_cast<float>(values.values[i * 4 + 2]),
                        static_cast<float>(values.values[i * 4 + 3])};
                    value.rotation = animation::normalized(value.rotation);
                    value = convertAnimationValue(value, conversion);
                    track.rotations.push_back(
                        {static_cast<float>(times.values[i]), value.rotation});
                    duration =
                        std::max(duration, static_cast<float>(times.values[i]));
                }
            } else if (path == "scale") {
                if (values.components != 3)
                    fail("scale animation values must be VEC3");
                track.scales.clear();
                for (std::size_t i = 0; i < values.count; ++i) {
                    animation::Transform value;
                    value.scale = {
                        static_cast<float>(values.values[i * 3 + 0]),
                        static_cast<float>(values.values[i * 3 + 1]),
                        static_cast<float>(values.values[i * 3 + 2])};
                    value = convertAnimationValue(value, conversion);
                    track.scales.push_back(
                        {static_cast<float>(times.values[i]), value.scale});
                    duration =
                        std::max(duration, static_cast<float>(times.values[i]));
                }
            } else {
                fail("unsupported animation target path '" + path + "'");
            }
            targetedJoint = true;
        }
        if (!targetedJoint)
            fail("animation '" + definition.name +
                 "' does not target any skeleton joint");
        if (!(duration > 0.0f))
            fail("animation '" + definition.name + "' has zero duration");
        definition.duration = duration;
        // Ozz expects a key at time zero. glTF clips that start later keep
        // their first value until the authored range begins.
        for (animation::JointTrackDefinition& track : definition.tracks) {
            if (!track.translations.empty() &&
                track.translations.front().time > 0.0f) {
                auto first = track.translations.front();
                first.time = 0.0f;
                track.translations.insert(track.translations.begin(), first);
            }
            if (!track.rotations.empty() &&
                track.rotations.front().time > 0.0f) {
                auto first = track.rotations.front();
                first.time = 0.0f;
                track.rotations.insert(track.rotations.begin(), first);
            }
            if (!track.scales.empty() && track.scales.front().time > 0.0f) {
                auto first = track.scales.front();
                first.time = 0.0f;
                track.scales.insert(track.scales.begin(), first);
            }
        }

        std::string error;
        auto clip = animation::AnimationClipAsset::build(joints.skeleton,
                                                         definition, &error);
        if (!clip)
            fail("cannot build animation '" + definition.name + "': " + error);
        if (clip->skeletonRef().get() != joints.skeleton.get())
            fail("animation skeleton does not match the model skeleton");

        ModelAnimation converted;
        converted.name = definition.name;
        converted.clip = std::move(clip);
        if (options.extract_root_motion) {
            animation::RootMotionExtractionSettings settings;
            settings.root_joint =
                std::clamp(options.root_motion_joint, 0,
                           static_cast<int>(joints.jointToNode.size()) - 1);
            settings.loop = options.root_motion_loop;
            settings.cyclic = options.root_motion_loop;
            auto extracted = animation::RootMotionClip::extract(
                joints.skeleton, definition, settings);
            if (!extracted)
                fail("cannot extract root motion from '" + definition.name +
                     "': " + extracted.error);
            converted.clip = std::move(extracted.in_place);
            converted.motion = std::move(extracted.motion);
        }
        result.push_back(std::move(converted));
    }
    return result;
}

// ---------------------------------------------------------------------------
// Visual primitive assembly

struct VisualPrimitive {
    int node = -1;
    int primitive = -1;
    std::size_t material = 0;
    int skin = -1;
};

struct MutableModel {
    ModelAsset asset;
    std::vector<ModelCollider> colliders;
    std::optional<ModelBounds> marker;
    std::vector<VisualPrimitive> visuals;
    std::vector<Mat4> convertedWorld;
    std::vector<Mat4> sourceWorld;
    std::vector<bool> active;
};

void appendVisualPrimitive(const tinygltf::Model& model,
                           const tinygltf::Primitive& primitive,
                           const VisualPrimitive& source, const Mat4& world,
                           const JointMap* joints,
                           const ModelImportOptions& options,
                           MutableModel& output) {
    if (primitive.mode != TINYGLTF_MODE_TRIANGLES)
        fail("mesh primitive is not a triangle list");
    if (!primitive.targets.empty()) fail("morph-target meshes are unsupported");
    auto positionIt = primitive.attributes.find("POSITION");
    if (positionIt == primitive.attributes.end())
        fail("mesh primitive has no POSITION attribute");
    AccessorData positions =
        readAccessor(model, positionIt->second, options.limits.max_vertices,
                     "mesh POSITION");
    if (positions.components != 3 || positions.count == 0)
        fail("mesh POSITION must be non-empty VEC3");
    if (positions.count > std::numeric_limits<std::uint32_t>::max())
        fail("mesh vertex count exceeds 32-bit indices");

    std::vector<std::uint32_t> indices;
    if (primitive.indices >= 0) {
        indices =
            readIndices(model, primitive.indices, options.limits.max_indices);
    } else {
        if (positions.count % 3 != 0)
            fail("non-indexed triangle mesh has a non-triangle vertex count");
        indices.resize(positions.count);
        for (std::size_t i = 0; i < positions.count; ++i)
            indices[i] = static_cast<std::uint32_t>(i);
    }
    if (indices.size() % 3 != 0)
        fail("mesh index count is not a multiple of three");
    if (indices.size() > options.limits.max_indices)
        fail("mesh index limit exceeded");
    for (std::uint32_t index : indices)
        if (index >= positions.count)
            fail("mesh index is outside its vertex accessor");

    AccessorData normals;
    if (auto it = primitive.attributes.find("NORMAL");
        it != primitive.attributes.end()) {
        normals = readAccessor(model, it->second, options.limits.max_vertices,
                               "mesh NORMAL");
        if (normals.components != 3 || normals.count != positions.count)
            fail("mesh NORMAL does not match POSITION");
    }
    AccessorData texcoords;
    if (auto it = primitive.attributes.find("TEXCOORD_0");
        it != primitive.attributes.end()) {
        texcoords = readAccessor(model, it->second, options.limits.max_vertices,
                                 "mesh TEXCOORD_0");
        if (texcoords.components != 2 || texcoords.count != positions.count)
            fail("mesh TEXCOORD_0 does not match POSITION");
    }
    AccessorData tangents;
    if (auto it = primitive.attributes.find("TANGENT");
        it != primitive.attributes.end()) {
        tangents = readAccessor(model, it->second, options.limits.max_vertices,
                                "mesh TANGENT");
        if (tangents.components != 4 || tangents.count != positions.count)
            fail("mesh TANGENT does not match POSITION");
    }
    AccessorData jointValues;
    AccessorData weightValues;
    const bool hasSkinAttributes = primitive.attributes.contains("JOINTS_0") ||
                                   primitive.attributes.contains("WEIGHTS_0");
    if (source.skin >= 0) {
        if (!joints || !joints->skeleton)
            fail("skinned mesh has no loaded skeleton");
        auto jointsIt = primitive.attributes.find("JOINTS_0");
        auto weightsIt = primitive.attributes.find("WEIGHTS_0");
        if (jointsIt == primitive.attributes.end() ||
            weightsIt == primitive.attributes.end())
            fail("skinned mesh is missing JOINTS_0 or WEIGHTS_0");
        jointValues =
            readAccessor(model, jointsIt->second, options.limits.max_vertices,
                         "mesh JOINTS_0");
        weightValues =
            readAccessor(model, weightsIt->second, options.limits.max_vertices,
                         "mesh WEIGHTS_0");
        if (jointValues.components != 4 || jointValues.count != positions.count)
            fail("mesh JOINTS_0 does not match POSITION");
        if (weightValues.components != 4 ||
            weightValues.count != positions.count)
            fail("mesh WEIGHTS_0 does not match POSITION");
    } else if (hasSkinAttributes) {
        fail("mesh has skin attributes but its node has no skin");
    }

    const std::uint32_t baseVertex =
        static_cast<std::uint32_t>(output.asset.vertices.size());
    if (output.asset.vertices.size() + positions.count >
        options.limits.max_vertices)
        fail("model exceeds the vertex limit");

    std::vector<Vec3> computedNormals(positions.count, Vec3{0, 0, 0});
    if (normals.count == 0) {
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
            const std::size_t ia = indices[i];
            const std::size_t ib = indices[i + 1];
            const std::size_t ic = indices[i + 2];
            const Vec3 a{static_cast<float>(positions.values[ia * 3 + 0]),
                         static_cast<float>(positions.values[ia * 3 + 1]),
                         static_cast<float>(positions.values[ia * 3 + 2])};
            const Vec3 b{static_cast<float>(positions.values[ib * 3 + 0]),
                         static_cast<float>(positions.values[ib * 3 + 1]),
                         static_cast<float>(positions.values[ib * 3 + 2])};
            const Vec3 c{static_cast<float>(positions.values[ic * 3 + 0]),
                         static_cast<float>(positions.values[ic * 3 + 1]),
                         static_cast<float>(positions.values[ic * 3 + 2])};
            const Vec3 ab = b - a;
            const Vec3 ac = c - a;
            const Vec3 normal{ab.y * ac.z - ab.z * ac.y,
                              ab.z * ac.x - ab.x * ac.z,
                              ab.x * ac.y - ab.y * ac.x};
            computedNormals[ia] = computedNormals[ia] + normal;
            computedNormals[ib] = computedNormals[ib] + normal;
            computedNormals[ic] = computedNormals[ic] + normal;
        }
    }

    Mat4 inverseWorld;
    if (!invertAffine(world, inverseWorld))
        fail("visual node transform is not invertible");
    const auto normalTransform = [&](const Vec3d& normal) {
        const Vec3d transformed = {
            inverseWorld[0] * normal.x + inverseWorld[1] * normal.y +
                inverseWorld[2] * normal.z,
            inverseWorld[4] * normal.x + inverseWorld[5] * normal.y +
                inverseWorld[6] * normal.z,
            inverseWorld[8] * normal.x + inverseWorld[9] * normal.y +
                inverseWorld[10] * normal.z,
        };
        return normalizedOr(transformed, {0.0, 1.0, 0.0});
    };

    for (std::size_t i = 0; i < positions.count; ++i) {
        ModelVertex vertex;
        const Vec3d position{positions.values[i * 3 + 0],
                             positions.values[i * 3 + 1],
                             positions.values[i * 3 + 2]};
        const Vec3d worldPosition = transformPoint(world, position);
        vertex.position = {static_cast<float>(worldPosition.x),
                           static_cast<float>(worldPosition.y),
                           static_cast<float>(worldPosition.z)};
        if (normals.count > 0) {
            const Vec3d normal{normals.values[i * 3 + 0],
                               normals.values[i * 3 + 1],
                               normals.values[i * 3 + 2]};
            const Vec3d transformed = normalTransform(normal);
            vertex.normal = {static_cast<float>(transformed.x),
                             static_cast<float>(transformed.y),
                             static_cast<float>(transformed.z)};
        } else {
            Vec3 normal = computedNormals[i];
            const double length = std::sqrt(double(normal.x) * normal.x +
                                            double(normal.y) * normal.y +
                                            double(normal.z) * normal.z);
            if (length > 1e-12) {
                normal.x = float(normal.x / length);
                normal.y = float(normal.y / length);
                normal.z = float(normal.z / length);
            } else {
                normal = {0, 1, 0};
            }
            const Vec3d transformed =
                normalTransform({normal.x, normal.y, normal.z});
            vertex.normal = {static_cast<float>(transformed.x),
                             static_cast<float>(transformed.y),
                             static_cast<float>(transformed.z)};
        }
        if (texcoords.count > 0) {
            vertex.u = static_cast<float>(texcoords.values[i * 2 + 0]);
            vertex.v = static_cast<float>(texcoords.values[i * 2 + 1]);
        }
        if (tangents.count > 0) {
            const Vec3d tangent{tangents.values[i * 4 + 0],
                                tangents.values[i * 4 + 1],
                                tangents.values[i * 4 + 2]};
            const Vec3d transformed = normalizedOr(
                transformDirection(world, tangent), {1.0, 0.0, 0.0});
            vertex.tangent = {static_cast<float>(transformed.x),
                              static_cast<float>(transformed.y),
                              static_cast<float>(transformed.z)};
        }
        if (jointValues.count > 0) {
            double weightSum = 0.0;
            for (int component = 0; component < 4; ++component) {
                const double weight =
                    weightValues
                        .values[i * 4 + static_cast<std::size_t>(component)];
                if (weight < -1e-5) fail("mesh skin weight is negative");
                const double clamped = std::max(0.0, weight);
                weightSum += clamped;
                vertex.weights[static_cast<std::size_t>(component)] =
                    static_cast<float>(clamped);
            }
            if (weightSum > 1e-9) {
                for (float& weight : vertex.weights)
                    weight = static_cast<float>(weight / weightSum);
            } else {
                vertex.weights = {1.0f, 0.0f, 0.0f, 0.0f};
            }
            for (int component = 0; component < 4; ++component) {
                const double rawJoint =
                    jointValues
                        .values[i * 4 + static_cast<std::size_t>(component)];
                if (rawJoint < 0.0 || std::floor(rawJoint) != rawJoint)
                    fail("mesh joint index must be a non-negative integer");
                const std::size_t skinJoint =
                    static_cast<std::size_t>(rawJoint);
                if (skinJoint >= joints->jointToNode.size())
                    fail("mesh joint index is outside the skin");
                const int skeletonJoint =
                    joints->nodeToJoint[static_cast<std::size_t>(
                        joints->jointToNode[skinJoint])];
                if (skeletonJoint < 0)
                    fail("mesh joint is not part of the skeleton");
                vertex.joints[static_cast<std::size_t>(component)] =
                    static_cast<std::uint16_t>(skeletonJoint);
            }
        }
        output.asset.vertices.push_back(vertex);
    }

    // Primitive ranges accumulate in LOD0; higher LODs are generated after
    // every primitive has contributed its vertices.
    if (output.asset.lods.empty()) output.asset.lods.push_back({});
    ModelLod& lod = output.asset.lods.front();
    const std::size_t indexStart = lod.indices.size();
    for (std::uint32_t index : indices)
        lod.indices.push_back(baseVertex + index);
    lod.submeshes.push_back({static_cast<std::uint32_t>(indexStart),
                             static_cast<std::uint32_t>(indices.size()),
                             static_cast<std::uint32_t>(source.material)});
}

// ---------------------------------------------------------------------------
// glTF model

void processColliderNode(const tinygltf::Model& model,
                         const tinygltf::Node& node, const Mat4& world,
                         const ColliderName& name,
                         const ModelImportOptions& options,
                         MutableModel& output) {
    if (node.mesh < 0 || node.mesh >= static_cast<int>(model.meshes.size()))
        fail("collider node '" + node.name + "' has no mesh");
    const tinygltf::Mesh& mesh =
        model.meshes[static_cast<std::size_t>(node.mesh)];
    if (mesh.primitives.empty())
        fail("collider node '" + node.name + "' has an empty mesh");
    std::vector<Vec3d> localPoints;
    std::vector<Vec3d> worldPoints;
    std::vector<std::uint32_t> indices;
    for (const tinygltf::Primitive& primitive : mesh.primitives) {
        if (primitive.mode != TINYGLTF_MODE_TRIANGLES)
            fail("collider mesh is not a triangle list");
        if (!primitive.targets.empty())
            fail("morph-target colliders are unsupported");
        auto positionIt = primitive.attributes.find("POSITION");
        if (positionIt == primitive.attributes.end())
            fail("collider mesh has no POSITION attribute");
        AccessorData positions =
            readAccessor(model, positionIt->second, options.limits.max_vertices,
                         "collider POSITION");
        if (positions.components != 3 || positions.count == 0)
            fail("collider POSITION must be non-empty VEC3");
        const std::uint32_t base =
            static_cast<std::uint32_t>(localPoints.size());
        for (std::size_t i = 0; i < positions.count; ++i) {
            const Vec3d point{positions.values[i * 3 + 0],
                              positions.values[i * 3 + 1],
                              positions.values[i * 3 + 2]};
            localPoints.push_back(point);
            worldPoints.push_back(transformPoint(world, point));
        }
        std::vector<std::uint32_t> primitiveIndices;
        if (primitive.indices >= 0)
            primitiveIndices = readIndices(model, primitive.indices,
                                           options.limits.max_indices);
        else {
            if (positions.count % 3 != 0)
                fail("collider mesh has an invalid non-indexed vertex count");
            primitiveIndices.resize(positions.count);
            for (std::size_t i = 0; i < positions.count; ++i)
                primitiveIndices[i] = static_cast<std::uint32_t>(i);
        }
        if (primitiveIndices.size() % 3 != 0)
            fail("collider index count is not a multiple of three");
        for (std::uint32_t index : primitiveIndices) {
            if (index >= positions.count)
                fail("collider index is outside its vertex accessor");
            indices.push_back(base + index);
        }
    }
    if (indices.empty())
        fail("collider node '" + node.name + "' has no triangles");
    if (name.kind == ColliderNameKind::Marker) {
        ModelBounds localBounds{};
        if (!meshLocalBox(localPoints, indices, localBounds))
            fail("COLLIDER_BOUNDS must be exactly one real box mesh");
        requireOrthogonalBox(world);
        std::array<Vec3d, 8> corners{};
        for (int index = 0; index < 8; ++index) {
            corners[static_cast<std::size_t>(index)] = {
                (index & 1) ? localBounds.max.x : localBounds.min.x,
                (index & 2) ? localBounds.max.y : localBounds.min.y,
                (index & 4) ? localBounds.max.z : localBounds.min.z,
            };
        }
        std::vector<Vec3d> transformed;
        transformed.reserve(8);
        for (const Vec3d& corner : corners)
            transformed.push_back(transformPoint(world, corner));
        ModelBounds bounds = boundsOf(transformed);
        if (!isValid(bounds))
            fail("COLLIDER_BOUNDS resolves to an empty bounds box");
        if (bounds.extentX() > options.limits.max_bounds_extent + 1e-6 ||
            bounds.extentY() > options.limits.max_bounds_extent + 1e-6 ||
            bounds.extentZ() > options.limits.max_bounds_extent + 1e-6)
            fail("COLLIDER_BOUNDS exceeds the 16-tile local cap");
        if (output.marker)
            fail("model has more than one COLLIDER_BOUNDS marker");
        output.marker = bounds;
        return;
    }

    if (output.colliders.size() >= options.limits.max_colliders)
        fail("model exposes too many physical colliders");
    for (const ModelCollider& existing : output.colliders)
        if (existing.name == name.token)
            fail("duplicate collider name '" + name.token + "'");

    ModelCollider collider;
    collider.name = name.token;
    collider.role = name.role;
    ModelBounds localBounds{};
    if (meshLocalBox(localPoints, indices, localBounds)) {
        requireOrthogonalBox(world);
        collider.kind = ModelColliderKind::Box;
        for (int index = 0; index < 8; ++index) {
            const Vec3d corner{
                (index & 1) ? localBounds.max.x : localBounds.min.x,
                (index & 2) ? localBounds.max.y : localBounds.min.y,
                (index & 4) ? localBounds.max.z : localBounds.min.z,
            };
            collider.box[static_cast<std::size_t>(index)] =
                transformPoint(world, corner);
        }
        collider.bounds = boundsOf(
            std::vector<Vec3d>(collider.box.begin(), collider.box.end()));
    } else {
        UniquePoints unique = uniquePoints(worldPoints);
        if (unique.points.size() < 4)
            fail("collider '" + node.name + "' is degenerate");
        collider.kind = ModelColliderKind::Hull;
        collider.hull = std::move(unique.points);
        collider.bounds = boundsOf(collider.hull);
    }
    if (!isValid(collider.bounds))
        fail("collider '" + node.name + "' resolves to empty bounds");
    if (name.role != ModelSupportRole::None) {
        collider.support_regions =
            buildSupportRegions(worldPoints, indices, name.role,
                                options.limits.max_support_regions);
        if (collider.support_regions.empty())
            fail(
                std::string("collider '") + node.name +
                "' exposes no sufficiently " +
                (name.role == ModelSupportRole::Floor ? "upward" : "vertical") +
                " support region");
    }
    output.colliders.push_back(std::move(collider));
}

void traverseGltfNodes(const tinygltf::Model& model, int nodeIndex,
                       const Mat4& parentWorld,
                       const CoordinateConversion& conversion,
                       const ModelImportOptions& options, MutableModel& output,
                       std::vector<int>& activeNodes) {
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(model.nodes.size()))
        fail("scene references an invalid node");
    if (std::find(activeNodes.begin(), activeNodes.end(), nodeIndex) !=
        activeNodes.end())
        fail("node hierarchy contains a cycle");
    activeNodes.push_back(nodeIndex);
    const tinygltf::Node& node =
        model.nodes[static_cast<std::size_t>(nodeIndex)];
    const Mat4 sourceLocal = nodeLocalMatrix(node);
    const Mat4 sourceWorld = multiply(parentWorld, sourceLocal);
    const Mat4 convertedWorld = multiply(conversion.forward, sourceWorld);
    output.sourceWorld[static_cast<std::size_t>(nodeIndex)] = sourceWorld;
    output.convertedWorld[static_cast<std::size_t>(nodeIndex)] = convertedWorld;
    output.active[static_cast<std::size_t>(nodeIndex)] = true;

    if (auto colliderName = parseColliderName(node.name)) {
        processColliderNode(model, node, convertedWorld, *colliderName, options,
                            output);
        // Collider helper subtrees never contribute to rendering or bounds.
        activeNodes.pop_back();
        return;
    }

    if (node.mesh >= 0) {
        if (node.mesh >= static_cast<int>(model.meshes.size()))
            fail("node '" + node.name + "' references a missing mesh");
        const tinygltf::Mesh& mesh =
            model.meshes[static_cast<std::size_t>(node.mesh)];
        if (mesh.primitives.empty())
            fail("node '" + node.name + "' has an empty mesh");
        for (std::size_t primitiveIndex = 0;
             primitiveIndex < mesh.primitives.size(); ++primitiveIndex) {
            const tinygltf::Primitive& primitive =
                mesh.primitives[primitiveIndex];
            std::size_t material = 0;
            if (primitive.material >= 0) {
                if (primitive.material >=
                    static_cast<int>(model.materials.size()))
                    fail("primitive references a missing material");
                material = static_cast<std::size_t>(primitive.material) + 1;
            }
            output.visuals.push_back({nodeIndex,
                                      static_cast<int>(primitiveIndex),
                                      material, node.skin});
        }
    }

    for (int child : node.children)
        traverseGltfNodes(model, child, sourceWorld, conversion, options,
                          output, activeNodes);
    activeNodes.pop_back();
}

void buildLods(ModelAsset& asset, const ModelImportOptions& options) {
    if (asset.lods.empty()) fail("model has no renderable triangles");
    ModelLod& lod0 = asset.lods.front();
    if (lod0.indices.empty()) fail("model has no renderable triangles");
    const std::size_t vertexCount = asset.vertices.size();
    for (std::uint32_t index : lod0.indices)
        if (index >= vertexCount)
            fail("visual index is outside the vertex array");
    if (!options.generate_lods) return;
    if (options.lod_ratios.size() + 1 > options.limits.max_lods)
        fail("too many LOD ratios requested");
    if (asset.vertices.size() < 32 || lod0.indices.size() < 48) return;

    // Keep the authored ranges by value. Appending generated LODs below may
    // reallocate asset.lods, and a reference to the first element would then
    // point at freed storage (which Release optimization exposes as a crash).
    const std::vector<std::uint32_t> baseIndices = lod0.indices;
    const std::vector<ModelSubmeshRange> baseSubmeshes = lod0.submeshes;

    std::vector<float> positions;
    positions.resize(asset.vertices.size() * 3);
    for (std::size_t i = 0; i < asset.vertices.size(); ++i) {
        positions[i * 3 + 0] = asset.vertices[i].position.x;
        positions[i * 3 + 1] = asset.vertices[i].position.y;
        positions[i * 3 + 2] = asset.vertices[i].position.z;
    }

    float previousError = 0.0f;
    float previousRatio = 1.0f;
    for (float ratio : options.lod_ratios) {
        if (!(std::isfinite(ratio) && ratio > 0.0f && ratio < 1.0f))
            fail("LOD ratio must be between zero and one");
        if (!(ratio < previousRatio))
            fail("LOD ratios must be strictly decreasing");
        previousRatio = ratio;
        ModelLod lod;
        lod.error = 0.0f;
        bool reduced = false;
        for (const ModelSubmeshRange& range : baseSubmeshes) {
            if (range.first_index > baseIndices.size() ||
                range.index_count > baseIndices.size() - range.first_index)
                fail("LOD0 submesh range is invalid");
            const std::uint32_t* sourceIndices =
                baseIndices.data() + range.first_index;
            const std::size_t sourceCount = range.index_count;
            if (sourceCount < 3) continue;
            std::size_t target = static_cast<std::size_t>(
                std::floor(double(sourceCount) * double(ratio)));
            target = std::max<std::size_t>(3, target / 3 * 3);
            target = std::min(target, sourceCount);
            std::vector<std::uint32_t> destination(sourceCount);
            float error = 0.0f;
            // `positions` is a packed float3 array, not a ModelVertex array:
            // keep the stride in step with the data actually passed.
            constexpr std::size_t PositionStride = sizeof(float) * 3;
            std::size_t result = meshopt_simplify(
                destination.data(), sourceIndices, sourceCount,
                positions.data(), asset.vertices.size(), PositionStride,
                target, options.max_lod_error, 0, &error);
            bool valid =
                result >= 3 && result <= sourceCount && result % 3 == 0;
            for (std::size_t i = 0; valid && i < result; ++i)
                if (destination[i] >= vertexCount) valid = false;
            if (!valid) {
                // Poor topology can prevent simplification. Keeping the
                // authored range at this LOD is safer than dropping content.
                result = sourceCount;
                error = 0.0f;
                for (std::size_t i = 0; i < sourceCount; ++i)
                    destination[i] = sourceIndices[i];
            }
            const std::uint32_t first =
                static_cast<std::uint32_t>(lod.indices.size());
            for (std::size_t i = 0; i < result; ++i)
                lod.indices.push_back(destination[i]);
            lod.submeshes.push_back(
                {first, static_cast<std::uint32_t>(result), range.material});
            lod.error = std::max(lod.error, error);
            if (result < sourceCount) reduced = true;
        }
        if (!reduced) continue;
        if (!(lod.error >= previousError))
            lod.error = std::nextafter(previousError, 1.0f);
        previousError = lod.error;
        asset.lods.push_back(std::move(lod));
    }
}

ModelImportResult importGltf(const std::filesystem::path& sourcePath,
                             const std::string& sourceBytes,
                             const ModelImportOptions& options,
                             const CoordinateConversion& conversion) {
    if (sourceBytes.size() > options.limits.max_source_bytes)
        fail("model source exceeds the byte limit");
    tinygltf::TinyGLTF loader;
    FsContext fs;
    fs.root = options.asset_root.empty() ? sourcePath.parent_path()
                                         : options.asset_root;
    fs.max_bytes = options.limits.max_dependency_bytes;
    tinygltf::FsCallbacks callbacks = makeFsCallbacks();
    callbacks.user_data = &fs;
    std::string error;
    if (!loader.SetFsCallbacks(callbacks, &error)) fail(error);
    tinygltf::Model model;
    std::string warning;
    bool loaded = false;
    if (sourcePath.extension() == ".gltf") {
        loaded = loader.LoadASCIIFromFile(&model, &error, &warning,
                                          sourcePath.string());
    } else {
        loaded = loader.LoadBinaryFromFile(&model, &error, &warning,
                                           sourcePath.string());
    }
    if (!fs.error.empty()) fail(fs.error);
    if (!loaded) {
        if (!error.empty()) fail(error);
        fail("tinygltf could not load the model");
    }
    if (!error.empty()) fail(error);
    if (model.nodes.size() > options.limits.max_nodes)
        fail("model exceeds the node limit");
    if (model.meshes.empty()) fail("model has no meshes");

    std::vector<int> parentOf(model.nodes.size(), -1);
    for (int node = 0; node < static_cast<int>(model.nodes.size()); ++node) {
        for (int child : model.nodes[static_cast<std::size_t>(node)].children) {
            if (child < 0 || child >= static_cast<int>(model.nodes.size()))
                fail("node hierarchy references an invalid child");
            if (parentOf[static_cast<std::size_t>(child)] != -1)
                fail("node has more than one parent");
            parentOf[static_cast<std::size_t>(child)] = node;
        }
    }
    std::vector<int> roots;
    if (!model.scenes.empty()) {
        const int sceneIndex = model.defaultScene >= 0 ? model.defaultScene : 0;
        if (sceneIndex < 0 ||
            sceneIndex >= static_cast<int>(model.scenes.size()))
            fail("model default scene is invalid");
        roots = model.scenes[static_cast<std::size_t>(sceneIndex)].nodes;
    } else {
        for (int node = 0; node < static_cast<int>(model.nodes.size()); ++node)
            if (parentOf[static_cast<std::size_t>(node)] < 0)
                roots.push_back(node);
    }
    if (roots.empty()) fail("model scene has no root nodes");

    MutableModel output;
    output.asset.source_path = normalizedDisplay(sourcePath);
    output.asset.format = ModelSourceFormat::Gltf;
    output.sourceWorld.assign(model.nodes.size(), identityMatrix());
    output.convertedWorld.assign(model.nodes.size(), identityMatrix());
    output.active.assign(model.nodes.size(), false);
    // Always reserve material 0 for primitives without a glTF material.
    output.asset.materials.push_back(defaultMaterial());
    if (model.materials.size() + 1 > options.limits.max_materials)
        fail("model exposes too many materials");
    for (std::size_t i = 0; i < model.materials.size(); ++i)
        output.asset.materials.push_back(
            convertMaterial(model.materials[i], model, i));

    std::vector<int> activeNodes;
    for (int root : roots)
        traverseGltfNodes(model, root, identityMatrix(), conversion, options,
                          output, activeNodes);

    // A model may only use one skin. Reject multiple skins even when only one
    // is referenced: animation/skeleton ownership would be ambiguous.
    if (model.skins.size() > 1)
        fail("models with multiple skins are unsupported");
    std::optional<JointMap> joints;
    if (model.skins.size() == 1) {
        joints = buildSkeleton(model, model.skins.front(), output.sourceWorld,
                               output.convertedWorld, output.active, conversion,
                               options);
    }
    for (const VisualPrimitive& visual : output.visuals)
        if (visual.skin >= 0 && !joints)
            fail("visual node references a missing skin");
    if (joints) {
        output.asset.skeleton = joints->skeleton;
        output.asset.animations =
            buildAnimations(model, *joints, conversion, options);
    } else if (!model.animations.empty()) {
        fail("model has animation clips but no skin");
    }

    output.asset.images = convertImages(model, options.limits);

    // Material image indices must exist.
    for (const ModelMaterial& material : output.asset.materials) {
        for (int image : {material.base_color_image, material.normal_image,
                          material.emissive_image}) {
            if (image >= 0 &&
                image >= static_cast<int>(output.asset.images.size()))
                fail("material references a texture that failed to load");
        }
    }

    output.asset.lods.clear();
    output.asset.lods.push_back({});
    // Rebuild visuals now that the skeleton (and joint remap) exists.
    for (const VisualPrimitive& visual : output.visuals) {
        const tinygltf::Node& node =
            model.nodes[static_cast<std::size_t>(visual.node)];
        const tinygltf::Mesh& mesh =
            model.meshes[static_cast<std::size_t>(node.mesh)];
        const tinygltf::Primitive& primitive =
            mesh.primitives[static_cast<std::size_t>(visual.primitive)];
        if (visual.skin >= 0 && visual.skin != 0)
            fail("models with multiple skins are unsupported");
        appendVisualPrimitive(
            model, primitive, visual,
            output.convertedWorld[static_cast<std::size_t>(visual.node)],
            joints ? &*joints : nullptr, options, output);
    }
    if (output.asset.vertices.empty())
        fail("model has no visible mesh geometry");
    {
        std::vector<Vec3d> points;
        points.reserve(output.asset.vertices.size());
        for (const ModelVertex& vertex : output.asset.vertices)
            points.push_back(
                {vertex.position.x, vertex.position.y, vertex.position.z});
        output.asset.render_bounds = boundsOf(points);
    }
    buildLods(output.asset, options);

    output.asset.bounds_marker = output.marker;
    output.asset.colliders = std::move(output.colliders);

    // Track external buffers/images by the raw bytes tinygltf read.
    for (const auto& [path, hash] : fs.hashes) {
        const std::filesystem::path absolute(path);
        if (absolute == std::filesystem::path(normalizedDisplay(sourcePath)))
            continue;
        std::error_code relativeError;
        const auto relative =
            std::filesystem::relative(absolute, fs.root, relativeError);
        if (relativeError) continue;
        output.asset.dependencies.push_back({relative.generic_string(), hash});
    }
    std::sort(output.asset.dependencies.begin(),
              output.asset.dependencies.end(),
              [](const ModelDependency& a, const ModelDependency& b) {
                  return a.relative_path < b.relative_path;
              });
    std::ostringstream content;
    content << "gltf;" << optionsSignature(options)
            << ";source=" << stable_hash::fnv1a64(sourceBytes);
    for (const ModelDependency& dependency : output.asset.dependencies)
        content << ";" << dependency.relative_path << "=" << dependency.hash;
    output.asset.content_hash = hexHash(stable_hash::fnv1a64(content.str()));

    ModelImportResult result;
    result.asset = std::make_shared<ModelAsset>(std::move(output.asset));
    return result;
}

// ---------------------------------------------------------------------------
// OBJ model

ModelImportResult importObj(const std::filesystem::path& sourcePath,
                            const ModelImportOptions& options,
                            const CoordinateConversion& conversion) {
    const Bytes sourceBytes = FileIO::readBytes(sourcePath);
    if (sourceBytes.size() > options.limits.max_source_bytes)
        fail("OBJ source exceeds the byte limit");
    const std::string sourceText(
        reinterpret_cast<const char*>(sourceBytes.data()), sourceBytes.size());
    // Parse material libraries ourselves so an OBJ cannot make tinyobjloader
    // read outside the approved asset root.
    std::string materialText;
    std::vector<ModelDependency> dependencies;
    std::istringstream lines(sourceText);
    std::string line;
    const std::filesystem::path root = options.asset_root.empty()
                                           ? sourcePath.parent_path()
                                           : options.asset_root;
    while (std::getline(lines, line)) {
        if (!line.starts_with("mtllib")) continue;
        std::string relative = line.substr(6);
        const auto first = relative.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        relative = relative.substr(first);
        while (!relative.empty() &&
               (relative.back() == '\r' || relative.back() == ' ' ||
                relative.back() == '\t'))
            relative.pop_back();
        validateRelativePath(relative, "OBJ material library");
        const std::filesystem::path path =
            sourcePath.parent_path() / std::filesystem::path(relative);
        if (!pathContained(root, path))
            fail("OBJ material library escapes the asset root: " + relative);
        std::error_code sizeError;
        const std::uintmax_t size = std::filesystem::file_size(path, sizeError);
        if (sizeError || size > options.limits.max_dependency_bytes)
            fail("cannot read OBJ material library: " + relative);
        const Bytes materialBytes = FileIO::readBytes(path);
        materialText.append(reinterpret_cast<const char*>(materialBytes.data()),
                            materialBytes.size());
        materialText.push_back('\n');
    }

    tinyobj::ObjReader reader;
    tinyobj::ObjReaderConfig config;
    config.triangulate = true;
    config.vertex_color = false;
    if (!reader.ParseFromString(sourceText, materialText, config))
        fail(reader.Error().empty() ? "tinyobjloader could not load the model"
                                    : reader.Error());
    if (!reader.Valid())
        fail(reader.Error().empty() ? "invalid OBJ model" : reader.Error());
    const tinyobj::attrib_t& attributes = reader.GetAttrib();
    const std::vector<tinyobj::shape_t>& shapes = reader.GetShapes();
    if (shapes.empty()) fail("OBJ model has no shapes");

    ModelAsset asset;
    asset.source_path = normalizedDisplay(sourcePath);
    asset.format = ModelSourceFormat::Obj;
    asset.materials.push_back(defaultMaterial());
    std::map<std::string, std::size_t> materialIndex;
    for (const tinyobj::material_t& material : reader.GetMaterials()) {
        if (asset.materials.size() >= options.limits.max_materials)
            fail("OBJ model exposes too many materials");
        ModelMaterial converted;
        converted.name = material.name;
        converted.base_color = {static_cast<float>(material.diffuse[0]),
                                static_cast<float>(material.diffuse[1]),
                                static_cast<float>(material.diffuse[2]),
                                static_cast<float>(material.dissolve)};
        asset.materials.push_back(std::move(converted));
        materialIndex[material.name] = asset.materials.size() - 1;
    }

    ModelLod lod;
    std::vector<Vec3d> points;
    for (const tinyobj::shape_t& shape : shapes) {
        const tinyobj::mesh_t& mesh = shape.mesh;
        if (mesh.indices.empty()) continue;
        std::size_t material = 0;
        if (!mesh.material_ids.empty() && mesh.material_ids.front() >= 0) {
            const int id = mesh.material_ids.front();
            if (id >= static_cast<int>(reader.GetMaterials().size()))
                fail("OBJ shape references a missing material");
            material = static_cast<std::size_t>(id) + 1;
        }
        const std::size_t firstIndex = lod.indices.size();
        for (const tinyobj::index_t& index : mesh.indices) {
            if (index.vertex_index < 0 ||
                static_cast<std::size_t>(index.vertex_index) * 3 + 2 >=
                    attributes.vertices.size())
                fail("OBJ index is outside the vertex array");
            ModelVertex vertex;
            const Vec3d position{
                attributes
                    .vertices[static_cast<std::size_t>(index.vertex_index) * 3 +
                              0],
                attributes
                    .vertices[static_cast<std::size_t>(index.vertex_index) * 3 +
                              1],
                attributes
                    .vertices[static_cast<std::size_t>(index.vertex_index) * 3 +
                              2]};
            const Vec3d worldPosition = conversion.point(position);
            vertex.position = {static_cast<float>(worldPosition.x),
                               static_cast<float>(worldPosition.y),
                               static_cast<float>(worldPosition.z)};
            points.push_back(worldPosition);
            if (index.normal_index >= 0 &&
                static_cast<std::size_t>(index.normal_index) * 3 + 2 <
                    attributes.normals.size()) {
                const Vec3d normal = conversion.direction(
                    {attributes.normals
                         [static_cast<std::size_t>(index.normal_index) * 3 + 0],
                     attributes.normals
                         [static_cast<std::size_t>(index.normal_index) * 3 + 1],
                     attributes
                         .normals[static_cast<std::size_t>(index.normal_index) *
                                      3 +
                                  2]});
                vertex.normal = {static_cast<float>(normal.x),
                                 static_cast<float>(normal.y),
                                 static_cast<float>(normal.z)};
            }
            if (index.texcoord_index >= 0 &&
                static_cast<std::size_t>(index.texcoord_index) * 2 + 1 <
                    attributes.texcoords.size()) {
                vertex.u = attributes.texcoords[static_cast<std::size_t>(
                                                    index.texcoord_index) *
                                                    2 +
                                                0];
                vertex.v = attributes.texcoords[static_cast<std::size_t>(
                                                    index.texcoord_index) *
                                                    2 +
                                                1];
            }
            asset.vertices.push_back(vertex);
            lod.indices.push_back(
                static_cast<std::uint32_t>(asset.vertices.size() - 1));
        }
        if (lod.indices.size() % 3 != 0) {
            lod.indices.resize(firstIndex);
            continue;
        }
        lod.submeshes.push_back(
            {static_cast<std::uint32_t>(firstIndex),
             static_cast<std::uint32_t>(lod.indices.size() - firstIndex),
             static_cast<std::uint32_t>(material)});
    }
    if (asset.vertices.empty() || points.empty())
        fail("OBJ model has no visible triangles");
    asset.render_bounds = boundsOf(points);
    asset.lods.push_back(std::move(lod));
    buildLods(asset, options);
    std::sort(dependencies.begin(), dependencies.end(),
              [](const ModelDependency& a, const ModelDependency& b) {
                  return a.relative_path < b.relative_path;
              });
    asset.dependencies = dependencies;
    std::ostringstream content;
    content << "obj;" << optionsSignature(options) << ";source="
            << hashFile(sourcePath, options.limits.max_source_bytes);
    for (const ModelDependency& dependency : asset.dependencies)
        content << ";" << dependency.relative_path << "=" << dependency.hash;
    asset.content_hash = hexHash(stable_hash::fnv1a64(content.str()));
    ModelImportResult result;
    result.asset = std::make_shared<ModelAsset>(std::move(asset));
    return result;
}

}  // namespace

std::filesystem::path resolveAssetPath(const std::filesystem::path& asset_root,
                                       std::string_view relative_path,
                                       std::string* error) {
    const auto report = [&](std::string message) {
        if (error) *error = std::move(message);
        return std::filesystem::path{};
    };
    try {
        validateRelativePath(relative_path, "asset path");
        const std::filesystem::path base =
            (asset_root.empty() ? std::filesystem::current_path()
                                : asset_root) /
            "assets";
        const std::filesystem::path candidate =
            base / std::filesystem::path(std::string(relative_path));
        if (!pathContained(base, candidate))
            return report("asset path escapes the asset root: " +
                          std::string(relative_path));
        return candidate;
    } catch (const std::exception& failure) {
        return report(failure.what());
    }
}

ModelImportResult importModel(const std::filesystem::path& source_path,
                              const ModelImportOptions& options) {
    ModelImportResult result;
    try {
        const std::filesystem::path source =
            std::filesystem::weakly_canonical(source_path);
        if (!std::filesystem::is_regular_file(source))
            fail("model file does not exist: " + normalizedDisplay(source));
        if (!options.asset_root.empty() &&
            !pathContained(options.asset_root, source))
            fail("model source escapes the asset root: " +
                 normalizedDisplay(source));
        const std::string extension = source.extension().string();
        if (extension != ".glb" && extension != ".gltf" && extension != ".obj")
            fail("unsupported model format '" + extension + "'");
        const CoordinateConversion conversion = makeConversion(options);
        if (extension == ".obj") return importObj(source, options, conversion);
        const std::uintmax_t size = std::filesystem::file_size(source);
        if (size > options.limits.max_source_bytes)
            fail("model source exceeds the byte limit");
        Bytes bytes = FileIO::readBytes(source);
        const std::string sourceBytes(
            reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return importGltf(source, sourceBytes, options, conversion);
    } catch (const std::exception& failure) {
        result.error = failure.what();
        return result;
    }
}

bool supportRegionContains(const ModelSupportRegion& region, const Vec3d& point,
                           double epsilon) {
    if (region.boundary.size() < 3) return false;
    const double planeDistance = dot(region.normal, point) - region.offset;
    if (std::abs(planeDistance) > epsilon) return false;
    const Vec3d helper = std::abs(region.normal.y) < 0.9 ? Vec3d{0.0, 1.0, 0.0}
                                                         : Vec3d{1.0, 0.0, 0.0};
    const Vec3d u = normalizedOr(cross(region.normal, helper), {1.0, 0.0, 0.0});
    const Vec3d v = normalizedOr(cross(region.normal, u), {0.0, 0.0, 1.0});
    const double x = dot(point, u);
    const double y = dot(point, v);
    bool inside = true;
    int sign = 0;
    for (std::size_t i = 0; i < region.boundary.size(); ++i) {
        const Vec3d& a = region.boundary[i];
        const Vec3d& b = region.boundary[(i + 1) % region.boundary.size()];
        const double ax = dot(a, u);
        const double ay = dot(a, v);
        const double bx = dot(b, u);
        const double by = dot(b, v);
        const double crossValue = (bx - ax) * (y - ay) - (by - ay) * (x - ax);
        const int direction = crossValue > epsilon    ? 1
                              : crossValue < -epsilon ? -1
                                                      : 0;
        if (direction == 0) continue;
        if (sign == 0)
            sign = direction;
        else if (sign != direction) {
            inside = false;
            break;
        }
    }
    return inside;
}

const ModelSupportRegion* findSupportRegion(const ModelCollider& collider,
                                            ModelSupportRole role,
                                            const Vec3d& point,
                                            double epsilon) {
    for (const ModelSupportRegion& region : collider.support_regions) {
        if (region.role != role) continue;
        if (supportRegionContains(region, point, epsilon)) return &region;
    }
    return nullptr;
}

}  // namespace anym::render
