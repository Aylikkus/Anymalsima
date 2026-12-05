#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/geometry.hpp"
#include "items/light_emission.hpp"
#include "items/thermal_emission.hpp"
#include "serialization/serializable_api.hpp"

// Native item, placeable, capability and recipe definitions compiled from the
// sandboxed Luau content (docs/handoff/items.md, step 4). Script callbacks are
// never stored here: queries use plain data only.
namespace anym::items {

// A definition's local model, collision and support geometry must fit in a
// 16x16x16-tile box. This is a local-space cap, not a promise about a rotated
// world AABB.
inline constexpr double ItemMaxLocalExtent = 16.0;
inline constexpr int ItemMaxStackSize = 1'000'000;
inline constexpr double ItemMaxWork = 1'000'000.0;
inline constexpr std::size_t ItemMaxTagBytes = 64;
inline constexpr std::size_t ItemMaxKeyBytes = 128;
inline constexpr std::size_t ItemMaxPathBytes = 512;
inline constexpr std::size_t ItemMaxCapabilities = 64;
inline constexpr std::size_t ItemMaxRecipes = 256;
inline constexpr std::size_t ItemMaxRecipeParts = 64;
inline constexpr std::size_t ItemMaxCollisionParts = 64;
inline constexpr std::size_t ItemMaxFullCells = 4096;
inline constexpr std::size_t ItemMaxSupportEntries = 32;
inline constexpr std::size_t ItemMaxInteractionPoints = 16;

enum class PlacementMode : uint8_t { Snapped, Free };

enum class SupportKind : uint8_t {
    None,
    Floor,
    WallMount,
    Ceiling,
    ItemSurface,
};

enum class ProviderKind : uint8_t {
    Floor,
    TableTop,
    WallMount,
    Bracket,
    Socket,
};

enum class UnsupportedBehavior : uint8_t { Drop, Break };

enum class CapabilityKind : uint8_t {
    Tool,
    Station,
    Storage,
    Seat,
    Rest,
    SupportSurface,
    Light,
    Heat,
    Interaction,
};

struct LocalBounds {
    Vec3d min{0, 0, 0};
    Vec3d max{1, 1, 1};

    double extentX() const { return max.x - min.x; }
    double extentY() const { return max.y - min.y; }
    double extentZ() const { return max.z - min.z; }
};

struct LocalCell {
    int x = 0, y = 0, z = 0;
    bool operator==(const LocalCell&) const = default;
};

struct CollisionPart {
    std::string name;
    LocalBounds bounds;
};

struct SupportRequirement {
    SupportKind kind = SupportKind::None;
    std::string surface;
};

struct SupportProvider {
    ProviderKind kind = ProviderKind::Floor;
    std::string surface;
    LocalBounds area;
};

struct InteractionPoint {
    std::string id;
    Vec3d position;
    double radius = 1.0;
};

struct ItemModelReference {
    std::string path;
    std::string skeleton;
    std::string animation_set;
};

struct HandTransform {
    Vec3d position;
    std::array<double, 4> rotation{0, 0, 0, 1};  // x, y, z, w
    Vec3d scale{1, 1, 1};
};

struct PlaceableDefinition {
    PlacementMode mode = PlacementMode::Snapped;
    LocalBounds bounds;
    std::vector<CollisionPart> collision;
    std::vector<LocalCell> full_cells;
    std::vector<SupportRequirement> support;
    std::vector<SupportProvider> providers;
    std::vector<InteractionPoint> interaction_points;
    UnsupportedBehavior unsupported = UnsupportedBehavior::Break;
    std::optional<LightEmission> light;
    std::optional<ThermalEmission> thermal;
};

struct RecipePart {
    std::string item;
    int count = 1;
    std::vector<std::string> tags;
    std::string role;
};

struct Recipe {
    std::string id;
    std::string action;
    std::vector<RecipePart> inputs;
    std::vector<RecipePart> outputs;
    double work = 1.0;
    double stamina_cost = 0.0;
    std::string skill;
};

struct ActionDefinition {
    std::string id;
    std::string item;
    CapabilityKind source = CapabilityKind::Tool;
    std::vector<std::string> target_tags;
    int tier = 0;
    double work_rate = 1.0;
    double stamina_cost = 0.0;
    std::string skill;
};

struct Capability {
    CapabilityKind kind = CapabilityKind::Tool;
    std::string action;
    std::vector<std::string> target_tags;
    int tier = 0;
    double work_rate = 1.0;
    double stamina_cost = 0.0;
    std::string skill;
    std::vector<std::string> recipes;
    std::string use_point;
    std::vector<std::string> roles;
    std::vector<std::string> surfaces;
    // Filled by ItemRegistry for capabilities that name an action.
    std::optional<ActionDefinition> compiled_action;
};

struct FoodDefinition {
    std::vector<std::string> tags;
    double nutrition = 0.0;
    double hydration = 0.0;
};

struct ItemDefinition {
    int api_version = 0;
    std::string key;
    std::string name_key;
    std::string icon;
    int stack_size = 1;
    std::vector<std::string> tags;
    std::optional<ItemModelReference> model;
    std::optional<HandTransform> hand_transform;
    std::optional<PlaceableDefinition> placeable;
    std::vector<Capability> capabilities;
    std::vector<Recipe> recipes;
    std::optional<FoodDefinition> food;

