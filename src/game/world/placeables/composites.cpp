#include "world/placeables/composites.hpp"

#include <algorithm>
#include <cmath>

#include "items/item_registry.hpp"

namespace anym::placeables {
namespace {

constexpr double Epsilon = 1e-6;

Rotation multiply(const Rotation& a, const Rotation& b) {
    return normalizedRotation({a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                               a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                               a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                               a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z});
}

int64_t floorDiv(int64_t value, int64_t divisor) {
    const int64_t quotient = value / divisor;
    const int64_t remainder = value % divisor;
    return (remainder != 0 && ((remainder < 0) != (divisor < 0))) ? quotient - 1
                                                                  : quotient;
}

std::pair<int64_t, int64_t> rotateHalfGrid(int64_t x, int64_t z, uint8_t yaw) {
    switch (yaw & 3) {
        case 1:
            return {z, -x};
        case 2:
            return {-x, -z};
        case 3:
            return {-z, x};
        default:
            return {x, z};
    }
}

bool nearHalf(double value) {
    const double doubled = value * 2.0;
    return std::abs(doubled - std::round(doubled)) <= Epsilon;
}

bool nearInteger(double value) {
    return std::abs(value - std::round(value)) <= Epsilon;
}

bool overlaps(const WorldAabb& a, const WorldAabb& b) {
    constexpr double gap = 1e-4;
    return a.min.x + gap < b.max.x && a.max.x - gap > b.min.x &&
           a.min.y + gap < b.max.y && a.max.y - gap > b.min.y &&
           a.min.z + gap < b.max.z && a.max.z - gap > b.min.z;
}

}  // namespace

const CompositePartState* CompositeGroupState::findPart(
    std::string_view id) const {
    for (const CompositePartState& part : parts)
        if (part.part && part.part->id == id) return &part;
    return nullptr;
}

bool CompositeGroupState::hasPart(std::string_view id) const {
    const CompositePartState* part = findPart(id);
    return part && part->present;
}

bool CompositeGroupState::capabilityActive(
    const items::Capability& capability) const {
    if (!valid) return false;
    if (capability.required_parts.empty()) return complete;
    for (const std::string& id : capability.required_parts)
        if (!hasPart(id)) return false;
    return true;
}

std::vector<const items::Capability*> CompositeGroupState::activeCapabilities()
    const {
    std::vector<const items::Capability*> result;
    if (!definition) return result;
    for (const items::Capability& capability : definition->capabilities)
        if (capabilityActive(capability)) result.push_back(&capability);
    return result;
}

PlacedItemId compositeAnchor(const PlacedItemStore& store, PlacedItemId id) {
    const PlacedItemRecord* record = store.find(id);
    if (!record) return 0;
    return record->composite != 0 ? record->composite : id;
}

CompositeGroupState compositeGroupState(const PlacedItemStore& store,
                                        PlacedItemId id) {
    CompositeGroupState state;
    const PlacedItemId anchor = compositeAnchor(store, id);
    if (anchor == 0) return state;
    const PlacedItemRecord* anchorRecord = store.find(anchor);
    const items::ItemRegistry* registry = store.registry();
    if (!anchorRecord || !registry) return state;
    const items::ItemDefinition* item =
        registry->find(anchorRecord->definition);
    if (!item || !item->valid || !item->composite) return state;

    state.valid = true;
    state.anchor = anchor;
    state.item = item;
    state.definition = &*item->composite;
    state.group = item->composite->group;
    state.parts.reserve(item->composite->parts.size());
    for (const items::CompositePartDefinition& part : item->composite->parts) {
        CompositePartState entry;
        entry.part = &part;
        if (part.anchor) {
            entry.placed = anchor;
            entry.present = anchorRecord->active();
        } else {
            for (const auto& [placedId, record] : store.recordMap()) {
                if (record.composite != anchor ||
                    record.composite_part != part.id ||
                    record.definition != part.item || !record.active())
                    continue;
                entry.placed = placedId;
                entry.present = true;
                break;
            }
        }
        state.parts.push_back(entry);
        if (part.required && !entry.present) state.missing.push_back(part.id);
    }
    state.complete = state.missing.empty();
    return state;
}

CompositePoseResult resolveCompositePartPose(
    const items::ItemDefinition& anchor,
    const items::CompositePartDefinition& part,
    const items::ItemDefinition& partItem, const Pose& anchorPose) {
    CompositePoseResult result;
    if (part.anchor) {
        result.ok = true;
        result.pose = anchorPose;
        return result;
    }
    if (!partItem.valid || !partItem.placeable) {
        result.reason = "composite part '" + part.id +
                        "' has no valid placeable definition";
        return result;
    }
    const items::PlacementMode mode = partItem.placeable->mode;
    if (mode == items::PlacementMode::Snapped) {
        if (anchorPose.mode != items::PlacementMode::Snapped) {
            result.reason = "snapped composite part '" + part.id +
                            "' needs a snapped group pose";
            return result;
        }
        if (!nearHalf(part.offset.x) || !nearHalf(part.offset.z) ||
            !nearInteger(part.offset.y)) {
            result.reason = "snapped composite part '" + part.id +
                            "' needs a half-tile local X/Z offset and a whole "
                            "Y offset";
            return result;
        }
        const int64_t localX = int64_t(std::llround(part.offset.x * 2.0));
        const int64_t localZ = int64_t(std::llround(part.offset.z * 2.0));
        const auto [rotatedX, rotatedZ] =
            rotateHalfGrid(localX, localZ, anchorPose.snapped.yaw);
        const int64_t totalX = anchorPose.snapped.x * 2 +
                               int64_t(anchorPose.snapped.halfSteps & 1) +
                               rotatedX;
        const int64_t totalZ =
            anchorPose.snapped.z * 2 +
            int64_t((anchorPose.snapped.halfSteps >> 1) & 1) + rotatedZ;
        const int64_t x = floorDiv(totalX, 2);
        const int64_t z = floorDiv(totalZ, 2);
        Pose pose = Pose::anchored(
            x, anchorPose.snapped.y + int64_t(std::llround(part.offset.y)), z,
            uint8_t((anchorPose.snapped.yaw + part.yaw) & 3));
        pose.snapped.halfSteps = uint8_t((totalX - x * 2 != 0 ? 1 : 0) |
                                         (totalZ - z * 2 != 0 ? 2 : 0));
        result.ok = true;
        result.pose = pose;
        return result;
    }

    const FreePose group = resolvedPose(anchorPose);
    const Vec3d offset = rotatePoint(group.rotation, part.offset);
    const Rotation rotation = multiply(group.rotation, yawRotation(part.yaw));
    if (!normalizedRotationValid(rotation)) {
        result.reason =
            "composite part '" + part.id + "' produced an invalid rotation";
        return result;
    }
    result.ok = true;
    result.pose = Pose::freeAt(group.position + offset, rotation);
    return result;
}

CompositePlacementResult previewCompositePlacement(
    const PlacedItemStore& store, const PlacementTerrain& terrain,
    const CompositePlacementRequest& request) {
    CompositePlacementResult result;
    const items::ItemRegistry* registry = store.registry();
    const items::ItemDefinition* definition =
        registry ? registry->find(request.definition) : nullptr;
    if (!definition || !definition->valid || !definition->composite) {
        result.failure = PlacementFailure::UnknownDefinition;
        result.reason = "cannot place an unknown or invalid composite";
        return result;
    }
    const items::CompositeDefinition& composite = *definition->composite;
    result.placements.reserve(composite.parts.size());
    const uint64_t storeRevision = store.revision();
    const uint64_t terrainRevision = terrain.revision();

    for (const items::CompositePartDefinition& part : composite.parts) {
        const items::ItemDefinition* partItem = registry->find(part.item);
        if (!partItem || !partItem->valid) {
            result.failure = PlacementFailure::UnknownDefinition;
            result.reason = "composite part '" + part.id +
                            "' names an unknown or invalid item";
            return result;
        }
        const CompositePoseResult pose = resolveCompositePartPose(
            *definition, part, *partItem, request.pose);
        if (!pose) {
            result.failure = PlacementFailure::InvalidPose;
            result.reason = pose.reason;
            return result;
        }
        PlacementRequest partRequest;
        partRequest.definition = part.item;
        partRequest.pose = pose.pose;
        partRequest.owner = request.owner;
        PlacementResult placement =
            previewNewPlacement(store, terrain, partRequest);
        if (!placement.valid) {
            result.failure = placement.failure;
            result.reason =
                "composite part '" + part.id + "': " + placement.reason;
            return result;
        }
        result.placements.push_back(std::move(placement));
    }

    for (std::size_t i = 0; i < result.placements.size(); ++i) {
        for (std::size_t j = i + 1; j < result.placements.size(); ++j) {
            if (!overlaps(result.placements[i].world_bounds,
                          result.placements[j].world_bounds))
                continue;
            result.failure = PlacementFailure::ItemOverlap;
            result.reason = "composite parts '" + composite.parts[i].id +
                            "' and '" + composite.parts[j].id +
                            "' overlap each other";
            return result;
        }
    }

    if (store.revision() != storeRevision ||
        terrain.revision() != terrainRevision) {
        result.failure = PlacementFailure::WorldChanged;
        result.reason = placementFailureText(result.failure);
        return result;
    }
    result.ok = true;
    result.failure = PlacementFailure::None;
    return result;
}

CompositePlacementResult commitCompositePlacement(
    PlacedItemStore& store, const PlacementTerrain& terrain,
    const CompositePlacementRequest& request) {
    CompositePlacementResult result =
        previewCompositePlacement(store, terrain, request);
    if (!result.ok) return result;

    const items::ItemDefinition* definition =
        store.registry()->find(request.definition);
    if (!definition || !definition->composite) {
        result.ok = false;
        result.failure = PlacementFailure::UnknownDefinition;
        result.reason = "cannot place an unknown or invalid composite";
        return result;
    }
    if (request.items.size() != definition->composite->parts.size()) {
        result.ok = false;
        result.failure = PlacementFailure::MissingItem;
        result.reason =
            "a composite placement needs one item instance per part";
        return result;
    }
    for (items::ItemId item : request.items) {
        if (item == 0) {
            result.ok = false;
            result.failure = PlacementFailure::MissingItem;
            result.reason = "a composite part needs a unique item instance";
            return result;
        }
    }

    result.parts.assign(definition->composite->parts.size(), 0);
    const auto rollback = [&]() {
        for (PlacedItemId part : result.parts)
            if (part != 0) store.remove(part);
        result.parts.assign(result.parts.size(), 0);
        result.anchor = 0;
    };

    std::vector<std::size_t> order;
    order.reserve(definition->composite->parts.size());
    for (std::size_t index = 0; index < definition->composite->parts.size();
         ++index)
        if (definition->composite->parts[index].anchor) order.push_back(index);
    for (std::size_t index = 0; index < definition->composite->parts.size();
         ++index)
        if (!definition->composite->parts[index].anchor) order.push_back(index);

    for (std::size_t index : order) {
        const items::CompositePartDefinition& part =
            definition->composite->parts[index];
        const items::ItemDefinition* partItem =
            store.registry()->find(part.item);
        if (!partItem || !partItem->valid) {
            rollback();
            result.ok = false;
            result.failure = PlacementFailure::UnknownDefinition;
            result.reason = "composite part '" + part.id +
                            "' names an unknown or invalid item";
            return result;
        }
        const CompositePoseResult pose = resolveCompositePartPose(
            *definition, part, *partItem, request.pose);
        if (!pose) {
            rollback();
            result.ok = false;
            result.failure = PlacementFailure::InvalidPose;
            result.reason = pose.reason;
            return result;
        }
        PlacementRequest partRequest;
        partRequest.definition = part.item;
        partRequest.item = request.items[index];
        partRequest.pose = pose.pose;
        partRequest.owner = request.owner;
        if (!part.anchor && result.anchor == 0) {
            rollback();
            result.ok = false;
            result.failure = PlacementFailure::InvalidPose;
            result.reason = "the anchor composite part must be committed first";
            return result;
        }
        if (!part.anchor) {
            partRequest.composite = result.anchor;
            partRequest.composite_part = part.id;
        }
        PlacementResult placement =
            commitPlacement(store, terrain, partRequest);
        if (!placement.valid) {
            rollback();
            result.ok = false;
            result.failure = placement.failure;
            result.reason =
                "composite part '" + part.id + "': " + placement.reason;
            return result;
        }
        result.parts[index] = placement.id;
        if (part.anchor) result.anchor = placement.id;
    }

    result.ok = true;
    result.failure = PlacementFailure::None;
    result.reason = placementFailureText(PlacementFailure::None);
    return result;
}

}  // namespace anym::placeables
