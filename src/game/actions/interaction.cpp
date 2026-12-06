#include "actions/interaction.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace anym::actions {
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
            for (const auto& [key, entry] : value.object)
                object[key] = toJson(entry);
            return object;
        }
        case scripting::ScriptValueKind::Function:
            return nullptr;
    }
    return nullptr;
}

scripting::ScriptValue stringValue(std::string text) {
    scripting::ScriptValue value;
    value.kind = scripting::ScriptValueKind::String;
    value.string = std::move(text);
    return value;
}

scripting::ScriptValue numberValue(double number) {
    scripting::ScriptValue value;
    value.kind = scripting::ScriptValueKind::Number;
    value.number = number;
    return value;
}

bool hasUiField(const scripting::ScriptValue& value) {
    return value.isObject() &&
           (value.find("title") || value.find("subtitle") ||
            value.find("controls") || value.find("buttons"));
}

bool hasRequestField(const scripting::ScriptValue& value) {
    return value.isObject() &&
           (value.find("request") || value.find("action") ||
            value.find("recipe") || value.find("kind") || value.find("item"));
}

std::string joinTags(const std::vector<std::string>& tags) {
    std::string result;
    for (const std::string& tag : tags) {
        if (!result.empty()) result += ',';
        result += tag;
    }
    return result;
}

}  // namespace

const char* interactionFailureText(InteractionFailure failure) {
    switch (failure) {
        case InteractionFailure::None:
            return "ok";
        case InteractionFailure::NoSession:
            return "no interaction session is open";
        case InteractionFailure::SessionClosed:
            return "the interaction session is closed";
        case InteractionFailure::InvalidActor:
            return "the actor is invalid";
        case InteractionFailure::ActorDead:
            return "the actor is dead";
        case InteractionFailure::ActorIncapacitated:
            return "the actor is incapacitated";
        case InteractionFailure::ForgedActor:
            return "the event came from a different actor";
        case InteractionFailure::UnknownTarget:
            return "the interaction target does not exist";
        case InteractionFailure::TargetInactive:
            return "the target is not a completed placeable";
        case InteractionFailure::UnknownDefinition:
            return "the target definition is unavailable";
        case InteractionFailure::UnknownItem:
            return "the target item instance does not exist";
        case InteractionFailure::ItemMismatch:
            return "the placed record names a different item instance";
        case InteractionFailure::RevisionMismatch:
            return "the target moved or changed since the session opened";
        case InteractionFailure::InvalidPoint:
            return "the interaction point does not exist";
        case InteractionFailure::OutOfRange:
            return "the actor is out of interaction range";
        case InteractionFailure::NoLineOfSight:
            return "the interaction target is obstructed";
        case InteractionFailure::PermissionDenied:
            return "the actor may not use this item";
        case InteractionFailure::UiRevisionMismatch:
            return "the control belongs to a replaced panel";
        case InteractionFailure::UnknownControl:
            return "the control is not part of the current panel";
        case InteractionFailure::DisabledControl:
            return "the control is disabled";
        case InteractionFailure::UndeclaredAction:
            return "the requested action is not declared by this item";
        case InteractionFailure::UndeclaredRecipe:
            return "the requested recipe is not declared by this item";
        case InteractionFailure::ForgedRequest:
            return "a script request may not address another actor or item";
        case InteractionFailure::ScriptError:
            return "the item script failed during interaction";
    }
    return "unknown interaction failure";
}

InteractionSession::InteractionSession(items::ItemRegistry& registry,
                                       items::ItemStore& items,
                                       placeables::PlacedItemStore& placed,
                                       InteractionEnvironment& environment)
    : registry_(registry),
      items_(items),
      placed_(placed),
      environment_(environment) {}

InteractionResult InteractionSession::fail(InteractionFailure failure,
                                           std::string reason,
                                           bool close_session) {
    if (close_session) {
        state_.active = false;
        state_.claim = 0;
        state_.ui = {};
        state_.ui_revision = 0;
        state_.storage_inventory = 0;
    }
    state_.failure = failure;
    state_.failure_reason = reason;
    return {.ok = false, .failure = failure, .reason = std::move(reason)};
}

