#include "world/placeables/loose_drops.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

#include "items/item_registry.hpp"
#include "serialization/binary_stream.hpp"

namespace anym::placeables {
namespace {

constexpr double QueryEpsilon = 1e-9;

std::string fail(std::string* error, std::string message) {
    if (error) *error = message;
    return message;
}

bool finite(const Vec3d& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}

bool validKey(std::string_view key) {
    return !key.empty() && key.size() <= LooseDropMaxKeyBytes &&
           key.find('\0') == std::string_view::npos;
}

std::string poseError(const FreePose& pose) {
    if (!finite(pose.position)) return "drop position must be finite";
    if (!normalizedRotationValid(pose.rotation))
        return "drop rotation must be a normalized quaternion";
    return {};
}

WorldAabb transformedBounds(const items::LocalBounds& local,
                            const FreePose& pose) {
    const auto corners = items::item_json::boxCorners(local);
    WorldAabb result;
    result.min = {std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity()};
    result.max = {-std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity()};
    for (const Vec3d& corner : corners) {
        const Vec3d world = pose.position + rotatePoint(pose.rotation, corner);
        result.min.x = std::min(result.min.x, world.x);
        result.min.y = std::min(result.min.y, world.y);
        result.min.z = std::min(result.min.z, world.z);
        result.max.x = std::max(result.max.x, world.x);
        result.max.y = std::max(result.max.y, world.y);
        result.max.z = std::max(result.max.z, world.z);
    }
    return result;
}

bool overlaps(const WorldAabb& a, const WorldAabb& b) {
    return a.min.x + QueryEpsilon < b.max.x &&
           a.max.x - QueryEpsilon > b.min.x &&
           a.min.y + QueryEpsilon < b.max.y &&
           a.max.y - QueryEpsilon > b.min.y &&
           a.min.z + QueryEpsilon < b.max.z && a.max.z - QueryEpsilon > b.min.z;
}

}  // namespace

std::string validateLooseDropSnapshot(const LooseDropSnapshot& snapshot) {
    if (snapshot.next_drop_id == 0)
        return "next drop id counter must be non-zero";
    if (snapshot.next_operation_id == 0)
        return "next operation id counter must be non-zero";
    if (snapshot.revision == 0) return "revision must be non-zero";

    std::unordered_set<LooseDropId> ids;
    std::unordered_set<items::ItemId> items;
    std::unordered_set<std::string> operationSources;
    for (const LooseDrop& drop : snapshot.drops) {
        if (drop.id == 0) return "loose drop id must be non-zero";
        if (!ids.insert(drop.id).second) return "duplicate loose drop id";
        if (drop.item == 0) return "loose drop has no item id";
        if (!items.insert(drop.item).second)
            return "one item appears in more than one loose drop";
        if (!validKey(drop.definition))
            return "loose drop definition key is missing or too long";
        const std::string poseFailure = poseError(drop.pose);
        if (!poseFailure.empty()) return poseFailure;
        if (!finite(drop.linear_velocity) || !finite(drop.angular_velocity))
            return "loose drop velocity is not finite";
        if (drop.phase != LooseDropPhase::Falling &&
            drop.phase != LooseDropPhase::Settled)
            return "loose drop phase is invalid";
        if (drop.operation == 0) return "loose drop has no operation id";
        if (drop.revision == 0) return "loose drop revision must be non-zero";
        if (drop.source != 0) {
            const std::string key = std::to_string(drop.operation) + ':' +
                                    std::to_string(drop.source);
            if (!operationSources.insert(key).second)
                return "one support operation dropped the same record twice";
        }
    }
    return {};
}

LooseDropStore::LooseDropStore(const items::ItemRegistry* registry)
    : registry_(registry) {}

void LooseDropStore::advanceRevision() {
    if (revision_ != std::numeric_limits<uint64_t>::max()) ++revision_;
    if (revision_ == 0) revision_ = 1;
}

void LooseDropStore::bumpRevision(LooseDrop& drop) {
    advanceRevision();
    drop.revision = revision_;
}

void LooseDropStore::setRegistry(const items::ItemRegistry* registry) {
    if (registry_ == registry) return;
    registry_ = registry;
    for (auto& [id, drop] : drops_) bumpRevision(drop);
}

void LooseDropStore::setWorldWrap(WorldWrap wrap) {
    if (wrap.tiles == wrap_.tiles && wrap.depth == wrap_.depth) return;
    wrap_ = wrap;
    for (auto& [id, drop] : drops_) {
        canonicalize(drop.pose);
        bumpRevision(drop);
    }
}

void LooseDropStore::canonicalize(FreePose& pose) const {
    pose.position.x = wrap_.wrapX(pose.position.x);
    pose.position.z = wrap_.wrapZ(pose.position.z);
}

bool LooseDropStore::validatePose(const FreePose& pose,
                                  std::string* error) const {
    const std::string failure = poseError(pose);
    if (!failure.empty()) {
        fail(error, failure);
        return false;
    }
    return true;
}

const items::PlaceableDefinition* LooseDropStore::placeable(
    const LooseDrop& drop) const {
    if (!registry_) return nullptr;
    const items::ItemDefinition* definition = registry_->find(drop.definition);
    if (!definition || !definition->valid || !definition->placeable)
        return nullptr;
    return &*definition->placeable;
}

std::optional<items::LocalBounds> LooseDropStore::localBounds(
    const LooseDrop& drop) const {
    const items::PlaceableDefinition* definition = placeable(drop);
    if (!definition || !definition->bounds) return std::nullopt;
    return *definition->bounds;
}

std::optional<WorldAabb> LooseDropStore::worldBounds(
    const LooseDrop& drop) const {
    const auto local = localBounds(drop);
    if (!local) return std::nullopt;
    const WorldAabb result = transformedBounds(*local, drop.pose);
    if (!result.valid()) return std::nullopt;
    return result;
}

std::optional<WorldAabb> LooseDropStore::worldBounds(LooseDropId id) const {
    const LooseDrop* drop = find(id);
    return drop ? worldBounds(*drop) : std::nullopt;
}

LooseDropId LooseDropStore::create(LooseDropInit init, std::string* error) {
    if (error) error->clear();
    if (init.item == 0) {
        fail(error, "loose drop needs a unique item id");
        return 0;
    }
    if (!validKey(init.definition)) {
        fail(error, "loose drop needs a definition key");
        return 0;
    }
    if (!validatePose(init.pose, error)) return 0;
    if (!finite(init.linear_velocity) || !finite(init.angular_velocity)) {
        fail(error, "loose drop velocity must be finite");
        return 0;
    }
    if (findByItem(init.item)) {
        fail(error, "item already belongs to a loose drop");
        return 0;
    }
    if (init.operation == 0) {
        init.operation = allocateOperationId();
    } else {
        if (init.source != 0 &&
            findByOperationSource(init.operation, init.source)) {
            fail(error, "support operation already owns this drop");
            return 0;
        }
        if (init.operation >= next_operation_id_ &&
            init.operation != std::numeric_limits<uint64_t>::max())
            next_operation_id_ = init.operation + 1;
    }
    canonicalize(init.pose);

    LooseDrop drop;
    drop.id = next_drop_id_;
    while (drop.id == 0 || drops_.contains(drop.id)) {
        if (next_drop_id_ == std::numeric_limits<LooseDropId>::max()) {
            fail(error, "loose drop id space is exhausted");
            return 0;
        }
        ++next_drop_id_;
        drop.id = next_drop_id_;
    }
    if (next_drop_id_ != std::numeric_limits<LooseDropId>::max())
        ++next_drop_id_;
    drop.item = init.item;
    drop.definition = std::move(init.definition);
    drop.pose = init.pose;
    drop.linear_velocity = init.linear_velocity;
    drop.angular_velocity = init.angular_velocity;
    drop.operation = init.operation;
    drop.source = init.source;
    bumpRevision(drop);

    const LooseDropId id = drop.id;
    drops_.emplace(id, std::move(drop));
    rebuildRecordView();
    return id;
}

bool LooseDropStore::remove(LooseDropId id) {
    if (!drops_.erase(id)) return false;
    advanceRevision();
    rebuildRecordView();
    return true;
}

bool LooseDropStore::settle(LooseDropId id, const FreePose& pose,
                            std::string* error) {
    if (error) error->clear();
    const auto found = drops_.find(id);
    if (found == drops_.end()) {
        fail(error, "loose drop does not exist");
        return false;
    }
    if (!validatePose(pose, error)) return false;
    FreePose canonical = pose;
    canonicalize(canonical);
    found->second.pose = canonical;
    found->second.linear_velocity = {};
    found->second.angular_velocity = {};
    found->second.phase = LooseDropPhase::Settled;
    bumpRevision(found->second);
    return true;
}

bool LooseDropStore::setMotion(LooseDropId id, const Vec3d& linear,
                               const Vec3d& angular, std::string* error) {
    if (error) error->clear();
    const auto found = drops_.find(id);
    if (found == drops_.end()) {
        fail(error, "loose drop does not exist");
        return false;
    }
    if (!finite(linear) || !finite(angular)) {
        fail(error, "loose drop velocity must be finite");
        return false;
    }
    found->second.linear_velocity = linear;
    found->second.angular_velocity = angular;
    found->second.phase = LooseDropPhase::Falling;
    bumpRevision(found->second);
    return true;
}

const LooseDrop* LooseDropStore::find(LooseDropId id) const {
    const auto found = drops_.find(id);
    return found == drops_.end() ? nullptr : &found->second;
}

LooseDrop* LooseDropStore::find(LooseDropId id) {
    const auto found = drops_.find(id);
    return found == drops_.end() ? nullptr : &found->second;
}

const LooseDrop* LooseDropStore::findByItem(items::ItemId item) const {
    if (item == 0) return nullptr;
    for (const auto& [id, drop] : drops_)
        if (drop.item == item) return &drop;
    return nullptr;
}

const LooseDrop* LooseDropStore::findByOperationSource(
    uint64_t operation, PlacedItemId source) const {
    if (operation == 0 || source == 0) return nullptr;
    for (const auto& [id, drop] : drops_)
        if (drop.operation == operation && drop.source == source) return &drop;
    return nullptr;
}

std::vector<LooseDropId> LooseDropStore::query(const WorldAabb& area) const {
    const Vec3d center = area.center();
    std::vector<LooseDropId> result;
    for (const auto& [id, drop] : drops_) {
        const auto bounds = worldBounds(drop);
        if (!bounds) continue;
        const Vec3d boundsCenter = bounds->center();
        const double shiftX =
            center.x + wrap_.deltaX(boundsCenter.x, center.x) - boundsCenter.x;
        const double shiftZ =
            center.z + wrap_.deltaZ(boundsCenter.z, center.z) - boundsCenter.z;
        WorldAabb image = *bounds;
        image.min.x += shiftX;
        image.max.x += shiftX;
        image.min.z += shiftZ;
        image.max.z += shiftZ;
        if (overlaps(image, area)) result.push_back(id);
    }
    std::sort(result.begin(), result.end());
    return result;
}

uint64_t LooseDropStore::allocateOperationId() {
    uint64_t result = next_operation_id_;
    if (result == 0) result = 1;
    if (next_operation_id_ != std::numeric_limits<uint64_t>::max())
        ++next_operation_id_;
    return result;
}

LooseDropSnapshot LooseDropStore::snapshot() const {
    LooseDropSnapshot snapshot;
    snapshot.next_drop_id = next_drop_id_;
    snapshot.next_operation_id = next_operation_id_;
    snapshot.revision = revision_;
    snapshot.drops.reserve(drops_.size());
    for (const auto& [id, drop] : drops_) snapshot.drops.push_back(drop);
    return snapshot;
}

void LooseDropStore::restore(const LooseDropSnapshot& snapshot) {
    const std::string error = validateLooseDropSnapshot(snapshot);
    if (!error.empty()) throw SerializationError("DROP: " + error);

    std::map<LooseDropId, LooseDrop> drops;
    LooseDropId maxId = 0;
    uint64_t maxRevision = 0;
    uint64_t maxOperation = 0;
    for (LooseDrop drop : snapshot.drops) {
        canonicalize(drop.pose);
        maxId = std::max(maxId, drop.id);
        maxRevision = std::max(maxRevision, drop.revision);
        maxOperation = std::max(maxOperation, drop.operation);
        drops.emplace(drop.id, std::move(drop));
    }

    drops_.swap(drops);
    next_drop_id_ = maxId == std::numeric_limits<LooseDropId>::max()
                        ? maxId
                        : std::max(snapshot.next_drop_id, maxId + 1);
    next_operation_id_ =
        maxOperation == std::numeric_limits<uint64_t>::max()
            ? maxOperation
            : std::max(snapshot.next_operation_id, maxOperation + 1);
    revision_ = std::max(snapshot.revision, maxRevision);
    if (revision_ == 0) revision_ = 1;
    rebuildRecordView();
}

void LooseDropStore::clear() {
    drops_.clear();
    recordView_.clear();
    next_drop_id_ = 1;
    next_operation_id_ = 1;
    revision_ = 1;
}

void LooseDropStore::rebuildRecordView() {
    recordView_.clear();
    recordView_.reserve(drops_.size());
    for (const auto& [id, drop] : drops_) recordView_.push_back(&drop);
}

}  // namespace anym::placeables