    // Registry bookkeeping. Invalid definitions remain findable by stable key
    // so an existing save can preserve an unknown or broken item as inert.
    bool valid = false;
    std::string diagnostic;
    std::string source_path;
};

namespace item_json {

[[noreturn]] inline void fail(std::string_view key, const std::string& what) {
    throw std::runtime_error(std::string(key) + ": " + what);
}

inline void known(const Json& j, std::string_view where,
                  std::initializer_list<std::string_view> allowed) {
    if (!j.is_object()) fail(where, "expected an object");
    for (auto it = j.begin(); it != j.end(); ++it) {
        bool found = false;
        for (std::string_view key : allowed)
            if (it.key() == key) {
                found = true;
                break;
            }
        if (!found) fail(where, "unknown field '" + it.key() + "'");
    }
}

inline const Json& object(const Json& parent, std::string_view key) {
    if (!parent.contains(key)) fail(key, "missing");
    const auto& value = parent.at(std::string(key));
    if (!value.is_object()) fail(key, "expected an object");
    return value;
}

inline std::string string(const Json& parent, std::string_view key) {
    if (!parent.contains(key)) fail(key, "missing");
    const auto& value = parent.at(std::string(key));
    if (!value.is_string()) fail(key, "expected a string");
    return value.get<std::string>();
}

inline std::string optionalString(const Json& parent, std::string_view key,
                                  std::string fallback = {}) {
    if (!parent.contains(key)) return fallback;
    const auto& value = parent.at(std::string(key));
    if (!value.is_string()) fail(key, "expected a string");
    return value.get<std::string>();
}

inline double number(const Json& parent, std::string_view key, double fallback,
                     double low, double high) {
    if (!parent.contains(key)) return fallback;
    const auto& value = parent.at(std::string(key));
    if (!value.is_number()) fail(key, "expected a number");
    const double result = value.get<double>();
    if (!std::isfinite(result) || result < low || result > high)
        fail(key, "expected a finite value in range");
    return result;
}

inline int integer(const Json& parent, std::string_view key, int fallback,
                   int low, int high) {
    if (!parent.contains(key)) return fallback;
    const auto& value = parent.at(std::string(key));
    if (!value.is_number()) fail(key, "expected an integer");
    const double number = value.get<double>();
    if (!std::isfinite(number) || std::floor(number) != number ||
        number < low || number > high)
        fail(key, "expected an integer in range");
    return static_cast<int>(number);
}

inline bool validToken(std::string_view text,
                       std::size_t maxBytes = ItemMaxTagBytes) {
    if (text.empty() || text.size() > maxBytes) return false;
    for (char c : text) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool digit = c >= '0' && c <= '9';
        if (!letter && !digit && c != '_' && c != '-' && c != '.' && c != ':')
            return false;
    }
    return true;
}

inline bool validStableKey(std::string_view key) {
    if (!validToken(key, ItemMaxKeyBytes)) return false;
    const std::size_t colon = key.find(':');
    return colon != std::string_view::npos && colon != 0 &&
           colon + 1 < key.size() &&
           key.find(':', colon + 1) == std::string_view::npos;
}

inline std::string stableKey(const Json& parent, std::string_view key) {
    const std::string value = string(parent, key);
    if (!validStableKey(value))
        fail(key, "expected a namespaced stable key like core:mine");
    return value;
}

inline std::string token(const Json& parent, std::string_view key,
                         std::string fallback = {}) {
    const std::string value = optionalString(parent, key, std::move(fallback));
    if (!validToken(value)) fail(key, "expected a non-empty token");
    return value;
}

inline std::vector<std::string> tags(
    const Json& parent, std::string_view key, bool required = false,
    std::size_t maxEntries = 64, std::size_t maxTokenBytes = ItemMaxTagBytes) {
    if (!parent.contains(key)) {
        if (required) fail(key, "missing");
        return {};
    }
    const auto& value = parent.at(std::string(key));
    if (!value.is_array()) fail(key, "expected an array of strings");
    if (value.size() > maxEntries) fail(key, "too many entries");
    std::vector<std::string> result;
    result.reserve(value.size());
    std::unordered_set<std::string> seen;
    for (const auto& entry : value) {
        if (!entry.is_string()) fail(key, "expected an array of strings");
        const std::string text = entry.get<std::string>();
        if (!validToken(text, maxTokenBytes))
            fail(key, "entries must be non-empty tokens");
        if (!seen.insert(text).second)
            fail(key, "duplicate entry '" + text + "'");
        result.push_back(text);
    }
    return result;
}

inline Vec3d vec3(const Json& parent, std::string_view key) {
    if (!parent.contains(key)) fail(key, "missing");
    const auto& value = parent.at(std::string(key));
    if (!value.is_array() || value.size() != 3)
        fail(key, "expected three numbers");
    std::array<double, 3> out{};
    for (int i = 0; i < 3; ++i) {
        if (!value[i].is_number()) fail(key, "expected three numbers");
        out[i] = value[i].get<double>();
        if (!std::isfinite(out[i])) fail(key, "values must be finite");
    }
    return {out[0], out[1], out[2]};
}

inline LocalBounds bounds(const Json& parent, std::string_view key,
                          bool requireStrict = true) {
    const Json& value = object(parent, key);
    known(value, key, {"min", "max"});
    LocalBounds result;
    result.min = vec3(value, "min");
    result.max = vec3(value, "max");
    if (requireStrict && (!(result.extentX() > 0) || !(result.extentY() > 0) ||
                          !(result.extentZ() > 0)))
        fail(key, "min must be strictly below max on every axis");
    return result;
}

inline bool contains(const LocalBounds& outer, const LocalBounds& inner) {
    constexpr double epsilon = 1e-6;
    return inner.min.x >= outer.min.x - epsilon &&
           inner.min.y >= outer.min.y - epsilon &&
           inner.min.z >= outer.min.z - epsilon &&
           inner.max.x <= outer.max.x + epsilon &&
           inner.max.y <= outer.max.y + epsilon &&
           inner.max.z <= outer.max.z + epsilon;
}

inline bool contains(const LocalBounds& outer, const Vec3d& point) {
    constexpr double epsilon = 1e-6;
    return point.x >= outer.min.x - epsilon &&
           point.x <= outer.max.x + epsilon &&
           point.y >= outer.min.y - epsilon &&
           point.y <= outer.max.y + epsilon &&
           point.z >= outer.min.z - epsilon && point.z <= outer.max.z + epsilon;
}

inline PlacementMode placementMode(const Json& value) {
    std::string mode;
    if (value.is_string()) {
        mode = value.get<std::string>();
    } else if (value.is_object()) {
        known(value, "placement", {"mode"});
        mode = string(value, "mode");
    } else {
        fail("placement", "expected \"snapped\", \"free\" or an object");
    }
    if (mode == "snapped") return PlacementMode::Snapped;
    if (mode == "free") return PlacementMode::Free;
    fail("placement", "expected \"snapped\" or \"free\"");
}

inline SupportKind supportKind(std::string_view text) {
    if (text == "none") return SupportKind::None;
    if (text == "floor") return SupportKind::Floor;
    if (text == "wall_mount") return SupportKind::WallMount;
    if (text == "ceiling") return SupportKind::Ceiling;
    if (text == "item_surface") return SupportKind::ItemSurface;
    fail("support",
         "expected none, floor, wall_mount, ceiling or item_surface");
}

inline ProviderKind providerKind(std::string_view text) {
    if (text == "floor") return ProviderKind::Floor;
    if (text == "table_top") return ProviderKind::TableTop;
    if (text == "wall_mount") return ProviderKind::WallMount;
    if (text == "bracket") return ProviderKind::Bracket;
    if (text == "socket") return ProviderKind::Socket;
    fail("providers",
         "expected floor, table_top, wall_mount, bracket or socket");
}

inline UnsupportedBehavior unsupportedBehavior(std::string_view text) {
    if (text == "drop") return UnsupportedBehavior::Drop;
    if (text == "break") return UnsupportedBehavior::Break;
    fail("unsupported", "expected \"drop\" or \"break\"");
}

inline CapabilityKind capabilityKind(std::string_view text) {
    if (text == "tool") return CapabilityKind::Tool;
    if (text == "station") return CapabilityKind::Station;
    if (text == "storage") return CapabilityKind::Storage;
    if (text == "seat") return CapabilityKind::Seat;
    if (text == "rest") return CapabilityKind::Rest;
    if (text == "support_surface") return CapabilityKind::SupportSurface;
    if (text == "light") return CapabilityKind::Light;
    if (text == "heat") return CapabilityKind::Heat;
    if (text == "interaction") return CapabilityKind::Interaction;
    fail("capabilities", "unknown capability kind '" + std::string(text) + "'");
}

inline SupportRequirement supportRequirement(const Json& value) {
    SupportRequirement result;
    if (value.is_string()) {
        result.kind = supportKind(value.get<std::string>());
    } else if (value.is_object()) {
        known(value, "support", {"kind", "surface"});
        result.kind = supportKind(string(value, "kind"));
        result.surface = optionalString(value, "surface");
    } else {
        fail("support", "expected a string or an object");
    }
    if (result.kind == SupportKind::ItemSurface && result.surface.empty())
        fail("support", "item_surface requires a surface name");
    if (!result.surface.empty() && !validToken(result.surface))
        fail("support.surface", "expected a token");
    return result;
}

inline SupportProvider supportProvider(const Json& value) {
    known(value, "providers", {"kind", "surface", "area"});
    SupportProvider result;
    result.kind = providerKind(string(value, "kind"));
    switch (result.kind) {
        case ProviderKind::Floor:
            result.surface = "floor";
            break;
        case ProviderKind::TableTop:
            result.surface = "table_top";
            break;
        case ProviderKind::WallMount:
        case ProviderKind::Bracket:
            result.surface = "wall_mount";
            break;
        case ProviderKind::Socket:
            result.surface = "socket";
            break;
    }
    if (value.contains("surface")) result.surface = token(value, "surface");
    result.area = bounds(value, "area");
    return result;
}

inline InteractionPoint interactionPoint(const Json& value) {
    known(value, "interaction_points", {"id", "position", "radius"});
    InteractionPoint result;
    result.id = token(value, "id");
    result.position = vec3(value, "position");
    result.radius = number(value, "radius", 1.0, 1e-6, ItemMaxLocalExtent);
    return result;
}

inline LocalCell localCell(const Json& value) {
    const auto cellValue = [](const Json& entry) {
        if (!entry.is_number()) fail("full_cells", "expected integers");
        const double number = entry.get<double>();
        if (!std::isfinite(number) || std::floor(number) != number ||
            number < -16 || number > 16)
            fail("full_cells", "expected integers in [-16, 16]");
        return static_cast<int>(number);
    };
    if (value.is_array()) {
        if (value.size() != 3) fail("full_cells", "expected {x, y, z}");
        return {cellValue(value[0]), cellValue(value[1]), cellValue(value[2])};
    }
    if (!value.is_object()) fail("full_cells", "expected {x, y, z}");
    known(value, "full_cells", {"x", "y", "z"});
    return {integer(value, "x", 0, -16, 16), integer(value, "y", 0, -16, 16),
            integer(value, "z", 0, -16, 16)};
}

inline void validateLocalBounds(const LocalBounds& value,
                                std::string_view key) {
    if (!std::isfinite(value.min.x) || !std::isfinite(value.min.y) ||
        !std::isfinite(value.min.z) || !std::isfinite(value.max.x) ||
        !std::isfinite(value.max.y) || !std::isfinite(value.max.z))
        fail(key, "values must be finite");
    if (!(value.extentX() > 0) || !(value.extentY() > 0) ||
        !(value.extentZ() > 0))
        fail(key, "min must be strictly below max on every axis");
    if (value.extentX() > ItemMaxLocalExtent + 1e-6 ||
        value.extentY() > ItemMaxLocalExtent + 1e-6 ||
        value.extentZ() > ItemMaxLocalExtent + 1e-6)
        fail(key, "must fit within 16x16x16 tiles");
}

inline void validateAssetPath(std::string_view path, std::string_view key) {
    if (path.empty() || path.size() > ItemMaxPathBytes)
        fail(key, "expected a non-empty asset path");
    if (path.find('\0') != std::string_view::npos)
        fail(key, "must not contain a NUL byte");
    if (path.front() == '/' || path.find('\\') != std::string_view::npos ||
        (path.size() >= 2 && path[1] == ':'))
        fail(key, "must be a relative POSIX path beneath assets/");
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end =
            slash == std::string_view::npos ? path.size() : slash;
        const std::string_view segment = path.substr(start, end - start);
        if (segment.empty() || segment == "." || segment == "..")
            fail(key, "must not contain empty, . or .. segments");
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
}

inline void validateIcon(std::string_view icon) {
    if (icon.empty() || icon.size() > ItemMaxKeyBytes)
        fail("icon", "expected a non-empty asset key");
    if (icon.find('\0') != std::string_view::npos || icon.front() == '/' ||
        icon.find('\\') != std::string_view::npos ||
        icon.find("..") != std::string_view::npos)
        fail("icon", "expected a stable asset key like items.iron_pickaxe");
    for (char c : icon) {
        const bool acceptable =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!acceptable) fail("icon", "unsupported character in asset key");
    }
}

