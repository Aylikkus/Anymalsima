#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "items/item_store.hpp"

// Actor anatomy, weight inventory, bulky cargo and equipment carrying
// (docs/handoff/items.md, step 12).
//
// The item store remains the authoritative container owner. This module adds
// the actor-side rules that decide whether an item can move at all: effective
// lift capacity, grip envelope, reach, injuries, stamina, free hands, anatomy
// sockets and the movement penalty of the current physical load. It never
// stores ECS, Jolt, bgfx or Luau handles; an actor is a durable ActorId plus a
// plain-data profile.
namespace anym::items {

// Body layout and physical ability. Named sockets use the same vocabulary as
// item_json::anatomyLayoutSlots(); an explicit list lets a future species use
// a custom body plan without changing item content.
struct AnatomyProfile {
    std::string species;
    std::string layout = "humanoid";
    std::vector<std::string> sockets;
    double reach_m = 1.4;
    double grip_scale = 1.0;
    double body_mass_kg = 70.0;
    double strength_kg = 40.0;
};

// Per-actor condition. `injuries` are named data, not native status effects;
// each one reduces lifting, reach and grip until removed.
struct ActorCondition {
    double stamina = 100.0;
    double max_stamina = 100.0;
    double health = 1.0;
    std::vector<std::string> injuries;
    bool alive = true;
    bool incapacitated = false;
    // Telekinesis overrides may require an uninterrupted concentration state.
    bool concentrating = true;
};

// A future strength or telekinesis ability supplies a capacity override. A
// strength ability still occupies the cargo slot and both hands; telekinesis
// declares its own hand occupancy, reach, concentration and movement terms.
struct CarryOverride {
    enum class Method : uint8_t { Strength, Telekinesis };

    Method method = Method::Strength;
    // Zero means "use the anatomy baseline" for each limit.
    double max_mass_kg = 0.0;
    double max_extent = 0.0;
    double reach_m = 0.0;
    double movement_multiplier = 1.0;
    double stamina_multiplier = 1.0;
    bool uses_hands = true;
    bool requires_concentration = false;
};

struct ActorCarryProfile {
    // Durable actor identity used by container lookups and equipment checks.
    ActorId id = 0;
    AnatomyProfile anatomy;
    ActorCondition condition;
    CarryOverride ability;
};

struct CarryLimits {
    double max_mass_kg = 0.0;
    double max_extent = 0.0;
    double reach_m = 0.0;
    double grip_scale = 0.0;
    bool uses_hands = true;
    CarryOverride::Method method = CarryOverride::Method::Strength;
};

// Effective limits from anatomy, injuries, health, stamina and any ability
// override. The capacity is absolute: callers compare the new total load
// (current load plus the candidate item) against it.
CarryLimits carryLimits(const ActorCarryProfile& actor);

// Total physical load: weight inventory contents, worn equipment and bulky
// cargo. A zero inventory id contributes only equipment and cargo.
double actorLoad(const ItemStore& store, ActorId actor, InventoryId inventory);

// Resolved sockets, either the explicit list or the built-in layout.
std::vector<std::string> anatomySockets(const AnatomyProfile& anatomy);

struct EquipmentMatch {
    bool compatible = false;
    std::string slot;
    std::string reason;
};

// Checks species, body layout, conflicts and occupied sockets, then chooses
// the first declared alternative socket that is free.
EquipmentMatch findEquipmentSlot(const ItemStore& store,
                                 const ItemDefinition& item, ActorId actor,
                                 const AnatomyProfile& anatomy);

enum class CarryFailure : uint8_t {
    None = 0,
    UnknownItem,
    UnknownDefinition,
    MissingBounds,
    NotOwned,
    Reserved,
    AlreadyCarried,
    NotCarryable,
    CargoOccupied,
    NoInventory,
    NotAlive,
    Incapacitated,
    NoConcentration,
    NoFreeHand,
    NoClearance,
    TooHeavy,
    TooLarge,
    OutOfReach,
    InsufficientStamina,
    InventoryFull,
    EquipmentIncompatible,
};

const char* carryFailureText(CarryFailure failure);

struct CarryAttempt {
    ActorId actor = 0;
    ItemId item = 0;
    // Destination for inventory-mode items.
    InventoryId inventory = 0;
    // Scene checks owned by the caller after its own raycast and permission
    // checks. They keep this module independent of the world.
    bool owned = true;
    bool clearance = true;
    bool free_hands = true;
    // Distance from the actor's grip origin to the item, in metres.
    double distance_m = 0.0;
};

struct CarryResult {
    bool ok = false;
    CarryFailure failure = CarryFailure::None;
    std::string reason;
    // Resulting unique id (an equivalent inventory stack may merge).
    ItemId item = 0;
    double item_mass_kg = 0.0;
    double total_load_kg = 0.0;
    double max_mass_kg = 0.0;
    double item_extent = 0.0;
    double max_extent = 0.0;
    double distance_m = 0.0;
    double reach_m = 0.0;
    double stamina_cost = 0.0;

    explicit operator bool() const { return ok; }
};

// Picks a world/inventory item into its carry mode. Inventory goods go to a
// weight-limited inventory; two-handed cargo occupies the single cargo slot
// and both hands. On success the attempt's stamina cost is deducted from the
// actor profile. Every failure leaves the item in exactly one location.
CarryResult pickUp(ItemStore& store, ActorCarryProfile& actor,
                   const CarryAttempt& attempt);

// Moves a carried item back to the world. The cargo slot or equipment socket
// is released only after the world record commits.
CarryResult drop(ItemStore& store, const ActorCarryProfile& actor, ItemId item);

// Wears an item in an anatomy socket. A nullopt slot chooses the first free
// compatible alternative. Cargo occupying both hands blocks hand equipment.
CarryResult equip(ItemStore& store, const ActorCarryProfile& actor, ItemId item,
                  std::optional<std::string> slot = std::nullopt);

// True when the cargo slot holds a two-handed item and the carrying method
// occupies hands.
bool cargoOccupiesHands(const ItemStore& store, ActorId actor,
                        const CarryOverride& ability = {});

// Equipment definitions available for a hand/tool/weapon action. Empty while
// cargo blocks both hands, so a pickaxe cannot be used meanwhile.
std::vector<const ItemDefinition*> handItems(const ItemStore& store,
                                             ActorId actor,
                                             const CarryOverride& ability = {});

// Movement and stamina/energy cost of the actor's current physical load.
// Rates are per second; gameplay applies them through its normal update.
struct LoadEffects {
    double load_kg = 0.0;
    double capacity_kg = 0.0;
    double speed_multiplier = 1.0;
    double stamina_drain_per_second = 0.0;
    double energy_drain_per_second = 0.0;
    bool both_hands_blocked = false;
    bool cannot_use_tools = false;
};

LoadEffects loadEffects(const ItemStore& store, const ActorCarryProfile& actor,
                        ActorId subject, InventoryId inventory);

}  // namespace anym::items
