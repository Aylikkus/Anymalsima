#include "world/save/world_meta.hpp"

#include <chrono>
#include <cmath>
#include <ctime>
#include <limits>
#include <stdexcept>

namespace {
const char* const KnownKeys[] = {"formatVersion",
                                 "generatorVersion",
                                 "seed",
                                 "width",
                                 "height",
                                 "shape",
                                 "projectionVersion",
                                 "createdAt",
                                 "lastPlayed",
                                 "startRegion",
                                 "startTile",
                                 "camera",
                                 "worldDays"};

const char* shapeName(WorldShape shape) {
    return shape == WorldShape::SphereOctahedral ? "sphere_octahedral"
                                                 : "torus";
}

WorldShape readShape(const Json& value) {
    if (!value.is_string()) throw std::runtime_error("invalid world shape");
    const std::string name = value.get<std::string>();
    if (name == "torus") return WorldShape::Torus;
    if (name == "sphere_octahedral") return WorldShape::SphereOctahedral;
    throw std::runtime_error("unknown world shape");
}

int readProjectionVersion(const Json& value) {
    if (!value.is_number_integer() && !value.is_number_unsigned())
        throw std::runtime_error("invalid world projection version");
    const long long version = value.get<long long>();
    if (version < 0 || version > std::numeric_limits<int>::max())
        throw std::runtime_error("invalid world projection version");
    return int(version);
}

double readFinite(double value) {
    if (!std::isfinite(value)) throw std::runtime_error("invalid camera");
    return value;
}
}  // namespace

Json WorldMeta::serialize() const {
    Json j = extra.is_object() ? extra : Json::object();
    j["formatVersion"] = formatVersion;
    j["generatorVersion"] = generatorVersion;
    // Stored as a string: JSON tools commonly lose 64-bit integer precision.
    j["seed"] = std::to_string(seed);
    j["width"] = width;
    j["height"] = height;
    j["shape"] = shapeName(shape);
    j["projectionVersion"] = projectionVersion;
    j["createdAt"] = createdAt;
    j["lastPlayed"] = lastPlayed;
    j["startRegion"] = {startRegion.x, startRegion.y};
    j.erase("startTile");
    if (startTile) j["startTile"] = {startTile->x, startTile->y};
    j["worldDays"] = worldDays;
    if (camera)
        j["camera"] = {
            {"position",
             {camera->position.x, camera->position.y, camera->position.z}},
            {"yaw", camera->yaw},
            {"pitch", camera->pitch},
            {"distance", camera->distance},
        };
    return j;
}

void WorldMeta::deserialize(const Json& j) {
    if (!j.is_object()) throw std::runtime_error("world.json is not an object");
    formatVersion = 0;
    if (const auto version = j.find("formatVersion"); version != j.end()) {
        if (!version->is_number_integer() || *version < 1 ||
            *version > std::numeric_limits<int>::max())
            throw std::runtime_error("invalid world format version");
        formatVersion = version->get<int>();
    }
    generatorVersion = j.value("generatorVersion", 1);
    seed = std::stoull(j.at("seed").get<std::string>());
    width = j.at("width").get<int>();
    height = j.at("height").get<int>();

    // Shape and projection are part of the save's identity, not its generator
    // revision. Missing means the original Torus world. A non-Torus declaration
    // is only valid from format 5 onward, which older builds reject outright.
    shape = WorldShape::Torus;
    if (const auto it = j.find("shape"); it != j.end()) shape = readShape(*it);
    projectionVersion = TorusProjectionVersion;
    if (const auto it = j.find("projectionVersion"); it != j.end())
        projectionVersion = readProjectionVersion(*it);
    if (formatVersion < FormatVersion && shape != WorldShape::Torus)
        throw std::runtime_error("world shape requires a newer format");
    if (!validWorldDimensions(shape, width, height))
        throw std::runtime_error("invalid world dimensions for its shape");
    if (projectionVersion != defaultProjectionVersion(shape))
        throw std::runtime_error("unsupported world projection version");

    createdAt = j.value("createdAt", std::string{});
    lastPlayed = j.value("lastPlayed", createdAt);
    if (auto it = j.find("startRegion"); it != j.end() && it->size() == 2)
        startRegion = {(*it)[0].get<uint32_t>(), (*it)[1].get<uint32_t>()};
    startTile.reset();
    if (auto it = j.find("startTile"); it != j.end() && it->size() == 2) {
        Vec2u tile{(*it)[0].get<uint32_t>(), (*it)[1].get<uint32_t>()};
        // Stored columns are canonical; keep a hand-edited or older value
        // inside this world so the tile provides a safe region.
        if (width > 0) {
            const uint64_t periodX = uint64_t(width) * WorldWrap::RegionSize;
            tile.x = uint32_t(tile.x % periodX);
        }
        if (height > 0) {
            const uint64_t periodZ = uint64_t(height) * WorldWrap::RegionSize;
            tile.y = uint32_t(tile.y % periodZ);
        }
        startTile = tile;
        startRegion = {tile.x / WorldWrap::RegionSize,
                       tile.y / WorldWrap::RegionSize};
    }
    worldDays = 0;
    if (auto it = j.find("worldDays"); it != j.end() && it->is_number()) {
        worldDays = it->get<double>();
        if (!std::isfinite(worldDays) || worldDays < 0) worldDays = 0;
    }
    camera.reset();
    if (auto it = j.find("camera"); it != j.end()) {
        if (!it->is_object()) throw std::runtime_error("invalid saved camera");
        const Json& saved = *it;
        const auto position = saved.find("position");
        if (position == saved.end() || !position->is_array() ||
            position->size() != 3 || !position->at(0).is_number() ||
            !position->at(1).is_number() || !position->at(2).is_number())
            throw std::runtime_error("invalid saved camera");
        const auto floatValue = [&saved](const char* key, float fallback) {
            const auto value = saved.find(key);
            if (value == saved.end()) return fallback;
            if (!value->is_number())
                throw std::runtime_error("invalid saved camera");
            const double number = readFinite(value->get<double>());
            if (std::abs(number) > std::numeric_limits<float>::max())
                throw std::runtime_error("invalid saved camera");
            return float(number);
        };
        CameraState c;
        c.position = {readFinite(position->at(0).get<double>()),
                      readFinite(position->at(1).get<double>()),
                      readFinite(position->at(2).get<double>())};
        c.yaw = floatValue("yaw", c.yaw);
        c.pitch = floatValue("pitch", c.pitch);
        c.distance = floatValue("distance", c.distance);
        if (c.distance < 0) throw std::runtime_error("invalid saved camera");
        camera = c;
    }
    extra = j;
    for (const char* key : KnownKeys) extra.erase(key);
}

std::string WorldMeta::now() {
    const std::time_t t =
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%S", &local);
    return buffer;
}