inline PlaceableDefinition placeable(const Json& item) {
    const Json* source = &item;
    if (item.contains("placeable")) {
        source = &object(item, "placeable");
        for (const char* key :
             {"placement", "bounds", "collision", "full_cells", "support",
              "providers", "interaction_points", "unsupported", "light",
              "thermal"})
            if (item.contains(key))
                fail("placeable",
                     std::string("field '") + key +
                         "' must live inside the placeable object");
    }

    if (!source->contains("placement"))
        fail("placement", "a placeable definition needs a placement mode");

    PlaceableDefinition result;
    result.mode = placementMode(source->at("placement"));
    result.bounds = bounds(*source, "bounds");
    validateLocalBounds(result.bounds, "bounds");

    if (source->contains("collision")) {
        const auto& collision = source->at("collision");
        if (!collision.is_array()) fail("collision", "expected an array");
        if (collision.size() > ItemMaxCollisionParts)
            fail("collision", "too many parts");
        for (const auto& entry : collision) {
            known(entry, "collision", {"name", "min", "max"});
            CollisionPart part;
            part.name = optionalString(entry, "name");
            if (!part.name.empty() && !validToken(part.name))
                fail("collision.name", "expected a token");
            LocalBounds partBounds;
            partBounds.min = vec3(entry, "min");
            partBounds.max = vec3(entry, "max");
            validateLocalBounds(partBounds, "collision");
            if (!contains(result.bounds, partBounds))
                fail("collision", "a collision part lies outside bounds");
            result.collision.push_back(std::move(part));
        }
    }

    if (source->contains("full_cells")) {
        const auto& cells = source->at("full_cells");
        if (!cells.is_array()) fail("full_cells", "expected an array");
        if (cells.size() > ItemMaxFullCells)
            fail("full_cells", "too many cells");
        std::unordered_set<std::string> seen;
        for (const auto& entry : cells) {
            const LocalCell cell = localCell(entry);
            const std::string key = std::to_string(cell.x) + "," +
                                    std::to_string(cell.y) + "," +
                                    std::to_string(cell.z);
            if (!seen.insert(key).second)
                fail("full_cells", "duplicate local cell");
            result.full_cells.push_back(cell);
        }
    }

    if (source->contains("support")) {
        const auto& support = source->at("support");
        if (!support.is_array()) fail("support", "expected an array");
        if (support.size() > ItemMaxSupportEntries)
            fail("support", "too many entries");
        for (const auto& entry : support) {
            SupportRequirement requirement = supportRequirement(entry);
            if (requirement.kind != SupportKind::None)
                result.support.push_back(std::move(requirement));
        }
    }

    if (source->contains("providers")) {
        const auto& providers = source->at("providers");
        if (!providers.is_array()) fail("providers", "expected an array");
        if (providers.size() > ItemMaxSupportEntries)
            fail("providers", "too many entries");
        for (const auto& entry : providers) {
            SupportProvider provider = supportProvider(entry);
            if (!contains(result.bounds, provider.area))
                fail("providers", "a support area lies outside bounds");
            result.providers.push_back(std::move(provider));
        }
    }

    if (source->contains("interaction_points")) {
        const auto& points = source->at("interaction_points");
        if (!points.is_array()) fail("interaction_points", "expected an array");
        if (points.size() > ItemMaxInteractionPoints)
            fail("interaction_points", "too many entries");
        std::unordered_set<std::string> seen;
        for (const auto& entry : points) {
            InteractionPoint point = interactionPoint(entry);
            if (!seen.insert(point.id).second)
                fail("interaction_points", "duplicate id '" + point.id + "'");
            if (!contains(result.bounds, point.position))
                fail("interaction_points", "a point lies outside bounds");
            result.interaction_points.push_back(std::move(point));
        }
    }

    if (source->contains("unsupported"))
        result.unsupported =
            unsupportedBehavior(string(*source, "unsupported"));

    if (source->contains("light"))
        result.light = source->at("light").get<LightEmission>();
    if (source->contains("thermal"))
        result.thermal = source->at("thermal").get<ThermalEmission>();
    return result;
}

