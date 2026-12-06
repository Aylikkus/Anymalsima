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
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/geometry.hpp"
#include "items/light_emission.hpp"
#include "items/thermal_emission.hpp"
#include "serialization/serializable_api.hpp"

// Native item, placeable, capability and recipe definitions compiled from the
// Lua/JSON content (docs/handoff/items.md, steps 4-5). Script callbacks are
// never stored here: queries use plain data only.
namespace anym::items {

// A definition's local model, collision and support geometry must fit in a
// 16x16x16-tile box. This is a local-space cap, not a promise about a rotated
// world AABB.
inline constexpr double ItemMaxLocalExtent = 16.0;
inline constexpr double ItemMaxMassKg = 1'000'000.0;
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
inline constexpr std::size_t ItemMaxEquipmentSlots = 32;
inline constexpr std::size_t ItemMaxConstructionStages = 32;
inline constexpr std::size_t ItemMaxInteractionControls = 64;
inline constexpr std::size_t ItemMaxCompositeParts = 64;
// A composite part's local offset may span several chunks and regions, but it
// is still bounded so a malformed definition cannot create an enormous query.
inline constexpr double ItemMaxCompositeOffset = 1024.0;

enum class PlacementMode : uint8_t { Snapped, Free };

// Support requirements are deliberately small: an item rests on a terrain or
// collider floor, attaches to a wall or ceiling, or does not need support at
// all. Item surfaces are not a separate kind; a table's floor collider is what
// supports a book (items.md, section 3.5).
enum class SupportKind : uint8_t { None, Floor, Wall, Ceiling };

// Optional role carried by a physical collider. The support geometry is
// derived from the collider itself, so there is no standalone provider table.
enum class SupportRole : uint8_t { None, Floor, Wall };

enum class UnsupportedBehavior : uint8_t { Drop, Break };

// How an item travels. Carry mode is independent of whether an item is
// placeable: every item can be dropped or placed, but a two-handed item uses
// the actor's single cargo slot instead of weight inventory.
enum class CarryMode : uint8_t { Inventory, TwoHanded };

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

enum class CollisionShapeKind : uint8_t { Box, Hull };

// A convex support patch exposed by a physical collider. Floor patches face
// upward; wall patches face horizontally. Boundary points are item-local and
// ordered around the patch.
struct SupportSurface {
    SupportRole role = SupportRole::None;
    Vec3d normal{0.0, 1.0, 0.0};
    double offset = 0.0;
    std::vector<Vec3d> boundary;
};

// Manual JSON/Luau boxes keep identity-transform corners. Imported model
// colliders may instead carry an oriented box or a convex hull; collision is
// independent of render LODs either way.
struct CollisionPart {
    std::string name;
    LocalBounds bounds;
    SupportRole support = SupportRole::None;
    CollisionShapeKind shape = CollisionShapeKind::Box;
    std::array<Vec3d, 8> box{};
    std::vector<Vec3d> hull;
    std::vector<SupportSurface> support_surfaces;
};

struct SupportRequirement {
    SupportKind kind = SupportKind::None;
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
    std::vector<Vec3d> light_probes;
};

struct HandTransform {
    Vec3d position;
    std::array<double, 4> rotation{0, 0, 0, 1};  // x, y, z, w
    Vec3d scale{1, 1, 1};
};

struct PlaceableDefinition {
    PlacementMode mode = PlacementMode::Snapped;
    // Explicit gameplay bounds override the model's COLLIDER_BOUNDS marker.
    // Missing bounds are resolved from that marker after model import, so
    // geometry checks that need them are deferred (items.md, step 5).
    std::optional<LocalBounds> bounds;
    // Manual collider boxes. When empty, collision comes from the model's
    // named COLLIDER_<name> nodes; `model_collision` records that source.
    std::vector<CollisionPart> collision;
    bool model_collision = false;
    std::vector<LocalCell> full_cells;
    std::vector<SupportRequirement> support;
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
    // Composite group capabilities become active only while every named part
    // is present. Empty means every required part is present. Ordinary item
    // capabilities never populate this.
    std::vector<std::string> required_parts;
    // Filled by ItemRegistry for capabilities that name an action.
    std::optional<ActionDefinition> compiled_action;
};

struct FoodDefinition {
    std::vector<std::string> tags;
    double nutrition = 0.0;
    double hydration = 0.0;
};

// Declarative local UI (items.md, step 16). Definitions and event callbacks
// return only this bounded plain-data shape; native code builds widgets from
// it and script code never receives or retains a widget. Controls name stable
// localization keys or literal text, an optional declared action or recipe,
// and an item/count for read-only slots.
enum class InteractionControlKind : uint8_t {
    Label,
    Button,
    Progress,
    ItemSlot,
    Separator,
};

struct InteractionControl {
    InteractionControlKind kind = InteractionControlKind::Label;
    std::string id;
    std::string label;
    std::string action;
    std::string recipe;
    std::string item;
    // Native storage panels refer to a unique instance. Script-declared
    // controls never populate this and cannot address another inventory.
    uint64_t instance = 0;
    int count = 0;
    double progress = 0.0;
    bool enabled = true;
};

struct InteractionUi {
    std::string title;
    std::string subtitle;
    std::vector<InteractionControl> controls;
    // True when native capability controls were added to the panel.
    bool native = false;
};

// Equipment compatibility is anatomy data, not an inventory slot index. Slots
// name anatomy sockets such as hand_left or tail; body_layouts restrict which
// anatomy can use them; conflicts name disjoint garment groups.
struct EquipmentDefinition {
    std::vector<std::string> slots;
    std::vector<std::string> conflicts;
    std::vector<std::string> species;
    std::vector<std::string> body_layouts;
};

// One staged contribution to a blueprint. Total work and tool/skill gates are
// native data so an NPC can plan construction without calling Luau.
struct ConstructionStage {
    std::string id;
    double work = 1.0;
    std::string skill;
    std::vector<std::string> tools;
};

// Mandatory for any item whose resolved local bounds exceed one tile on any
// axis. A blueprint reserves the footprint first; only the completed instance
// becomes a normal collidable, supporting item again.
struct ConstructionDefinition {
    std::optional<std::pair<double, double>> footprint;  // local X and Z
    std::vector<RecipePart> materials;
    std::vector<ConstructionStage> stages;
    std::vector<std::string> skills;
    std::vector<std::string> tools;
    std::vector<std::string> permissions;
    std::vector<RecipePart> salvage;
};

// A composite is an optional authored assembly (items.md, step 18). The item
// declaring it is the group anchor and is one of the parts. Every part names a
// normal item definition and a local pose, so each part is placed, indexed,
// saved, removed and damaged independently. Group capabilities activate only
// while their required parts are present.
struct CompositePartDefinition {
    std::string id;
    std::string item;
    // Item-local offset from the anchor's resolved origin, in tiles.
    Vec3d offset{0.0, 0.0, 0.0};
    // Extra quarter turns around +Y relative to the anchor.
    uint8_t yaw = 0;
    bool anchor = false;
    bool required = true;
};

struct CompositeDefinition {
    // Stable group key. A placed anchor record carries the group identity;
    // linked part records refer to that placed ID instead of a load-order
    // index.
    std::string group;
    std::vector<CompositePartDefinition> parts;
    std::vector<Capability> capabilities;
};

struct ItemDefinition {
    int api_version = 0;
    std::string key;
    std::string name_key;
    std::string icon;
    int stack_size = 1;
    double mass_kg = 0.0;
    CarryMode carry_mode = CarryMode::Inventory;
    std::vector<std::string> tags;
    std::optional<ItemModelReference> model;
    std::optional<HandTransform> hand_transform;
    std::optional<PlaceableDefinition> placeable;
    std::optional<EquipmentDefinition> equipment;
    std::optional<ConstructionDefinition> construction;
    std::optional<CompositeDefinition> composite;
    std::vector<Capability> capabilities;
    std::vector<Recipe> recipes;
    std::optional<FoodDefinition> food;
    // Optional declarative panel. A script's on_interact/on_ui result may
    // replace it for one validated session; nothing here is executable.
    std::optional<InteractionUi> ui;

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

inline Vec3d vector3Value(const Json& value, std::string_view key) {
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

inline Vec3d vec3(const Json& parent, std::string_view key) {
    if (!parent.contains(key)) fail(key, "missing");
    return vector3Value(parent.at(std::string(key)), key);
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

inline std::array<Vec3d, 8> boxCorners(const LocalBounds& bounds) {
    std::array<Vec3d, 8> corners{};
    for (int index = 0; index < 8; ++index) {
        corners[static_cast<std::size_t>(index)] = {
            (index & 1) ? bounds.max.x : bounds.min.x,
            (index & 2) ? bounds.max.y : bounds.min.y,
            (index & 4) ? bounds.max.z : bounds.min.z,
        };
    }
    return corners;
}

// Axis-aligned manual boxes expose the same support roles as imported model
// colliders. Floor support is the upward face; wall support is every vertical
// side.
inline std::vector<SupportSurface> boxSupportSurfaces(const LocalBounds& box,
                                                      SupportRole role) {
    std::vector<SupportSurface> result;
    const auto corners = boxCorners(box);
    if (role == SupportRole::Floor) {
        SupportSurface floor;
        floor.role = SupportRole::Floor;
        floor.normal = {0.0, 1.0, 0.0};
        floor.offset = box.max.y;
        for (int index : {2, 6, 7, 3})
            floor.boundary.push_back(corners[static_cast<std::size_t>(index)]);
        result.push_back(std::move(floor));
    } else if (role == SupportRole::Wall) {
        struct Face {
            Vec3d normal;
            int corners[4];
        };
        const Face faces[] = {
            {{1.0, 0.0, 0.0}, {1, 3, 7, 5}},
            {{-1.0, 0.0, 0.0}, {0, 4, 6, 2}},
            {{0.0, 0.0, 1.0}, {4, 5, 7, 6}},
            {{0.0, 0.0, -1.0}, {0, 2, 3, 1}},
        };
        for (const Face& face : faces) {
            SupportSurface surface;
            surface.role = SupportRole::Wall;
            surface.normal = face.normal;
            surface.offset =
                face.normal.x != 0.0
                    ? (face.normal.x > 0.0 ? box.max.x : box.min.x)
                    : (face.normal.z > 0.0 ? box.max.z : box.min.z);
            for (int index : face.corners)
                surface.boundary.push_back(
                    corners[static_cast<std::size_t>(index)]);
            result.push_back(std::move(surface));
        }
    }
    return result;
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
    if (text == "wall") return SupportKind::Wall;
    if (text == "ceiling") return SupportKind::Ceiling;
    fail("support", "unknown support kind '" + std::string(text) +
                        "' (expected none, floor, wall or ceiling)");
}

inline SupportRole supportRole(std::string_view text) {
    if (text == "floor") return SupportRole::Floor;
    if (text == "wall") return SupportRole::Wall;
    fail("collision.support", "expected \"floor\" or \"wall\"");
}

inline UnsupportedBehavior unsupportedBehavior(std::string_view text) {
    if (text == "drop") return UnsupportedBehavior::Drop;
    if (text == "break") return UnsupportedBehavior::Break;
    fail("unsupported", "expected \"drop\" or \"break\"");
}

inline CarryMode carryMode(std::string_view text) {
    if (text == "inventory") return CarryMode::Inventory;
    if (text == "two_handed") return CarryMode::TwoHanded;
    fail("carry_mode", "expected \"inventory\" or \"two_handed\"");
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
        known(value, "support", {"kind"});
        result.kind = supportKind(string(value, "kind"));
    } else {
        fail("support", "expected a string or an object");
    }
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
    if (icon.empty() || icon.size() > ItemMaxPathBytes)
        fail("icon", "expected a non-empty asset key or PNG path");
    // An explicit PNG path bypasses generated model icons. Existing texture
    // keys stay valid for current content.
    if (icon.find('/') != std::string_view::npos) {
        validateAssetPath(icon, "icon");
        if (!icon.ends_with(".png"))
            fail("icon", "an icon path must end in .png");
        return;
    }
    if (icon.size() > ItemMaxKeyBytes)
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
    const Json& source = object(item, "placeable");
    known(source, "placeable",
          {"placement", "bounds", "collision", "full_cells", "support",
           "interaction_points", "unsupported", "light", "thermal"});

    if (!source.contains("placement"))
        fail("placement", "a placeable definition needs a placement mode");

    PlaceableDefinition result;
    result.mode = placementMode(source.at("placement"));

    if (source.contains("bounds")) {
        result.bounds = bounds(source, "bounds");
        validateLocalBounds(*result.bounds, "bounds");
    }

    // Omitted collision uses the model's named collider nodes. Manual boxes
    // are an alternative source, never a merge of both.
    if (!source.contains("collision")) {
        result.model_collision = true;
    } else {
        const auto& collision = source.at("collision");
        if (collision.is_string()) {
            if (collision.get<std::string>() != "model")
                fail("collision", "expected \"model\" or an array of boxes");
            result.model_collision = true;
        } else if (collision.is_array()) {
            if (collision.empty())
                fail("collision",
                     "a manual collision needs at least one physical part");
            if (collision.size() > ItemMaxCollisionParts)
                fail("collision", "too many parts");
            for (const auto& entry : collision) {
                known(entry, "collision", {"name", "min", "max", "support"});
                CollisionPart part;
                part.name = optionalString(entry, "name");
                if (!part.name.empty() && !validToken(part.name))
                    fail("collision.name", "expected a token");
                part.bounds.min = vec3(entry, "min");
                part.bounds.max = vec3(entry, "max");
                validateLocalBounds(part.bounds, "collision");
                if (entry.contains("support"))
                    part.support = supportRole(string(entry, "support"));
                if (result.bounds && !contains(*result.bounds, part.bounds))
                    fail("collision", "a collision part lies outside bounds");
                part.shape = CollisionShapeKind::Box;
                part.box = boxCorners(part.bounds);
                part.support_surfaces =
                    boxSupportSurfaces(part.bounds, part.support);
                result.collision.push_back(std::move(part));
            }
        } else {
            fail("collision", "expected \"model\" or an array of boxes");
        }
    }

    if (source.contains("full_cells")) {
        const auto& cells = source.at("full_cells");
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

    if (source.contains("support")) {
        const auto& support = source.at("support");
        if (!support.is_array()) fail("support", "expected an array");
        if (support.size() > ItemMaxSupportEntries)
            fail("support", "too many entries");
        std::unordered_set<std::string> seen;
        for (const auto& entry : support) {
            SupportRequirement requirement = supportRequirement(entry);
            if (requirement.kind == SupportKind::None) continue;
            const std::string key =
                std::to_string(static_cast<int>(requirement.kind));
            if (!seen.insert(key).second)
                fail("support", "duplicate support requirement");
            result.support.push_back(std::move(requirement));
        }
    }

    if (source.contains("interaction_points")) {
        const auto& points = source.at("interaction_points");
        if (!points.is_array()) fail("interaction_points", "expected an array");
        if (points.size() > ItemMaxInteractionPoints)
            fail("interaction_points", "too many entries");
        std::unordered_set<std::string> seen;
        for (const auto& entry : points) {
            InteractionPoint point = interactionPoint(entry);
            if (!seen.insert(point.id).second)
                fail("interaction_points", "duplicate id '" + point.id + "'");
            if (result.bounds && !contains(*result.bounds, point.position))
                fail("interaction_points", "a point lies outside bounds");
            result.interaction_points.push_back(std::move(point));
        }
    }

    if (source.contains("unsupported"))
        result.unsupported = unsupportedBehavior(string(source, "unsupported"));

    if (source.contains("light"))
        result.light = source.at("light").get<LightEmission>();
    if (source.contains("thermal"))
        result.thermal = source.at("thermal").get<ThermalEmission>();
    return result;
}

inline ItemModelReference model(const Json& item) {
    const Json& value = object(item, "model");
    known(value, "model",
          {"path", "skeleton", "animation_set", "light_probes"});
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
    if (value.contains("light_probes")) {
        constexpr std::string_view field = "model.light_probes";
        const auto& probes = value.at("light_probes");
        if (!probes.is_array() || probes.empty() || probes.size() > 8)
            fail(field, "expected one to eight local positions");
        for (const auto& probe : probes) {
            const auto position = vector3Value(probe, field);
            if (std::max({std::abs(position.x), std::abs(position.y),
                          std::abs(position.z)}) > 32)
                fail(field, "positions must be within 32 metres of the origin");
            result.light_probes.push_back(position);
        }
    }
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
           "skill", "recipes", "use_point", "roles", "surfaces", "requires"});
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
    result.required_parts = tags(value, "requires");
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

inline bool optionalBoolean(const Json& parent, std::string_view key,
                            bool fallback) {
    if (!parent.contains(key)) return fallback;
    const auto& value = parent.at(std::string(key));
    if (!value.is_boolean()) fail(key, "expected a boolean");
    return value.get<bool>();
}

inline std::string uiLabel(const Json& value, std::string_view key) {
    const std::string text = optionalString(value, key);
    if (text.empty()) return text;
    if (text.size() > 256 || text.find('\0') != std::string::npos)
        fail(key, "expected text up to 256 bytes");
    return text;
}

inline InteractionControlKind interactionControlKind(std::string_view text) {
    if (text == "label") return InteractionControlKind::Label;
    if (text == "button") return InteractionControlKind::Button;
    if (text == "progress") return InteractionControlKind::Progress;
    if (text == "item_slot") return InteractionControlKind::ItemSlot;
    if (text == "separator") return InteractionControlKind::Separator;
    fail("ui.controls", "unknown control type '" + std::string(text) + "'");
}

inline void validateUiActionFields(InteractionControl& control,
                                   const Json& value, std::string_view key) {
    if (value.contains("action")) control.action = stableKey(value, "action");
    if (value.contains("recipe")) {
        control.recipe = string(value, "recipe");
        if (!validStableKey(control.recipe))
            fail(key, "recipe must be a namespaced stable key");
    }
}

// Parses both `buttons = {{ id, label }}` shorthand and the fuller
// `controls = {{ type, ... }}` array. Unknown fields are errors so a typo
// cannot silently hide a control.
inline InteractionUi interactionUi(const Json& value) {
    known(value, "ui", {"title", "subtitle", "controls", "buttons"});
    InteractionUi result;
    result.title = uiLabel(value, "title");
    result.subtitle = uiLabel(value, "subtitle");

    if (value.contains("controls") && value.contains("buttons"))
        fail("ui", "declare controls or buttons, not both");
    if (!value.contains("controls") && !value.contains("buttons"))
        return result;
    const auto& list =
        value.contains("controls") ? value.at("controls") : value.at("buttons");
    const bool shorthand = value.contains("buttons");
    if (!list.is_array()) fail("ui.controls", "expected an array");
    if (list.size() > ItemMaxInteractionControls)
        fail("ui.controls", "too many controls");
    for (const auto& entry : list) {
        if (!entry.is_object()) fail("ui.controls", "expected control objects");
        if (shorthand) {
            known(entry, "ui.buttons",
                  {"id", "label", "action", "recipe", "enabled"});
            InteractionControl control;
            control.kind = InteractionControlKind::Button;
            control.id = token(entry, "id");
            control.label = uiLabel(entry, "label");
            if (control.label.empty()) control.label = control.id;
            validateUiActionFields(control, entry, "ui.buttons");
            control.enabled = optionalBoolean(entry, "enabled", true);
            result.controls.push_back(std::move(control));
            continue;
        }

        known(entry, "ui.controls",
              {"type", "id", "label", "text", "action", "recipe", "item",
               "count", "progress", "value", "enabled"});
        InteractionControl control;
        control.kind = interactionControlKind(string(entry, "type"));
        if (entry.contains("id")) control.id = token(entry, "id");
        control.label = uiLabel(entry, "label");
        if (control.label.empty()) control.label = uiLabel(entry, "text");
        validateUiActionFields(control, entry, "ui.controls");
        control.enabled = optionalBoolean(entry, "enabled", true);
        if (entry.contains("item")) {
            control.item = string(entry, "item");
            if (!validStableKey(control.item))
                fail("ui.controls", "item must be a namespaced stable key");
        }
        control.count = integer(entry, "count", 0, 0, ItemMaxStackSize);
        control.progress = number(entry, "progress", 0.0, 0.0, 1.0);
        if (entry.contains("value"))
            control.progress = number(entry, "value", 0.0, 0.0, 1.0);

        switch (control.kind) {
            case InteractionControlKind::Button:
                if (control.id.empty())
                    fail("ui.controls", "a button needs an id");
                if (control.label.empty()) control.label = control.id;
                break;
            case InteractionControlKind::Progress:
                break;
            case InteractionControlKind::ItemSlot:
                if (control.id.empty())
                    fail("ui.controls", "an item slot needs an id");
                if (control.item.empty())
                    fail("ui.controls", "an item slot needs an item key");
                if (control.count <= 0) control.count = 1;
                break;
            case InteractionControlKind::Label:
            case InteractionControlKind::Separator:
                break;
        }
        result.controls.push_back(std::move(control));
    }
    std::unordered_set<std::string> ids;
    for (const InteractionControl& control : result.controls)
        if (!control.id.empty() && !ids.insert(control.id).second)
            fail("ui.controls", "duplicate control id '" + control.id + "'");
    return result;
}

// Named anatomy sockets used to validate equipment compatibility. Species and
// body-layout definitions will grow with NPCs; items only name the layouts
// they fit, so incompatible sockets fail before content reaches an actor.
inline const std::vector<std::string>& anatomyLayoutSlots(
    std::string_view layout) {
    static const std::unordered_map<std::string, std::vector<std::string>>
        layouts = {
            {"humanoid",
             {"head", "face", "neck", "torso", "back", "waist", "holster",
              "shoulder_left", "shoulder_right", "hand_left", "hand_right",
              "wrist_left", "wrist_right", "legs", "feet"}},
            {"quadruped",
             {"head", "face", "neck", "back", "waist", "tail", "leg_front_left",
              "leg_front_right", "leg_back_left", "leg_back_right",
              "paw_front_left", "paw_front_right", "paw_back_left",
              "paw_back_right"}},
            {"avian",
             {"head", "face", "neck", "back", "tail", "wing_left", "wing_right",
              "legs", "feet"}},
            {"dragon",
             {"head", "face", "neck", "torso", "back", "tail", "wing_left",
              "wing_right", "leg_front_left", "leg_front_right",
              "leg_back_left", "leg_back_right", "feet"}},
        };
    static const std::vector<std::string> empty;
    const auto it = layouts.find(std::string(layout));
    return it == layouts.end() ? empty : it->second;
}

inline EquipmentDefinition equipment(const Json& value) {
    known(value, "equipment",
          {"slots", "conflicts", "species", "body_layouts"});
    EquipmentDefinition result;
    result.slots =
        tags(value, "slots", true, ItemMaxEquipmentSlots, ItemMaxTagBytes);
    if (result.slots.empty()) fail("equipment.slots", "missing");
    result.conflicts = tags(value, "conflicts", false, ItemMaxEquipmentSlots);
    result.species = tags(value, "species", false, ItemMaxEquipmentSlots);
    result.body_layouts =
        tags(value, "body_layouts", false, ItemMaxEquipmentSlots);

    std::unordered_set<std::string> allowed;
    if (result.body_layouts.empty()) {
        for (std::string_view layout :
             {"humanoid", "quadruped", "avian", "dragon"})
            for (const std::string& slot : anatomyLayoutSlots(layout))
                allowed.insert(slot);
    } else {
        for (const std::string& layout : result.body_layouts) {
            const auto& slots = anatomyLayoutSlots(layout);
            if (slots.empty())
                fail("equipment.body_layouts",
                     "unknown anatomy layout '" + layout + "'");
            allowed.insert(slots.begin(), slots.end());
        }
    }
    for (const std::string& slot : result.slots)
        if (!allowed.contains(slot))
            fail("equipment.slots",
                 "slot '" + slot +
                     "' is not part of the declared anatomy layout");
    return result;
}

inline RecipePart constructionPart(const Json& entry, std::string_view key) {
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
    return part;
}

inline ConstructionDefinition construction(const Json& value) {
    known(value, "construction",
          {"footprint", "materials", "stages", "work", "skills", "tools",
           "permissions", "salvage"});
    ConstructionDefinition result;

    if (value.contains("footprint")) {
        const auto& footprint = value.at("footprint");
        double x = 0.0;
        double z = 0.0;
        if (footprint.is_array()) {
            if (footprint.size() != 2)
                fail("construction.footprint", "expected [x, z]");
            if (!footprint[0].is_number() || !footprint[1].is_number())
                fail("construction.footprint", "expected [x, z]");
            x = footprint[0].get<double>();
            z = footprint[1].get<double>();
        } else if (footprint.is_object()) {
            known(footprint, "construction.footprint", {"x", "z"});
            x = number(footprint, "x", 0.0, 0, ItemMaxLocalExtent);
            z = number(footprint, "z", 0.0, 0, ItemMaxLocalExtent);
        } else {
            fail("construction.footprint", "expected {x, z} or [x, z]");
        }
        if (!std::isfinite(x) || !std::isfinite(z) || !(x > 0) || !(z > 0) ||
            x > ItemMaxLocalExtent || z > ItemMaxLocalExtent)
            fail("construction.footprint",
                 "expected positive local X and Z within 16 tiles");
        result.footprint = std::pair<double, double>{x, z};
    }

    const auto parseParts = [&](std::string_view key,
                                std::vector<RecipePart>& destination) {
        if (!value.contains(key)) return;
        const auto& list = value.at(std::string(key));
        if (!list.is_array()) fail(key, "expected an array");
        if (list.size() > ItemMaxRecipeParts) fail(key, "too many parts");
        for (const auto& entry : list)
            destination.push_back(constructionPart(entry, key));
    };
    parseParts("materials", result.materials);
    parseParts("salvage", result.salvage);

    if (value.contains("stages")) {
        const auto& stages = value.at("stages");
        if (!stages.is_array())
            fail("construction.stages", "expected an array");
        if (stages.empty())
            fail("construction.stages", "a blueprint needs a work stage");
        if (stages.size() > ItemMaxConstructionStages)
            fail("construction.stages", "too many stages");
        for (const auto& entry : stages) {
            known(entry, "construction.stages",
                  {"id", "work", "skill", "tools"});
            ConstructionStage stage;
            stage.id = optionalString(entry, "id");
            if (!stage.id.empty() && !validToken(stage.id))
                fail("construction.stages.id", "expected a token");
            stage.work = number(entry, "work", 0.0, 0, ItemMaxWork);
            if (!(stage.work > 0))
                fail("construction.stages.work", "must be positive");
            if (entry.contains("skill")) stage.skill = token(entry, "skill");
            stage.tools = tags(entry, "tools");
            result.stages.push_back(std::move(stage));
        }
    } else if (value.contains("work")) {
        ConstructionStage stage;
        stage.work = number(value, "work", 0.0, 0, ItemMaxWork);
        if (!(stage.work > 0)) fail("construction.work", "must be positive");
        result.stages.push_back(std::move(stage));
    } else {
        fail("construction", "a blueprint needs work stages");
    }

    result.skills = tags(value, "skills");
    result.tools = tags(value, "tools");
    result.permissions = tags(value, "permissions");
    return result;
}

// Composite parts name other normal item definitions. Local offsets are in
// tiles; snapped parts must land on a half-tile lattice and free parts accept
// any finite offset. Exactly one part is the anchor and must be the defining
// item itself at zero offset, so the group identity is a real placed record.
inline CompositeDefinition composite(const Json& value,
                                     std::string_view itemKey) {
    known(value, "composite", {"group", "parts", "capabilities"});
    CompositeDefinition result;
    result.group = stableKey(value, "group");

    if (!value.contains("parts")) fail("composite.parts", "missing");
    const auto& parts = value.at("parts");
    if (!parts.is_array() || parts.empty())
        fail("composite.parts", "expected a non-empty array");
    if (parts.size() > ItemMaxCompositeParts)
        fail("composite.parts", "too many parts");
    std::unordered_set<std::string> ids;
    std::size_t anchors = 0;
    for (const auto& entry : parts) {
        known(entry, "composite.parts",
              {"id", "item", "offset", "yaw", "anchor", "required"});
        CompositePartDefinition part;
        part.id = token(entry, "id");
        if (!ids.insert(part.id).second)
            fail("composite.parts", "duplicate part id '" + part.id + "'");
        part.item = stableKey(entry, "item");
        if (entry.contains("offset")) part.offset = vec3(entry, "offset");
        for (double axis : {part.offset.x, part.offset.y, part.offset.z})
            if (!std::isfinite(axis) || std::abs(axis) > ItemMaxCompositeOffset)
                fail("composite.parts.offset",
                     "offsets must be finite and within 1024 tiles");
        part.yaw = uint8_t(integer(entry, "yaw", 0, 0, 3));
        part.anchor = optionalBoolean(entry, "anchor", false);
        part.required = optionalBoolean(entry, "required", true);
        if (part.anchor) {
            ++anchors;
            if (part.item != itemKey)
                fail("composite.parts",
                     "the anchor part must name the defining item");
            if (part.yaw != 0 || part.offset.x != 0.0 || part.offset.y != 0.0 ||
                part.offset.z != 0.0)
                fail("composite.parts",
                     "the anchor part must use the zero local pose");
            if (!part.required)
                fail("composite.parts", "the anchor part cannot be optional");
        }
        result.parts.push_back(std::move(part));
    }
    if (anchors != 1)
        fail("composite.parts", "exactly one part must be the anchor");

    if (value.contains("capabilities")) {
        const auto& capabilities = value.at("capabilities");
        if (!capabilities.is_array())
            fail("composite.capabilities", "expected an array");
        if (capabilities.size() > ItemMaxCapabilities)
            fail("composite.capabilities", "too many entries");
        for (const auto& entry : capabilities) {
            Capability capability = item_json::capability(entry);
            for (const std::string& required : capability.required_parts)
                if (!ids.contains(required))
                    fail("composite.capabilities",
                         "capability names unknown part '" + required + "'");
            result.capabilities.push_back(std::move(capability));
        }
    }
    return result;
}

inline bool exceedsOneTile(const LocalBounds& value) {
    constexpr double oneTile = 1.0 + 1e-6;
    return value.extentX() > oneTile || value.extentY() > oneTile ||
           value.extentZ() > oneTile;
}

inline ItemDefinition itemDefinition(const Json& j) {
    known(j, "item", {"api_version",  "id",
                      "name",         "icon",
                      "stack_size",   "mass_kg",
                      "carry_mode",   "tags",
                      "model",        "hand_transform",
                      "placeable",    "equipment",
                      "construction", "composite",
                      "capabilities", "recipes",
                      "food",         "on_placed",
                      "on_removed",   "on_interact",
                      "on_ui",        "ui"});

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

    if (!j.contains("mass_kg")) fail("mass_kg", "missing");
    result.mass_kg = number(j, "mass_kg", 0.0, 0, ItemMaxMassKg);
    if (!(result.mass_kg > 0)) fail("mass_kg", "must be positive");
    if (!j.contains("carry_mode")) fail("carry_mode", "missing");
    result.carry_mode = carryMode(string(j, "carry_mode"));

    // Every item has a world form: a required model and placeable definition.
    // Bounds and collision may be resolved from that model after import.
    if (!j.contains("model")) fail("model", "missing");
    result.model = model(j);
    if (!j.contains("placeable")) fail("placeable", "missing");
    result.placeable = placeable(j);
    if (j.contains("hand_transform")) result.hand_transform = handTransform(j);
    if (j.contains("equipment"))
        result.equipment = equipment(j.at("equipment"));
    if (j.contains("construction"))
        result.construction = construction(j.at("construction"));
    if (j.contains("composite"))
        result.composite = composite(j.at("composite"), result.key);

    // An explicit bounds override can decide the mandatory-construction rule
    // now. Model-supplied bounds defer that check until import.
    if (result.placeable->bounds && exceedsOneTile(*result.placeable->bounds) &&
        !result.construction)
        fail("construction",
             "bounds exceed one tile on an axis; construction data is "
             "required");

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
    if (j.contains("ui")) result.ui = interactionUi(j.at("ui"));
    return result;
}

}  // namespace item_json

}  // namespace anym::items
