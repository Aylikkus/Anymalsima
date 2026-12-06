#include "world/placeables/placed_item_store.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "items/item_registry.hpp"
#include "serialization/binary_stream.hpp"

namespace anym::placeables {
namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr double QueryEpsilon = 1e-9;
constexpr int64_t MaxQueryChunks = 1 << 20;

std::string fail(std::string* error, std::string message) {
    if (error) *error = message;
    return message;
}

bool finite(const Vec3d& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}

std::string poseError(const Pose& pose) {
    if (pose.mode == items::PlacementMode::Snapped) {
        if (pose.snapped.yaw > 3) return "snapped yaw must be 0-3";
        if (pose.snapped.halfSteps > 3) return "invalid snapped offset";
        return {};
    }
    if (pose.mode == items::PlacementMode::Free) {
        if (!finite(pose.free.position))
            return "free pose position must be finite";
        if (!normalizedRotationValid(pose.free.rotation))
            return "free pose rotation must be a normalized quaternion";
        return {};
    }
    return "invalid placement mode";
}

bool validKey(std::string_view key) {
    return !key.empty() && key.size() <= PlacedMaxKeyBytes &&
           key.find('\0') == std::string_view::npos;
}

bool validPart(std::string_view part) {
    return part.size() <= PlacedMaxPartBytes &&
           part.find('\0') == std::string_view::npos;
}

std::string constructionError(const ConstructionSite& site) {
    if (!std::isfinite(site.work_completed) || site.work_completed < 0)
        return "construction work must be finite and non-negative";
    if (site.delivered.size() > PlacedMaxDelivered)
        return "too many delivered materials";
    for (const DeliveredMaterial& material : site.delivered) {
        if (!validKey(material.definition))
            return "delivered material has an invalid definition key";
        if (material.count == 0) return "delivered count must be positive";
    }
    return {};
}

WorldAabb transformedBounds(const items::LocalBounds& local,
                            const Vec3d& origin, const Rotation& rotation) {
    const auto corners = items::item_json::boxCorners(local);
    WorldAabb result;
    result.min = {std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity()};
    result.max = {-std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity()};
    for (const Vec3d& corner : corners) {
        const Vec3d world = origin + rotatePoint(rotation, corner);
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

items::LocalCell rotateCell(const items::LocalCell& cell, uint8_t yaw) {
    switch (yaw & 3) {
        case 1:
            return {cell.z, cell.y, -cell.x};
        case 2:
            return {-cell.x, cell.y, -cell.z};
        case 3:
            return {-cell.z, cell.y, cell.x};
        default:
            return cell;
    }
}

bool closeRotation(const Rotation& a, const Rotation& b) {
    const auto close = [](double x, double y) {
        return std::abs(x - y) <= GridAlignEpsilon;
    };
    const auto opposite = [](double x, double y) {
        return std::abs(x + y) <= GridAlignEpsilon;
    };
    return (close(a.x, b.x) && close(a.y, b.y) && close(a.z, b.z) &&
            close(a.w, b.w)) ||
           (opposite(a.x, b.x) && opposite(a.y, b.y) && opposite(a.z, b.z) &&
            opposite(a.w, b.w));
}

std::optional<uint8_t> alignedYaw(const Rotation& rotation) {
    for (uint8_t yaw = 0; yaw < 4; ++yaw)
        if (closeRotation(rotation, yawRotation(yaw))) return yaw;
    return std::nullopt;
}

bool integerAligned(double value) {
    return std::abs(value - std::round(value)) <= GridAlignEpsilon;
}

std::optional<SnappedPose> gridSnappedPose(const Pose& pose) {
    if (pose.mode == items::PlacementMode::Snapped) {
        if (pose.snapped.halfSteps) return std::nullopt;
        return pose.snapped;
    }
    const FreePose& free = pose.free;
    const auto yaw = alignedYaw(free.rotation);
    if (!yaw) return std::nullopt;
    if (!integerAligned(free.position.x) || !integerAligned(free.position.y) ||
        !integerAligned(free.position.z))
        return std::nullopt;
    SnappedPose snapped;
    snapped.x = int64_t(std::llround(free.position.x));
    snapped.y = int64_t(std::llround(free.position.y));
    snapped.z = int64_t(std::llround(free.position.z));
    snapped.yaw = *yaw;
    return snapped;
}

}  // namespace

FreePose resolvedPose(const Pose& pose) {
    if (pose.mode == items::PlacementMode::Free) return pose.free;
    return {pose.snapped.origin(), yawRotation(pose.snapped.yaw)};
}

Rotation yawRotation(uint8_t yaw) {
    const double angle = double(yaw & 3) * Pi * 0.5;
    return {0.0, std::sin(angle * 0.5), 0.0, std::cos(angle * 0.5)};
}

Rotation normalizedRotation(Rotation rotation) {
    const double length =
        std::sqrt(rotation.x * rotation.x + rotation.y * rotation.y +
                  rotation.z * rotation.z + rotation.w * rotation.w);
    if (!(length > 1e-12)) return {};
    rotation.x /= length;
    rotation.y /= length;
    rotation.z /= length;
    rotation.w /= length;
    return rotation;
}

bool finiteRotation(const Rotation& rotation) {
    return std::isfinite(rotation.x) && std::isfinite(rotation.y) &&
           std::isfinite(rotation.z) && std::isfinite(rotation.w);
}

bool normalizedRotationValid(const Rotation& rotation, double epsilon) {
    if (!finiteRotation(rotation)) return false;
    const double length =
        std::sqrt(rotation.x * rotation.x + rotation.y * rotation.y +
                  rotation.z * rotation.z + rotation.w * rotation.w);
    return std::abs(length - 1.0) <= epsilon;
}

Vec3d rotatePoint(const Rotation& rotation, const Vec3d& point) {
    // v' = v + w * t + q.xyz x t, with t = 2 * (q.xyz x v).
    const double tx = 2.0 * (rotation.y * point.z - rotation.z * point.y);
    const double ty = 2.0 * (rotation.z * point.x - rotation.x * point.z);
    const double tz = 2.0 * (rotation.x * point.y - rotation.y * point.x);
    return {
        point.x + rotation.w * tx + rotation.y * tz - rotation.z * ty,
        point.y + rotation.w * ty + rotation.z * tx - rotation.x * tz,
        point.z + rotation.w * tz + rotation.x * ty - rotation.y * tx,
    };
}

std::vector<WorldCell> fullCellWorldCells(
    const items::PlaceableDefinition& definition, const Pose& pose,
    const WorldWrap& wrap) {
    std::vector<WorldCell> cells;
    if (definition.full_cells.empty()) return cells;
    const auto snapped = gridSnappedPose(pose);
    if (!snapped) return cells;
    cells.reserve(definition.full_cells.size());
    for (const items::LocalCell& cell : definition.full_cells) {
        const items::LocalCell rotated = rotateCell(cell, snapped->yaw);
        cells.push_back({wrap.wrapTile(snapped->x + rotated.x),
                         snapped->y + rotated.y,
                         wrap.wrapTileZ(snapped->z + rotated.z)});
    }
    std::sort(cells.begin(), cells.end(),
              [](const WorldCell& a, const WorldCell& b) {
                  return std::tie(a.x, a.y, a.z) < std::tie(b.x, b.y, b.z);
              });
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
    return cells;
}

std::string validatePlacedItemSnapshot(const PlacedItemSnapshot& snapshot) {
    if (snapshot.next_placed_id == 0)
        return "next placed id counter must be non-zero";
    if (snapshot.revision == 0) return "revision must be non-zero";

    std::unordered_set<PlacedItemId> ids;
    std::unordered_map<PlacedItemId, const PlacedItemRecord*> byId;
    for (const PlacedItemRecord& record : snapshot.records) {
        if (record.id == 0) return "placed item id must be non-zero";
        if (!ids.insert(record.id).second) return "duplicate placed item id";
        byId.emplace(record.id, &record);
        if (!validKey(record.definition))
            return "placed item definition key is missing or too long";
        if (record.phase == ConstructionPhase::Complete && record.item == 0)
            return "a completed placed item needs a unique item id";
        if (record.revision == 0)
            return "placed item revision must be non-zero";
        if (record.support == record.id || record.composite == record.id)
            return "a placed item cannot link to itself";
        if (!validPart(record.support_part) ||
            !validPart(record.composite_part))
            return "placed item link part name is invalid";
        if ((record.composite == 0) != record.composite_part.empty())
            return "a composite link needs both a parent id and a part name";
        const std::string poseFailure = poseError(record.pose);
        if (!poseFailure.empty()) return poseFailure;
        const std::string constructionFailure =
            constructionError(record.construction);
        if (!constructionFailure.empty()) return constructionFailure;
    }

    for (const PlacedItemRecord& record : snapshot.records) {
        if (record.support != 0 && !ids.contains(record.support))
            return "placed item names a missing supporter";
        if (record.composite != 0) {
            const auto target = byId.find(record.composite);
            if (target == byId.end())
                return "placed item names a missing composite";
            if (target->second->composite != 0)
                return "a composite part cannot itself be a group anchor";
        }
    }

    // Support is a single-parent graph. A cycle has no valid resolution order
    // for support loss and would keep every member attached forever. Walk each
    // chain once: 1 marks the current path, 2 a finished chain.
    std::unordered_map<PlacedItemId, PlacedItemId> support;
    for (const PlacedItemRecord& record : snapshot.records)
        support.emplace(record.id, record.support);
    std::unordered_map<PlacedItemId, uint8_t> state;
    for (const PlacedItemRecord& record : snapshot.records) {
        std::vector<PlacedItemId> path;
        PlacedItemId current = record.id;
        while (current != 0) {
            const auto found = state.find(current);
            if (found != state.end()) {
                if (found->second == 1)
                    return "placed item support graph contains a cycle";
                break;
            }
            state[current] = 1;
            path.push_back(current);
            const auto next = support.find(current);
            current = next == support.end() ? 0 : next->second;
        }
        for (PlacedItemId id : path) state[id] = 2;
    }
    return {};
}

PlacedItemStore::PlacedItemStore(const items::ItemRegistry* registry)
    : registry_(registry) {}

void PlacedItemStore::advanceRevision() {
    if (revision_ != std::numeric_limits<uint64_t>::max()) ++revision_;
    if (revision_ == 0) revision_ = 1;
}

void PlacedItemStore::bumpRevision(PlacedItemRecord& record) {
    advanceRevision();
    record.revision = revision_;
}

void PlacedItemStore::setRegistry(const items::ItemRegistry* registry) {
    if (registry_ == registry) return;
    registry_ = registry;
    for (auto& [id, record] : records_) bumpRevision(record);
    rebuildIndex();
}

void PlacedItemStore::setWorldWrap(WorldWrap wrap) {
    if (wrap.tiles == wrap_.tiles && wrap.depth == wrap_.depth) return;
    wrap_ = wrap;
    for (auto& [id, record] : records_) {
        canonicalize(record.pose);
        bumpRevision(record);
    }
    rebuildIndex();
}

void PlacedItemStore::canonicalize(Pose& pose) const {
    if (pose.mode == items::PlacementMode::Snapped) {
        pose.snapped.x = wrap_.wrapTile(pose.snapped.x);
        pose.snapped.z = wrap_.wrapTileZ(pose.snapped.z);
    } else {
        pose.free.position.x = wrap_.wrapX(pose.free.position.x);
        pose.free.position.z = wrap_.wrapZ(pose.free.position.z);
    }
}

bool PlacedItemStore::validatePose(const Pose& pose, std::string* error) const {
    const std::string failure = poseError(pose);
    if (!failure.empty()) {
        fail(error, failure);
        return false;
    }
    return true;
}

const items::PlaceableDefinition* PlacedItemStore::placeable(
    const PlacedItemRecord& record) const {
    if (!registry_) return nullptr;
    const items::ItemDefinition* definition =
        registry_->find(record.definition);
    if (!definition || !definition->valid || !definition->placeable)
        return nullptr;
    return &*definition->placeable;
}

std::optional<items::LocalBounds> PlacedItemStore::localBounds(
    const PlacedItemRecord& record) const {
    const items::PlaceableDefinition* definition = placeable(record);
    if (!definition || !definition->bounds) return std::nullopt;
    return *definition->bounds;
}

std::optional<WorldAabb> PlacedItemStore::worldBounds(
    const PlacedItemRecord& record) const {
    const auto local = localBounds(record);
    if (!local) return std::nullopt;
    const auto pose = resolvedPose(record.pose);
    return transformedBounds(*local, pose.position, pose.rotation);
}

std::optional<WorldAabb> PlacedItemStore::worldBounds(PlacedItemId id) const {
    const auto found = bounds_.find(id);
    if (found == bounds_.end()) return std::nullopt;
    return found->second;
}

PlacedItemId PlacedItemStore::create(PlacedItemInit init, std::string* error) {
    if (error) error->clear();
    if (!validKey(init.definition)) {
        fail(error, "placed item needs a definition key");
        return 0;
    }
    const items::ItemDefinition* definition =
        registry_ ? registry_->find(init.definition) : nullptr;
    if (!definition || !definition->valid || !definition->placeable) {
        fail(error, "cannot place an unknown or invalid item definition");
        return 0;
    }
    if (!definition->placeable->bounds) {
        fail(error, "item bounds are not resolved; import its model first");
        return 0;
    }
    if (init.phase == ConstructionPhase::Complete && init.item == 0) {
        fail(error, "a completed placed item needs a unique item id");
        return 0;
    }
    if (!validatePose(init.pose, error)) return 0;
    const std::string constructionFailure =
        constructionError(init.construction);
    if (!constructionFailure.empty()) {
        fail(error, constructionFailure);
        return 0;
    }
    if (init.support == 0 ? !init.support_part.empty()
                          : !records_.contains(init.support)) {
        fail(error, "support reference is invalid");
        return 0;
    }
    if (init.composite == 0 ? !init.composite_part.empty()
                            : init.composite_part.empty() ||
                                  !records_.contains(init.composite)) {
        fail(error, "composite reference is invalid");
        return 0;
    }
    if (init.composite != 0 &&
        records_.find(init.composite)->second.composite != 0) {
        fail(error, "a composite part cannot itself be a group anchor");
        return 0;
    }
    canonicalize(init.pose);

    PlacedItemRecord record;
    record.id = next_placed_id_;
    while (record.id == 0 || records_.contains(record.id)) {
        if (next_placed_id_ == std::numeric_limits<PlacedItemId>::max()) {
            fail(error, "placed item id space is exhausted");
            return 0;
        }
        ++next_placed_id_;
        record.id = next_placed_id_;
    }
    if (next_placed_id_ != std::numeric_limits<PlacedItemId>::max())
        ++next_placed_id_;
    record.item = init.item;
    record.definition = std::move(init.definition);
    record.pose = init.pose;
    record.owner = init.owner;
    record.phase = init.phase;
    record.construction = std::move(init.construction);
    record.support = init.support;
    record.support_part = std::move(init.support_part);
    record.composite = init.composite;
    record.composite_part = std::move(init.composite_part);
    bumpRevision(record);

    const PlacedItemId id = record.id;
    records_.emplace(id, std::move(record));
    reindex(id);
    rebuildRecordView();
    return id;
}

void PlacedItemStore::clearDanglingLinks(PlacedItemId removed) {
    for (auto& [id, record] : records_) {
        if (record.support == removed) {
            record.support = 0;
            record.support_part.clear();
            bumpRevision(record);
        }
        if (record.composite == removed) {
            record.composite = 0;
            record.composite_part.clear();
            bumpRevision(record);
        }
    }
}

bool PlacedItemStore::remove(PlacedItemId id) {
    const auto found = records_.find(id);
    if (found == records_.end()) return false;
    dropIndex(id);
    records_.erase(found);
    clearDanglingLinks(id);
    advanceRevision();
    rebuildRecordView();
    return true;
}

bool PlacedItemStore::updatePose(PlacedItemId id, const Pose& pose,
                                 std::string* error) {
    if (error) error->clear();
    const auto found = records_.find(id);
    if (found == records_.end()) {
        fail(error, "placed item does not exist");
        return false;
    }
    if (!validatePose(pose, error)) return false;
    if (!localBounds(found->second)) {
        fail(error, "placed item bounds are not resolved");
        return false;
    }
    Pose canonical = pose;
    canonicalize(canonical);
    dropIndex(id);
    found->second.pose = canonical;
    reindex(id);
    bumpRevision(found->second);
    return true;
}

bool PlacedItemStore::setConstructionPhase(PlacedItemId id,
                                           ConstructionPhase phase,
                                           std::string* error) {
    if (error) error->clear();
    const auto found = records_.find(id);
    if (found == records_.end()) {
        fail(error, "placed item does not exist");
        return false;
    }
    if (phase == ConstructionPhase::Complete && found->second.item == 0) {
        fail(error, "a completed placed item needs a unique item id");
        return false;
    }
    found->second.phase = phase;
    bumpRevision(found->second);
    return true;
}

bool PlacedItemStore::setConstructionSite(PlacedItemId id,
                                          ConstructionSite site,
                                          std::string* error) {
    if (error) error->clear();
    const auto found = records_.find(id);
    if (found == records_.end()) {
        fail(error, "placed item does not exist");
        return false;
    }
    const std::string failure = constructionError(site);
    if (!failure.empty()) {
        fail(error, failure);
        return false;
    }
    found->second.construction = std::move(site);
    bumpRevision(found->second);
    return true;
}

bool PlacedItemStore::assignItem(PlacedItemId id, items::ItemId item,
                                 std::string* error) {
    if (error) error->clear();
    const auto found = records_.find(id);
    if (found == records_.end()) {
        fail(error, "placed item does not exist");
        return false;
    }
    if (item == 0) {
        fail(error, "a completed placed item needs a unique item id");
        return false;
    }
    if (found->second.item != 0 && found->second.item != item) {
        fail(error, "placed item already owns a unique item");
        return false;
    }
    found->second.item = item;
    bumpRevision(found->second);
    return true;
}

bool PlacedItemStore::setLinks(PlacedItemId id, PlacedItemId support,
                               std::string support_part, PlacedItemId composite,
                               std::string composite_part, std::string* error) {
    if (error) error->clear();
    const auto found = records_.find(id);
    if (found == records_.end()) {
        fail(error, "placed item does not exist");
        return false;
    }
    if (support == id || composite == id) {
        fail(error, "a placed item cannot link to itself");
        return false;
    }
    if (support != 0 && !records_.contains(support)) {
        fail(error, "support reference is invalid");
        return false;
    }
    if (composite != 0 && !records_.contains(composite)) {
        fail(error, "composite reference is invalid");
        return false;
    }
    if (composite != 0 && records_.find(composite)->second.composite != 0) {
        fail(error, "a composite part cannot itself be a group anchor");
        return false;
    }
    if (!validPart(support_part) || !validPart(composite_part)) {
        fail(error, "link part name is invalid");
        return false;
    }
    if ((composite == 0) != composite_part.empty()) {
        fail(error, "a composite link needs both a parent id and a part name");
        return false;
    }
    if (support != 0) {
        PlacedItemId current = support;
        std::size_t guard = 0;
        while (current != 0 && guard <= records_.size()) {
            if (current == id) {
                fail(error, "support attachment would create a cycle");
                return false;
            }
            const auto next = records_.find(current);
            if (next == records_.end()) break;
            current = next->second.support;
            ++guard;
        }
        if (current != 0 && guard > records_.size()) {
            fail(error, "support graph already contains a cycle");
            return false;
        }
    }
    found->second.support = support;
    found->second.support_part = std::move(support_part);
    found->second.composite = composite;
    found->second.composite_part = std::move(composite_part);
    bumpRevision(found->second);
    return true;
}

const PlacedItemRecord* PlacedItemStore::find(PlacedItemId id) const {
    const auto found = records_.find(id);
    return found == records_.end() ? nullptr : &found->second;
}

PlacedItemRecord* PlacedItemStore::find(PlacedItemId id) {
    const auto found = records_.find(id);
    return found == records_.end() ? nullptr : &found->second;
}

std::vector<PlacedChunk> PlacedItemStore::coveredChunks(PlacedItemId id) const {
    const auto found = coverage_.find(id);
    if (found == coverage_.end()) return {};
    return found->second;
}

void PlacedItemStore::dropIndex(PlacedItemId id) {
    const auto covered = coverage_.find(id);
    if (covered != coverage_.end()) {
        for (const PlacedChunk& chunk : covered->second) {
            const auto bucket = chunks_.find(chunk);
            if (bucket == chunks_.end()) continue;
            bucket->second.erase(id);
            if (bucket->second.empty()) chunks_.erase(bucket);
        }
        coverage_.erase(covered);
    }
    bounds_.erase(id);
}

void PlacedItemStore::reindex(PlacedItemId id) {
    const auto found = records_.find(id);
    if (found == records_.end()) return;
    const auto bounds = worldBounds(found->second);
    if (!bounds) return;
    bounds_[id] = *bounds;

    constexpr double size = double(WorldWrap::ChunkSize);
    constexpr double edge = 1e-9;
    const int64_t minX = int64_t(std::floor(bounds->min.x / size));
    const int64_t maxX = int64_t(std::floor((bounds->max.x - edge) / size));
    const int64_t minY = int64_t(std::floor(bounds->min.y / size));
    const int64_t maxY = int64_t(std::floor((bounds->max.y - edge) / size));
    const int64_t minZ = int64_t(std::floor(bounds->min.z / size));
    const int64_t maxZ = int64_t(std::floor((bounds->max.z - edge) / size));

    std::vector<PlacedChunk> covered;
    covered.reserve(
        std::size_t((maxX - minX + 1) * (maxY - minY + 1) * (maxZ - minZ + 1)));
    for (int64_t x = minX; x <= maxX; ++x) {
        for (int64_t y = minY; y <= maxY; ++y) {
            for (int64_t z = minZ; z <= maxZ; ++z) {
                const auto chunk =
                    PlacedChunk{int32_t(wrap_.wrapChunk(x)), int32_t(y),
                                int32_t(wrap_.wrapChunkZ(z))};
                if (std::find(covered.begin(), covered.end(), chunk) !=
                    covered.end())
                    continue;
                covered.push_back(chunk);
                chunks_[chunk].insert(id);
            }
        }
    }
    coverage_[id] = std::move(covered);
}

void PlacedItemStore::rebuildIndex() {
    chunks_.clear();
    bounds_.clear();
    coverage_.clear();
    for (const auto& [id, record] : records_) reindex(id);
    rebuildRecordView();
}

void PlacedItemStore::rebuildRecordView() {
    recordView_.clear();
    recordView_.reserve(records_.size());
    for (const auto& [id, record] : records_) recordView_.push_back(&record);
}

std::vector<PlacedItemId> PlacedItemStore::query(const WorldAabb& area) const {
    std::set<PlacedItemId> candidates;

    constexpr double size = double(WorldWrap::ChunkSize);
    constexpr double edge = 1e-9;
    const int64_t minX = int64_t(std::floor(area.min.x / size));
    const int64_t maxX = int64_t(std::floor((area.max.x - edge) / size));
    const int64_t minY = int64_t(std::floor(area.min.y / size));
    const int64_t maxY = int64_t(std::floor((area.max.y - edge) / size));
    const int64_t minZ = int64_t(std::floor(area.min.z / size));
    const int64_t maxZ = int64_t(std::floor((area.max.z - edge) / size));
    const int64_t countX = maxX - minX + 1;
    const int64_t countY = maxY - minY + 1;
    const int64_t countZ = maxZ - minZ + 1;
    const bool large =
        countX <= 0 || countY <= 0 || countZ <= 0 || countX > MaxQueryChunks ||
        countY > MaxQueryChunks || countZ > MaxQueryChunks ||
        countX * countY > MaxQueryChunks || countX * countZ > MaxQueryChunks ||
        countY * countZ > MaxQueryChunks ||
        countX * countY * countZ > MaxQueryChunks;
    if (large) {
        for (const auto& [id, bounds] : bounds_) candidates.insert(id);
    } else {
        for (int64_t x = minX; x <= maxX; ++x) {
            for (int64_t y = minY; y <= maxY; ++y) {
                for (int64_t z = minZ; z <= maxZ; ++z) {
                    const PlacedChunk chunk{int32_t(wrap_.wrapChunk(x)),
                                            int32_t(y),
                                            int32_t(wrap_.wrapChunkZ(z))};
                    const auto bucket = chunks_.find(chunk);
                    if (bucket == chunks_.end()) continue;
                    candidates.insert(bucket->second.begin(),
                                      bucket->second.end());
                }
            }
        }
    }

    const Vec3d center = area.center();
    std::vector<PlacedItemId> result;
    result.reserve(candidates.size());
    for (PlacedItemId id : candidates) {
        const auto found = bounds_.find(id);
        if (found == bounds_.end()) continue;
        const WorldAabb& bounds = found->second;
        const Vec3d boundsCenter = bounds.center();
        const double shiftX =
            center.x + wrap_.deltaX(boundsCenter.x, center.x) - boundsCenter.x;
        const double shiftZ =
            center.z + wrap_.deltaZ(boundsCenter.z, center.z) - boundsCenter.z;
        WorldAabb image = bounds;
        image.min.x += shiftX;
        image.max.x += shiftX;
        image.min.z += shiftZ;
        image.max.z += shiftZ;
        if (overlaps(image, area)) result.push_back(id);
    }
    return result;
}

std::vector<PlacedItemId> PlacedItemStore::queryChunk(PlacedChunk chunk) const {
    return queryChunk(chunk.x, chunk.y, chunk.z);
}

std::vector<PlacedItemId> PlacedItemStore::queryChunk(int64_t chunkX,
                                                      int64_t chunkY,
                                                      int64_t chunkZ) const {
    constexpr double size = double(WorldWrap::ChunkSize);
    const int64_t x = wrap_.wrapChunk(chunkX);
    const int64_t z = wrap_.wrapChunkZ(chunkZ);
    const WorldAabb area{
        {double(x) * size, double(chunkY) * size, double(z) * size},
        {double(x + 1) * size, double(chunkY + 1) * size,
         double(z + 1) * size}};
    return query(area);
}

std::vector<PlacedItemId> PlacedItemStore::queryColumn(int64_t chunkX,
                                                       int64_t chunkZ) const {
    constexpr double size = double(WorldWrap::ChunkSize);
    const int64_t x = wrap_.wrapChunk(chunkX);
    const int64_t z = wrap_.wrapChunkZ(chunkZ);
    const WorldAabb area{{double(x) * size, -1.0e12, double(z) * size},
                         {double(x + 1) * size, 1.0e12, double(z + 1) * size}};
    return query(area);
}

std::vector<PlacedItemId> PlacedItemStore::queryRegion(
    PlacedChunk region) const {
    return queryRegion(region.x, region.z);
}

std::vector<PlacedItemId> PlacedItemStore::queryRegion(int64_t regionX,
                                                       int64_t regionZ) const {
    constexpr double size = double(WorldWrap::RegionSize);
    const int64_t x = wrap_.wrapRegion(regionX);
    const int64_t z = wrap_.wrapRegionZ(regionZ);
    const WorldAabb area{{double(x) * size, -1.0e12, double(z) * size},
                         {double(x + 1) * size, 1.0e12, double(z + 1) * size}};
    return query(area);
}

Residency PlacedItemStore::residencyFor(
    std::span<const PlacedChunk> chunks) const {
    std::set<PlacedItemId> candidates;
    for (const PlacedChunk& chunk : chunks) {
        const PlacedChunk canonical{int32_t(wrap_.wrapChunk(chunk.x)), chunk.y,
                                    int32_t(wrap_.wrapChunkZ(chunk.z))};
        const auto bucket = chunks_.find(canonical);
        if (bucket == chunks_.end()) continue;
        candidates.insert(bucket->second.begin(), bucket->second.end());
    }

    Residency result;
    for (PlacedItemId id : candidates) {
        const auto bounds = bounds_.find(id);
        if (bounds == bounds_.end()) continue;
        result.presentation.push_back(id);
        const PlacedItemRecord* record = find(id);
        if (!record || !record->active()) continue;
        result.collision.push_back(id);
        const items::PlaceableDefinition* definition = placeable(*record);
        if (definition && !definition->full_cells.empty())
            result.full_cells.push_back(id);
    }
    return result;
}

FullCellSnapshot PlacedItemStore::fullCellSnapshot() const {
    std::map<WorldCell, PlacedItemId> occupancy;
    for (const auto& [id, record] : records_) {
        if (!record.active()) continue;
        const items::PlaceableDefinition* definition = placeable(record);
        if (!definition || definition->full_cells.empty()) continue;
        for (const WorldCell& world :
             fullCellWorldCells(*definition, record.pose, wrap_)) {
            occupancy.emplace(world, id);
        }
    }

    FullCellSnapshot snapshot;
    snapshot.revision = revision_;
    snapshot.cells.reserve(occupancy.size());
    for (const auto& [cell, owner] : occupancy)
        snapshot.cells.push_back({cell, owner});
    return snapshot;
}

PlacedItemSnapshot PlacedItemStore::snapshot() const {
    PlacedItemSnapshot snapshot;
    snapshot.next_placed_id = next_placed_id_;
    snapshot.revision = revision_;
    snapshot.records.reserve(records_.size());
    for (const auto& [id, record] : records_)
        snapshot.records.push_back(record);
    return snapshot;
}

void PlacedItemStore::restore(const PlacedItemSnapshot& snapshot) {
    const std::string error = validatePlacedItemSnapshot(snapshot);
    if (!error.empty()) throw SerializationError("PLAC: " + error);

    std::map<PlacedItemId, PlacedItemRecord> records;
    PlacedItemId maxId = 0;
    uint64_t maxRevision = 0;
    for (PlacedItemRecord record : snapshot.records) {
        canonicalize(record.pose);
        maxId = std::max(maxId, record.id);
        maxRevision = std::max(maxRevision, record.revision);
        records.emplace(record.id, std::move(record));
    }

    records_.swap(records);
    next_placed_id_ = maxId == std::numeric_limits<PlacedItemId>::max()
                          ? maxId
                          : std::max(snapshot.next_placed_id, maxId + 1);
    revision_ = std::max(snapshot.revision, maxRevision);
    if (revision_ == 0) revision_ = 1;
    rebuildIndex();
}

void PlacedItemStore::clear() {
    records_.clear();
    bounds_.clear();
    coverage_.clear();
    chunks_.clear();
    recordView_.clear();
    next_placed_id_ = 1;
    revision_ = 1;
}

}  // namespace anym::placeables
