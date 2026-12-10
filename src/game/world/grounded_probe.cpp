#include "world/grounded_probe.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "physics/physics.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/physics/voxel_collision.hpp"
#include "world/placeables/placed_item_collision.hpp"
#include "world/placeables/placed_item_store.hpp"

struct GroundedProbe::Impl {
    std::unique_ptr<physics::World> world;
    std::unique_ptr<physics::World::Character> character;
    std::unique_ptr<VoxelCollision> colliders;
    std::unique_ptr<anym::placeables::PlacedItemCollision> items;
    const anym::placeables::PlacedItemStore* itemStore = nullptr;
    int itemRadiusChunks = 2;
    ChunkManager* chunks = nullptr;
    Vec3d position;
    double accumulator = 0;
};

namespace {

physics::CharacterSettings characterSettings() {
    physics::CharacterSettings settings;
    settings.halfWidth = GroundedProbe::Radius;
    settings.height = GroundedProbe::Height - .02;
    settings.maxSlopeAngleDegrees = 55;
    settings.characterPadding = .01;
    settings.collisionTolerance = .0005;
    settings.predictiveDistance = .02;
    return settings;
}

std::vector<physics::SubShape> boxShape() {
    return {physics::SubShape{
        physics::Shape::box({GroundedProbe::Radius, GroundedProbe::Height * .5,
                             GroundedProbe::Radius}),
        {}}};
}

}  // namespace

GroundedProbe::GroundedProbe() : impl(std::make_unique<Impl>()) {}

GroundedProbe::~GroundedProbe() = default;

GroundedProbe::GroundedProbe(const GroundedProbe& other) : GroundedProbe() {
    *this = other;
}

GroundedProbe& GroundedProbe::operator=(const GroundedProbe& other) {
    if (this == &other) return *this;
    impl = std::make_unique<Impl>();
    if (!other.impl || !other.impl->character || !other.impl->chunks)
        return *this;
    impl->chunks = other.impl->chunks;
    impl->position = other.feetD();
    impl->itemStore = other.impl->itemStore;
    impl->itemRadiusChunks = other.impl->itemRadiusChunks;
    const auto feet = other.impl->character->feet();
    impl->world = std::make_unique<physics::World>();
    impl->world->setGravity({0, -GroundedProbe::Gravity, 0});
    impl->colliders = std::make_unique<VoxelCollision>(*impl->chunks);
    impl->colliders->refresh(
        *impl->world, {feet.x, feet.y + GroundedProbe::Height * .5, feet.z}, 3);
    impl->items = std::make_unique<anym::placeables::PlacedItemCollision>();
    if (impl->itemStore)
        impl->items->refresh(
            *impl->world, *impl->itemStore,
            {feet.x, feet.y + GroundedProbe::Height * .5, feet.z},
            impl->itemRadiusChunks);
    impl->character = impl->world->createCharacter(characterSettings(), feet);
    impl->world->refreshCharacter(*impl->character);
    return *this;
}

GroundedProbe::GroundedProbe(GroundedProbe&&) noexcept = default;
GroundedProbe& GroundedProbe::operator=(GroundedProbe&&) noexcept = default;

std::optional<GroundedProbe> GroundedProbe::spawn(ChunkManager& chunks,
                                                  Vec3d from) {
    GroundedProbe probe;
    probe.impl->chunks = &chunks;
    probe.impl->world = std::make_unique<physics::World>();
    probe.impl->world->setGravity({0, -GroundedProbe::Gravity, 0});
    probe.impl->colliders = std::make_unique<VoxelCollision>(chunks);
    probe.impl->colliders->refresh(*probe.impl->world, {from.x, from.y, from.z},
                                   4);

    const auto shape = boxShape();
    const physics::Pose start{
        {from.x, from.y + GroundedProbe::Height * .5, from.z}, {}};
    const auto hit =
        probe.impl->world->castShape(shape, start, {0, -1, 0}, 128);
    if (!hit || !hit->hit) return std::nullopt;
    const double floor = hit->point.y;
    const double x = from.x;
    const double z = from.z;
    probe.impl->position = {x, floor, z};
    probe.impl->character =
        probe.impl->world->createCharacter(characterSettings(), {x, floor, z});
    // Settle the feet onto the exact support and build contacts.
    probe.impl->world->updateCharacter(*probe.impl->character, {}, 1.0 / 60.0,
                                       GroundedProbe::Gravity,
                                       GroundedProbe::TerminalSpeed);
    probe.impl->position = probe.feetD();
    return probe;
}

Vec3d GroundedProbe::feetD() const {
    if (!impl->character)
        return {double(impl->position.x), double(impl->position.y),
                double(impl->position.z)};
    const auto value = impl->character->feet();
    // A sphere camera and probe live in one signed unwrapped chart. Rebasing
    // is a deliberate topology transform, never an independent X/Z wrap.
    if (impl->chunks->topology().isSphere()) return {value.x, value.y, value.z};
    const auto wrap = impl->chunks->wrap();
    return {wrap.wrapX(value.x), value.y, wrap.wrapZ(value.z)};
}