InteractionResult InteractionSession::close(InteractionFailure failure,
                                            std::string reason) {
    if (failure == InteractionFailure::None && reason.empty())
        reason = "the interaction session closed";
    return fail(failure, std::move(reason), true);
}

const items::InteractionPoint* InteractionSession::findPoint(
    const items::ItemDefinition& definition, std::string_view id) const {
    if (!definition.placeable) return nullptr;
    for (const items::InteractionPoint& point :
         definition.placeable->interaction_points)
        if (point.id == id) return &point;
    return nullptr;
}

std::optional<Vec3d> InteractionSession::pointWorld(
    const InteractionActor& actor, const items::ItemDefinition& definition,
    const placeables::PlacedItemRecord& record, std::string_view point,
    double* radius) const {
    *radius = 0.5;
    Vec3d local;
    if (point.empty()) {
        const auto bounds = placed_.worldBounds(record);
        if (!bounds) return std::nullopt;
        const Vec3d centre = bounds->center();
        Vec3d world = centre;
        world.x =
            actor.eye.x + placed_.worldWrap().deltaX(world.x, actor.eye.x);
        world.z =
            actor.eye.z + placed_.worldWrap().deltaZ(world.z, actor.eye.z);
        return world;
    }
    const items::InteractionPoint* found = findPoint(definition, point);
    if (!found) return std::nullopt;
    *radius = found->radius;
    local = found->position;
    const auto pose = placeables::resolvedPose(record.pose);
    Vec3d world = pose.position + placeables::rotatePoint(pose.rotation, local);
    world.x = actor.eye.x + placed_.worldWrap().deltaX(world.x, actor.eye.x);
    world.z = actor.eye.z + placed_.worldWrap().deltaZ(world.z, actor.eye.z);
    return world;
}

InteractionResult InteractionSession::revalidate(
    const InteractionActor& actor) {
    if (!state_.active)
        return fail(InteractionFailure::SessionClosed,
                    "the interaction session is closed", false);
    if (actor.id == 0)
        return fail(InteractionFailure::InvalidActor, "the actor is invalid",
                    true);
    if (actor.id != state_.actor)
        return fail(InteractionFailure::ForgedActor,
                    "the event came from a different actor", true);
    if (!actor.alive)
        return fail(InteractionFailure::ActorDead, "the actor is dead", true);
    if (actor.incapacitated)
        return fail(InteractionFailure::ActorIncapacitated,
                    "the actor is incapacitated", true);

    const placeables::PlacedItemRecord* record = placed_.find(state_.placed);
    if (!record)
        return fail(InteractionFailure::UnknownTarget,
                    "the interaction target does not exist", true);
    if (!record->active())
        return fail(InteractionFailure::TargetInactive,
                    "the target is not a completed placeable", true);
    if (record->revision != state_.revision)
        return fail(InteractionFailure::RevisionMismatch,
                    "the target moved or changed since the session opened",
                    true);
    if (record->definition != state_.definition)
        return fail(InteractionFailure::RevisionMismatch,
                    "the target definition changed", true);
    if (record->item != state_.item)
        return fail(InteractionFailure::ItemMismatch,
                    "the placed record names a different item instance", true);
    const items::ItemRecord* instance = items_.find(state_.item);
    if (!instance)
        return fail(InteractionFailure::UnknownItem,
                    "the target item instance does not exist", true);
    if (instance->definition != state_.definition)
        return fail(InteractionFailure::ItemMismatch,
                    "the target item instance has a different definition",
                    true);

    const items::ItemDefinition* definition = registry_.find(state_.definition);
    if (!definition || !definition->valid)
        return fail(InteractionFailure::UnknownDefinition,
                    "the target definition is unavailable", true);

    double radius = 0.0;
    const std::optional<Vec3d> point =
        pointWorld(actor, *definition, *record, state_.point, &radius);
    if (!point) {
        return fail(InteractionFailure::InvalidPoint,
                    "the interaction point does not exist", true);
    }
    const Vec3d delta = *point - actor.eye;
    const double distance =
        std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    const double limit =
        std::min(InteractionMaxRangeM,
                 std::max(0.0, actor.reach_m) + std::max(0.0, radius));
    if (!std::isfinite(distance) || distance > limit) {
        return fail(InteractionFailure::OutOfRange,
                    "the actor is out of interaction range", true);
    }
    if (!environment_.canUse(actor, *record))
        return fail(InteractionFailure::PermissionDenied,
                    "the actor may not use this item", true);
    if (!environment_.lineOfSight(actor.eye, *point))
        return fail(InteractionFailure::NoLineOfSight,
                    "the interaction target is obstructed", true);
    InteractionResult result;
    result.ok = true;
    return result;
}

