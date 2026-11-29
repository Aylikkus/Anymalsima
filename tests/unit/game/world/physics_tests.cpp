#include <cmath>

#include "physics/physics.hpp"
#include "test.hpp"

namespace {

void near(double actual, double expected, double tolerance, const char* what) {
    EQUAL(std::abs(actual - expected) <= tolerance, true,
          std::string(what) + ": expected " + std::to_string(expected) +
              ", actual " + std::to_string(actual));
}

physics::BodySettings staticBox(physics::Vec3 half, physics::Vec3 position) {
    physics::BodySettings body;
    body.type = physics::BodyType::Static;
    body.shapes = {physics::SubShape{physics::Shape::box(half), {}}};
    body.pose.position = position;
    return body;
}

physics::BodySettings dynamicBox(physics::Vec3 half, physics::Vec3 position,
                                 double mass) {
    physics::BodySettings body;
    body.type = physics::BodyType::Dynamic;
    body.shapes = {physics::SubShape{physics::Shape::box(half), {}}};
    body.pose.position = position;
    body.mass = mass;
    body.linearCast = true;
    return body;
}

}  // namespace

// Step 1 checkpoint: a gameplay world owns the Jolt system. Drop a box onto a
// floor, verify its resting height, destroy the world, and repeat in the same
// process. Registration of Jolt's types must survive both cycles.
TEST(physics_box_drop_restart) {
    for (int run = 0; run < 2; ++run) {
        physics::World world;
        const uint32_t floor =
            world.addBody(staticBox({2, .5, 2}, {0, -.5, 0}));
        const uint32_t box =
            world.addBody(dynamicBox({.5, .5, .5}, {0, 4, 0}, 2.0));
        CHECK(floor != 0);
        CHECK(box != 0);
        EQUAL(world.bodyCount(), 2u, "both bodies exist");

        for (int step = 0; step < 300; ++step)
            EQUAL(int(world.step(1.0 / 60.0)), int(physics::StepResult::Ok),
                  "step succeeds");

        const auto pose = world.pose(box);
        near(pose.position.y, .5, .03, "box rests on the floor");
        near(pose.position.x, 0, .02, "box does not drift horizontally");
        near(pose.position.z, 0, .02, "box does not drift horizontally");
        const auto velocity = world.linearVelocity(box);
        CHECK(velocity.length() < .05);
        CHECK(world.isSleeping(box) || velocity.length() < .02);
    }
}

TEST(physics_contact_records_and_layers) {
    physics::World world;
    world.addBody(staticBox({2, .5, 2}, {0, -.5, 0}));
    auto falling = dynamicBox({.5, .5, .5}, {0, 2, 0}, 1.0);
    falling.userData = 42;
    const uint32_t box = world.addBody(falling);
    CHECK(box != 0);

    for (int step = 0; step < 120; ++step) world.step(1.0 / 60.0);
    const auto contacts = world.takeContacts();
    CHECK(!contacts.empty());
    bool sawBox = false;
    double strongest = 0;
    for (const auto& contact : contacts) {
        if (contact.bodyA == 42 || contact.bodyB == 42) sawBox = true;
        strongest = std::max(strongest, contact.closingSpeed);
        CHECK(std::isfinite(contact.closingSpeed));
        CHECK(std::isfinite(contact.normal.length()));
    }
    CHECK(sawBox);
    CHECK(strongest > .1);
    CHECK(world.takeContacts().empty());
}

TEST(physics_releases_collider_slots) {
    physics::World world;
    const auto settings = staticBox({1, .02, 1}, {0, 0, 0});
    for (int i = 0; i < 3000; ++i) {
        const auto body = world.addBody(settings);
        CHECK(body != 0);
        world.removeBody(body);
    }
    EQUAL(world.bodyCount(), 0u, "removed colliders release the Jolt bodies");
}
