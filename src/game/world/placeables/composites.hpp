#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "items/item_definition.hpp"
#include "world/placeables/placement.hpp"

// Independently removable composite parts (docs/handoff/items.md, step 18).
//
// A composite item definition names an anchor part, optional sibling parts and
// group capabilities. Committing a group creates one ordinary placed record per
// part: every part is indexed, saved, supported, removed and damaged on its
// own. The anchor record carries the group identity; sibling records link to it
// with `composite`/`composite_part`. Group capabilities activate only while the
// parts their requirements name are present.
namespace anym::placeables {

struct CompositePartState {
    const items::CompositePartDefinition* part = nullptr;
    // The placed record for this part, or zero while it is missing.
    PlacedItemId placed = 0;
    bool present = false;
};

struct CompositeGroupState {
    bool valid = false;
    PlacedItemId anchor = 0;
    const items::ItemDefinition* item = nullptr;
    const items::CompositeDefinition* definition = nullptr;
    std::string group;
    // One entry per declared part, in declaration order.
    std::vector<CompositePartState> parts;
    // True when every required part is present.
    bool complete = false;
    std::vector<std::string> missing;

    const CompositePartState* findPart(std::string_view id) const;
    bool hasPart(std::string_view id) const;
    // Named requirements must all be present. An empty requirement list means
    // the whole required composition must be complete.
    bool capabilityActive(const items::Capability& capability) const;
    std::vector<const items::Capability*> activeCapabilities() const;
};

// The anchor record for a placed ID: a linked part resolves to its composite
// parent; an anchor (or any standalone record) resolves to itself.
PlacedItemId compositeAnchor(const PlacedItemStore& store, PlacedItemId id);

// Inspects the current store only. A missing record yields an invalid state.
CompositeGroupState compositeGroupState(const PlacedItemStore& store,
                                        PlacedItemId id);

// Resolves one part's world pose from the anchor pose and the authored local
// offset. Snapped parts need a snapped anchor and a half-tile lattice offset;
// free parts accept any finite offset. The anchor part always uses the anchor
// pose unchanged.
struct CompositePoseResult {
    bool ok = false;
    std::string reason;
    Pose pose;

    explicit operator bool() const { return ok; }
};

CompositePoseResult resolveCompositePartPose(
    const items::ItemDefinition& anchor,
    const items::CompositePartDefinition& part,
    const items::ItemDefinition& partItem, const Pose& anchorPose);

struct CompositePlacementRequest {
    std::string definition;
    Pose pose;
    items::OwnerId owner = 0;
    // One unique item instance per declared part, in declaration order. The
    // caller owns these instances and must remove them if the group fails.
    std::vector<items::ItemId> items;
};

struct CompositePlacementResult {
    bool ok = false;
    PlacementFailure failure = PlacementFailure::None;
    std::string reason;
    PlacedItemId anchor = 0;
    // One placed ID per declared part, in declaration order; zero on failure.
    std::vector<PlacedItemId> parts;
    std::vector<PlacementResult> placements;

    explicit operator bool() const { return ok; }
};

// Validates every part's pose, support and overlap without mutating the store.
// Sibling parts may not overlap each other, but they are validated independent
// of each other so an assembly can straddle seams without shared support links.
CompositePlacementResult previewCompositePlacement(
    const PlacedItemStore& store, const PlacementTerrain& terrain,
    const CompositePlacementRequest& request);

// Validates the whole group again, then commits the anchor and every sibling
// atomically. Any part rejection rolls back the records already created; the
// caller keeps responsibility for its item instances.
CompositePlacementResult commitCompositePlacement(
    PlacedItemStore& store, const PlacementTerrain& terrain,
    const CompositePlacementRequest& request);

}  // namespace anym::placeables