InteractionResult InteractionSession::update(const InteractionActor& actor) {
    return revalidate(actor);
}

InteractionResult InteractionSession::open(
    const InteractionOpenRequest& request) {
    close();
    if (request.actor.id == 0)
        return fail(InteractionFailure::InvalidActor, "the actor is invalid",
                    false);
    if (!request.actor.alive)
        return fail(InteractionFailure::ActorDead, "the actor is dead", false);
    if (request.actor.incapacitated)
        return fail(InteractionFailure::ActorIncapacitated,
                    "the actor is incapacitated", false);

    const placeables::PlacedItemRecord* record = placed_.find(request.placed);
    if (!record)
        return fail(InteractionFailure::UnknownTarget,
                    "the interaction target does not exist", false);
    if (!record->active())
        return fail(InteractionFailure::TargetInactive,
                    "the target is not a completed placeable", false);
    if (record->revision != request.revision)
        return fail(InteractionFailure::RevisionMismatch,
                    "the target moved or changed since it was picked", false);
    const items::ItemDefinition* definition =
        registry_.find(record->definition);
    if (!definition || !definition->valid)
        return fail(InteractionFailure::UnknownDefinition,
                    "the target definition is unavailable", false);
    const items::ItemRecord* instance = items_.find(record->item);
    if (!instance)
        return fail(InteractionFailure::UnknownItem,
                    "the target item instance does not exist", false);
    if (instance->definition != record->definition)
        return fail(InteractionFailure::ItemMismatch,
                    "the target item instance has a different definition",
                    false);

    std::string point = request.point;
    if (!point.empty()) {
        if (!findPoint(*definition, point))
            return fail(InteractionFailure::InvalidPoint,
                        "the interaction point does not exist", false);
    } else if (const items::InteractionPoint* use =
                   registry_.stationUsePoint(*definition)) {
        point = use->id;
    } else if (definition->placeable &&
               !definition->placeable->interaction_points.empty()) {
        point = definition->placeable->interaction_points.front().id;
    }

    state_ = {};
    state_.active = true;
    state_.actor = request.actor.id;
    state_.placed = record->id;
    state_.item = record->item;
    state_.definition = record->definition;
    state_.point = std::move(point);
    state_.revision = record->revision;
    state_.ui_revision = 1;
    state_.storage_inventory = request.storage_inventory;

    const InteractionResult valid = revalidate(request.actor);
    if (!valid) return valid;

    state_.claim = items_.allocateActionId();
    buildPanel();
    InteractionResult opened;
    opened.ok = true;
    return opened;
}

const items::Recipe* InteractionSession::declaredRecipe(
    const items::ItemDefinition& definition, std::string_view recipe) const {
    for (const items::Recipe& entry : definition.recipes)
        if (entry.id == recipe) return &entry;
    for (const items::Capability& capability : definition.capabilities) {
        if (capability.kind != items::CapabilityKind::Station) continue;
        for (const std::string& id : capability.recipes)
            if (id == recipe) {
                if (const items::Recipe* found = registry_.findRecipe(id))
                    return found;
            }
    }
    return nullptr;
}

bool InteractionSession::declaredAction(const items::ItemDefinition& definition,
                                        std::string_view action) const {
    for (const items::Capability& capability : definition.capabilities)
        if (capability.action == action) return true;
    return false;
}

