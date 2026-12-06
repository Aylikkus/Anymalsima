#include "world/placeables/loose_drop_physics.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "world/placeables/item_collider.hpp"

namespace anym::placeables {
namespace {

constexpr double RestLinearSpeed = 0.05;
constexpr double RestAngularSpeed = 0.10;

double length(const physics::Vec3& value) {
    return std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
}

std::vector<physics::SubShape> bodyShapes(
    const items::ItemDefinition& definition) {
    std::vector<physics::SubShape> shapes;
    if (!definition.placeable) return shapes;
    const items::PlaceableDefinition& placeable = *definition.placeable;

    shapes.reserve(placeable.collision.size());
    for (const items::CollisionPart& part : placeable.collision) {
        const std::vector<Vec3d> points = collisionPartPoints(part);
        if (points.size() < 4) continue;
        std::vector<physics::Vec3> hull;
        hull.reserve(points.size());
        for (const Vec3d& point : points)
            hull.emplace_back(point.x, point.y, point.z);
        physics::SubShape sub;
        sub.shape = physics::Shape::hull(std::move(hull));
        shapes.push_back(std::move(sub));
    }
    if (!shapes.empty() || !placeable.bounds) return shapes;

    const items::LocalBounds& bounds = *placeable.bounds;
    physics::SubShape sub;
    sub.shape =
        physics::Shape::box({bounds.extentX() * 0.5, bounds.extentY() * 0.5,
                             bounds.extentZ() * 0.5});
    sub.local.position = {(bounds.min.x + bounds.max.x) * 0.5,
                          (bounds.min.y + bounds.max.y) * 0.5,
                          (bounds.min.z + bounds.max.z) * 0.5};
    shapes.push_back(std::move(sub));
    return shapes;
}

double radiusTiles(int radiusChunks) {
    return double(std::max(0, radiusChunks)) * double(WorldWrap::ChunkSize);
}

}  // namespace

LooseDropBodies::~LooseDropBodies() { clear(); }

void LooseDropBodies::refresh(physics::World& world,
                              const LooseDropStore& drops,
                              const items::ItemStore& items,
                              physics::Vec3 center, int radiusChunks) {
    refresh(world, drops, items, std::span{&center, std::size_t(1)},
            radiusChunks);
}

void LooseDropBodies::refresh(physics::World& world,
                              const LooseDropStore& drops,
                              const items::ItemStore& items,
                              std::span<const physics::Vec3> centers,
                              int radiusChunks) {
    if (world_ && world_ != &world) clear();
    world_ = &world;

    const WorldWrap wrap = drops.worldWrap();
    const double radius = radiusTiles(radiusChunks);
    std::map<ImageKey, Vec3d> wanted;
    for (const physics::Vec3& center : centers) {
        const WorldAabb area{
            {center.x - radius, center.y - radius, center.z - radius},
            {center.x + radius, center.y + radius, center.z + radius}};
        const Vec3d reference{center.x, center.y, center.z};
        for (LooseDropId id : drops.query(area)) {
            const LooseDrop* drop = drops.find(id);
            if (!drop || drop->phase != LooseDropPhase::Falling) continue;
            const std::optional<WorldAabb> bounds = drops.worldBounds(*drop);
            if (!bounds) continue;

            const Vec3d boundsCenter = bounds->center();
            const double shiftX =
                wrap.tiles > 0
                    ? reference.x + wrap.deltaX(boundsCenter.x, reference.x) -
                          boundsCenter.x
                    : 0.0;
            const double shiftZ =
                wrap.depth > 0
                    ? reference.z + wrap.deltaZ(boundsCenter.z, reference.z) -
                          boundsCenter.z
                    : 0.0;
            ImageKey key;
            key.id = id;
            key.imageX =
                wrap.tiles > 0
                    ? int64_t(std::llround(shiftX / double(wrap.tiles)))
                    : 0;
            key.imageZ =
                wrap.depth > 0
                    ? int64_t(std::llround(shiftZ / double(wrap.depth)))
                    : 0;
            wanted.emplace(key, Vec3d{shiftX, 0.0, shiftZ});
        }
    }

    for (auto it = entries_.begin(); it != entries_.end();) {
        if (wanted.contains(it->first))
            ++it;
        else
            it = removeEntry(it);
    }

    for (const auto& [key, shift] : wanted) {
        const LooseDrop* drop = drops.find(key.id);
        if (!drop || drop->phase != LooseDropPhase::Falling) continue;
        const auto existing = entries_.find(key);
        if (existing != entries_.end() &&
            existing->second.revision == drop->revision)
            continue;
        if (existing != entries_.end()) removeEntry(existing);

        const items::ItemDefinition* definition = items.definition(drop->item);
        if (!definition || !definition->valid) continue;
        std::vector<physics::SubShape> shapes = bodyShapes(*definition);
        if (shapes.empty()) continue;

        physics::BodySettings body;
        body.type = physics::BodyType::Dynamic;
        body.shapes = std::move(shapes);
        body.pose.position = {
            drop->pose.position.x + shift.x,
            drop->pose.position.y + shift.y,
            drop->pose.position.z + shift.z,
        };
        body.pose.rotation = {drop->pose.rotation.x, drop->pose.rotation.y,
                              drop->pose.rotation.z, drop->pose.rotation.w};
        body.mass = std::max(0.05, items.itemMass(drop->item));
        body.friction = 0.55;
        body.restitution = 0.05;
        body.linearCast = true;
        const uint32_t id = world.addBody(body);
        if (id == 0) continue;
        if (length({drop->linear_velocity.x, drop->linear_velocity.y,
                    drop->linear_velocity.z}) > 0.0)
            world.setLinearVelocity(
                id, {drop->linear_velocity.x, drop->linear_velocity.y,
                     drop->linear_velocity.z});
        if (length({drop->angular_velocity.x, drop->angular_velocity.y,
                    drop->angular_velocity.z}) > 0.0)
            world.setAngularVelocity(
                id, {drop->angular_velocity.x, drop->angular_velocity.y,
                     drop->angular_velocity.z});

        Entry entry;
        entry.body = id;
        entry.revision = drop->revision;
        entry.shift = shift;
        entries_.emplace(key, entry);
    }
}

std::vector<DropSettle> LooseDropBodies::takeSettled(
    const LooseDropStore& drops, int quietSteps) {
    std::vector<DropSettle> result;
    if (!world_) return result;
    const int threshold = std::max(1, quietSteps);
    for (auto it = entries_.begin(); it != entries_.end();) {
        Entry& entry = it->second;
        if (!world_->hasBody(entry.body)) {
            it = entries_.erase(it);
            continue;
        }
        const LooseDrop* drop = drops.find(it->first.id);
        if (!drop || drop->phase != LooseDropPhase::Falling) {
            it = removeEntry(it);
            continue;
        }

        const physics::Vec3 linear = world_->linearVelocity(entry.body);
        const physics::Vec3 angular = world_->angularVelocity(entry.body);
        const bool slow = length(linear) < RestLinearSpeed &&
                          length(angular) < RestAngularSpeed;
        if (slow || world_->isSleeping(entry.body))
            ++entry.quietSteps;
        else
            entry.quietSteps = 0;

        if (entry.quietSteps < threshold) {
            ++it;
            continue;
        }

        const physics::Pose pose = world_->pose(entry.body);
        DropSettle settled;
        settled.id = it->first.id;
        settled.pose.position = {
            pose.position.x - entry.shift.x,
            pose.position.y - entry.shift.y,
            pose.position.z - entry.shift.z,
        };
        settled.pose.rotation =
            normalizedRotation({pose.rotation.x, pose.rotation.y,
                                pose.rotation.z, pose.rotation.w});
        result.push_back(settled);
        it = removeEntry(it);
    }
    return result;
}

void LooseDropBodies::clear() {
    for (const auto& [key, entry] : entries_)
        if (world_) world_->removeBody(entry.body);
    entries_.clear();
    world_ = nullptr;
}

bool LooseDropBodies::hasBody(LooseDropId id) const {
    return std::any_of(
        entries_.begin(), entries_.end(),
        [id](const auto& entry) { return entry.first.id == id; });
}

std::map<LooseDropBodies::ImageKey, LooseDropBodies::Entry>::iterator
LooseDropBodies::removeEntry(std::map<ImageKey, Entry>::iterator entry) {
    if (world_) world_->removeBody(entry->second.body);
    return entries_.erase(entry);
}

}  // namespace anym::placeables
