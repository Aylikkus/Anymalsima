#include "world/grounded_probe.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "physics/physics.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/physics/voxel_collision.hpp"

struct GroundedProbe::Impl {
    std::unique_ptr<physics::World> world;
    std::unique_ptr<physics::World::Character> character;
    std::unique_ptr<VoxelCollision> colliders;
    ChunkManager* chunks = nullptr;
    Vec3 position;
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
    impl->position = other.feet();
    impl->world = std::make_unique<physics::World>();
    impl->world->setGravity({0, -GroundedProbe::Gravity, 0});
    impl->colliders = std::make_unique<VoxelCollision>(*impl->chunks);
    impl->colliders->refresh(
        *impl->world,
        {double(impl->position.x),
         double(impl->position.y) + GroundedProbe::Height * .5,
         double(impl->position.z)},
        3);
    impl->character = impl->world->createCharacter(
        characterSettings(),
        {double(impl->position.x), double(impl->position.y),
         double(impl->position.z)});
    return *this;
}

GroundedProbe::GroundedProbe(GroundedProbe&&) noexcept = default;
GroundedProbe& GroundedProbe::operator=(GroundedProbe&&) noexcept = default;

std::optional<GroundedProbe> GroundedProbe::spawn(ChunkManager& chunks,
                                                  Vec3 from) {
    GroundedProbe probe;
    probe.impl->chunks = &chunks;
    probe.impl->world = std::make_unique<physics::World>();
    probe.impl->world->setGravity({0, -GroundedProbe::Gravity, 0});
    probe.impl->colliders = std::make_unique<VoxelCollision>(chunks);
    probe.impl->colliders->refresh(
        *probe.impl->world, {double(from.x), double(from.y), double(from.z)},
        4);
    if (!probe.impl->colliders->built()) return std::nullopt;

    const auto shape = boxShape();
    const physics::Pose start{
        {double(from.x), double(from.y) + GroundedProbe::Height * .5,
         double(from.z)},
        {}};
    const auto hit =
        probe.impl->world->castShape(shape, start, {0, -1, 0}, 128);
    if (!hit || !hit->hit) return std::nullopt;
    const double floor = hit->point.y;
    const auto wrap = chunks.wrap();
    const double x = wrap.wrapX(double(from.x));
    const double z = wrap.wrapsZ() ? wrap.wrapZ(double(from.z)) : from.z;
    probe.impl->position = {float(x), float(floor), float(z)};
    probe.impl->character =
        probe.impl->world->createCharacter(characterSettings(), {x, floor, z});
    // Settle the feet onto the exact support and build contacts.
    probe.impl->world->updateCharacter(*probe.impl->character, {}, 1.0 / 60.0,
                                       GroundedProbe::Gravity,
                                       GroundedProbe::TerminalSpeed);
    probe.impl->position = probe.feet();
    return probe;
}

Vec3 GroundedProbe::feet() const {
    if (!impl->character) return impl->position;
    const auto value = impl->character->feet();
    return {float(value.x), float(value.y), float(value.z)};
}

bool GroundedProbe::grounded() const {
    return impl->character && impl->character->supported();
}

void GroundedProbe::update(ChunkManager& chunks, Vec2 velocity, float dt) {
    if (!impl->character || dt <= 0) return;
    dt = std::clamp(dt, 0.f, .25f);
    auto feet = impl->character->feet();
    const auto before = feet;
    const bool wasSupported = impl->character->supported();
    impl->colliders->refresh(*impl->world,
                             {feet.x, feet.y + Height * .5, feet.z}, 3);
    const physics::Vec3 horizontal{double(velocity.x), 0, double(velocity.y)};
    impl->world->updateCharacter(*impl->character, horizontal, dt,
                                 GroundedProbe::Gravity,
                                 GroundedProbe::TerminalSpeed);
    auto next = impl->character->feet();
    const auto wrap = chunks.wrap();
    const double wrappedX = wrap.wrapX(next.x);
    const double wrappedZ = wrap.wrapsZ() ? wrap.wrapZ(next.z) : next.z;
    if (std::abs(wrappedX - next.x) > 1e-9 ||
        std::abs(wrappedZ - next.z) > 1e-9) {
        next.x = wrappedX;
        next.z = wrappedZ;
        impl->character->setFeet(next);
        impl->world->updateCharacter(*impl->character, {}, 1.0 / 60.0,
                                     GroundedProbe::Gravity,
                                     GroundedProbe::TerminalSpeed);
        next = impl->character->feet();
    }
    // A collider can be missing for a slab that is still loading or being
    // rebuilt. Never let that turn into a fall through the world: hold the
    // last supported pose until the slab arrives. A real fall into a loaded
    // (or empty) slab is still allowed.
    if (wasSupported && !impl->character->supported()) {
        const auto wrapCheck = chunks.wrap();
        const TilePos below{
            int(std::floor(next.x)), int(std::floor(next.y)) - 1,
            wrapCheck.wrapsZ() ? int(wrapCheck.wrapZ(std::floor(next.z)))
                               : int(std::floor(next.z))};
        if (!impl->colliders->hasBodyFor(below)) {
            next = before;
            impl->character->setFeet(next);
            impl->world->refreshCharacter(*impl->character);
        }
    }
    impl->position = {float(next.x), float(next.y), float(next.z)};
}