void InteractionSession::appendNativeControls() {
    const items::ItemDefinition* definition = registry_.find(state_.definition);
    if (!definition || !definition->valid) return;

    bool has_station = false;
    bool has_storage = false;
    for (const items::Capability& capability : definition->capabilities) {
        if (capability.kind == items::CapabilityKind::Station)
            has_station = true;
        if (capability.kind == items::CapabilityKind::Storage)
            has_storage = true;
    }

    auto addUniqueButton = [&](std::string id, std::string label,
                               std::string action, std::string recipe) {
        for (const items::InteractionControl& control : state_.ui.controls)
            if (control.id == id) return;
        items::InteractionControl control;
        control.kind = items::InteractionControlKind::Button;
        control.id = std::move(id);
        control.label = std::move(label);
        control.action = std::move(action);
        control.recipe = std::move(recipe);
        state_.ui.controls.push_back(std::move(control));
        state_.ui.native = true;
    };

    if (has_station) {
        const std::vector<const items::Recipe*> recipes =
            registry_.recipesForStation(*definition);
        for (const items::Recipe* recipe : recipes) {
            if (!recipe) continue;
            items::InteractionControl title;
            title.kind = items::InteractionControlKind::Label;
            title.id = "recipe_label:" + recipe->id;
            title.label = recipe->id;
            state_.ui.controls.push_back(std::move(title));
            int input = 0;
            for (const items::RecipePart& part : recipe->inputs) {
                if (!part.item.empty()) {
                    items::InteractionControl slot;
                    slot.kind = items::InteractionControlKind::ItemSlot;
                    slot.id =
                        "recipe:" + recipe->id + ":in:" + std::to_string(input);
                    slot.item = part.item;
                    slot.count = part.count;
                    slot.label = part.item;
                    state_.ui.controls.push_back(std::move(slot));
                } else if (!part.tags.empty()) {
                    items::InteractionControl tags;
                    tags.kind = items::InteractionControlKind::Label;
                    tags.id = "recipe:" + recipe->id +
                              ":tags:" + std::to_string(input);
                    tags.label = joinTags(part.tags);
                    state_.ui.controls.push_back(std::move(tags));
                }
                ++input;
            }
            std::string label = "ui.craft";
            if (!recipe->outputs.empty() &&
                !recipe->outputs.front().item.empty()) {
                if (const items::ItemDefinition* output =
                        registry_.find(recipe->outputs.front().item))
                    label = output->name_key;
            }
            addUniqueButton("recipe:" + recipe->id, std::move(label),
                            recipe->action, recipe->id);
            for (const items::RecipePart& part : recipe->outputs) {
                if (part.item.empty()) continue;
                items::InteractionControl slot;
                slot.kind = items::InteractionControlKind::ItemSlot;
                slot.id = "recipe:" + recipe->id + ":out:" + part.item;
                slot.item = part.item;
                slot.count = part.count;
                slot.label = part.item;
                state_.ui.controls.push_back(std::move(slot));
            }
        }
    }

    if (has_storage) {
        items::InteractionControl label;
        label.kind = items::InteractionControlKind::Label;
        label.id = "storage_label";
        label.label = "ui.storage";
        state_.ui.controls.push_back(std::move(label));
        const items::InventoryRecord* inventory =
            state_.storage_inventory
                ? items_.findInventory(state_.storage_inventory)
                : nullptr;
        std::size_t shown = 0;
        if (inventory) {
            for (items::ItemId id : inventory->entries) {
                const items::ItemRecord* record = items_.find(id);
                if (!record) continue;
                items::InteractionControl slot;
                slot.kind = items::InteractionControlKind::ItemSlot;
                slot.id = "storage:" + std::to_string(id);
                slot.item = record->definition;
                slot.label = record->definition;
                slot.instance = id;
                slot.count = static_cast<int>(
                    std::min<uint32_t>(record->count, 1'000'000));
                state_.ui.controls.push_back(std::move(slot));
                ++shown;
            }
        }
        if (shown == 0) {
            items::InteractionControl empty;
            empty.kind = items::InteractionControlKind::Label;
            empty.id = "storage_empty";
            empty.label = "ui.storage_empty";
            state_.ui.controls.push_back(std::move(empty));
        }
        state_.ui.native = true;
    }
}

