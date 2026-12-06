#include "items/item_registry.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>
#include <utility>

#include "render/model_cache.hpp"

namespace anym::items {
namespace {

Json toJson(const scripting::ScriptValue& value) {
    switch (value.kind) {
        case scripting::ScriptValueKind::Nil:
            return nullptr;
        case scripting::ScriptValueKind::Boolean:
            return value.boolean;
        case scripting::ScriptValueKind::Number:
            return value.number;
        case scripting::ScriptValueKind::String:
            return value.string;
        case scripting::ScriptValueKind::Array: {
            Json array = Json::array();
            for (const auto& entry : value.array)
                array.push_back(toJson(entry));
            return array;
        }
        case scripting::ScriptValueKind::Object: {
            Json object = Json::object();
            for (const auto& [key, entry] : value.object) {
                // Top-level functions are retained as opaque callbacks by the
                // script loader and are not part of the native definition.
                if (entry.kind == scripting::ScriptValueKind::Function)
                    continue;
                object[key] = toJson(entry);
            }
            return object;
        }
        case scripting::ScriptValueKind::Function:
            return nullptr;
    }
    return nullptr;
}

std::string scriptId(const scripting::ScriptEntry& entry) {
    const scripting::ScriptValue* id = entry.definition.value.find("id");
    if (id && id->kind == scripting::ScriptValueKind::String) return id->string;
    return entry.id;
}

LocalBounds localBounds(const render::ModelBounds& bounds) {
    return {{bounds.min.x, bounds.min.y, bounds.min.z},
            {bounds.max.x, bounds.max.y, bounds.max.z}};
}

bool boundsEqual(const LocalBounds& a, const LocalBounds& b) {
    constexpr double epsilon = 1e-4;
    return std::abs(a.min.x - b.min.x) <= epsilon &&
           std::abs(a.min.y - b.min.y) <= epsilon &&
           std::abs(a.min.z - b.min.z) <= epsilon &&
           std::abs(a.max.x - b.max.x) <= epsilon &&
           std::abs(a.max.y - b.max.y) <= epsilon &&
           std::abs(a.max.z - b.max.z) <= epsilon;
}

SupportRole supportRole(render::ModelSupportRole role) {
    switch (role) {
        case render::ModelSupportRole::None:
            return SupportRole::None;
        case render::ModelSupportRole::Floor:
            return SupportRole::Floor;
        case render::ModelSupportRole::Wall:
            return SupportRole::Wall;
    }
    return SupportRole::None;
}

SupportSurface supportSurface(const render::ModelSupportRegion& region) {
    SupportSurface surface;
    surface.role = supportRole(region.role);
    surface.normal = region.normal;
    surface.offset = region.offset;
    surface.boundary = region.boundary;
    return surface;
}

CollisionPart collisionPart(const render::ModelCollider& collider) {
    CollisionPart part;
    part.name = collider.name;
    part.bounds = localBounds(collider.bounds);
    part.support = supportRole(collider.role);
    if (collider.kind == render::ModelColliderKind::Box) {
        part.shape = CollisionShapeKind::Box;
        part.box = collider.box;
    } else {
        part.shape = CollisionShapeKind::Hull;
        part.hull = collider.hull;
    }
    part.support_surfaces.reserve(collider.support_regions.size());
    for (const render::ModelSupportRegion& region : collider.support_regions)
        part.support_surfaces.push_back(supportSurface(region));
    return part;
}

}  // namespace

void ItemRegistry::addDiagnostic(RegistryDiagnosticSeverity severity,
                                 std::string path, std::string item,
                                 std::string message) {
    diagnostics_.push_back(RegistryDiagnostic{.severity = severity,
                                              .path = std::move(path),
                                              .item = std::move(item),
                                              .message = std::move(message)});
}

void ItemRegistry::invalidate(ItemDefinition& item, std::string message) {
    item.valid = false;
    item.diagnostic = std::move(message);
    addDiagnostic(RegistryDiagnosticSeverity::Error, item.source_path, item.key,
                  item.diagnostic);
}

void ItemRegistry::loadFromManifest(const std::filesystem::path& manifestPath,
                                    const std::filesystem::path& assetRoot) {
    items_.clear();
    models_.clear();
    diagnostics_.clear();
    index_.clear();
    actions_.clear();
    actionsById_.clear();
    recipesById_.clear();
    // ItemScriptRegistry::loadFromManifest returns the placeholders for these
    // keys itself; reapplying them also keeps a registry whose keys were set
    // after an earlier load consistent across the next load.
    if (!savedKeys_.empty()) scripts_.setSavedKeys(savedKeys_);
    scripts_.loadFromManifest(manifestPath, assetRoot);
    compile(scripts_.entries());
    // Content-loader failures (escaping paths, behavior/JSON overlap, script
    // budgets) belong in the same caller-facing diagnostic stream as native
    // schema failures, while their entries stay in ItemScriptRegistry.
    for (const scripting::ScriptDiagnostic& diagnostic :
         scripts_.diagnostics()) {
        diagnostics_.push_back(RegistryDiagnostic{
            .severity = diagnostic.severity ==
                                scripting::ScriptDiagnosticSeverity::Error
                            ? RegistryDiagnosticSeverity::Error
                            : RegistryDiagnosticSeverity::Warning,
            .path = diagnostic.path,
            .item = {},
            .message = diagnostic.message});
    }
}

void ItemRegistry::setSavedKeys(std::span<const std::string> keys) {
    savedKeys_.assign(keys.begin(), keys.end());
    scripts_.setSavedKeys(keys);
    compile(scripts_.entries());
}

void ItemRegistry::reset() {
    savedKeys_.clear();
    scripts_.reset();
    items_.clear();
    models_.clear();
    diagnostics_.clear();
    index_.clear();
    actions_.clear();
    actionsById_.clear();
    recipesById_.clear();
}

void ItemRegistry::compile(std::span<const scripting::ScriptEntry> entries) {
    items_.clear();
    models_.clear();
    diagnostics_.clear();
    index_.clear();
    actions_.clear();
    actionsById_.clear();
    recipesById_.clear();
    items_.reserve(entries.size());

    for (const scripting::ScriptEntry& entry : entries) {
        ItemDefinition item;
        item.source_path = entry.definition.sourcePath;
        if (entry.placeholder) {
            item.key = entry.id;
            item.valid = false;
            item.diagnostic =
                "definition unavailable; preserved as an inert placeholder";
        } else {
            try {
                item =
                    item_json::itemDefinition(toJson(entry.definition.value));
                item.source_path = entry.definition.sourcePath;
                item.valid = true;
                if (item.key != entry.id)
                    throw std::runtime_error(
                        "compiled id does not match the loaded entry");
            } catch (const std::exception& error) {
                item.key = scriptId(entry);
                item.source_path = entry.definition.sourcePath;
                item.valid = false;
                item.diagnostic = error.what();
                addDiagnostic(RegistryDiagnosticSeverity::Error,
                              item.source_path, item.key, item.diagnostic);
            }
        }

        if (index_.contains(item.key)) {
            addDiagnostic(RegistryDiagnosticSeverity::Error, item.source_path,
                          item.key, "duplicate item key");
            continue;
        }
        index_[item.key] = items_.size();
        items_.push_back(std::move(item));
    }

    validateReferences();
    buildCatalogs();
}

void ItemRegistry::resolveModels(render::ModelCache& cache,
                                 const std::filesystem::path& assetRoot) {
    models_.clear();
    for (ItemDefinition& item : items_) {
        if (!item.valid) continue;
        if (!item.model || item.model->path.empty()) {
            invalidate(item, "item model is missing");
            continue;
        }
        if (!item.placeable) {
            invalidate(item, "item has no placeable definition");
            continue;
        }
        std::string error;
        std::shared_ptr<const render::ModelAsset> asset =
            cache.load(assetRoot, item.model->path, &error);
        if (!asset) {
            invalidate(item, "cannot import model '" + item.model->path +
                                 "': " + error);
            continue;
        }

        const std::optional<LocalBounds> marker =
            asset->bounds_marker
                ? std::optional<LocalBounds>(localBounds(*asset->bounds_marker))
                : std::nullopt;
        LocalBounds resolved;
        if (item.placeable->bounds) {
            resolved = *item.placeable->bounds;
            if (marker && !boundsEqual(resolved, *marker)) {
                invalidate(item,
                           "explicit bounds conflict with the model's "
                           "COLLIDER_BOUNDS marker");
                continue;
            }
        } else {
            if (!marker) {
                invalidate(item,
                           "model '" + item.model->path +
                               "' has no COLLIDER_BOUNDS marker and the item "
                               "declares no explicit bounds");
                continue;
            }
            resolved = *marker;
        }

        try {
            item_json::validateLocalBounds(resolved, "bounds");
        } catch (const std::exception& failure) {
            invalidate(item, failure.what());
            continue;
        }
        item.placeable->bounds = resolved;

        std::string geometryError;
        if (item.placeable->model_collision) {
            if (asset->colliders.empty()) {
                geometryError =
                    "model has no physical COLLIDER_<name> collider";
            } else {
                item.placeable->collision.clear();
                item.placeable->collision.reserve(asset->colliders.size());
                for (const render::ModelCollider& collider : asset->colliders) {
                    CollisionPart part = collisionPart(collider);
                    if (!item_json::contains(resolved, part.bounds)) {
                        geometryError = "model collider '" + collider.name +
                                        "' lies outside the resolved bounds";
                        break;
                    }
                    item.placeable->collision.push_back(std::move(part));
                }
            }
        } else {
            for (const CollisionPart& part : item.placeable->collision) {
                if (!item_json::contains(resolved, part.bounds)) {
                    geometryError = "collision part '" + part.name +
                                    "' lies outside the resolved bounds";
                    break;
                }
            }
        }
        if (!geometryError.empty()) {
            invalidate(item, std::move(geometryError));
            continue;
        }

        for (const InteractionPoint& point :
             item.placeable->interaction_points) {
            if (!item_json::contains(resolved, point.position)) {
                geometryError = "interaction point '" + point.id +
                                "' lies outside the resolved bounds";
                break;
            }
        }
        if (!geometryError.empty()) {
            invalidate(item, std::move(geometryError));
            continue;
        }

        if (item_json::exceedsOneTile(resolved) && !item.construction) {
            invalidate(item,
                       "resolved bounds exceed one tile on an axis; "
                       "construction data is required");
            continue;
        }

        models_[item.key] = std::move(asset);
    }

    validateReferences();
    buildCatalogs();
}

const render::ModelAsset* ItemRegistry::model(std::string_view key) const {
    return modelRef(key).get();
}

std::shared_ptr<const render::ModelAsset> ItemRegistry::modelRef(
    std::string_view key) const {
    const auto found = models_.find(key);
    return found == models_.end() ? nullptr : found->second;
}

void ItemRegistry::validateReferences() {
    std::set<std::string> recipeIds;
    for (ItemDefinition& item : items_) {
        if (!item.valid) continue;
        for (const Recipe& recipe : item.recipes) {
            if (!recipeIds.insert(recipe.id).second) {
                invalidate(item, "duplicate recipe id '" + recipe.id + "'");
                break;
            }
        }
    }

    // Invalidating an item can strand a reference held by another item. Repeat
    // until the valid set stops shrinking so no query sees a broken graph.
    bool changed = true;
    while (changed) {
        changed = false;
        std::set<std::string> validKeys;
        std::set<std::string> validRecipeIds;
        std::map<std::string, std::string> compositeGroups;
        for (const ItemDefinition& item : items_) {
            if (!item.valid) continue;
            validKeys.insert(item.key);
            for (const Recipe& recipe : item.recipes)
                validRecipeIds.insert(recipe.id);
            if (item.composite)
                compositeGroups.emplace(item.composite->group, item.key);
        }

        for (ItemDefinition& item : items_) {
            if (!item.valid) continue;
            std::string failure;
            for (const Recipe& recipe : item.recipes) {
                for (const RecipePart& part : recipe.inputs) {
                    if (!part.item.empty() && !validKeys.contains(part.item)) {
                        failure = "recipe '" + recipe.id + "' names unknown " +
                                  "input item '" + part.item + "'";
                        break;
                    }
                }
                if (!failure.empty()) break;
                for (const RecipePart& part : recipe.outputs) {
                    if (!part.item.empty() && !validKeys.contains(part.item)) {
                        failure = "recipe '" + recipe.id + "' names unknown " +
                                  "output item '" + part.item + "'";
                        break;
                    }
                }
                if (!failure.empty()) break;
            }
            if (failure.empty() && item.composite) {
                const auto found = compositeGroups.find(item.composite->group);
                if (found != compositeGroups.end() &&
                    found->second != item.key) {
                    failure = "duplicate composite group key '" +
                              item.composite->group + "'";
                }
                for (const CompositePartDefinition& part :
                     item.composite->parts) {
                    if (!failure.empty()) break;
                    if (!validKeys.contains(part.item)) {
                        failure = "composite part '" + part.id +
                                  "' names unknown item '" + part.item + "'";
                    }
                }
            }
            if (failure.empty()) {
                const auto validateCapabilities =
                    [&](const std::vector<Capability>& capabilities) {
                        for (const Capability& capability : capabilities) {
                            if (capability.kind != CapabilityKind::Station)
                                continue;
                            for (const std::string& id : capability.recipes) {
                                if (!validRecipeIds.contains(id)) {
                                    return std::string(
                                               "station capability names "
                                               "unknown recipe '") +
                                           id + "'";
                                }
                            }
                            if (capability.use_point.empty()) continue;
                            const bool found =
                                item.placeable &&
                                std::any_of(
                                    item.placeable->interaction_points.begin(),
                                    item.placeable->interaction_points.end(),
                                    [&](const InteractionPoint& point) {
                                        return point.id == capability.use_point;
                                    });
                            if (!found) {
                                return std::string(
                                           "station capability names unknown "
                                           "use point '") +
                                       capability.use_point + "'";
                            }
                        }
                        return std::string{};
                    };
                failure = validateCapabilities(item.capabilities);
                if (failure.empty() && item.composite)
                    failure =
                        validateCapabilities(item.composite->capabilities);
            }
            if (!failure.empty()) {
                invalidate(item, std::move(failure));
                changed = true;
            }
        }
    }
}

void ItemRegistry::buildCatalogs() {
    actions_.clear();
    actionsById_.clear();
    recipesById_.clear();
    std::size_t capabilityCount = 0;
    for (const ItemDefinition& item : items_) {
        if (!item.valid) continue;
        capabilityCount += item.capabilities.size();
        if (item.composite)
            capabilityCount += item.composite->capabilities.size();
    }
    actions_.reserve(capabilityCount);

    const auto compileAction = [this](ItemDefinition& item,
                                      Capability& capability) {
        if (capability.action.empty()) return;
        ActionDefinition action;
        action.id = capability.action;
        action.item = item.key;
        action.source = capability.kind;
        action.target_tags = capability.target_tags;
        action.tier = capability.tier;
        action.work_rate = capability.work_rate;
        action.stamina_cost = capability.stamina_cost;
        action.skill = capability.skill;
        capability.compiled_action = std::move(action);
        const ActionDefinition* compiled = &*capability.compiled_action;
        actions_.push_back(compiled);
        actionsById_[compiled->id].push_back(compiled);
    };

    for (ItemDefinition& item : items_) {
        if (!item.valid) continue;
        for (Capability& capability : item.capabilities)
            compileAction(item, capability);
        if (item.composite) {
            for (Capability& capability : item.composite->capabilities)
                compileAction(item, capability);
        }
        for (const Recipe& recipe : item.recipes)
            recipesById_[recipe.id] = &recipe;
    }
}

const ItemDefinition* ItemRegistry::find(std::string_view key) const {
    const auto it = index_.find(std::string(key));
    return it == index_.end() ? nullptr : &items_[it->second];
}

std::vector<const ActionDefinition*> ItemRegistry::findActions(
    std::string_view action) const {
    const auto it = actionsById_.find(std::string(action));
    if (it == actionsById_.end()) return {};
    return it->second;
}

const Recipe* ItemRegistry::findRecipe(std::string_view id) const {
    const auto it = recipesById_.find(std::string(id));
    return it == recipesById_.end() ? nullptr : it->second;
}

void ItemRegistry::appendCapabilities(
    const ItemDefinition& item, const actions::ActionTarget& target,
    std::vector<CapabilityMatch>& result) const {
    if (!item.valid) return;
    for (const Capability& capability : item.capabilities) {
        if (capability.kind != CapabilityKind::Tool) continue;
        if (!capability.compiled_action) continue;
        if (!target.accepts(capability.target_tags)) continue;
        result.push_back(
            CapabilityMatch{.item = &item,
                            .capability = &capability,
                            .action = &*capability.compiled_action});
    }
}

std::vector<CapabilityMatch> ItemRegistry::findCapabilities(
    const actions::ActionTarget& target) const {
    std::vector<CapabilityMatch> result;
    for (const ItemDefinition& item : items_)
        appendCapabilities(item, target, result);
    return result;
}

std::vector<CapabilityMatch> ItemRegistry::findCapabilities(
    const actions::ActionTarget& target,
    std::span<const ItemDefinition* const> available) const {
    std::vector<CapabilityMatch> result;
    for (const ItemDefinition* item : available)
        if (item) appendCapabilities(*item, target, result);
    return result;
}

std::vector<const Recipe*> ItemRegistry::recipesForStation(
    const ItemDefinition& station) const {
    std::vector<const Recipe*> result;
    std::set<std::string> seen;
    if (!station.valid) return result;
    for (const Capability& capability : station.capabilities) {
        if (capability.kind != CapabilityKind::Station) continue;
        for (const std::string& id : capability.recipes) {
            if (!seen.insert(id).second) continue;
            const auto it = recipesById_.find(id);
            if (it != recipesById_.end()) result.push_back(it->second);
        }
    }
    return result;
}

const InteractionPoint* ItemRegistry::stationUsePoint(
    const ItemDefinition& station, std::string_view action) const {
    if (!station.valid || !station.placeable) return nullptr;
    for (const Capability& capability : station.capabilities) {
        if (capability.kind != CapabilityKind::Station) continue;
        if (!action.empty() && capability.action != action) continue;
        const auto& points = station.placeable->interaction_points;
        if (!capability.use_point.empty()) {
            for (const InteractionPoint& point : points)
                if (point.id == capability.use_point) return &point;
            return nullptr;
        }
        if (!points.empty()) return &points.front();
        return nullptr;
    }
    return nullptr;
}

const ItemDefinition* ItemRegistry::findFirstWithTags(
    std::span<const std::string> tags) const {
    if (tags.empty()) return nullptr;
    const ItemDefinition* result = nullptr;
    for (const ItemDefinition& item : items_) {
        if (!item.valid) continue;
        bool matches = true;
        for (const std::string& tag : tags) {
            if (std::find(item.tags.begin(), item.tags.end(), tag) ==
                item.tags.end()) {
                matches = false;
                break;
            }
        }
        if (!matches) continue;
        if (!result || item.key < result->key) result = &item;
    }
    return result;
}

const FoodDefinition* ItemRegistry::food(std::string_view itemKey) const {
    const ItemDefinition* item = find(itemKey);
    if (!item || !item->valid || !item->food) return nullptr;
    return &*item->food;
}

}  // namespace anym::items
