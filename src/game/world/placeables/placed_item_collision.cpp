#include "world/placeables/placed_item_collision.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "world/placeables/item_collider.hpp"

namespace anym::placeables {
namespace {

physics::Pose bodyPose(const PlacedItemImage& image) {
    physics::Pose pose;
    pose.position = {image.pose.position.x, image.pose.position.y,
                     image.pose.position.z};
    const Rotation& rotation = image.pose.rotation;
    pose.rotation = {rotation.x, rotation.y, rotation.z, rotation.w};
    return pose;
}

std::vector<physics::SubShape> bodyShapes(
    const items::PlaceableDefinition& definition) {
    std::vector<physics::SubShape> shapes;
    shapes.reserve(definition.collision.size());
    for (const items::CollisionPart& part : definition.collision) {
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
    return shapes;
}

double radiusTiles(int radiusChunks) {
    return double(std::max(0, radiusChunks)) * double(WorldWrap::ChunkSize);
}

}  // namespace

PlacedItemCollision::~PlacedItemCollision() { clear(); }

void PlacedItemCollision::refresh(physics::World& world,
                                  const PlacedItemStore& store,
                                  physics::Vec3 center, int radiusChunks) {
    refresh(world, store, std::span{&center, std::size_t(1)}, radiusChunks);
}

void PlacedItemCollision::refresh(physics::World& world,
                                  const PlacedItemStore& store,
                                  std::span<const physics::Vec3> centers,
                                  int radiusChunks) {
    if (world_ && world_ != &world) clear();
    world_ = &world;

    const double radius = radiusTiles(radiusChunks);
    std::map<ImageKey, PlacedItemImage> wanted;
    for (const physics::Vec3& center : centers) {
        const WorldAabb area{
            {center.x - radius, center.y - radius, center.z - radius},
            {center.x + radius, center.y + radius, center.z + radius}};
        for (const PlacedItemImage& image : store.images(area, false)) {
            const PlacedItemRecord* record = store.find(image.id);
            if (!record || !record->active()) continue;
            const items::PlaceableDefinition* definition =
                store.placeable(*record);
            if (!definition || definition->collision.empty()) continue;

            ImageKey key;
            key.id = image.id;
            key.imageX = int64_t(std::floor(image.pose.position.x));
            key.imageZ = int64_t(std::floor(image.pose.position.z));
            key.turn = image.turn;
            wanted.emplace(key, image);
        }
    }

    for (auto it = entries_.begin(); it != entries_.end();) {
        if (wanted.contains(it->first))
            ++it;
        else
            it = removeEntry(it);
    }

    for (const auto& [key, image] : wanted) {
        const PlacedItemRecord* record = store.find(key.id);
        if (!record || !record->active()) continue;
        const auto existing = entries_.find(key);
        if (existing != entries_.end() &&
            existing->second.revision == record->revision)
            continue;
        if (existing != entries_.end()) removeEntry(existing);

        const items::PlaceableDefinition* definition = store.placeable(*record);
        if (!definition || definition->collision.empty()) continue;
        std::vector<physics::SubShape> shapes = bodyShapes(*definition);
        if (shapes.empty()) continue;

        physics::BodySettings body;
        body.type = physics::BodyType::Static;
        body.shapes = std::move(shapes);
        body.pose = bodyPose(image);
        body.userData = ItemBodyFlag | (nextUserData_++ & (ItemBodyFlag - 1));
        body.friction = 0.5;
        const uint32_t id = world.addBody(body);
        if (id == 0) continue;

        Entry entry;
        entry.body = id;
        entry.userData = body.userData;
        entry.revision = record->revision;
        entries_.emplace(key, entry);
        byUserData_.emplace(entry.userData, key);
        ++revision_;
    }
}

void PlacedItemCollision::clear() {
    for (const auto& [key, entry] : entries_)
        if (world_) world_->removeBody(entry.body);
    if (!entries_.empty() || world_) ++revision_;
    entries_.clear();
    byUserData_.clear();
    world_ = nullptr;
}

std::optional<ItemBodyHit> PlacedItemCollision::resolve(
    uint64_t userData) const {
    if (!isItemBody(userData)) return std::nullopt;
    const auto found = byUserData_.find(userData);
    if (found == byUserData_.end()) return std::nullopt;
    const auto entry = entries_.find(found->second);
    if (entry == entries_.end()) return std::nullopt;
    return ItemBodyHit{entry->first.id, entry->second.revision};
}

std::map<PlacedItemCollision::ImageKey, PlacedItemCollision::Entry>::iterator
PlacedItemCollision::removeEntry(std::map<ImageKey, Entry>::iterator entry) {
    if (world_) world_->removeBody(entry->second.body);
    byUserData_.erase(entry->second.userData);
    const auto next = entries_.erase(entry);
    ++revision_;
    return next;
}

}  // namespace anym::placeables