inline ItemModelReference model(const Json& item) {
    const Json& value = object(item, "model");
    known(value, "model", {"path", "skeleton", "animation_set"});
    ItemModelReference result;
    result.path = string(value, "path");
    validateAssetPath(result.path, "model.path");
    const bool supported = result.path.ends_with(".glb") ||
                           result.path.ends_with(".gltf") ||
                           result.path.ends_with(".obj");
    if (!supported) fail("model.path", "expected a .glb, .gltf or .obj file");
    result.skeleton = optionalString(value, "skeleton");
    if (!result.skeleton.empty() && !validToken(result.skeleton))
        fail("model.skeleton", "expected a token");
    result.animation_set = optionalString(value, "animation_set");
    if (!result.animation_set.empty() && !validToken(result.animation_set))
        fail("model.animation_set", "expected a token");
    return result;
}

inline HandTransform handTransform(const Json& item) {
    const Json& value = object(item, "hand_transform");
    known(value, "hand_transform", {"position", "rotation", "scale"});
    HandTransform result;
    result.position = vec3(value, "position");
    if (value.contains("rotation")) {
        const auto& rotation = value.at("rotation");
        if (!rotation.is_array() || rotation.size() != 4)
            fail("hand_transform.rotation", "expected four numbers");
        for (int i = 0; i < 4; ++i) {
            if (!rotation[i].is_number())
                fail("hand_transform.rotation", "expected four numbers");
            result.rotation[i] = rotation[i].get<double>();
            if (!std::isfinite(result.rotation[i]))
                fail("hand_transform.rotation", "values must be finite");
        }
        const double length =
            std::sqrt(result.rotation[0] * result.rotation[0] +
                      result.rotation[1] * result.rotation[1] +
                      result.rotation[2] * result.rotation[2] +
                      result.rotation[3] * result.rotation[3]);
        if (!(std::abs(length - 1.0) <= 1e-4))
            fail("hand_transform.rotation", "expected a normalized quaternion");
    }
    if (value.contains("scale")) {
        const Vec3d scale = vec3(value, "scale");
        if (!(scale.x > 0 && scale.y > 0 && scale.z > 0))
            fail("hand_transform.scale", "expected positive scales");
        result.scale = scale;
    }
    return result;
}

