#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// A small, game-owned face on Jolt Physics. The rest of the game never
// includes a Jolt header; everything here uses metres, Y up and double
// precision positions so a fall can cross a large wrapped world without
// losing precision around the origin.
namespace physics {

struct Vec3 {
    double x = 0, y = 0, z = 0;

    Vec3() = default;
    Vec3(double x, double y, double z) : x(x), y(y), z(z) {}

    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(double s) const { return {x * s, y * s, z * s}; }
    Vec3 operator/(double s) const { return {x / s, y / s, z / s}; }
    Vec3& operator+=(const Vec3& o) {
        x += o.x;
        y += o.y;
        z += o.z;
        return *this;
    }
    bool operator==(const Vec3&) const = default;

    double length() const;
    Vec3 normalized() const;
    double dot(const Vec3& o) const { return x * o.x + y * o.y + z * o.z; }
    Vec3 cross(const Vec3& o) const {
        return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
    }
};

// Quaternion in (x, y, z, w) order.
struct Quat {
    double x = 0, y = 0, z = 0, w = 1;

    Quat() = default;
    Quat(double x, double y, double z, double w) : x(x), y(y), z(z), w(w) {}

    static Quat identity() { return {}; }
    static Quat axisAngle(Vec3 axis, double radians);
    Quat normalized() const;
    Vec3 rotate(Vec3 v) const;
    Quat operator*(const Quat& o) const;
    bool operator==(const Quat&) const = default;
};

struct Pose {
    Vec3 position;
    Quat rotation;

    bool operator==(const Pose&) const = default;
};

// A convex shape description. Convex hulls use their points directly; the
// voxel adapter turns each convex cell part into one hull.
struct Shape {
    enum class Kind { Box, Sphere, ConvexHull };

    Kind kind = Kind::Box;
    Vec3 halfExtents{0.5, 0.5, 0.5};
    double radius = 0.5;
    std::vector<Vec3> points;

    static Shape box(Vec3 halfExtents);
    static Shape sphere(double radius);
    static Shape hull(std::vector<Vec3> points);
    bool operator==(const Shape&) const = default;
};

struct SubShape {
    Shape shape;
    Pose local;
};

enum class BodyType { Static, Dynamic, Kinematic };

struct BodySettings {
    BodyType type = BodyType::Static;
    // One shape is a simple body; more than one becomes a static compound.
    std::vector<SubShape> shapes;
    Pose pose;
    double mass = 1;
    double friction = .5;
    double restitution = 0;
    bool linearCast = false;
    bool allowSleep = true;
    // Stable game identity copied into every contact, independent of the
    // Jolt body id.
    uint64_t userData = 0;
};

struct ContactEvent {
    uint64_t bodyA = 0;  // stable user data
    uint64_t bodyB = 0;
    Pose poseA;
    Pose poseB;
    Vec3 pointA, pointB;
    Vec3 normal;  // from body B toward body A
    // Velocity of A relative to B at the contact point, including angular
    // motion. `closingSpeed` is the component along -normal (positive when
    // the bodies approach).
    Vec3 relativeVelocity;
    double closingSpeed = 0;
    double effectiveMass = 0;  // inverse normal response at the contact point
    double separation = 0;     // positive when the contact points are apart
    bool persisted = false;
};

struct RayHit {
    bool hit = false;
    double distance = 0;
    Vec3 point;
    Vec3 normal;
    uint64_t userData = 0;
};

struct ShapeCastHit {
    bool hit = false;
    double fraction = 1;
    Vec3 point;
    Vec3 normal;
    uint64_t userData = 0;
};

struct CharacterSettings {
    // Square footprint like the developer walk probe.
    double halfWidth = .25;
    double height = 1.7;
    double mass = 70;
    double maxSlopeAngleDegrees = 55;
    double characterPadding = .02;
    double collisionTolerance = .001;
    double predictiveDistance = .05;
};

enum class StepResult { Ok, CapacityExceeded, Failed };

// A self-contained Jolt system. Each gameplay world owns one; registration of
// the allocator, factory and types happens once per process.
class World {
   public:
    World();
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    void setGravity(Vec3 value);
    Vec3 gravity() const { return gravity_; }

    uint32_t addBody(const BodySettings& settings);
    void removeBody(uint32_t id);
    void setBodyEnabled(uint32_t id, bool enabled);
    bool hasBody(uint32_t id) const;
    void clearBodies();

    Pose pose(uint32_t id) const;
    void setPose(uint32_t id, const Pose& pose, bool activate = true);
    Vec3 linearVelocity(uint32_t id) const;
    Vec3 angularVelocity(uint32_t id) const;
    void setLinearVelocity(uint32_t id, Vec3 value, bool activate = true);
    void setAngularVelocity(uint32_t id, Vec3 value, bool activate = true);
    double mass(uint32_t id) const;
    bool isActive(uint32_t id) const;
    bool isSleeping(uint32_t id) const;
    void wake(uint32_t id);
    void sleep(uint32_t id);

    // Adds `steps` fixed substeps of at most maxSubstep seconds. Contacts
    // are copied on the calling thread and drained with takeContacts().
    StepResult step(double dt, int maxSubsteps = 4, double maxSubstep = .02);
    void setContactCallback(std::function<void(const ContactEvent&)> fn);
    std::vector<ContactEvent> takeContacts();

    std::optional<RayHit> castRay(Vec3 origin, Vec3 direction,
                                  double maxDistance) const;
    std::optional<ShapeCastHit> castShape(const std::vector<SubShape>& shape,
                                          const Pose& pose, Vec3 direction,
                                          double maxDistance) const;

    // Physics body id of the character's optional inner body is not exposed;
    // characters are driven explicitly between system steps.
    class Character;
    std::unique_ptr<Character> createCharacter(const CharacterSettings&,
                                               Vec3 feet);
    // Rebuild contacts after a teleport or a world wrap so grounded state and
    // floor following use the new position immediately.
    void refreshCharacter(Character& character);
    void updateCharacter(Character& character, Vec3 desiredHorizontalVelocity,
                         double dt, double gravity, double terminalSpeed);

    std::string lastError() const { return lastError_; }

    // Test/diagnostic access: number of Jolt bodies, active bodies.
    uint32_t bodyCount() const;
    uint32_t activeBodyCount() const;

   private:
    friend class Character;
    struct Impl;
    std::unique_ptr<Impl> impl;
    Vec3 gravity_{0, -9.81, 0};
    std::string lastError_;
};

// A JPH::CharacterVirtual wrapper driven by the game. `position()` is the
// centre of the feet, matching GroundedProbe's convention.
class World::Character {
   public:
    ~Character();
    Character(const Character&) = delete;
    Character& operator=(const Character&) = delete;

    Vec3 feet() const;
    // Teleport the feet. `preserveVerticalSpeed` keeps the current fall speed
    // for a chart rebase; contacts still have to be refreshed by the caller.
    void setFeet(Vec3 value, bool preserveVerticalSpeed = false);
    Vec3 velocity() const;
    bool grounded() const;
    bool supported() const;
    Vec3 groundNormal() const;

   private:
    friend class World;
    Character();
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// Registers Jolt once, before any World exists, and releases it after the
// last World is destroyed. Safe to call repeatedly. The process owns the
// registration for its whole lifetime; explicit release is for tests that
// need deterministic teardown.
void initialize();
void shutdown();

}  // namespace physics
