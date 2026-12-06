#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "world/placeables/placement.hpp"

// Optional on-site construction (items.md, step 12).
//
// Providing construction data declares a constructible item: a new instance
// starts as a saved blueprint that reserves support and footprint but has no
// collision, support surface, light or station capability. Materials are
// delivered from a weight inventory, stages consume native work with tool/skill
// gates, and only the completed revision becomes a normal carried/placed item.
// Deconstruction retires that instance and emits the declared salvage. Items
// without construction data are ordinary items, even when their model is large.
namespace anym::placeables {

enum class ConstructionFailure : uint8_t {
    None = 0,
    UnknownDefinition,
    InvalidDefinition,
    NotConstruction,
    WrongPhase,
    MaterialsMissing,
    SkillMissing,
    ToolMissing,
    StaminaLow,
    InvalidWork,
    InventoryMissing,
    PlacementRejected,
    NoItem,
    CarriedItem,
    SalvageUnavailable,
    StoreRejected,
};

const char* constructionFailureText(ConstructionFailure failure);

// True when a brand-new instance must be built from a blueprint. The presence
// of construction data opts the item in; model size never does.
bool requiresConstruction(const items::ItemDefinition& item);

struct PlacementAdmission {
    bool allowed = false;
    ConstructionFailure failure = ConstructionFailure::None;
    std::string reason;

    explicit operator bool() const { return allowed; }
};

// Direct creation from inventory or cargo is an admitted placement only for
// items that do not require construction. `existing_instance` is true when a
// completed object is being put down again after being carried; that is
// ordinary placement, not initial creation.
PlacementAdmission admitInitialPlacement(const items::ItemDefinition& item,
                                         bool existing_instance = false);

struct BlueprintRequest {
    std::string definition;
    Pose pose;
    items::OwnerId owner = 0;
};

struct BlueprintResult {
    bool ok = false;
    ConstructionFailure failure = ConstructionFailure::None;
    std::string reason;
    PlacedItemId site = 0;
    PlacementResult placement;

    explicit operator bool() const { return ok; }
};

// Commits a blueprint with no unique item and the Blueprint phase. The pose
// and support are validated exactly like a completed placement.
BlueprintResult createBlueprint(PlacedItemStore& store,
                                const PlacementTerrain& terrain,
                                const BlueprintRequest& request);

struct PlaceInstanceRequest {
    std::string definition;
    items::ItemId item = 0;
    Pose pose;
    items::OwnerId owner = 0;
    // False when a caller is trying to create the first instance directly
    // from inventory or cargo. That is rejected for construction items.
    bool existing_instance = true;
};

struct PlaceInstanceResult {
    bool ok = false;
    ConstructionFailure failure = ConstructionFailure::None;
    std::string reason;
    PlacementResult placement;

    explicit operator bool() const { return ok; }
};

// The admitted direct-placement path. It rejects initial creation of a
// construction item, then commits a completed existing or small item.
PlaceInstanceResult placeInstance(PlacedItemStore& store,
                                  const PlacementTerrain& terrain,
                                  const PlaceInstanceRequest& request);

struct DeliveryResult {
    bool ok = false;
    ConstructionFailure failure = ConstructionFailure::None;
    std::string reason;
    // Unique instances consumed from the source inventory. A stack may be
    // consumed partially and keep its id.
    std::vector<items::ItemId> consumed;

    explicit operator bool() const { return ok; }
};

// Consumes as much of each still-missing material as `source` holds and saves
// the partial delivery. Tag parts match a definition's tags; exact item parts
// match its stable key. Work cannot start until every deficit is zero.
DeliveryResult deliverMaterials(PlacedItemStore& store, items::ItemStore& items,
                                PlacedItemId site, items::InventoryId source);

struct ConstructionWorker {
    std::vector<std::string> skills;
    std::vector<std::string> tools;
    double stamina = 100.0;
};

struct WorkRequest {
    PlacedItemId site = 0;
    double work = 0.0;
    ConstructionWorker worker;
};

struct WorkResult {
    bool ok = false;
    ConstructionFailure failure = ConstructionFailure::None;
    std::string reason;
    bool completed = false;
    double work_applied = 0.0;
    double stamina_cost = 0.0;
    uint32_t completed_stages = 0;
    items::ItemId item = 0;

    explicit operator bool() const { return ok; }
};

// Validates the current stage's skill/tool gate, applies bounded work and
// activates the completed revision (creating its unique item instance) on the
// final stage.
WorkResult advanceConstruction(PlacedItemStore& store, items::ItemStore& items,
                               const WorkRequest& request);

struct DeconstructRequest {
    PlacedItemId site = 0;
    ConstructionWorker worker;
    // Salvage enters this weight inventory when it fits; otherwise each
    // created item stays in the world rather than failing the operation.
    items::InventoryId salvage_inventory = 0;
};

struct DeconstructResult {
    bool ok = false;
    ConstructionFailure failure = ConstructionFailure::None;
    std::string reason;
    std::vector<items::ItemId> salvage;

    explicit operator bool() const { return ok; }
};

// Retires the completed placed instance and emits exactly the definition's
// declared salvage. The worker must satisfy the construction tools and skills.
DeconstructResult deconstruct(PlacedItemStore& store, items::ItemStore& items,
                              const DeconstructRequest& request);

}  // namespace anym::placeables