inline Capability capability(const Json& value) {
    known(value, "capability",
          {"kind", "action", "target_tags", "tier", "work_rate", "stamina_cost",
           "skill", "recipes", "use_point", "roles", "surfaces"});
    Capability result;
    result.kind = capabilityKind(string(value, "kind"));
    if (value.contains("action")) result.action = stableKey(value, "action");
    if (result.kind == CapabilityKind::Tool && result.action.empty())
        fail("capabilities", "tool capabilities need an action");
    if (result.kind == CapabilityKind::Station && result.action.empty())
        fail("capabilities", "station capabilities need an action");

    result.target_tags = tags(value, "target_tags");
    if (result.kind == CapabilityKind::Tool && result.target_tags.empty())
        fail("capabilities", "tool capabilities need target_tags");
    result.tier = integer(value, "tier", 0, 0, 255);
    result.work_rate = number(value, "work_rate", 1.0, 1e-6, ItemMaxWork);
    result.stamina_cost = number(value, "stamina_cost", 0.0, 0, ItemMaxWork);
    if (value.contains("skill")) result.skill = token(value, "skill");
    result.recipes =
        tags(value, "recipes", false, ItemMaxRecipes, ItemMaxKeyBytes);
    for (const auto& recipe : result.recipes)
        if (!validStableKey(recipe))
            fail("capabilities.recipes",
                 "expected namespaced stable recipe keys");
    if (value.contains("use_point"))
        result.use_point = token(value, "use_point");
    result.roles = tags(value, "roles");
    result.surfaces = tags(value, "surfaces");
    return result;
}