Vec3 GroundedProbe::feet() const { return feetD().toVec3(); }

bool GroundedProbe::grounded() const {
    return impl->character && impl->character->supported();
}

void GroundedProbe::setPlacedItems(
    const anym::placeables::PlacedItemStore* store, int radiusChunks) {
    if (!impl) return;
    impl->itemStore = store;
    impl->itemRadiusChunks = radiusChunks;
    if (!store) {
        if (impl->items) impl->items->clear();
        return;
    }
    // Step 8 adds oriented placed-item bodies. Keep the half-migrated Torus
    // image path out of a sphere physics world until then.
    if (!impl->world || impl->chunks->topology().isSphere()) return;
    if (!impl->items)
        impl->items = std::make_unique<anym::placeables::PlacedItemCollision>();
    const auto feet = impl->character
                          ? impl->character->feet()
                          : physics::Vec3{impl->position.x, impl->position.y,
                                          impl->position.z};
    impl->items->refresh(*impl->world, *store,
                         {feet.x, feet.y + GroundedProbe::Height * .5, feet.z},
                         radiusChunks);
    if (impl->character) impl->world->refreshCharacter(*impl->character);
}

bool GroundedProbe::rebase(ChunkManager& chunks, float& yaw) {
    if (!impl->character || !impl->world || !impl->colliders) return false;
    const auto topology = chunks.topology();
    if (!topology.isSphere() || !topology.enabled()) return false;
    const auto feet = impl->character->feet();
    const SurfaceTransform image = topology.blockTransform(
        int64_t(std::floor(feet.x)), int64_t(std::floor(feet.z)));
    const UnwrappedSurfacePoint canonical =
        image.inverse().point(feet.x, feet.z);
    if (std::abs(canonical.x - feet.x) < 1e-9 &&
        std::abs(canonical.z - feet.z) < 1e-9)
        return false;

    const physics::Vec3 next{canonical.x, feet.y, canonical.z};
    const physics::Vec3 nextCenter{next.x, next.y + Height * .5, next.z};
    // Build the target frame before moving. The old signed image's bodies are
    // removed by the same window update, so the character never stands on
    // stale colliders in the new chart frame.
    impl->colliders->refresh(*impl->world, nextCenter, 2);
    bool ready = true;
    for (double x : {-double(Radius), double(Radius)})
        for (double z : {-double(Radius), double(Radius)})
            for (double y : {-.02, double(Height) - .02})
                ready &= impl->colliders->readyAt(
                    {next.x + x, next.y + y, next.z + z});
    if (!ready) {
        // Keep the original frame; the caller may retry after streaming.
        impl->colliders->refresh(*impl->world,
                                 {feet.x, feet.y + Height * .5, feet.z}, 2);
        impl->world->refreshCharacter(*impl->character);
        return false;
    }

    impl->character->setFeet(next, true);
    impl->position = {next.x, next.y, next.z};
    impl->world->refreshCharacter(*impl->character);
    yaw = float(topology.yawToCanonical(yaw, image.turn));
    return true;
}

void GroundedProbe::update(ChunkManager&, Vec2 velocity, float dt) {
    if (!impl->character || dt <= 0) return;
    constexpr double step = 1.0 / 60.0;
    impl->accumulator = std::min(.25, impl->accumulator + dt);
    const auto feet = impl->character->feet();
    const auto revision = impl->colliders->revision();
    const auto itemRevision =
        impl->items ? impl->items->revision() : uint64_t(0);
    impl->colliders->refresh(*impl->world,
                             {feet.x, feet.y + Height * .5, feet.z}, 2);
    if (impl->itemStore && !impl->chunks->topology().isSphere()) {
        if (!impl->items)
            impl->items =
                std::make_unique<anym::placeables::PlacedItemCollision>();
        impl->items->refresh(*impl->world, *impl->itemStore,
                             {feet.x, feet.y + Height * .5, feet.z},
                             impl->itemRadiusChunks);
    }
    if (revision != impl->colliders->revision() ||
        itemRevision != (impl->items ? impl->items->revision() : uint64_t(0)))
        impl->world->refreshCharacter(*impl->character);
    const physics::Vec3 horizontal{double(velocity.x), 0, double(velocity.y)};
    while (impl->accumulator + 1e-9 >= step) {
        const auto current = impl->character->feet();
        auto next = current + horizontal * step;
        next.y -= step * std::min(double(TerminalSpeed),
                                  std::max(0., -impl->character->velocity().y) +
                                      Gravity * step);
        bool ready = true;
        for (double x : {-double(Radius), double(Radius)})
            for (double z : {-double(Radius), double(Radius)})
                for (double y : {-.02, double(Height) - .02})
                    ready &=
                        impl->colliders->readyAt(next + physics::Vec3{x, y, z});
        if (!ready) {
            impl->accumulator = 0;
            break;
        }
        impl->world->updateCharacter(*impl->character, horizontal, step,
                                     Gravity, TerminalSpeed);
        impl->accumulator -= step;
    }
    impl->position = this->feetD();
}