scripting::ScriptValue InteractionSession::contextValue(
    const std::string& event, const InteractionEvent* event_data) const {
    scripting::ScriptValue context;
    context.kind = scripting::ScriptValueKind::Object;
    context.object.emplace("api_version", numberValue(1));
    context.object.emplace("event", stringValue(event));
    context.object.emplace("actor", numberValue(double(state_.actor)));
    context.object.emplace("placed", numberValue(double(state_.placed)));
    context.object.emplace("item", numberValue(double(state_.item)));
    context.object.emplace("definition", stringValue(state_.definition));
    context.object.emplace("revision", numberValue(double(state_.revision)));
    context.object.emplace("point", stringValue(state_.point));
    context.object.emplace("ui_revision",
                           numberValue(double(state_.ui_revision)));
    if (event_data) {
        context.object.emplace("control", stringValue(event_data->control));
        context.object.emplace("value", numberValue(event_data->value));
        scripting::ScriptValue data;
        data.kind = scripting::ScriptValueKind::Object;
        data.object.emplace("id", stringValue(event_data->control));
        data.object.emplace("ui_revision",
                            numberValue(double(event_data->ui_revision)));
        data.object.emplace("value", numberValue(event_data->value));
        context.object.emplace("event_data", std::move(data));
    }
    return context;
}

std::optional<InteractionActionRequest> InteractionSession::validateRequest(
    const items::ItemDefinition& definition,
    const scripting::ScriptValue& request, std::string& failure) {
    if (!request.isObject()) {
        failure = "an interaction request must be a table";
        return std::nullopt;
    }
    for (const char* forged :
         {"actor", "placed", "target", "definition", "owner"}) {
        if (request.find(forged)) {
            failure = "a script request may not address another actor or item";
            return std::nullopt;
        }
    }

    InteractionActionRequest result;
    result.definition = definition.key;
    result.placed = state_.placed;
    result.revision = state_.revision;
    result.claim = state_.claim;
    const scripting::ScriptValue* kind = request.find("kind");
    std::string kindText;
    if (kind) {
        if (kind->kind != scripting::ScriptValueKind::String) {
            failure = "request kind must be a string";
            return std::nullopt;
        }
        kindText = kind->string;
    }

    const scripting::ScriptValue* action = request.find("action");
    const scripting::ScriptValue* recipe = request.find("recipe");
    const scripting::ScriptValue* item = request.find("item");

    if (item) {
        if (item->kind == scripting::ScriptValueKind::Number &&
            std::isfinite(item->number) && item->number >= 0.0 &&
            std::floor(item->number) == item->number) {
            result.item = static_cast<items::ItemId>(item->number);
            result.kind = InteractionRequestKind::StorageItem;
        } else {
            failure = "request item must be a unique instance id";
            return std::nullopt;
        }
    }

    if (action) {
        if (action->kind != scripting::ScriptValueKind::String) {
            failure = "request action must be a string";
            return std::nullopt;
        }
        result.action = action->string;
        result.kind = kindText == "craft" ? InteractionRequestKind::Recipe
                                          : InteractionRequestKind::Action;
        if (kindText == "craft" && !recipe)
            failure = "a craft request needs a recipe";
    }

    if (recipe) {
        if (recipe->kind != scripting::ScriptValueKind::String) {
            failure = "request recipe must be a string";
            return std::nullopt;
        }
        result.recipe = recipe->string;
        const items::Recipe* declared =
            declaredRecipe(definition, result.recipe);
        if (!declared) {
            failure = "the requested recipe is not declared by this item";
            return std::nullopt;
        }
        if (result.action.empty()) result.action = declared->action;
        result.kind = InteractionRequestKind::Recipe;
    } else if (!result.action.empty() &&
               !declaredAction(definition, result.action)) {
        failure = "the requested action is not declared by this item";
        return std::nullopt;
    }

    if (!failure.empty()) return std::nullopt;

    if (result.kind == InteractionRequestKind::StorageItem) {
        if (state_.storage_inventory == 0) {
            failure = "the session has no storage inventory";
            return std::nullopt;
        }
        const items::InventoryRecord* inventory =
            items_.findInventory(state_.storage_inventory);
        if (!inventory) {
            failure = "the storage inventory does not exist";
            return std::nullopt;
        }
        const auto& entries = inventory->entries;
        if (result.item == 0 || std::find(entries.begin(), entries.end(),
                                          result.item) == entries.end()) {
            failure = "the item is not in this session's storage";
            return std::nullopt;
        }
        result.inventory = state_.storage_inventory;
        return result;
    }

    if (result.action.empty() && result.recipe.empty()) {
        failure = "a request needs an action, recipe or item";
        return std::nullopt;
    }
    return result;
}