inline Recipe recipe(const Json& value) {
    known(
        value, "recipe",
        {"id", "action", "inputs", "outputs", "work", "stamina_cost", "skill"});
    Recipe result;
    result.id = stableKey(value, "id");
    result.action = stableKey(value, "action");
    if (!value.contains("inputs")) fail("inputs", "missing");
    if (!value.contains("outputs")) fail("outputs", "missing");
    const auto parseParts = [&](std::string_view key, bool outputs,
                                std::vector<RecipePart>& destination) {
        const auto& list = value.at(std::string(key));
        if (!list.is_array()) fail(key, "expected an array");
        if (list.size() > ItemMaxRecipeParts) fail(key, "too many parts");
        for (const auto& entry : list) {
            known(entry, key, {"item", "count", "tags", "role"});
            RecipePart part;
            part.item = optionalString(entry, "item");
            if (!part.item.empty() && !validStableKey(part.item))
                fail(key, "item must be a namespaced stable key");
            part.count = integer(entry, "count", 1, 1, ItemMaxStackSize);
            part.tags = tags(entry, "tags");
            if (entry.contains("role")) part.role = token(entry, "role");
            if (part.item.empty() && part.tags.empty())
                fail(key, "needs an item key or matching tags");
            if (outputs && part.item.empty())
                fail("outputs", "an output needs an item key");
            destination.push_back(std::move(part));
        }
    };
    parseParts("inputs", false, result.inputs);
    parseParts("outputs", true, result.outputs);
    if (result.inputs.empty()) fail("inputs", "a recipe needs an input");
    if (result.outputs.empty()) fail("outputs", "a recipe needs an output");
    result.work = number(value, "work", 1.0, 1e-6, ItemMaxWork);
    result.stamina_cost = number(value, "stamina_cost", 0.0, 0, ItemMaxWork);
    if (value.contains("skill")) result.skill = token(value, "skill");
    return result;
}

