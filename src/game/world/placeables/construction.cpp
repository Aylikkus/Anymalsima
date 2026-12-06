#include "world/placeables/construction.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace anym::placeables {
namespace {

constexpr double Epsilon = 1e-9;

bool hasValue(const std::vector<std::string>& values, std::string_view value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

bool hasEvery(const std::vector<std::string>& available,
              const std::vector<std::string>& required) {
    for (const std::string& value : required)
        if (!hasValue(available, value)) return false;
    return true;
}

bool partMatches(const items::RecipePart& part,
                 const items::ItemDefinition& definition) {
    if (!part.item.empty()) return part.item == definition.key;
    if (part.tags.empty()) return false;
    for (const std::string& tag : part.tags)
        if (!hasValue(definition.tags, tag)) return false;
    return true;
}

// Greedy allocation of already-delivered materials to the declared parts, in
// declaration order. Returns the still-missing count for each part.
std::vector<uint32_t> materialDeficits(
    const items::ItemRegistry& registry,
    const items::ConstructionDefinition& construction,
    const std::vector<DeliveredMaterial>& delivered) {
    std::map<std::string, uint32_t> pool;
    for (const DeliveredMaterial& material : delivered)
        pool[material.definition] += material.count;

    std::vector<uint32_t> deficits;
    deficits.reserve(construction.materials.size());
    for (const items::RecipePart& part : construction.materials) {
        uint32_t need = uint32_t(part.count);
        for (auto& [key, available] : pool) {
            if (need == 0 || available == 0) continue;
            const items::ItemDefinition* definition = registry.find(key);
            if (!definition || !definition->valid) continue;
            if (!partMatches(part, *definition)) continue;
            const uint32_t take = std::min(need, available);
            need -= take;
            available -= take;
        }
        deficits.push_back(need);
    }
    return deficits;
}

bool anyDeficit(const std::vector<uint32_t>& deficits) {
    return std::any_of(deficits.begin(), deficits.end(),
                       [](uint32_t value) { return value > 0; });
}

ConstructionFailure validateWorker(
    const items::ConstructionDefinition& construction,
    const items::ConstructionStage* stage, const ConstructionWorker& worker) {
    if (!hasEvery(worker.skills, construction.skills))
        return ConstructionFailure::SkillMissing;
    if (!hasEvery(worker.tools, construction.tools))
        return ConstructionFailure::ToolMissing;
    if (stage) {
        if (!stage->skill.empty() && !hasValue(worker.skills, stage->skill))
            return ConstructionFailure::SkillMissing;
        if (!hasEvery(worker.tools, stage->tools))
            return ConstructionFailure::ToolMissing;
    }
    return ConstructionFailure::None;
}

WorkResult workFailure(ConstructionFailure kind, std::string reason) {
    WorkResult result;
    result.failure = kind;
    result.reason = std::move(reason);
    return result;
}

}  // namespace

const char* constructionFailureText(ConstructionFailure failure) {
    switch (failure) {
        case ConstructionFailure::None:
            return "ok";
        case ConstructionFailure::UnknownDefinition:
            return "item definition is unknown or invalid";
        case ConstructionFailure::InvalidDefinition:
            return "item definition cannot be constructed";
        case ConstructionFailure::NotConstruction:
            return "item has no construction data";
        case ConstructionFailure::WrongPhase:
            return "construction site is not in a workable phase";
        case ConstructionFailure::MaterialsMissing:
            return "construction materials are not fully delivered";
        case ConstructionFailure::SkillMissing:
            return "worker lacks the required construction skill";
        case ConstructionFailure::ToolMissing:
            return "worker lacks the required construction tool";
        case ConstructionFailure::StaminaLow:
            return "worker lacks stamina for the work";
        case ConstructionFailure::InvalidWork:
            return "work amount must be finite and positive";
        case ConstructionFailure::InventoryMissing:
            return "source inventory does not exist";
        case ConstructionFailure::PlacementRejected:
            return "blueprint placement was rejected";
        case ConstructionFailure::NoItem:
            return "completed construction item is missing";
        case ConstructionFailure::CarriedItem:
            return "cannot deconstruct a carried item";
        case ConstructionFailure::SalvageUnavailable:
            return "declared salvage has no matching item definition";
        case ConstructionFailure::StoreRejected:
            return "store rejected the construction change";
    }
    return "unknown construction failure";
}

bool requiresConstruction(const items::ItemDefinition& item) {
    if (!item.valid || !item.placeable) return true;
    if (item.construction) return true;
    if (!item.placeable->bounds) return false;
    return items::item_json::exceedsOneTile(*item.placeable->bounds);
}

PlacementAdmission admitInitialPlacement(const items::ItemDefinition& item,
                                         bool existing_instance) {
    PlacementAdmission admission;
    if (!item.valid || !item.placeable) {
        admission.failure = ConstructionFailure::InvalidDefinition;
        admission.reason = constructionFailureText(admission.failure);
        return admission;
    }
    if (existing_instance) {
        admission.allowed = true;
        return admission;
    }
    if (requiresConstruction(item)) {
        admission.failure = ConstructionFailure::NotConstruction;
        admission.reason =
            "an oversized or construction item needs a blueprint before its "
            "first instance exists";
        return admission;
    }
    admission.allowed = true;
    return admission;
}

BlueprintResult createBlueprint(PlacedItemStore& store,
                                const PlacementTerrain& terrain,
                                const BlueprintRequest& request) {
    BlueprintResult result;
    const items::ItemDefinition* definition =
        store.registry() ? store.registry()->find(request.definition) : nullptr;
    if (!definition || !definition->valid) {
        result.failure = ConstructionFailure::UnknownDefinition;
        result.reason = constructionFailureText(result.failure);
        return result;
    }
    if (!definition->construction) {
        result.failure = ConstructionFailure::NotConstruction;
        result.reason = constructionFailureText(result.failure);
        return result;
    }

    PlacementRequest placement;
    placement.definition = request.definition;
    placement.pose = request.pose;
    placement.owner = request.owner;
    placement.phase = ConstructionPhase::Blueprint;

    result.placement = commitPlacement(store, terrain, placement);
    if (!result.placement.valid) {
        result.failure = ConstructionFailure::PlacementRejected;
        result.reason = result.placement.reason;
        return result;
    }
    result.ok = true;
    result.site = result.placement.id;
    return result;
}

PlaceInstanceResult placeInstance(PlacedItemStore& store,
                                  const PlacementTerrain& terrain,
                                  const PlaceInstanceRequest& request) {
    PlaceInstanceResult result;
    const items::ItemDefinition* definition =
        store.registry() ? store.registry()->find(request.definition) : nullptr;
    if (!definition || !definition->valid) {
        result.failure = ConstructionFailure::UnknownDefinition;
        result.reason = constructionFailureText(result.failure);
        return result;
    }
    const PlacementAdmission admission =
        admitInitialPlacement(*definition, request.existing_instance);
    if (!admission.allowed) {
        result.failure = admission.failure;
        result.reason = admission.reason;
        return result;
    }
    if (request.item == 0) {
        result.failure = ConstructionFailure::NoItem;
        result.reason = constructionFailureText(result.failure);
        return result;
    }

    PlacementRequest placement;
    placement.definition = request.definition;
    placement.item = request.item;
    placement.pose = request.pose;
    placement.owner = request.owner;
    placement.phase = ConstructionPhase::Complete;
    result.placement = commitPlacement(store, terrain, placement);
    if (!result.placement.valid) {
        result.failure = ConstructionFailure::PlacementRejected;
        result.reason = result.placement.reason;
        return result;
    }
    result.ok = true;
    return result;
}

DeliveryResult deliverMaterials(PlacedItemStore& store,
                                items::ItemStore& itemStore, PlacedItemId site,
                                items::InventoryId source) {
    DeliveryResult result;
    const PlacedItemRecord* record = store.find(site);
    if (!record) {
        result.failure = ConstructionFailure::WrongPhase;
        result.reason = "construction site does not exist";
        return result;
    }
    if (record->phase == ConstructionPhase::Complete) {
        result.failure = ConstructionFailure::WrongPhase;
        result.reason = constructionFailureText(result.failure);
        return result;
    }
    const items::ItemDefinition* definition =
        itemStore.registry() ? itemStore.registry()->find(record->definition)
                             : nullptr;
    if (!definition || !definition->valid || !definition->construction) {
        result.failure = ConstructionFailure::InvalidDefinition;
        result.reason = constructionFailureText(result.failure);
        return result;
    }
    const items::InventoryRecord* inventory = itemStore.findInventory(source);
    if (!inventory) {
        result.failure = ConstructionFailure::InventoryMissing;
        result.reason = constructionFailureText(result.failure);
        return result;
    }

    std::vector<uint32_t> deficits =
        materialDeficits(*itemStore.registry(), *definition->construction,
                         record->construction.delivered);
    if (!anyDeficit(deficits)) {
        // Nothing to deliver is a successful no-op.
        result.ok = true;
        return result;
    }

    struct Consumption {
        items::ItemId item = 0;
        uint32_t count = 0;
        std::string definition;
    };
    std::vector<Consumption> consumptions;
    const std::vector<items::ItemId> entries(inventory->entries.begin(),
                                             inventory->entries.end());
    for (items::ItemId id : entries) {
        const items::ItemRecord* item = itemStore.find(id);
        const items::ItemDefinition* itemDefinition = itemStore.definition(id);
        if (!item || !itemDefinition || item->reservation != 0) continue;
        uint32_t remaining = item->count;
        for (std::size_t part = 0; part < deficits.size() && remaining > 0;
             ++part) {
            if (deficits[part] == 0) continue;
            if (!partMatches(definition->construction->materials[part],
                             *itemDefinition))
                continue;
            const uint32_t take = std::min(remaining, deficits[part]);
            deficits[part] -= take;
            remaining -= take;
            consumptions.push_back({id, take, itemDefinition->key});
        }
    }
    if (consumptions.empty()) {
        result.failure = ConstructionFailure::MaterialsMissing;
        result.reason = constructionFailureText(result.failure);
        return result;
    }

    for (const Consumption& consumption : consumptions) {
        if (!itemStore.consumeItem(consumption.item, consumption.count)) {
            result.failure = ConstructionFailure::StoreRejected;
            result.reason = "a selected material stack changed during delivery";
            return result;
        }
        result.consumed.push_back(consumption.item);
    }

    ConstructionSite updated = record->construction;
    for (const Consumption& consumption : consumptions) {
        auto found = std::find_if(
            updated.delivered.begin(), updated.delivered.end(),
            [&](const DeliveredMaterial& material) {
                return material.definition == consumption.definition;
            });
        if (found == updated.delivered.end())
            updated.delivered.push_back(
                {consumption.definition, consumption.count});
        else
            found->count += consumption.count;
    }
    std::string error;
    if (!store.setConstructionSite(site, std::move(updated), &error)) {
        result.failure = ConstructionFailure::StoreRejected;
        result.reason = error;
        return result;
    }
    result.ok = true;
    return result;
}

WorkResult advanceConstruction(PlacedItemStore& store,
                               items::ItemStore& itemStore,
                               const WorkRequest& request) {
    const PlacedItemRecord* record = store.find(request.site);
    if (!record) {
        return workFailure(ConstructionFailure::WrongPhase,
                           "construction site does not exist");
    }
    if (record->phase == ConstructionPhase::Complete) {
        return workFailure(
            ConstructionFailure::WrongPhase,
            constructionFailureText(ConstructionFailure::WrongPhase));
    }
    const items::ItemDefinition* definition =
        itemStore.registry() ? itemStore.registry()->find(record->definition)
                             : nullptr;
    if (!definition || !definition->valid || !definition->construction) {
        return workFailure(
            ConstructionFailure::InvalidDefinition,
            constructionFailureText(ConstructionFailure::InvalidDefinition));
    }
    const items::ConstructionDefinition& construction =
        *definition->construction;
    if (!std::isfinite(request.work) || !(request.work > 0)) {
        return workFailure(
            ConstructionFailure::InvalidWork,
            constructionFailureText(ConstructionFailure::InvalidWork));
    }

    std::vector<uint32_t> deficits = materialDeficits(
        *itemStore.registry(), construction, record->construction.delivered);
    if (anyDeficit(deficits)) {
        return workFailure(
            ConstructionFailure::MaterialsMissing,
            constructionFailureText(ConstructionFailure::MaterialsMissing));
    }

    ConstructionSite site = record->construction;
    if (site.completed_stages >= construction.stages.size()) {
        return workFailure(ConstructionFailure::WrongPhase,
                           "construction has no remaining work stages");
    }
    const std::size_t stageIndex = site.completed_stages;
    const items::ConstructionStage& stage = construction.stages[stageIndex];
    const ConstructionFailure workerFailure =
        validateWorker(construction, &stage, request.worker);
    if (workerFailure != ConstructionFailure::None) {
        return workFailure(workerFailure,
                           constructionFailureText(workerFailure));
    }

    const double staminaCost = request.work * 0.1;
    if (request.worker.stamina + Epsilon < staminaCost) {
        return workFailure(
            ConstructionFailure::StaminaLow,
            constructionFailureText(ConstructionFailure::StaminaLow));
    }

    double previousWork = 0.0;
    for (std::size_t index = 0; index < stageIndex; ++index)
        previousWork += construction.stages[index].work;
    const double progress = std::max(0.0, site.work_completed - previousWork);
    const double remaining = std::max(0.0, stage.work - progress);
    const double applied = std::min(request.work, remaining);
    site.work_completed += applied;

    WorkResult result;
    result.work_applied = applied;
    result.stamina_cost = staminaCost;
    bool completedStage = applied + Epsilon >= remaining;
    if (completedStage) {
        site.work_completed = previousWork + stage.work;
        ++site.completed_stages;
    }

    const bool complete = site.completed_stages >= construction.stages.size();
    items::ItemId createdItem = 0;
    if (complete) {
        std::string createError;
        createdItem = itemStore.createItem(definition->key, 1, {},
                                           record->owner, &createError);
        if (createdItem == 0) {
            return workFailure(ConstructionFailure::StoreRejected, createError);
        }
    }

    const ConstructionSite previous = record->construction;
    std::string error;
    if (!store.setConstructionSite(request.site, site, &error)) {
        if (createdItem != 0) itemStore.removeItem(createdItem);
        return workFailure(ConstructionFailure::StoreRejected, error);
    }
    if (complete) {
        if (!store.assignItem(request.site, createdItem, &error)) {
            store.setConstructionSite(request.site, previous);
            itemStore.removeItem(createdItem);
            return workFailure(ConstructionFailure::StoreRejected, error);
        }
    }
    const ConstructionPhase phase =
        complete ? ConstructionPhase::Complete : ConstructionPhase::Building;
    if (!store.setConstructionPhase(request.site, phase, &error)) {
        if (createdItem != 0) itemStore.removeItem(createdItem);
        store.setConstructionSite(request.site, previous);
        return workFailure(ConstructionFailure::StoreRejected, error);
    }

    result.ok = true;
    result.completed = complete;
    result.completed_stages = site.completed_stages;
    result.item = createdItem;
    return result;
}

DeconstructResult deconstruct(PlacedItemStore& store,
                              items::ItemStore& itemStore,
                              const DeconstructRequest& request) {
    DeconstructResult result;
    const PlacedItemRecord* record = store.find(request.site);
    if (!record || !record->active()) {
        result.failure = ConstructionFailure::WrongPhase;
        result.reason = "only a completed placed item can be deconstructed";
        return result;
    }
    if (record->item == 0) {
        result.failure = ConstructionFailure::NoItem;
        result.reason = constructionFailureText(result.failure);
        return result;
    }
    const items::ItemDefinition* definition =
        itemStore.registry() ? itemStore.registry()->find(record->definition)
                             : nullptr;
    if (!definition || !definition->valid || !definition->construction) {
        result.failure = ConstructionFailure::InvalidDefinition;
        result.reason = constructionFailureText(result.failure);
        return result;
    }
    const items::ItemRecord* item = itemStore.find(record->item);
    if (!item) {
        result.failure = ConstructionFailure::NoItem;
        result.reason = constructionFailureText(result.failure);
        return result;
    }
    if (item->location.kind != items::ItemLocationKind::World ||
        item->holder != 0) {
        result.failure = ConstructionFailure::CarriedItem;
        result.reason = constructionFailureText(result.failure);
        return result;
    }
    const ConstructionFailure workerFailure =
        validateWorker(*definition->construction, nullptr, request.worker);
    if (workerFailure != ConstructionFailure::None) {
        result.failure = workerFailure;
        result.reason = constructionFailureText(workerFailure);
        return result;
    }
    for (const items::ConstructionStage& stage :
         definition->construction->stages) {
        const ConstructionFailure stageFailure =
            validateWorker(*definition->construction, &stage, request.worker);
        if (stageFailure != ConstructionFailure::None) {
            result.failure = stageFailure;
            result.reason = constructionFailureText(stageFailure);
            return result;
        }
    }

    struct SalvagePlan {
        const items::ItemDefinition* definition = nullptr;
        uint32_t count = 0;
    };
    std::vector<SalvagePlan> plan;
    for (const items::RecipePart& part : definition->construction->salvage) {
        const items::ItemDefinition* target = nullptr;
        if (!part.item.empty())
            target = itemStore.registry()->find(part.item);
        else
            target = itemStore.registry()->findFirstWithTags(part.tags);
        if (!target || !target->valid) {
            result.failure = ConstructionFailure::SalvageUnavailable;
            result.reason =
                "salvage part '" +
                (part.item.empty() ? part.tags.front() : part.item) +
                "' has no matching item definition";
            return result;
        }
        plan.push_back({target, uint32_t(part.count)});
    }

    // Create salvage before retiring the placed record so an unresolvable
    // definition cannot destroy the completed object.
    std::vector<items::ItemId> created;
    for (const SalvagePlan& entry : plan) {
        std::string error;
        const items::ItemId id = itemStore.createItem(
            entry.definition->key, entry.count, {}, record->owner, &error);
        if (id == 0) {
            for (items::ItemId rollback : created)
                itemStore.removeItem(rollback);
            result.failure = ConstructionFailure::StoreRejected;
            result.reason = error;
            return result;
        }
        created.push_back(id);
    }

    const items::ItemId originalItem = record->item;
    if (!store.remove(request.site) || !itemStore.removeItem(originalItem)) {
        for (items::ItemId rollback : created) itemStore.removeItem(rollback);
        result.failure = ConstructionFailure::StoreRejected;
        result.reason = "could not retire the completed placed item";
        return result;
    }

    for (items::ItemId id : created) {
        if (request.salvage_inventory != 0) {
            const items::ItemTransferResult transfer =
                itemStore.moveToInventory(id, request.salvage_inventory, 0);
            if (transfer.ok()) {
                result.salvage.push_back(transfer.item);
                continue;
            }
        }
        result.salvage.push_back(id);
    }
    result.ok = true;
    return result;
}

}  // namespace anym::placeables