void InteractionSession::applyScriptResult(const scripting::ScriptValue& value,
                                           bool allow_request,
                                           InteractionEventResult& result) {
    if (value.isNil()) return;
    if (!value.isObject()) {
        result.accepted = false;
        result.failure = InteractionFailure::ScriptError;
        result.reason = "a UI callback must return a table or nil";
        return;
    }

    const items::ItemDefinition* definition = registry_.find(state_.definition);
    if (!definition) {
        result.failure = InteractionFailure::UnknownDefinition;
        result.reason = "the target definition is unavailable";
        return;
    }

    auto replaceUi = [&](const scripting::ScriptValue& source) {
        try {
            state_.ui = items::item_json::interactionUi(toJson(source));
            ++state_.ui_revision;
            result.ui_changed = true;
        } catch (const std::exception& error) {
            result.failure = InteractionFailure::ScriptError;
            result.reason = std::string("invalid script UI: ") + error.what();
        }
    };

    if (const scripting::ScriptValue* ui = value.find("ui")) {
        replaceUi(*ui);
        if (result.failure != InteractionFailure::None) return;
    } else if (hasUiField(value)) {
        replaceUi(value);
        if (result.failure != InteractionFailure::None) return;
    }

    if (!allow_request) return;

    const scripting::ScriptValue* requestValue = value.find("request");
    if (!requestValue && hasRequestField(value) && !hasUiField(value))
        requestValue = &value;
    if (!requestValue) return;

    std::string failure;
    std::optional<InteractionActionRequest> request =
        validateRequest(*definition, *requestValue, failure);
    if (!request) {
        result.failure = failure.find("not declared") != std::string::npos
                             ? (failure.find("recipe") != std::string::npos
                                    ? InteractionFailure::UndeclaredRecipe
                                    : InteractionFailure::UndeclaredAction)
                             : InteractionFailure::ForgedRequest;
        result.reason = std::move(failure);
        return;
    }
    result.request = std::move(request);
}

void InteractionSession::buildPanel() {
    state_.ui = {};
    const items::ItemDefinition* definition = registry_.find(state_.definition);
    if (!definition) return;
    if (definition->ui) state_.ui = *definition->ui;
    if (state_.ui.title.empty()) state_.ui.title = definition->name_key;

    const scripting::ItemScriptRegistry& scripts = registry_.scripts();
    if (scripts.hasCallback(state_.definition, "on_interact")) {
        scripting::ScriptCallResult call =
            registry_.scripts().call(state_.definition, "on_interact",
                                     contextValue("interact", nullptr));
        if (!call.ok) {
            state_.ui.subtitle = call.error.size() > 256
                                     ? call.error.substr(0, 256)
                                     : call.error;
        } else {
            InteractionEventResult applied;
            applyScriptResult(call.value, true, applied);
            if (applied.failure != InteractionFailure::None)
                state_.ui.subtitle = applied.reason.size() > 256
                                         ? applied.reason.substr(0, 256)
                                         : applied.reason;
            if (applied.request) state_.pending_request = applied.request;
        }
    }

    appendNativeControls();
    if (state_.ui.controls.empty()) {
        items::InteractionControl control;
        control.kind = items::InteractionControlKind::Label;
        control.id = "empty";
        control.label = "ui.no_actions";
        state_.ui.controls.push_back(std::move(control));
    }
}