inline FoodDefinition food(const Json& value) {
    known(value, "food", {"tags", "nutrition", "hydration"});
    FoodDefinition result;
    result.tags = tags(value, "tags", true);
    result.nutrition = number(value, "nutrition", 0.0, 0, ItemMaxWork);
    result.hydration = number(value, "hydration", 0.0, 0, ItemMaxWork);
    if (result.tags.empty()) fail("food.tags", "missing");
    return result;
}

inline ItemDefinition itemDefinition(const Json& j) {
    known(j, "item",
          {"api_version", "id",        "name",      "icon",
           "stack_size",  "tags",      "model",     "hand_transform",
           "placeable",   "placement", "bounds",    "collision",
           "full_cells",  "support",   "providers", "interaction_points",
           "unsupported", "light",     "thermal",   "capabilities",
           "recipes",     "food",      "on_placed", "on_removed",
           "on_interact", "ui"});

    ItemDefinition result;
    if (!j.contains("api_version")) fail("api_version", "missing");
    result.api_version = integer(j, "api_version", 0, 1, 1);
    result.key = stableKey(j, "id");
    result.name_key = string(j, "name");
    if (result.name_key.empty() || result.name_key.size() > 256)
        fail("name", "expected a non-empty localization key");
    if (j.contains("icon")) {
        result.icon = string(j, "icon");
        validateIcon(result.icon);
    }
    result.stack_size = integer(j, "stack_size", 1, 1, ItemMaxStackSize);
    result.tags = tags(j, "tags");
    if (j.contains("model")) result.model = model(j);
    if (j.contains("hand_transform")) result.hand_transform = handTransform(j);

    const bool hasPlaceable = j.contains("placeable");
    const bool hasTopLevelPlacement = j.contains("placement");
    const bool hasStrayPlaceableField =
        j.contains("bounds") || j.contains("collision") ||
        j.contains("full_cells") || j.contains("support") ||
        j.contains("providers") || j.contains("interaction_points") ||
        j.contains("unsupported");
    if (hasStrayPlaceableField && !hasPlaceable && !hasTopLevelPlacement)
        fail("placeable",
             "placeable fields require a placement mode (or a placeable "
             "object)");
    if (hasPlaceable || hasTopLevelPlacement) result.placeable = placeable(j);

    if (j.contains("capabilities")) {
        const auto& capabilities = j.at("capabilities");
        if (!capabilities.is_array()) fail("capabilities", "expected an array");
        if (capabilities.size() > ItemMaxCapabilities)
            fail("capabilities", "too many entries");
        for (const auto& entry : capabilities)
            result.capabilities.push_back(capability(entry));
    }

    if (j.contains("recipes")) {
        const auto& recipes = j.at("recipes");
        if (!recipes.is_array()) fail("recipes", "expected an array");
        if (recipes.size() > ItemMaxRecipes)
            fail("recipes", "too many recipes");
        for (const auto& entry : recipes)
            result.recipes.push_back(recipe(entry));
    }

    if (j.contains("food")) result.food = food(j.at("food"));
    return result;
}

}  // namespace item_json

}  // namespace anym::items
