#include "actions/action_service.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

namespace anym::actions {
namespace {

constexpr double Epsilon = 1e-9;

bool finite(double value) { return std::isfinite(value); }

bool hasTag(const std::vector<std::string>& tags, std::string_view tag) {
    return std::find(tags.begin(), tags.end(), tag) != tags.end();
}

bool partMatches(const items::RecipePart& part,
                 const items::ItemDefinition& definition) {
    if (!part.item.empty()) return part.item == definition.key;
    if (part.tags.empty()) return false;
    for (const std::string& tag : part.tags)
        if (!hasTag(definition.tags, tag)) return false;
    return true;
}

double skillFactor(const ActionActor& actor, std::string_view skill) {
    const double level =
        std::clamp(actor.skill(skill), 0.0, ActionMaxSkillLevel);
    return 1.0 + level / ActionMaxSkillLevel;
}

double healthFactor(const ActionActor& actor) {
    return std::clamp(0.5 + 0.5 * actor.profile.condition.health, 0.25, 1.0);
}

double staminaFactor(const ActionActor& actor) {
    const auto& condition = actor.profile.condition;
    if (condition.stamina <= 0) return 0.0;
    const double ratio =
        condition.max_stamina > 0
            ? std::clamp(condition.stamina / condition.max_stamina, 0.0, 1.0)
            : 1.0;
    return 0.5 + 0.5 * ratio;
}

double injuryFactor(const ActionActor& actor) {
    return std::max(
        0.2, 1.0 - 0.15 * double(actor.profile.condition.injuries.size()));
}

double strengthFactor(const ActionActor& actor) {
    return std::clamp(
        actor.profile.anatomy.strength_kg / ActionBaselineStrengthKg, 0.25,
        2.5);
}

bool actorUsable(const ActionActor& actor, items::ActorId expected,
                 ActionFailure& failure, std::string& reason) {
    if (expected == 0 || actor.id() != expected) {
        failure = ActionFailure::ActorMismatch;
        reason = "action belongs to another actor";
        return false;
    }
    if (!actor.profile.condition.alive) {
        failure = ActionFailure::ActorUnavailable;
        reason = "actor is dead";
        return false;
    }
    if (actor.profile.condition.incapacitated) {
        failure = ActionFailure::ActorUnavailable;
        reason = "actor is incapacitated";
        return false;
    }
    failure = ActionFailure::None;
    reason.clear();
    return true;
}

ActionResult failureResult(ActionFailure failure, std::string reason) {
    ActionResult result;
    result.failure = failure;
    result.reason = std::move(reason);
    return result;
}

ActionAdvanceResult failureAdvance(ActionFailure failure, std::string reason) {
    ActionAdvanceResult result;
    result.failure = failure;
    result.reason = std::move(reason);
    return result;
}

ActionCommitResult failureCommit(ActionFailure failure, std::string reason) {
    ActionCommitResult result;
    result.failure = failure;
    result.reason = std::move(reason);
    return result;
}

bool boundedString(const std::string& value) {
    return value.size() <= ActionMaxKeyBytes;
}

bool boundedTags(const std::vector<std::string>& tags) {
    if (tags.size() > ActionMaxTags) return false;
    for (const std::string& tag : tags)
        if (!boundedString(tag)) return false;
    return true;
}

bool validConsumptions(const std::vector<ActionConsumption>& consumptions) {
    std::set<items::ItemId> seen;
    for (const ActionConsumption& consumption : consumptions) {
        if (consumption.item == 0 || consumption.count == 0) return false;
        if (!seen.insert(consumption.item).second) return false;
    }
    return true;
}

bool validOutputs(const std::vector<ActionOutput>& outputs) {
    if (outputs.size() > ActionMaxOutputs) return false;
    for (const ActionOutput& output : outputs)
        if (output.definition.empty() || output.count == 0 ||
            !boundedString(output.definition))
            return false;
    return true;
}

bool terminal(ActionStatus status) {
    return status == ActionStatus::Completed ||
           status == ActionStatus::Cancelled || status == ActionStatus::Failed;
}

}  // namespace

double WorkPower::total() const {
    return skill * strength * health * stamina * injuries * tool;
}

double breakWork(const ActionTarget& target) {
    const double hardness = std::max(0, target.hardness);
    return std::max(
        0.5, ActionBreakWorkBase + ActionBreakWorkPerHardness * hardness);
}

WorkPower breakPower(const ActionActor& actor,
                     const items::ActionDefinition& action,
                     const ActionTarget& target) {
    (void)target;
    WorkPower power;
    power.skill = skillFactor(actor, action.skill);
    power.strength = strengthFactor(actor);
    power.health = healthFactor(actor);
    power.stamina = staminaFactor(actor);
    power.injuries = injuryFactor(actor);
    power.tool = std::max(0.05, action.work_rate) *
                 (1.0 + ActionToolTierBonus * std::max(0, action.tier));
    return power;
}

WorkPower recipePower(const ActionActor& actor, const items::Recipe& recipe) {
    WorkPower power;
    power.skill = skillFactor(actor, recipe.skill);
    power.health = healthFactor(actor);
    power.stamina = staminaFactor(actor);
    power.injuries = injuryFactor(actor);
    power.tool = 1.0;
    return power;
}

double breakWorkRate(const ActionActor& actor,
                     const items::ActionDefinition& action,
                     const ActionTarget& target) {
    return ActionWorkBaselineRate * breakPower(actor, action, target).total();
}

double recipeWorkRate(const ActionActor& actor, const items::Recipe& recipe) {
    return ActionWorkBaselineRate * recipePower(actor, recipe).total();
}

const char* actionStatusText(ActionStatus status) {
    switch (status) {
        case ActionStatus::Reserved:
            return "reserved";
        case ActionStatus::Active:
            return "active";
        case ActionStatus::Interrupted:
            return "interrupted";
        case ActionStatus::Completed:
            return "completed";
        case ActionStatus::Cancelled:
            return "cancelled";
        case ActionStatus::Failed:
            return "failed";
    }
    return "unknown";
}

const char* actionFailureText(ActionFailure failure) {
    switch (failure) {
        case ActionFailure::None:
            return "ok";
        case ActionFailure::UnknownAction:
            return "error: action does not exist";
        case ActionFailure::UnknownTool:
            return "error: tool item does not exist";
        case ActionFailure::UnknownDefinition:
            return "error: item definition is unknown or invalid";
        case ActionFailure::UnknownTarget:
            return "error: target is missing or is no longer breakable";
        case ActionFailure::UnknownRecipe:
            return "error: recipe does not exist";
        case ActionFailure::TargetMismatch:
            return "error: target does not match the reserved action";
        case ActionFailure::TargetChanged:
            return "error: target changed since the action was reserved";
        case ActionFailure::ToolReserved:
            return "error: tool is claimed by another action";
        case ActionFailure::TargetClaimed:
            return "error: another action already claims this target";
        case ActionFailure::WrongTool:
            return "error: the tool cannot perform this action on the target";
        case ActionFailure::WrongStatus:
            return "error: action is not in a state that allows this step";
        case ActionFailure::NotReady:
            return "error: action has not accumulated enough work";
        case ActionFailure::InvalidAdvance:
            return "error: work advance must not be negative";
        case ActionFailure::ActorMismatch:
            return "error: action belongs to another actor";
        case ActionFailure::ActorUnavailable:
            return "error: actor cannot work";
        case ActionFailure::NoStamina:
            return "error: actor has no stamina for work";
        case ActionFailure::PermissionDenied:
            return "error: the actor may not use this target";
        case ActionFailure::OutOfReach:
            return "error: target is out of reach";
        case ActionFailure::NoEnvironment:
            return "error: no world action environment";
        case ActionFailure::NoPlacedStore:
            return "error: no placed item store";
        case ActionFailure::InventoryMissing:
            return "error: source inventory does not exist";
        case ActionFailure::StationUnavailable:
            return "error: station is missing or incomplete";
        case ActionFailure::StationRevision:
            return "error: station changed since the action was reserved";
        case ActionFailure::RecipeNotDeclared:
            return "error: station does not declare this recipe";
        case ActionFailure::InputsMissing:
            return "error: recipe inputs are missing or claimed";
        case ActionFailure::OutputUnavailable:
            return "error: recipe output has no item definition";
        case ActionFailure::StoreRejected:
            return "error: the item store rejected the commit";
        case ActionFailure::WorldRejected:
            return "error: the world editor rejected the block removal";
    }
    return "unknown action failure";
}

std::string validateActionSnapshot(const ActionSnapshot& snapshot) {
    if (snapshot.actions.size() > ActionMaxActions) return "too many actions";
    if (snapshot.next_action_id == 0) return "next action id is zero";
    if (snapshot.revision == 0) return "action revision is zero";
    std::set<items::ActionId> ids;
    for (const ActionRecord& record : snapshot.actions) {
        if (record.id == 0) return "action id is zero";
        if (!ids.insert(record.id).second) return "duplicate action id";
        if (record.id >= snapshot.next_action_id)
            return "next action id does not cover the records";
        if (record.actor == 0) return "action has no actor";
        if (record.revision == 0) return "action record revision is zero";
        if (uint8_t(record.kind) > uint8_t(ActionKind::Recipe))
            return "invalid action kind";
        if (uint8_t(record.status) > uint8_t(ActionStatus::Failed))
            return "invalid action status";
        if (record.action.empty() || !boundedString(record.action))
            return "action key is missing or too long";
        if (record.tool_tier < 0) return "negative tool tier";
        if (!boundedString(record.skill) ||
            !boundedString(record.tool_definition) ||
            !boundedString(record.target_key) ||
            !boundedString(record.target_block) ||
            !boundedString(record.target_species) ||
            !boundedString(record.station_definition) ||
            !boundedString(record.recipe))
            return "action string is too long";
        if (!boundedTags(record.target_tags)) return "too many target tags";
        if (!finite(record.total_work) || record.total_work <= 0)
            return "invalid action work total";
        if (!finite(record.completed_work) || record.completed_work < 0 ||
            record.completed_work > record.total_work + 1e-6)
            return "invalid completed work";
        if (!finite(record.work_rate) || record.work_rate < 0)
            return "invalid action work rate";
        if (!finite(record.stamina_cost) || record.stamina_cost < 0)
            return "invalid action stamina cost";
        if (!finite(record.next_deadline))
            return "invalid action next deadline";
        if (record.kind == ActionKind::Break) {
            if (record.tool == 0 || record.tool_definition.empty() ||
                record.target_key.empty() || record.target_block.empty())
                return "break action is missing its tool or target";
            if (!record.consumptions.empty() || !record.outputs.empty())
                return "break action has recipe resources";
        } else {
            if (record.station == 0 || record.station_definition.empty() ||
                record.recipe.empty() || record.inventory == 0)
                return "recipe action is missing its station, recipe or "
                       "inventory";
            if (!validConsumptions(record.consumptions))
                return "recipe action has invalid input claims";
            if (!validOutputs(record.outputs))
                return "recipe action has invalid outputs";
        }
        if (record.status == ActionStatus::Completed &&
            record.completed_work + 1e-6 < record.total_work)
            return "completed action has unfinished work";
    }
    return {};
}

ActionService::ActionService(items::ItemRegistry& registry,
                             items::ItemStore& items,
                             placeables::PlacedItemStore* placed,
                             ActionEnvironment* environment)
    : registry_(registry),
      items_(items),
      placed_(placed),
      environment_(environment) {}

void ActionService::touch(ActionRecord& record) {
    record.revision = ++revision_;
}

void ActionService::fail(ActionRecord& record, ActionFailure failure,
                         std::string reason) {
    releaseClaims(record);
    record.status = ActionStatus::Failed;
    touch(record);
    last_failure_ =
        reason.empty() ? actionFailureText(failure) : std::move(reason);
}

void ActionService::releaseTargetClaim(const ActionRecord& record) {
    if (record.kind == ActionKind::Break) {
        const auto it = tileClaims_.find(record.tile);
        if (it != tileClaims_.end() && it->second == record.id)
            tileClaims_.erase(it);
    } else {
        const auto it = placedClaims_.find(record.station);
        if (it != placedClaims_.end() && it->second == record.id)
            placedClaims_.erase(it);
    }
}

void ActionService::releaseClaims(ActionRecord& record) {
    items_.releaseAction(record.id);
    releaseTargetClaim(record);
}

bool ActionService::acquireTargetClaim(ActionRecord& record,
                                       std::string& reason) {
    if (record.kind == ActionKind::Break) {
        const auto found = tileClaims_.find(record.tile);
        if (found != tileClaims_.end() && found->second != record.id) {
            reason = "another action already claims this tile";
            return false;
        }
        tileClaims_[record.tile] = record.id;
        return true;
    }
    const auto found = placedClaims_.find(record.station);
    if (found != placedClaims_.end() && found->second != record.id) {
        reason = "another action already claims this station";
        return false;
    }
    placedClaims_[record.station] = record.id;
    return true;
}

const items::ItemDefinition* ActionService::stationDefinition(
    const ActionRecord& record) const {
    const items::ItemDefinition* definition =
        registry_.find(record.station_definition);
    if (!definition || !definition->valid || !definition->placeable)
        return nullptr;
    return definition;
}

ActionFailure ActionService::resolveBreak(
    const ActionRecord& record, const items::ActionDefinition*& action,
    std::string& reason) const {
    action = nullptr;
    const items::ItemRecord* tool = items_.find(record.tool);
    if (!tool) {
        reason = "tool item no longer exists";
        return ActionFailure::UnknownTool;
    }
    if (tool->reservation != record.id) {
        reason = "tool claim was lost";
        return ActionFailure::ToolReserved;
    }
    const items::ItemDefinition* definition = registry_.find(tool->definition);
    if (!definition || !definition->valid) {
        reason = "tool definition is unknown or invalid";
        return ActionFailure::UnknownDefinition;
    }
    if (!environment_) {
        reason = "break actions need a world action environment";
        return ActionFailure::NoEnvironment;
    }
    const auto target = environment_->breakTarget(record.tile, reason);
    if (!target) {
        if (reason.empty()) reason = "target is missing";
        return ActionFailure::UnknownTarget;
    }
    if (target->block_key != record.target_block ||
        target->hardness != record.target_hardness ||
        target->tree_wood != record.tree_wood) {
        reason = "target content changed";
        return ActionFailure::TargetChanged;
    }
    // A tree column may become ready after the action was reserved while the
    // living wood block was already present. The block identity is what the
    // cut rule needs; a resolved species may fill in later (or be temporarily
    // absent) without invalidating the same tile.
    if (!record.target_species.empty() && !target->species.empty() &&
        target->species != record.target_species) {
        reason = "tree species changed";
        return ActionFailure::TargetChanged;
    }
    if (!record.target_species.empty() && target->species.empty() &&
        target->key != record.target_block) {
        reason = "living wood target changed";
        return ActionFailure::TargetChanged;
    }
    if (target->revision != record.target_revision) {
        reason = "target revision changed";
        return ActionFailure::TargetChanged;
    }
    const std::array<const items::ItemDefinition*, 1> available{definition};
    const auto matches = registry_.findCapabilities(*target, available);
    for (const items::CapabilityMatch& match : matches) {
        if (!match.action || match.action->id != record.action) continue;
        action = match.action;
        break;
    }
    if (!action) {
        reason = "tool no longer accepts the target for this action";
        return ActionFailure::WrongTool;
    }
    return ActionFailure::None;
}

ActionFailure ActionService::resolveRecipe(
    const ActionRecord& record, const items::Recipe*& recipe,
    const items::ItemDefinition*& station, std::string& reason) const {
    recipe = nullptr;
    station = nullptr;
    if (!placed_) {
        reason = "recipe actions need a placed item store";
        return ActionFailure::NoPlacedStore;
    }
    const placeables::PlacedItemRecord* placed = placed_->find(record.station);
    if (!placed || !placed->active()) {
        reason = "station is missing or not complete";
        return ActionFailure::StationUnavailable;
    }
    if (placed->revision != record.station_revision) {
        reason = "station revision changed";
        return ActionFailure::StationRevision;
    }
    if (placed->definition != record.station_definition) {
        reason = "station definition changed";
        return ActionFailure::StationUnavailable;
    }
    station = stationDefinition(record);
    if (!station) {
        reason = "station definition is unknown or invalid";
        return ActionFailure::UnknownDefinition;
    }
    recipe = registry_.findRecipe(record.recipe);
    if (!recipe) {
        reason = "recipe no longer exists";
        return ActionFailure::UnknownRecipe;
    }
    if (recipe->action != record.action) {
        reason = "recipe action changed";
        return ActionFailure::TargetChanged;
    }
    const auto recipes = registry_.recipesForStation(*station);
    const bool declared = std::any_of(
        recipes.begin(), recipes.end(), [&](const items::Recipe* value) {
            return value && value->id == record.recipe;
        });
    if (!declared) {
        reason = "station no longer declares this recipe";
        return ActionFailure::RecipeNotDeclared;
    }
    if (!items_.findInventory(record.inventory)) {
        reason = "source inventory no longer exists";
        return ActionFailure::InventoryMissing;
    }
    if (std::abs(recipe->work - record.total_work) > 1e-6) {
        reason = "recipe work changed";
        return ActionFailure::TargetChanged;
    }
    return ActionFailure::None;
}

ActionFailure ActionService::planRecipeInputs(ActionRecord& record,
                                              std::string& reason) {
    record.consumptions.clear();
    const items::Recipe* recipe = registry_.findRecipe(record.recipe);
    if (!recipe) {
        reason = "recipe no longer exists";
        return ActionFailure::UnknownRecipe;
    }
    const items::InventoryRecord* inventory =
        items_.findInventory(record.inventory);
    if (!inventory) {
        reason = "source inventory does not exist";
        return ActionFailure::InventoryMissing;
    }
    std::vector<uint32_t> deficits;
    deficits.reserve(recipe->inputs.size());
    for (const items::RecipePart& part : recipe->inputs) {
        if (part.count <= 0 || (part.item.empty() && part.tags.empty())) {
            reason = "recipe has an invalid input part";
            return ActionFailure::InputsMissing;
        }
        deficits.push_back(uint32_t(part.count));
    }

    std::vector<ActionConsumption> planned;
    std::unordered_map<items::ItemId, uint32_t> used;
    const std::vector<items::ItemId> entries(inventory->entries.begin(),
                                             inventory->entries.end());
    for (items::ItemId id : entries) {
        const items::ItemRecord* item = items_.find(id);
        const items::ItemDefinition* definition = items_.definition(id);
        if (!item || !definition) continue;
        if (item->reservation != 0 && item->reservation != record.id) continue;
        const uint32_t already = used[id];
        if (already >= item->count) continue;
        uint32_t remaining = item->count - already;
        for (std::size_t part = 0; part < deficits.size() && remaining > 0;
             ++part) {
            if (deficits[part] == 0) continue;
            if (!partMatches(recipe->inputs[part], *definition)) continue;
            const uint32_t take = std::min(remaining, deficits[part]);
            deficits[part] -= take;
            remaining -= take;
            used[id] += take;
            auto found = std::find_if(planned.begin(), planned.end(),
                                      [&](const ActionConsumption& value) {
                                          return value.item == id;
                                      });
            if (found == planned.end())
                planned.push_back({id, take});
            else
                found->count += take;
        }
    }
    for (uint32_t deficit : deficits) {
        if (deficit > 0) {
            reason = "recipe inputs are missing or claimed";
            record.consumptions.clear();
            return ActionFailure::InputsMissing;
        }
    }
    std::sort(planned.begin(), planned.end(),
              [](const ActionConsumption& a, const ActionConsumption& b) {
                  return a.item < b.item;
              });
    record.consumptions = std::move(planned);
    return ActionFailure::None;
}

bool ActionService::reserveRecipeInputs(ActionRecord& record,
                                        std::string& reason) {
    for (const ActionConsumption& consumption : record.consumptions) {
        const items::ItemRecord* item = items_.find(consumption.item);
        if (!item || item->count < consumption.count) {
            reason = "an input stack changed";
            items_.releaseAction(record.id);
            return false;
        }
        if (!items_.reserve(consumption.item, record.id)) {
            reason = "an input is claimed by another action";
            items_.releaseAction(record.id);
            return false;
        }
    }
    return true;
}

ActionFailure ActionService::revalidateClaims(const ActionRecord& record,
                                              std::string& reason) const {
    if (record.kind == ActionKind::Break) {
        const auto tile = tileClaims_.find(record.tile);
        if (tile == tileClaims_.end() || tile->second != record.id) {
            reason = "target claim was lost";
            return ActionFailure::TargetClaimed;
        }
        const items::ItemRecord* tool = items_.find(record.tool);
        if (!tool || tool->reservation != record.id) {
            reason = "tool claim was lost";
            return ActionFailure::ToolReserved;
        }
        return ActionFailure::None;
    }
    const auto placed = placedClaims_.find(record.station);
    if (placed == placedClaims_.end() || placed->second != record.id) {
        reason = "station claim was lost";
        return ActionFailure::TargetClaimed;
    }
    for (const ActionConsumption& consumption : record.consumptions) {
        const items::ItemRecord* item = items_.find(consumption.item);
        if (!item || item->reservation != record.id ||
            item->count < consumption.count) {
            reason = "an input claim was lost";
            return ActionFailure::InputsMissing;
        }
    }
    return ActionFailure::None;
}

ActionResult ActionService::reserve(const ActionReserveRequest& request,
                                    const ActionActor& actor) {
    ActionFailure failure = ActionFailure::None;
    std::string reason;
    if (!actorUsable(actor, request.actor, failure, reason))
        return failureResult(failure, reason);
    if (!request.permitted)
        return failureResult(ActionFailure::PermissionDenied,
                             "the actor may not use this target");
    if (!request.reachable)
        return failureResult(ActionFailure::OutOfReach,
                             "target is out of reach");

    ActionRecord record;
    record.kind = request.kind;
    record.actor = request.actor;
    record.owner = request.owner;
    record.revision = revision_ + 1;

    if (request.kind == ActionKind::Break) {
        if (request.tool == 0)
            return failureResult(ActionFailure::UnknownTool,
                                 "a break action needs a tool item");
        if (!environment_)
            return failureResult(
                ActionFailure::NoEnvironment,
                "break actions need a world action environment");
        record.tool = request.tool;
        record.tile = environment_->canonicalTile(request.tile);
        auto target = environment_->breakTarget(record.tile, reason);
        if (!target)
            return failureResult(ActionFailure::UnknownTarget,
                                 reason.empty() ? "target is missing" : reason);
        const items::ItemRecord* tool = items_.find(record.tool);
        if (!tool)
            return failureResult(ActionFailure::UnknownTool,
                                 "tool item does not exist");
        if (tool->reservation != 0)
            return failureResult(ActionFailure::ToolReserved,
                                 "tool is claimed by another action");
        const items::ItemDefinition* toolDefinition =
            registry_.find(tool->definition);
        if (!toolDefinition || !toolDefinition->valid)
            return failureResult(ActionFailure::UnknownDefinition,
                                 "tool definition is unknown or invalid");
        const std::array<const items::ItemDefinition*, 1> available{
            toolDefinition};
        const auto matches = registry_.findCapabilities(*target, available);
        const items::ActionDefinition* action = nullptr;
        for (const items::CapabilityMatch& match : matches) {
            if (!match.action) continue;
            if (!request.action.empty() && match.action->id != request.action)
                continue;
            action = match.action;
            break;
        }
        if (!action)
            return failureResult(ActionFailure::WrongTool,
                                 "the tool cannot perform this action on the "
                                 "target");
        if (tileClaims_.contains(record.tile))
            return failureResult(ActionFailure::TargetClaimed,
                                 "another action already claims this tile");

        record.action = action->id;
        record.tool_definition = toolDefinition->key;
        record.target_key = target->key;
        record.target_block = target->block_key;
        record.target_species = target->species;
        record.target_tags = target->tags;
        record.target_hardness = target->hardness;
        record.target_revision = target->revision;
        record.tree_wood = target->tree_wood;
        record.total_work = breakWork(*target);
        record.work_rate = breakWorkRate(actor, *action, *target);
        record.stamina_cost = action->stamina_cost;
        record.tool_tier = action->tier;
        record.skill = action->skill;
        if (record.work_rate <= 0)
            return failureResult(ActionFailure::NoStamina,
                                 "actor has no stamina for work");
    } else {
        if (request.station == 0)
            return failureResult(ActionFailure::StationUnavailable,
                                 "a recipe action needs a station");
        if (!placed_)
            return failureResult(ActionFailure::NoPlacedStore,
                                 "recipe actions need a placed item store");
        record.station = request.station;
        record.station_revision = request.station_revision;
        record.recipe = request.recipe;
        record.inventory = request.inventory;
        const placeables::PlacedItemRecord* station =
            placed_->find(record.station);
        if (!station || !station->active())
            return failureResult(ActionFailure::StationUnavailable,
                                 "station is missing or incomplete");
        if (station->revision != record.station_revision)
            return failureResult(ActionFailure::StationRevision,
                                 "station changed since the action was "
                                 "requested");
        record.station_definition = station->definition;
        const items::ItemDefinition* definition =
            registry_.find(record.station_definition);
        if (!definition || !definition->valid || !definition->placeable)
            return failureResult(ActionFailure::UnknownDefinition,
                                 "station definition is unknown or invalid");
        const items::Recipe* recipe = registry_.findRecipe(record.recipe);
        if (!recipe)
            return failureResult(ActionFailure::UnknownRecipe,
                                 "recipe does not exist");
        const auto recipes = registry_.recipesForStation(*definition);
        const bool declared = std::any_of(
            recipes.begin(), recipes.end(), [&](const items::Recipe* value) {
                return value && value->id == record.recipe;
            });
        if (!declared)
            return failureResult(ActionFailure::RecipeNotDeclared,
                                 "station does not declare this recipe");
        if (!items_.findInventory(record.inventory))
            return failureResult(ActionFailure::InventoryMissing,
                                 "source inventory does not exist");
        record.action = recipe->action;
        record.total_work = recipe->work;
        record.work_rate = recipeWorkRate(actor, *recipe);
        record.stamina_cost = recipe->stamina_cost;
        record.skill = recipe->skill;
        for (const items::RecipePart& part : recipe->outputs) {
            if (part.count <= 0)
                return failureResult(ActionFailure::OutputUnavailable,
                                     "recipe output count is invalid");
            const items::ItemDefinition* output = nullptr;
            if (!part.item.empty())
                output = registry_.find(part.item);
            else
                output = registry_.findFirstWithTags(part.tags);
            if (!output || !output->valid)
                return failureResult(ActionFailure::OutputUnavailable,
                                     "recipe output has no item definition");
            record.outputs.push_back({output->key, uint32_t(part.count)});
        }
        if (record.work_rate <= 0)
            return failureResult(ActionFailure::NoStamina,
                                 "actor has no stamina for work");
        const ActionFailure planned = planRecipeInputs(record, reason);
        if (planned != ActionFailure::None)
            return failureResult(planned, reason);
    }

    record.id = items_.allocateActionId();
    next_action_id_ = std::max(next_action_id_, record.id + 1);
    record.next_deadline =
        record.work_rate > 0
            ? request.now + record.total_work / record.work_rate
            : request.now;

    if (request.kind == ActionKind::Break) {
        if (!items_.reserve(record.tool, record.id))
            return failureResult(ActionFailure::ToolReserved,
                                 "tool is claimed by another action");
    } else if (!reserveRecipeInputs(record, reason)) {
        return failureResult(ActionFailure::InputsMissing, reason);
    }
    if (!acquireTargetClaim(record, reason)) {
        releaseClaims(record);
        return failureResult(ActionFailure::TargetClaimed, reason);
    }

    record.status = ActionStatus::Reserved;
    records_[record.id] = record;
    ++revision_;
    ActionResult result;
    result.ok = true;
    result.action = record.id;
    result.summary = summarize(record);
    return result;
}

ActionResult ActionService::start(items::ActionId action,
                                  const ActionActor& actor, double now) {
    const auto found = records_.find(action);
    if (found == records_.end())
        return failureResult(ActionFailure::UnknownAction,
                             "action does not exist");
    ActionRecord& record = found->second;
    if (record.status != ActionStatus::Reserved)
        return failureResult(ActionFailure::WrongStatus,
                             "only a reserved action can start");
    ActionFailure failure = ActionFailure::None;
    std::string reason;
    if (!actorUsable(actor, record.actor, failure, reason))
        return failureResult(failure, reason);
    if ((failure = revalidateClaims(record, reason)) != ActionFailure::None) {
        fail(record, failure, reason);
        return failureResult(failure, reason);
    }

    double rate = 0;
    if (record.kind == ActionKind::Break) {
        const items::ActionDefinition* definition = nullptr;
        failure = resolveBreak(record, definition, reason);
        if (failure != ActionFailure::None) {
            fail(record, failure, reason);
            return failureResult(failure, reason);
        }
        const auto target = environment_->breakTarget(record.tile, reason);
        if (!target) {
            fail(record, ActionFailure::UnknownTarget,
                 reason.empty() ? "target is missing" : reason);
            return failureResult(ActionFailure::UnknownTarget,
                                 reason.empty() ? "target is missing" : reason);
        }
        rate = breakWorkRate(actor, *definition, *target);
    } else {
        const items::Recipe* recipe = nullptr;
        const items::ItemDefinition* station = nullptr;
        failure = resolveRecipe(record, recipe, station, reason);
        if (failure != ActionFailure::None) {
            fail(record, failure, reason);
            return failureResult(failure, reason);
        }
        rate = recipeWorkRate(actor, *recipe);
    }
    if (rate <= 0) {
        fail(record, ActionFailure::NoStamina, "actor has no stamina for work");
        return failureResult(ActionFailure::NoStamina,
                             "actor has no stamina for work");
    }
    record.work_rate = rate;
    record.status = ActionStatus::Active;
    const double remaining =
        std::max(0.0, record.total_work - record.completed_work);
    record.next_deadline = now + remaining / rate;
    touch(record);
    ActionResult result;
    result.ok = true;
    result.action = record.id;
    result.summary = summarize(record);
    return result;
}

ActionAdvanceResult ActionService::advance(items::ActionId action,
                                           const ActionActor& actor, double now,
                                           double seconds) {
    const auto found = records_.find(action);
    if (found == records_.end())
        return failureAdvance(ActionFailure::UnknownAction,
                              "action does not exist");
    ActionRecord& record = found->second;
    if (record.status != ActionStatus::Active)
        return failureAdvance(ActionFailure::WrongStatus,
                              "only an active action advances");
    ActionFailure failure = ActionFailure::None;
    std::string reason;
    if (!actorUsable(actor, record.actor, failure, reason))
        return failureAdvance(failure, reason);
    if (seconds < 0)
        return failureAdvance(ActionFailure::InvalidAdvance,
                              "work advance must not be negative");

    if ((failure = revalidateClaims(record, reason)) != ActionFailure::None) {
        fail(record, failure, reason);
        return failureAdvance(failure, reason);
    }
    double rate = 0;
    if (record.kind == ActionKind::Break) {
        const items::ActionDefinition* definition = nullptr;
        failure = resolveBreak(record, definition, reason);
        if (failure != ActionFailure::None) {
            fail(record, failure, reason);
            return failureAdvance(failure, reason);
        }
        const auto target = environment_->breakTarget(record.tile, reason);
        if (!target) {
            fail(record, ActionFailure::UnknownTarget,
                 reason.empty() ? "target is missing" : reason);
            return failureAdvance(
                ActionFailure::UnknownTarget,
                reason.empty() ? "target is missing" : reason);
        }
        rate = breakWorkRate(actor, *definition, *target);
    } else {
        const items::Recipe* recipe = nullptr;
        const items::ItemDefinition* station = nullptr;
        failure = resolveRecipe(record, recipe, station, reason);
        if (failure != ActionFailure::None) {
            fail(record, failure, reason);
            return failureAdvance(failure, reason);
        }
        rate = recipeWorkRate(actor, *recipe);
    }
    if (rate <= 0) {
        fail(record, ActionFailure::NoStamina, "actor has no stamina for work");
        return failureAdvance(ActionFailure::NoStamina,
                              "actor has no stamina for work");
    }

    const double before = record.completed_work;
    record.completed_work =
        std::min(record.total_work, record.completed_work + rate * seconds);
    if (record.completed_work + 1e-9 >= record.total_work)
        record.completed_work = record.total_work;
    const double remaining =
        std::max(0.0, record.total_work - record.completed_work);
    record.work_rate = rate;
    record.next_deadline = now + remaining / rate;
    if (seconds > 0) ++record.segments;
    touch(record);

    ActionAdvanceResult result;
    result.ok = true;
    result.action = record.id;
    result.work_added = record.completed_work - before;
    result.completed_work = record.completed_work;
    result.remaining_work = remaining;
    result.work_rate = rate;
    result.next_deadline = record.next_deadline;
    result.ready = remaining <= Epsilon;
    return result;
}

ActionResult ActionService::interrupt(items::ActionId action,
                                      std::string reason) {
    const auto found = records_.find(action);
    if (found == records_.end())
        return failureResult(ActionFailure::UnknownAction,
                             "action does not exist");
    ActionRecord& record = found->second;
    if (record.status != ActionStatus::Reserved &&
        record.status != ActionStatus::Active)
        return failureResult(ActionFailure::WrongStatus,
                             "only a reserved or active action can interrupt");
    releaseClaims(record);
    record.status = ActionStatus::Interrupted;
    touch(record);
    if (!reason.empty()) last_failure_ = std::move(reason);
    ActionResult result;
    result.ok = true;
    result.action = record.id;
    result.summary = summarize(record);
    return result;
}

ActionResult ActionService::resume(items::ActionId action,
                                   const ActionActor& actor, double now) {
    const auto found = records_.find(action);
    if (found == records_.end())
        return failureResult(ActionFailure::UnknownAction,
                             "action does not exist");
    ActionRecord& record = found->second;
    if (record.status != ActionStatus::Interrupted)
        return failureResult(ActionFailure::WrongStatus,
                             "only an interrupted action can resume");
    ActionFailure failure = ActionFailure::None;
    std::string reason;
    if (!actorUsable(actor, record.actor, failure, reason))
        return failureResult(failure, reason);

    double rate = 0;
    if (record.kind == ActionKind::Break) {
        const items::ItemRecord* tool = items_.find(record.tool);
        if (!tool)
            return failureResult(ActionFailure::UnknownTool,
                                 "tool item no longer exists");
        if (tool->reservation != 0)
            return failureResult(ActionFailure::ToolReserved,
                                 "tool is claimed by another action");
        if (!acquireTargetClaim(record, reason))
            return failureResult(ActionFailure::TargetClaimed, reason);
        if (!items_.reserve(record.tool, record.id)) {
            releaseTargetClaim(record);
            return failureResult(ActionFailure::ToolReserved,
                                 "tool is claimed by another action");
        }
        const items::ActionDefinition* definition = nullptr;
        failure = resolveBreak(record, definition, reason);
        if (failure != ActionFailure::None) {
            releaseClaims(record);
            return failureResult(failure, reason);
        }
        const auto target = environment_->breakTarget(record.tile, reason);
        if (!target) {
            releaseClaims(record);
            return failureResult(ActionFailure::UnknownTarget,
                                 reason.empty() ? "target is missing" : reason);
        }
        rate = breakWorkRate(actor, *definition, *target);
    } else {
        const items::Recipe* recipe = nullptr;
        const items::ItemDefinition* station = nullptr;
        failure = resolveRecipe(record, recipe, station, reason);
        if (failure != ActionFailure::None)
            return failureResult(failure, reason);
        failure = planRecipeInputs(record, reason);
        if (failure != ActionFailure::None)
            return failureResult(failure, reason);
        if (!acquireTargetClaim(record, reason))
            return failureResult(ActionFailure::TargetClaimed, reason);
        if (!reserveRecipeInputs(record, reason)) {
            releaseTargetClaim(record);
            return failureResult(ActionFailure::InputsMissing, reason);
        }
        rate = recipeWorkRate(actor, *recipe);
    }
    if (rate <= 0) {
        releaseClaims(record);
        return failureResult(ActionFailure::NoStamina,
                             "actor has no stamina for work");
    }

    record.work_rate = rate;
    record.status = ActionStatus::Active;
    const double remaining =
        std::max(0.0, record.total_work - record.completed_work);
    record.next_deadline = now + remaining / rate;
    touch(record);
    ActionResult result;
    result.ok = true;
    result.action = record.id;
    result.summary = summarize(record);
    return result;
}

ActionCommitResult ActionService::commit(items::ActionId action) {
    const auto found = records_.find(action);
    if (found == records_.end())
        return failureCommit(ActionFailure::UnknownAction,
                             "action does not exist");
    ActionRecord& record = found->second;
    if (record.status != ActionStatus::Active)
        return failureCommit(ActionFailure::WrongStatus,
                             "only an active action can commit");
    if (record.completed_work + 1e-6 < record.total_work)
        return failureCommit(ActionFailure::NotReady,
                             "action has not accumulated enough work");

    ActionFailure failure = ActionFailure::None;
    std::string reason;
    if ((failure = revalidateClaims(record, reason)) != ActionFailure::None) {
        fail(record, failure, reason);
        return failureCommit(failure, reason);
    }

    ActionCommitResult result;
    result.action = record.id;
    result.stamina_cost = record.stamina_cost;
    result.segment = record.segments + 1;
    if (record.kind == ActionKind::Break) {
        const items::ActionDefinition* definition = nullptr;
        failure = resolveBreak(record, definition, reason);
        if (failure != ActionFailure::None) {
            fail(record, failure, reason);
            return failureCommit(failure, reason);
        }
        if (!environment_->breakBlock(record.tile, reason)) {
            fail(record, ActionFailure::WorldRejected,
                 reason.empty() ? "block removal failed" : reason);
            return failureCommit(
                ActionFailure::WorldRejected,
                reason.empty() ? "block removal failed" : reason);
        }
        result.effects.removes_block = true;
        result.effects.tree_wood = record.tree_wood;
        result.effects.block_key = record.target_block;
        result.effects.species = record.target_species;
        result.effects.tile = record.tile;
        releaseClaims(record);
        record.status = ActionStatus::Completed;
        record.completed_work = record.total_work;
        touch(record);
        result.ok = true;
        return result;
    }

    const items::Recipe* recipe = nullptr;
    const items::ItemDefinition* station = nullptr;
    failure = resolveRecipe(record, recipe, station, reason);
    if (failure != ActionFailure::None) {
        fail(record, failure, reason);
        return failureCommit(failure, reason);
    }
    if (record.consumptions.empty()) {
        failure = planRecipeInputs(record, reason);
        if (failure != ActionFailure::None) {
            fail(record, failure, reason);
            return failureCommit(failure, reason);
        }
    }

    const items::ItemStoreSnapshot before = items_.snapshot();
    items_.releaseAction(record.id);
    for (const ActionConsumption& consumption : record.consumptions) {
        const items::ItemRecord* item = items_.find(consumption.item);
        if (!item || item->count < consumption.count ||
            !items_.consumeItem(consumption.item, consumption.count)) {
            items_.restore(before);
            fail(record, ActionFailure::StoreRejected,
                 "recipe input changed during commit");
            return failureCommit(ActionFailure::StoreRejected,
                                 "recipe input changed during commit");
        }
        result.effects.consumes.push_back(consumption);
    }

    for (const ActionOutput& output : record.outputs) {
        const items::ItemDefinition* definition =
            registry_.find(output.definition);
        if (!definition || !definition->valid) {
            items_.restore(before);
            fail(record, ActionFailure::OutputUnavailable,
                 "recipe output definition disappeared");
            return failureCommit(ActionFailure::OutputUnavailable,
                                 "recipe output definition disappeared");
        }
        uint32_t remaining = output.count;
        while (remaining > 0) {
            const uint32_t chunk =
                std::min<uint32_t>(remaining, definition->stack_size);
            std::string error;
            const items::ItemId created = items_.createItem(
                output.definition, chunk, {}, record.owner, &error);
            if (created == 0) {
                items_.restore(before);
                fail(
                    record, ActionFailure::StoreRejected,
                    error.empty() ? "could not create a recipe output" : error);
                return failureCommit(
                    ActionFailure::StoreRejected,
                    error.empty() ? "could not create a recipe output" : error);
            }
            const auto transfer =
                items_.moveToInventory(created, record.inventory);
            if (!transfer.ok()) {
                items_.restore(before);
                fail(record, ActionFailure::StoreRejected, transfer.error);
                return failureCommit(ActionFailure::StoreRejected,
                                     transfer.error);
            }
            result.produced.push_back(transfer.item ? transfer.item : created);
            remaining -= chunk;
        }
    }

    result.effects.outputs = record.outputs;
    releaseTargetClaim(record);
    record.status = ActionStatus::Completed;
    record.completed_work = record.total_work;
    touch(record);
    result.ok = true;
    return result;
}

ActionResult ActionService::cancel(items::ActionId action, std::string reason) {
    const auto found = records_.find(action);
    if (found == records_.end())
        return failureResult(ActionFailure::UnknownAction,
                             "action does not exist");
    ActionRecord& record = found->second;
    if (terminal(record.status))
        return failureResult(ActionFailure::WrongStatus,
                             "action has already ended");
    releaseClaims(record);
    record.status = ActionStatus::Cancelled;
    touch(record);
    if (!reason.empty()) last_failure_ = std::move(reason);
    ActionResult result;
    result.ok = true;
    result.action = record.id;
    result.summary = summarize(record);
    return result;
}

const ActionRecord* ActionService::find(items::ActionId action) const {
    const auto found = records_.find(action);
    return found == records_.end() ? nullptr : &found->second;
}

ActionWorkSummary ActionService::summarize(const ActionRecord& record) const {
    ActionWorkSummary summary;
    summary.id = record.id;
    summary.kind = record.kind;
    summary.status = record.status;
    summary.action = record.action;
    summary.target =
        record.kind == ActionKind::Break
            ? (record.target_species.empty() ? record.target_block
                                             : record.target_species)
            : record.station_definition;
    summary.target_tags = record.target_tags;
    summary.tool = record.tool_definition;
    summary.tool_tier = record.tool_tier;
    summary.skill = record.skill;
    summary.total_work = record.total_work;
    summary.completed_work = record.completed_work;
    summary.remaining_work =
        std::max(0.0, record.total_work - record.completed_work);
    summary.progress =
        record.total_work > 0
            ? std::clamp(record.completed_work / record.total_work, 0.0, 1.0)
            : 0.0;
    summary.work_rate = record.work_rate;
    summary.progress_per_second =
        record.total_work > 0 ? record.work_rate / record.total_work : 0.0;
    summary.seconds_remaining =
        record.work_rate > 0 ? summary.remaining_work / record.work_rate : 0.0;
    summary.next_deadline = record.next_deadline;
    summary.stamina_cost = record.stamina_cost;
    summary.ready = summary.remaining_work <= Epsilon;
    if (record.kind == ActionKind::Break) {
        summary.effects.removes_block = true;
        summary.effects.tree_wood = record.tree_wood;
        summary.effects.block_key = record.target_block;
        summary.effects.species = record.target_species;
        summary.effects.tile = record.tile;
    } else {
        summary.effects.consumes = record.consumptions;
        summary.effects.outputs = record.outputs;
    }
    return summary;
}

std::optional<ActionWorkSummary> ActionService::summary(
    items::ActionId action) const {
    const ActionRecord* record = find(action);
    if (!record) return std::nullopt;
    return summarize(*record);
}

std::vector<ActionWorkSummary> ActionService::summaries() const {
    std::vector<ActionWorkSummary> result;
    result.reserve(records_.size());
    for (const auto& [id, record] : records_) {
        (void)id;
        result.push_back(summarize(record));
    }
    return result;
}

std::vector<items::ActionId> ActionService::activeActions() const {
    std::vector<items::ActionId> result;
    for (const auto& [id, record] : records_)
        if (record.status == ActionStatus::Reserved ||
            record.status == ActionStatus::Active)
            result.push_back(id);
    return result;
}

ActionSnapshot ActionService::snapshot() const {
    ActionSnapshot snapshot;
    snapshot.next_action_id =
        std::max(next_action_id_, items_.peekNextActionId());
    snapshot.revision = revision_;
    snapshot.actions.reserve(records_.size());
    for (const auto& [id, record] : records_) {
        (void)id;
        snapshot.actions.push_back(record);
    }
    return snapshot;
}

std::string ActionService::restore(const ActionSnapshot& snapshot) {
    const std::string problem = validateActionSnapshot(snapshot);
    if (!problem.empty()) return problem;

    std::unordered_map<TilePos, items::ActionId> tiles;
    std::unordered_map<placeables::PlacedItemId, items::ActionId> placed;
    for (const ActionRecord& record : snapshot.actions) {
        if (record.status != ActionStatus::Reserved &&
            record.status != ActionStatus::Active)
            continue;
        if (record.kind == ActionKind::Break) {
            if (!tiles.emplace(record.tile, record.id).second)
                return "duplicate tile claim";
        } else if (!placed.emplace(record.station, record.id).second) {
            return "duplicate station claim";
        }
    }

    records_.clear();
    tileClaims_.clear();
    placedClaims_.clear();
    for (const ActionRecord& source : snapshot.actions) {
        ActionRecord record = source;
        if (record.status == ActionStatus::Reserved ||
            record.status == ActionStatus::Active) {
            bool valid = true;
            if (record.kind == ActionKind::Break) {
                const items::ItemRecord* tool = items_.find(record.tool);
                valid = tool && tool->reservation == record.id;
            } else {
                const items::Recipe* recipe =
                    registry_.findRecipe(record.recipe);
                if (!recipe ||
                    (!recipe->inputs.empty() && record.consumptions.empty()))
                    valid = false;
                for (const ActionConsumption& consumption :
                     record.consumptions) {
                    const items::ItemRecord* item =
                        items_.find(consumption.item);
                    if (!item || item->reservation != record.id ||
                        item->count < consumption.count) {
                        valid = false;
                        break;
                    }
                }
            }
            if (!valid) {
                items_.releaseAction(record.id);
                record.status = ActionStatus::Interrupted;
            }
        }
        records_[record.id] = std::move(record);
    }
    for (const auto& [tile, id] : tiles) {
        const auto found = records_.find(id);
        if (found != records_.end() &&
            (found->second.status == ActionStatus::Reserved ||
             found->second.status == ActionStatus::Active))
            tileClaims_[tile] = id;
    }
    for (const auto& [station, id] : placed) {
        const auto found = records_.find(id);
        if (found != records_.end() &&
            (found->second.status == ActionStatus::Reserved ||
             found->second.status == ActionStatus::Active))
            placedClaims_[station] = id;
    }

    // A save written between the item and action files can leave a claim
    // without a live action. Release those orphans instead of making a tool
    // permanently unusable.
    for (const items::ItemRecord& item : items_.snapshot().items) {
        if (item.reservation == 0) continue;
        const auto found = records_.find(item.reservation);
        if (found == records_.end() ||
            (found->second.status != ActionStatus::Reserved &&
             found->second.status != ActionStatus::Active))
            items_.release(item.id, item.reservation);
    }

    next_action_id_ =
        std::max(snapshot.next_action_id, items_.peekNextActionId());
    uint64_t revision = std::max<uint64_t>(snapshot.revision, 1);
    for (const auto& [id, record] : records_) {
        next_action_id_ = std::max(next_action_id_, id + 1);
        revision = std::max(revision, record.revision);
    }
    revision_ = revision;
    last_failure_.clear();
    return {};
}

}  // namespace anym::actions