InteractionEventResult InteractionSession::handle(
    const InteractionActor& actor, const InteractionEvent& event) {
    InteractionEventResult result;
    const InteractionResult valid = revalidate(actor);
    if (!valid) {
        result.failure = valid.failure;
        result.reason = valid.reason;
        return result;
    }
    if (event.ui_revision != state_.ui_revision) {
        result.failure = InteractionFailure::UiRevisionMismatch;
        result.reason = interactionFailureText(result.failure);
        return result;
    }

    const items::InteractionControl* control = nullptr;
    for (const items::InteractionControl& entry : state_.ui.controls)
        if (entry.id == event.control) {
            control = &entry;
            break;
        }
    if (!control) {
        result.failure = InteractionFailure::UnknownControl;
        result.reason = interactionFailureText(result.failure);
        return result;
    }
    if (!control->enabled) {
        result.failure = InteractionFailure::DisabledControl;
        result.reason = interactionFailureText(result.failure);
        return result;
    }

    const items::ItemDefinition* definition = registry_.find(state_.definition);
    if (!definition) {
        result.failure = InteractionFailure::UnknownDefinition;
        result.reason = interactionFailureText(result.failure);
        return result;
    }

    if (!control->recipe.empty()) {
        if (!declaredRecipe(*definition, control->recipe)) {
            result.failure = InteractionFailure::UndeclaredRecipe;
            result.reason = interactionFailureText(result.failure);
            return result;
        }
    } else if (!control->action.empty() &&
               !declaredAction(*definition, control->action)) {
        result.failure = InteractionFailure::UndeclaredAction;
        result.reason = interactionFailureText(result.failure);
        return result;
    }

    if (!control->recipe.empty()) {
        InteractionActionRequest request;
        request.kind = InteractionRequestKind::Recipe;
        request.definition = definition->key;
        request.placed = state_.placed;
        request.revision = state_.revision;
        request.claim = state_.claim;
        request.recipe = control->recipe;
        request.action = control->action;
        if (request.action.empty()) {
            if (const items::Recipe* recipe =
                    declaredRecipe(*definition, request.recipe))
                request.action = recipe->action;
        }
        result.request = std::move(request);
    } else if (!control->action.empty()) {
        InteractionActionRequest request;
        request.kind = InteractionRequestKind::Action;
        request.action = control->action;
        request.definition = definition->key;
        request.placed = state_.placed;
        request.revision = state_.revision;
        request.claim = state_.claim;
        result.request = std::move(request);
    } else if (control->instance != 0 && state_.storage_inventory != 0) {
        const items::InventoryRecord* inventory =
            items_.findInventory(state_.storage_inventory);
        const bool present =
            inventory &&
            std::find(inventory->entries.begin(), inventory->entries.end(),
                      control->instance) != inventory->entries.end();
        if (!present) {
            result.failure = InteractionFailure::UndeclaredAction;
            result.reason = "the storage item is no longer present";
            return result;
        }
        InteractionActionRequest request;
        request.kind = InteractionRequestKind::StorageItem;
        request.definition = definition->key;
        request.placed = state_.placed;
        request.revision = state_.revision;
        request.claim = state_.claim;
        request.item = control->instance;
        request.inventory = state_.storage_inventory;
        result.request = std::move(request);
    }

    if (registry_.scripts().hasCallback(state_.definition, "on_ui")) {
        scripting::ScriptCallResult call = registry_.scripts().call(
            state_.definition, "on_ui", contextValue("ui", &event));
        if (!call.ok) {
            state_.active = false;
            state_.claim = 0;
            state_.ui = {};
            state_.ui_revision = 0;
            state_.failure = InteractionFailure::ScriptError;
            state_.failure_reason = call.error;
            result.failure = InteractionFailure::ScriptError;
            result.reason = std::move(call.error);
            return result;
        }
        const std::optional<InteractionActionRequest> before = result.request;
        applyScriptResult(call.value, true, result);
        if (result.failure != InteractionFailure::None) {
            state_.active = false;
            state_.claim = 0;
            state_.ui = {};
            state_.ui_revision = 0;
            state_.failure = result.failure;
            state_.failure_reason = result.reason;
            return result;
        }
        // A callback that returns neither a panel nor a request keeps the
        // control's own declared request.
        if (!result.request && before) result.request = before;
    }

    result.accepted = true;
    return result;
}

}  // namespace anym::actions
