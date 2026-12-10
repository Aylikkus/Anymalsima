#include "world/placeables/loose_drops.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <unordered_set>

#include "items/item_registry.hpp"
#include "serialization/binary_stream.hpp"

namespace anym::placeables {
namespace {

constexpr double QueryEpsilon = 1e-9;
constexpr double Pi = 3.14159265358979323846;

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

Rotation imageRotation(const Rotation& canonical, SurfaceTurn turn) {
    if (turn != SurfaceTurn::Rotate180) return canonical;
    const double half = Pi * 0.5;
    const Rotation yaw{0.0, std::sin(half), 0.0, std::cos(half)};
    return normalizedRotation({yaw.w * canonical.x + yaw.x * canonical.w +
                                   yaw.y * canonical.z - yaw.z * canonical.y,
                               yaw.w * canonical.y - yaw.x * canonical.z +
                                   yaw.y * canonical.w + yaw.z * canonical.x,
                               yaw.w * canonical.z + yaw.x * canonical.y -
                                   yaw.y * canonical.x + yaw.z * canonical.w,
                               yaw.w * canonical.w - yaw.x * canonical.x -
                                   yaw.y * canonical.y - yaw.z * canonical.z});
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
    setTopology(SurfaceTopology::forTorus(wrap));
}

void LooseDropStore::setTopology(SurfaceTopology topology) {
    const WorldWrap wrap = topology.wrap();
    if (topology.shape() == topology_.shape() &&
        topology.projectionVersion() == topology_.projectionVersion() &&
        wrap.tiles == topology_.wrap().tiles &&
        wrap.depth == topology_.wrap().depth) {
        return;
    }
    topology_ = std::move(topology);
    for (auto& [id, drop] : drops_) {
        canonicalize(drop.pose);
        bumpRevision(drop);
    }
}

FreePose LooseDropStore::canonicalPose(const FreePose& pose) const {
    FreePose result = pose;
    canonicalize(result);
    return result;
}

void LooseDropStore::canonicalize(FreePose& pose) const {
    if (!topology_.isSphere()) {
        pose.position.x = topology_.wrap().wrapX(pose.position.x);
        pose.position.z = topology_.wrap().wrapZ(pose.position.z);
        return;
    }
    const CanonicalSurfacePoint point =
        topology_.canonicalPoint(pose.position.x, pose.position.z);
    pose.position.x = point.x;
    pose.position.z = point.z;
    if (point.turn == SurfaceTurn::Rotate180)
        pose.rotation = imageRotation(pose.rotation, point.turn);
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

LooseDropImage LooseDropStore::imageFor(const LooseDrop& drop,
                                        const PointImage& image) const {
    LooseDropImage result;
    result.id = drop.id;
    result.revision = drop.revision;
    result.turn = image.turn;
    result.pose = drop.pose;
    result.pose.position.x = image.x;
    result.pose.position.z = image.z;
    result.pose.rotation = imageRotation(drop.pose.rotation, image.turn);
    if (const auto local = localBounds(drop))
        result.bounds = transformedBounds(*local, result.pose);
    return result;
}

std::optional<LooseDropImage> LooseDropStore::nearestImage(
    const LooseDrop& drop, double focusX, double focusZ) const {
    if (!localBounds(drop)) return std::nullopt;
    const PointImage image = topology_.nearestPointImage(
        drop.pose.position.x, drop.pose.position.z, focusX, focusZ);
    return imageFor(drop, image);
}

std::optional<LooseDropImage> LooseDropStore::nearestImage(
    LooseDropId id, double focusX, double focusZ) const {
    const LooseDrop* drop = find(id);
    return drop ? nearestImage(*drop, focusX, focusZ) : std::nullopt;
}

std::vector<LooseDropImage> LooseDropStore::images(
    const WorldAabb& area) const {
    std::vector<LooseDropImage> result;
    for (const auto& [id, drop] : drops_) {
        const auto local = localBounds(drop);
        if (!local) continue;
        const WorldAabb canonical = transformedBounds(*local, drop.pose);
        if (!canonical.valid()) continue;
        const double anchorX = drop.pose.position.x;
        const double anchorZ = drop.pose.position.z;
        const double reachX = std::max(std::abs(canonical.min.x - anchorX),
                                       std::abs(canonical.max.x - anchorX));
        const double reachZ = std::max(std::abs(canonical.min.z - anchorZ),
                                       std::abs(canonical.max.z - anchorZ));
        if (topology_.isSphere()) {
            for (const PointImage& image : topology_.pointImages(
                     anchorX, anchorZ, area.min.x - reachX, area.min.z - reachZ,
                     area.max.x + reachX, area.max.z + reachZ)) {
                LooseDropImage entry = imageFor(drop, image);
                if (entry.bounds.valid() && overlaps(entry.bounds, area))
                    result.push_back(std::move(entry));
            }
        } else {
            const PointImage image = topology_.nearestPointImage(
                anchorX, anchorZ, (area.min.x + area.max.x) * .5,
                (area.min.z + area.max.z) * .5);
            LooseDropImage entry = imageFor(drop, image);
            if (entry.bounds.valid() && overlaps(entry.bounds, area))
                result.push_back(std::move(entry));
        }
    }
    std::sort(result.begin(), result.end(),
              [](const LooseDropImage& a, const LooseDropImage& b) {
                  return std::tie(a.id, a.pose.position.x, a.pose.position.z,
                                  a.turn) < std::tie(b.id, b.pose.position.x,
                                                     b.pose.position.z, b.turn);
              });
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

std::vector<LooseDropId> LooseDropStore::query(const WorldAabb& area) const {
    std::vector<LooseDropId> result;
    for (const LooseDropImage& image : images(area)) result.push_back(image.id);
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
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
