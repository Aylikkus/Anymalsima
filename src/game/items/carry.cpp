#include "items/carry.hpp"

#include <algorithm>
#include <cmath>

#include "items/item_registry.hpp"

namespace anym::items {
namespace {

constexpr double Epsilon = 1e-9;

bool hasValue(const std::vector<std::string>& values, std::string_view value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

bool sharesConflict(const ItemDefinition& item, const ItemDefinition& worn) {
    if (!item.equipment || !worn.equipment) return false;
    for (const std::string& conflict : item.equipment->conflicts)
        if (hasValue(worn.equipment->conflicts, conflict)) return true;
    return false;
}

bool resolvedBounds(const ItemDefinition& item, LocalBounds& bounds) {
    if (!item.placeable || !item.placeable->bounds) return false;
    bounds = *item.placeable->bounds;
    return bounds.extentX() > 0 && bounds.extentY() > 0 && bounds.extentZ() > 0;
}

double extentOf(const LocalBounds& bounds) {
    return std::max({bounds.extentX(), bounds.extentY(), bounds.extentZ()});
}

CarryResult failure(CarryFailure kind, std::string text) {
    CarryResult result;
    result.failure = kind;
    result.reason = std::move(text);
    return result;
}

}  // namespace

const char* carryFailureText(CarryFailure failure) {
    switch (failure) {
        case CarryFailure::None:
            return "ok";
        case CarryFailure::UnknownItem:
            return "item does not exist";
        case CarryFailure::UnknownDefinition:
            return "item definition is unknown or invalid";
        case CarryFailure::MissingBounds:
            return "item gameplay bounds are not resolved";
        case CarryFailure::NotOwned:
            return "item is not owned by the actor";
        case CarryFailure::Reserved:
            return "item is reserved by an action";
        case CarryFailure::AlreadyCarried:
            return "item is already carried";
        case CarryFailure::NotCarryable:
            return "item cannot be carried this way";
        case CarryFailure::CargoOccupied:
            return "the cargo slot is occupied";
        case CarryFailure::NoInventory:
            return "no inventory is available";
        case CarryFailure::NotAlive:
            return "actor is dead";
        case CarryFailure::Incapacitated:
            return "actor is incapacitated";
        case CarryFailure::NoConcentration:
            return "telekinesis requires concentration";
        case CarryFailure::NoFreeHand:
            return "both hands are required for cargo";
        case CarryFailure::NoClearance:
            return "there is no clearance to lift the item";
        case CarryFailure::TooHeavy:
            return "item mass exceeds the actor's effective lift capacity";
        case CarryFailure::TooLarge:
            return "item dimensions exceed the actor's grip envelope";
        case CarryFailure::OutOfReach:
            return "item is beyond the actor's reach";
        case CarryFailure::InsufficientStamina:
            return "actor lacks the stamina to lift the item";
        case CarryFailure::InventoryFull:
            return "inventory weight capacity would be exceeded";
        case CarryFailure::EquipmentIncompatible:
            return "item is not compatible with the actor's anatomy";
    }
    return "unknown carry failure";
}

CarryLimits carryLimits(const ActorCarryProfile& actor) {
    CarryLimits limits;
    const double injuryFactor =
        std::max(0.15, 1.0 - 0.2 * double(actor.condition.injuries.size()));
    const double health = std::clamp(actor.condition.health, 0.0, 1.0);
    const double staminaRatio =
        actor.condition.max_stamina > 0
            ? std::clamp(actor.condition.stamina / actor.condition.max_stamina,
                         0.0, 1.0)
            : 1.0;
    const double staminaFactor =
        actor.condition.stamina <= 0 ? 0.0 : 0.5 + 0.5 * staminaRatio;

    const double baseMass =
        actor.anatomy.strength_kg + actor.anatomy.body_mass_kg * 0.25;
    limits.max_mass_kg = baseMass * injuryFactor * health * staminaFactor;
    limits.max_extent = (0.5 + actor.anatomy.reach_m) *
                        actor.anatomy.grip_scale * injuryFactor *
                        (0.5 + 0.5 * health);
    limits.reach_m =
        actor.anatomy.reach_m * std::sqrt(injuryFactor) * (0.5 + 0.5 * health);
    limits.grip_scale = actor.anatomy.grip_scale * injuryFactor;
    limits.uses_hands = actor.ability.uses_hands;
    limits.method = actor.ability.method;

    if (actor.ability.max_mass_kg > 0)
        limits.max_mass_kg =
            std::max(limits.max_mass_kg, actor.ability.max_mass_kg);
    if (actor.ability.max_extent > 0)
        limits.max_extent =
            std::max(limits.max_extent, actor.ability.max_extent);
    if (actor.ability.reach_m > 0)
        limits.reach_m = std::max(limits.reach_m, actor.ability.reach_m);

    if (!actor.condition.alive || actor.condition.incapacitated)
        limits.max_mass_kg = 0.0;
    return limits;
}

double actorLoad(const ItemStore& store, ActorId actor, InventoryId inventory) {
    double load = 0.0;
    if (inventory != 0) load += store.inventoryMass(inventory);
    load += store.equipmentMass(actor);
    load += store.cargoMass(actor);
    return load;
}

std::vector<std::string> anatomySockets(const AnatomyProfile& anatomy) {
    if (!anatomy.sockets.empty()) return anatomy.sockets;
    const std::vector<std::string>& slots =
        item_json::anatomyLayoutSlots(anatomy.layout);
    return std::vector<std::string>(slots.begin(), slots.end());
}

EquipmentMatch equipmentMatch(const ItemStore& store,
                              const ItemDefinition& item, ActorId actor,
                              const AnatomyProfile& anatomy,
                              const std::string* preferred) {
    EquipmentMatch match;
    if (!item.equipment) {
        match.reason = "item has no equipment slots";
        return match;
    }
    if (!item.equipment->species.empty() &&
        !hasValue(item.equipment->species, anatomy.species)) {
        match.reason = "item is restricted to another species";
        return match;
    }
    if (!item.equipment->body_layouts.empty() &&
        !hasValue(item.equipment->body_layouts, anatomy.layout)) {
        match.reason = "item does not fit this body layout";
        return match;
    }

    const std::vector<std::string> sockets = anatomySockets(anatomy);
    if (sockets.empty()) {
        match.reason = "anatomy has no equipment sockets";
        return match;
    }

    const std::vector<EquipmentRecord> worn = store.equipmentFor(actor);
    for (const EquipmentRecord& record : worn) {
        const ItemDefinition* wornDefinition = store.definition(record.item);
        if (wornDefinition && sharesConflict(item, *wornDefinition)) {
            match.reason = "item conflicts with worn equipment";
            return match;
        }
    }

    if (preferred) {
        if (!hasValue(item.equipment->slots, *preferred) ||
            !hasValue(sockets, *preferred)) {
            match.reason = "item is not compatible with this anatomy slot";
            return match;
        }
        if (store.equipmentItem(actor, *preferred) != 0) {
            match.reason = "the equipment slot is already occupied";
            return match;
        }
        match.compatible = true;
        match.slot = *preferred;
        return match;
    }

    for (const std::string& slot : item.equipment->slots) {
        if (!hasValue(sockets, slot)) continue;
        if (store.equipmentItem(actor, slot) != 0) continue;
        match.compatible = true;
        match.slot = slot;
        return match;
    }

    match.reason = "no free compatible equipment socket";
    return match;
}

EquipmentMatch findEquipmentSlot(const ItemStore& store,
                                 const ItemDefinition& item, ActorId actor,
                                 const AnatomyProfile& anatomy) {
    return equipmentMatch(store, item, actor, anatomy, nullptr);
}

CarryResult pickUp(ItemStore& store, ActorCarryProfile& actor,
                   const CarryAttempt& attempt) {
    const ItemRecord* record = store.find(attempt.item);
    if (!record)
        return failure(CarryFailure::UnknownItem,
                       carryFailureText(CarryFailure::UnknownItem));
    const ItemDefinition* definition = store.definition(attempt.item);
    if (!definition)
        return failure(CarryFailure::UnknownDefinition,
                       carryFailureText(CarryFailure::UnknownDefinition));
    if (actor.id == 0) actor.id = attempt.actor;
    if (actor.id != attempt.actor)
        return failure(CarryFailure::NotCarryable,
                       "actor identity does not match the carry attempt");

    if (record->owner != 0 && !attempt.owned)
        return failure(CarryFailure::NotOwned,
                       carryFailureText(CarryFailure::NotOwned));
    if (record->reservation != 0)
        return failure(CarryFailure::Reserved,
                       carryFailureText(CarryFailure::Reserved));
    if (!actor.condition.alive)
        return failure(CarryFailure::NotAlive,
                       carryFailureText(CarryFailure::NotAlive));
    if (actor.condition.incapacitated)
        return failure(CarryFailure::Incapacitated,
                       carryFailureText(CarryFailure::Incapacitated));
    if (actor.ability.method == CarryOverride::Method::Telekinesis &&
        actor.ability.requires_concentration && !actor.condition.concentrating)
        return failure(CarryFailure::NoConcentration,
                       carryFailureText(CarryFailure::NoConcentration));
    if (record->holder == attempt.actor &&
        (record->location.kind == ItemLocationKind::Cargo ||
         record->location.kind == ItemLocationKind::Equipment))
        return failure(CarryFailure::AlreadyCarried,
                       carryFailureText(CarryFailure::AlreadyCarried));
    if (!attempt.clearance)
        return failure(CarryFailure::NoClearance,
                       carryFailureText(CarryFailure::NoClearance));

    const bool cargo = definition->carry_mode == CarryMode::TwoHanded;
    if (cargo && record->count != 1)
        return failure(CarryFailure::NotCarryable,
                       "the cargo slot holds one persistent instance");
    if (!cargo && attempt.inventory == 0)
        return failure(CarryFailure::NoInventory,
                       carryFailureText(CarryFailure::NoInventory));
    if (cargo) {
        if (store.cargoItem(attempt.actor) != 0)
            return failure(CarryFailure::CargoOccupied,
                           carryFailureText(CarryFailure::CargoOccupied));
        if (!attempt.free_hands && actor.ability.uses_hands)
            return failure(CarryFailure::NoFreeHand,
                           carryFailureText(CarryFailure::NoFreeHand));
    }

    LocalBounds bounds;
    double extent = 0.0;
    if (resolvedBounds(*definition, bounds)) {
        extent = extentOf(bounds);
    } else if (cargo) {
        return failure(CarryFailure::MissingBounds,
                       carryFailureText(CarryFailure::MissingBounds));
    }

    const CarryLimits limits = carryLimits(actor);
    const double unitMass = definition->mass_kg;
    const double itemMass = unitMass * double(record->count);
    const double currentLoad =
        actorLoad(store, attempt.actor, attempt.inventory);

    CarryResult result;
    result.item = attempt.item;
    result.item_mass_kg = itemMass;
    result.total_load_kg = currentLoad + itemMass;
    result.max_mass_kg = limits.max_mass_kg;
    result.item_extent = extent;
    result.max_extent = limits.max_extent;
    result.distance_m = attempt.distance_m;
    result.reach_m = limits.reach_m;

    if (currentLoad + itemMass > limits.max_mass_kg + Epsilon)
        return failure(CarryFailure::TooHeavy,
                       carryFailureText(CarryFailure::TooHeavy));

    if (cargo) {
        if (extent > limits.max_extent + Epsilon)
            return failure(CarryFailure::TooLarge,
                           carryFailureText(CarryFailure::TooLarge));
        if (attempt.distance_m > limits.reach_m + extent * 0.5 + Epsilon)
            return failure(CarryFailure::OutOfReach,
                           carryFailureText(CarryFailure::OutOfReach));
    }

    const double baseStamina =
        cargo ? 0.5 + itemMass * 0.1 : 0.1 + itemMass * 0.05;
    result.stamina_cost =
        baseStamina * std::max(0.0, actor.ability.stamina_multiplier);
    if (actor.condition.stamina < result.stamina_cost - Epsilon)
        return failure(CarryFailure::InsufficientStamina,
                       carryFailureText(CarryFailure::InsufficientStamina));

    ItemTransferResult transfer;
    if (cargo) {
        transfer = store.moveToCargo(attempt.item, attempt.actor);
    } else {
        transfer = store.moveToInventory(attempt.item, attempt.inventory, 0);
    }
    if (!transfer.ok())
        return failure(CarryFailure::InventoryFull, transfer.error);

    result.ok = true;
    result.item = transfer.item;
    actor.condition.stamina =
        std::max(0.0, actor.condition.stamina - result.stamina_cost);
    return result;
}

CarryResult drop(ItemStore& store, const ActorCarryProfile& actor,
                 ItemId item) {
    const ItemRecord* record = store.find(item);
    if (!record)
        return failure(CarryFailure::UnknownItem,
                       carryFailureText(CarryFailure::UnknownItem));
    if (record->holder != 0 && record->holder != actor.id)
        return failure(CarryFailure::NotCarryable,
                       "item is held by another actor");
    const ItemTransferResult transfer = store.moveToWorld(item);
    if (!transfer.ok())
        return failure(CarryFailure::NotCarryable, transfer.error);
    CarryResult result;
    result.ok = true;
    result.item = transfer.item;
    return result;
}

CarryResult equip(ItemStore& store, const ActorCarryProfile& actor, ItemId item,
                  std::optional<std::string> slot) {
    const ItemDefinition* definition = store.definition(item);
    if (!definition)
        return failure(CarryFailure::UnknownDefinition,
                       carryFailureText(CarryFailure::UnknownDefinition));
    if (!actor.condition.alive)
        return failure(CarryFailure::NotAlive,
                       carryFailureText(CarryFailure::NotAlive));
    if (actor.condition.incapacitated)
        return failure(CarryFailure::Incapacitated,
                       carryFailureText(CarryFailure::Incapacitated));
    if (cargoOccupiesHands(store, actor.id, actor.ability))
        return failure(CarryFailure::NoFreeHand,
                       "both hands are holding cargo");

    std::string chosen;
    const EquipmentMatch match = equipmentMatch(
        store, *definition, actor.id, actor.anatomy, slot ? &*slot : nullptr);
    if (!match.compatible)
        return failure(CarryFailure::EquipmentIncompatible, match.reason);
    chosen = match.slot;

    const ItemTransferResult transfer =
        store.moveToEquipment(item, actor.id, chosen);
    if (!transfer.ok())
        return failure(CarryFailure::EquipmentIncompatible, transfer.error);
    CarryResult result;
    result.ok = true;
    result.item = transfer.item;
    return result;
}

bool cargoOccupiesHands(const ItemStore& store, ActorId actor,
                        const CarryOverride& ability) {
    if (!ability.uses_hands) return false;
    const ItemId cargo = store.cargoItem(actor);
    if (cargo == 0) return false;
    const ItemDefinition* definition = store.definition(cargo);
    return definition && definition->carry_mode == CarryMode::TwoHanded;
}

std::vector<const ItemDefinition*> handItems(const ItemStore& store,
                                             ActorId actor,
                                             const CarryOverride& ability) {
    std::vector<const ItemDefinition*> result;
    if (cargoOccupiesHands(store, actor, ability)) return result;
    for (const EquipmentRecord& record : store.equipmentFor(actor)) {
        const ItemDefinition* definition = store.definition(record.item);
        if (!definition || !definition->equipment) continue;
        if (hasValue(definition->equipment->slots, "hand_left") ||
            hasValue(definition->equipment->slots, "hand_right"))
            result.push_back(definition);
    }
    std::sort(result.begin(), result.end(),
              [](const ItemDefinition* a, const ItemDefinition* b) {
                  return a->key < b->key;
              });
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

LoadEffects loadEffects(const ItemStore& store, const ActorCarryProfile& actor,
                        ActorId subject, InventoryId inventory) {
    LoadEffects effects;
    effects.load_kg = actorLoad(store, subject, inventory);
    const CarryLimits limits = carryLimits(actor);
    effects.capacity_kg = limits.max_mass_kg;
    const double ratio =
        effects.capacity_kg > 0
            ? std::clamp(effects.load_kg / effects.capacity_kg, 0.0, 1.0)
            : 1.0;
    double speed = 1.0 - 0.4 * ratio;
    const bool cargo = cargoOccupiesHands(store, subject, actor.ability);
    if (cargo) speed *= 0.85;
    effects.speed_multiplier = std::clamp(
        speed * std::max(0.0, actor.ability.movement_multiplier), 0.25, 1.0);
    const double drain = effects.load_kg * 0.01 + (cargo ? 0.4 : 0.0);
    effects.stamina_drain_per_second =
        drain * std::max(0.0, actor.ability.stamina_multiplier);
    effects.energy_drain_per_second = effects.stamina_drain_per_second;
    effects.both_hands_blocked = cargo;
    effects.cannot_use_tools = cargo;
    return effects;
}

}  // namespace anym::items
