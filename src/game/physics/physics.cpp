#include "physics/physics.hpp"

// clang-format off
// Jolt.h must be included before every other Jolt header.
#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Math/Math.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>
// clang-format on

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "core/profiling.hpp"

JPH_SUPPRESS_WARNINGS

namespace physics {
namespace {

namespace J = JPH;
using JVec = JPH::Vec3;
using RVec = JPH::RVec3;
using JQuat = JPH::Quat;

constexpr JPH::ObjectLayer NonMovingLayer = 0;
constexpr JPH::ObjectLayer MovingLayer = 1;
constexpr JPH::ObjectLayer NumLayers = 2;

constexpr JPH::BroadPhaseLayer NonMovingBroadPhase(0);
constexpr JPH::BroadPhaseLayer MovingBroadPhase(1);
constexpr uint NumBroadPhaseLayers = 2;

class BroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
   public:
    BroadPhaseLayers() {
        mapping[NonMovingLayer] = NonMovingBroadPhase;
        mapping[MovingLayer] = MovingBroadPhase;
    }
    uint GetNumBroadPhaseLayers() const override { return NumBroadPhaseLayers; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(
        JPH::ObjectLayer layer) const override {
        return mapping[layer];
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(
        JPH::BroadPhaseLayer layer) const override {
        return layer == NonMovingBroadPhase ? "NON_MOVING" : "MOVING";
    }
#endif

   private:
    JPH::BroadPhaseLayer mapping[NumLayers];
};

class ObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
   public:
    bool ShouldCollide(JPH::ObjectLayer layer,
                       JPH::BroadPhaseLayer broadPhase) const override {
        return layer == NonMovingLayer ? broadPhase == MovingBroadPhase : true;
    }
};

class PairFilter final : public JPH::ObjectLayerPairFilter {
   public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return a == MovingLayer || b == MovingLayer;
    }
};

RVec toR(const Vec3& v) { return RVec(v.x, v.y, v.z); }
JVec toV(const Vec3& v) { return JVec(float(v.x), float(v.y), float(v.z)); }
Vec3 fromV(const Vec3& v) { return v; }
Vec3 fromV(const JVec& v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
Vec3 fromR(const RVec& v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
Quat fromQ(const JQuat& q) { return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()}; }
JQuat toQ(const Quat& q) {
    JQuat value(float(q.x), float(q.y), float(q.z), float(q.w));
    value = value.Normalized();
    return value;
}

JPH::RefConst<JPH::Shape> makeShape(const Shape& shape) {
    switch (shape.kind) {
        case Shape::Kind::Box:
            return new JPH::BoxShape(JVec(float(shape.halfExtents.x),
                                          float(shape.halfExtents.y),
                                          float(shape.halfExtents.z)));
        case Shape::Kind::Sphere:
            return new JPH::SphereShape(float(shape.radius));
        case Shape::Kind::ConvexHull: {
            JPH::Array<JVec> points;
            points.reserve(shape.points.size());
            for (const auto& p : shape.points)
                points.push_back(JVec(float(p.x), float(p.y), float(p.z)));
            JPH::ConvexHullShapeSettings settings(points);
            auto result = settings.Create();
            if (result.HasError()) return nullptr;
            return result.Get();
        }
    }
    return nullptr;
}

JPH::RefConst<JPH::Shape> makeBodyShape(const BodySettings& body) {
    if (body.shapes.empty()) return nullptr;
    if (body.shapes.size() == 1 && body.shapes.front().local == Pose{}) {
        return makeShape(body.shapes.front().shape);
    }
    JPH::StaticCompoundShapeSettings settings;
    for (const auto& part : body.shapes) {
        auto shape = makeShape(part.shape);
        if (!shape) return nullptr;
        settings.AddShape(toV(part.local.position), toQ(part.local.rotation),
                          shape);
    }
    auto result = settings.Create();
    if (result.HasError()) return nullptr;
    return result.Get();
}

class Listener final : public JPH::ContactListener {
   public:
    explicit Listener(std::vector<ContactEvent>* out) : events(out) {}

    void OnContactAdded(const JPH::Body& a, const JPH::Body& b,
                        const JPH::ContactManifold& manifold,
                        JPH::ContactSettings&) override {
        record(a, b, manifold, false);
    }
    void OnContactPersisted(const JPH::Body& a, const JPH::Body& b,
                            const JPH::ContactManifold& manifold,
                            JPH::ContactSettings&) override {
        record(a, b, manifold, true);
    }

    std::mutex mutex;

   private:
    void record(const JPH::Body& a, const JPH::Body& b,
                const JPH::ContactManifold& manifold, bool persisted) {
        const Vec3 velocityA = fromV(a.GetLinearVelocity());
        const Vec3 velocityB = fromV(b.GetLinearVelocity());
        const Vec3 angularA = fromV(a.GetAngularVelocity());
        const Vec3 angularB = fromV(b.GetAngularVelocity());
        const Pose poseA{fromR(a.GetPosition()), fromQ(a.GetRotation())};
        const Pose poseB{fromR(b.GetPosition()), fromQ(b.GetRotation())};
        // Jolt's manifold normal moves body 2 out of body 1. Every call has
        // body 1 as the lower id, so flip it and treat it as B -> A.
        const Vec3 normal = fromV(-manifold.mWorldSpaceNormal);
        const Vec3 comA = fromR(a.GetCenterOfMassPosition());
        const Vec3 comB = fromR(b.GetCenterOfMassPosition());
        const auto inverseMass = [&](const JPH::Body& body, Vec3 radius) {
            if (!body.IsDynamic()) return 0.0;
            const auto torque = toV(radius.cross(normal));
            return double(body.GetMotionProperties()->GetInverseMass()) +
                   double(torque.Dot(
                       body.GetInverseInertia().Multiply3x3(torque)));
        };
        for (uint i = 0; i < manifold.mRelativeContactPointsOn1.size(); ++i) {
            const Vec3 pointA = fromR(manifold.GetWorldSpaceContactPointOn1(i));
            const Vec3 pointB = fromR(manifold.GetWorldSpaceContactPointOn2(i));
            const Vec3 radiusA = pointA - comA;
            const Vec3 radiusB = pointB - comB;
            const Vec3 atA = velocityA + angularA.cross(radiusA);
            const Vec3 atB = velocityB + angularB.cross(radiusB);
            const Vec3 relative = atA - atB;
            ContactEvent event;
            event.bodyA = a.GetUserData();
            event.bodyB = b.GetUserData();
            event.poseA = poseA;
            event.poseB = poseB;
            event.pointA = pointA;
            event.pointB = pointB;
            event.normal = normal;
            event.relativeVelocity = relative;
            event.closingSpeed = -relative.dot(normal);
            event.separation = (event.pointA - event.pointB).dot(normal);
            event.persisted = persisted;
            if (!persisted && event.closingSpeed > 0) {
                const double response =
                    inverseMass(a, radiusA) + inverseMass(b, radiusB);
                if (response > 0) event.effectiveMass = 1 / response;
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (events->size() < 8192) events->push_back(event);
            }
        }
    }

    std::vector<ContactEvent>* events;
};

std::mutex registrationMutex;
int registrationCount = 0;

}  // namespace

double Vec3::length() const { return std::sqrt(dot(*this)); }

Vec3 Vec3::normalized() const {
    const double l = length();
    return l > 1e-12 ? *this / l : Vec3{0, 1, 0};
}

Quat Quat::axisAngle(Vec3 axis, double radians) {
    axis = axis.normalized();
    const double s = std::sin(radians * .5);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(radians * .5)};
}

Quat Quat::normalized() const {
    const double l = std::sqrt(x * x + y * y + z * z + w * w);
    return l > 1e-12 ? Quat{x / l, y / l, z / l, w / l} : Quat{};
}

Vec3 Quat::rotate(Vec3 v) const {
    const Vec3 q{x, y, z};
    const Vec3 t = q.cross(v) * 2.0;
    return v + t * w + q.cross(t);
}

Quat Quat::operator*(const Quat& o) const {
    return {w * o.x + x * o.w + y * o.z - z * o.y,
            w * o.y - x * o.z + y * o.w + z * o.x,
            w * o.z + x * o.y - y * o.x + z * o.w,
            w * o.w - x * o.x - y * o.y - z * o.z};
}

Shape Shape::box(Vec3 halfExtents) {
    Shape shape;
    shape.kind = Kind::Box;
    shape.halfExtents = halfExtents;
    return shape;
}

Shape Shape::sphere(double radius) {
    Shape shape;
    shape.kind = Kind::Sphere;
    shape.radius = radius;
    return shape;
}

Shape Shape::hull(std::vector<Vec3> points) {
    Shape shape;
    shape.kind = Kind::ConvexHull;
    shape.points = std::move(points);
    return shape;
}

void initialize() {
    std::lock_guard<std::mutex> lock(registrationMutex);
    if (registrationCount++ != 0) return;
    JPH::RegisterDefaultAllocator();
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();
}

void shutdown() {
    std::lock_guard<std::mutex> lock(registrationMutex);
    if (registrationCount == 0 || --registrationCount != 0) return;
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
}

struct World::Impl {
    Impl()
        : tempAllocator(16 * 1024 * 1024),
          jobSystem(4096),
          listener(&pendingContacts) {
        system.Init(2048, 0, 4096, 4096, broadPhase, objectVsBroadPhase,
                    pairFilter);
        system.SetContactListener(&listener);
        system.SetGravity(JVec(0, -9.81f, 0));
    }

    ~Impl() {
        system.SetContactListener(nullptr);
        JPH::BodyInterface& bodies = system.GetBodyInterface();
        std::vector<JPH::BodyID> remove;
        remove.reserve(handles.size());
        for (const auto& [handle, id] : handles) remove.push_back(id);
        for (const JPH::BodyID id : remove) {
            if (bodies.IsAdded(id)) bodies.RemoveBody(id);
            bodies.DestroyBody(id);
        }
        handles.clear();
    }

    JPH::BodyID* find(uint32_t handle) {
        const auto it = handles.find(handle);
        return it == handles.end() ? nullptr : &it->second;
    }
    const JPH::BodyID* find(uint32_t handle) const {
        const auto it = handles.find(handle);
        return it == handles.end() ? nullptr : &it->second;
    }

    BroadPhaseLayers broadPhase;
    ObjectVsBroadPhase objectVsBroadPhase;
    PairFilter pairFilter;
    JPH::TempAllocatorImpl tempAllocator;
    JPH::JobSystemSingleThreaded jobSystem;
    JPH::PhysicsSystem system;
    Listener listener;
    std::vector<ContactEvent> pendingContacts;
    std::unordered_map<uint32_t, JPH::BodyID> handles;
    uint32_t nextHandle = 1;
    double accumulator = 0;
    std::function<void(const ContactEvent&)> callback;
};

World::World() : impl(nullptr) {
    initialize();
    impl = std::make_unique<Impl>();
}

World::~World() {
    impl.reset();
    shutdown();
}

void World::setGravity(Vec3 value) {
    gravity_ = value;
    impl->system.SetGravity(toV(value));
}

uint32_t World::addBody(const BodySettings& settings) {
    auto shape = makeBodyShape(settings);
    if (!shape) {
        lastError_ = "invalid or empty body shape";
        return 0;
    }
    JPH::BodyCreationSettings body(
        shape, toR(settings.pose.position), toQ(settings.pose.rotation),
        settings.type == BodyType::Static      ? JPH::EMotionType::Static
        : settings.type == BodyType::Kinematic ? JPH::EMotionType::Kinematic
                                               : JPH::EMotionType::Dynamic,
        settings.type == BodyType::Static ? NonMovingLayer : MovingLayer);
    body.mFriction = float(settings.friction);
    body.mRestitution = float(settings.restitution);
    body.mUserData = settings.userData;
    body.mAllowSleeping = settings.allowSleep;
    if (settings.linearCast)
        body.mMotionQuality = JPH::EMotionQuality::LinearCast;
    if (settings.type != BodyType::Static) {
        body.mOverrideMassProperties =
            JPH::EOverrideMassProperties::CalculateInertia;
        body.mMassPropertiesOverride.mMass = float(settings.mass);
    }
    JPH::BodyInterface& bodies = impl->system.GetBodyInterface();
    JPH::Body* created = bodies.CreateBody(body);
    if (!created) {
        lastError_ = "Jolt could not create a body";
        return 0;
    }
    const JPH::BodyID id = created->GetID();
    bodies.AddBody(id, JPH::EActivation::Activate);
    const uint32_t handle = impl->nextHandle++;
    impl->handles[handle] = id;
    return handle;
}

void World::removeBody(uint32_t id) {
    auto* body = impl->find(id);
    if (!body) return;
    JPH::BodyInterface& bodies = impl->system.GetBodyInterface();
    if (bodies.IsAdded(*body)) bodies.RemoveBody(*body);
    bodies.DestroyBody(*body);
    impl->handles.erase(id);
}

void World::setBodyEnabled(uint32_t id, bool enabled) {
    auto* body = impl->find(id);
    if (!body) return;
    auto& bodies = impl->system.GetBodyInterface();
    if (bodies.IsAdded(*body) == enabled) return;
    if (enabled)
        bodies.AddBody(*body, JPH::EActivation::Activate);
    else
        bodies.RemoveBody(*body);
}

bool World::hasBody(uint32_t id) const { return impl->find(id) != nullptr; }

void World::clearBodies() {
    JPH::BodyInterface& bodies = impl->system.GetBodyInterface();
    for (const auto& [handle, id] : impl->handles) {
        if (bodies.IsAdded(id)) bodies.RemoveBody(id);
        bodies.DestroyBody(id);
    }
    impl->handles.clear();
    impl->pendingContacts.clear();
}

Pose World::pose(uint32_t id) const {
    const auto* body = impl->find(id);
    if (!body) return {};
    JPH::BodyLockRead lock(impl->system.GetBodyLockInterface(), *body);
    if (!lock.Succeeded()) return {};
    const JPH::Body& value = lock.GetBody();
    return {fromR(value.GetPosition()), fromQ(value.GetRotation())};
}

void World::setPose(uint32_t id, const Pose& pose, bool activate) {
    auto* body = impl->find(id);
    if (!body) return;
    impl->system.GetBodyInterface().SetPositionAndRotation(
        *body, toR(pose.position), toQ(pose.rotation),
        activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
}

Vec3 World::linearVelocity(uint32_t id) const {
    const auto* body = impl->find(id);
    if (!body) return {};
    JPH::BodyLockRead lock(impl->system.GetBodyLockInterface(), *body);
    return lock.Succeeded() ? fromV(lock.GetBody().GetLinearVelocity())
                            : Vec3{};
}

Vec3 World::angularVelocity(uint32_t id) const {
    const auto* body = impl->find(id);
    if (!body) return {};
    JPH::BodyLockRead lock(impl->system.GetBodyLockInterface(), *body);
    return lock.Succeeded() ? fromV(lock.GetBody().GetAngularVelocity())
                            : Vec3{};
}

void World::setLinearVelocity(uint32_t id, Vec3 value, bool activate) {
    auto* body = impl->find(id);
    if (!body) return;
    impl->system.GetBodyInterface().SetLinearVelocity(*body, toV(value));
    if (activate) impl->system.GetBodyInterface().ActivateBody(*body);
}

void World::setAngularVelocity(uint32_t id, Vec3 value, bool activate) {
    auto* body = impl->find(id);
    if (!body) return;
    impl->system.GetBodyInterface().SetAngularVelocity(*body, toV(value));
    if (activate) impl->system.GetBodyInterface().ActivateBody(*body);
}

double World::mass(uint32_t id) const {
    const auto* body = impl->find(id);
    if (!body) return 0;
    JPH::BodyLockRead lock(impl->system.GetBodyLockInterface(), *body);
    if (!lock.Succeeded()) return 0;
    const JPH::Body& value = lock.GetBody();
    return value.IsStatic() ? 0 : value.GetMotionProperties()->GetInverseMass();
}

bool World::isActive(uint32_t id) const {
    const auto* body = impl->find(id);
    if (!body) return false;
    JPH::BodyLockRead lock(impl->system.GetBodyLockInterface(), *body);
    return lock.Succeeded() && lock.GetBody().IsActive();
}

bool World::isSleeping(uint32_t id) const {
    const auto* body = impl->find(id);
    if (!body) return false;
    JPH::BodyLockRead lock(impl->system.GetBodyLockInterface(), *body);
    return lock.Succeeded() && !lock.GetBody().IsActive();
}

void World::wake(uint32_t id) {
    auto* body = impl->find(id);
    if (!body) return;
    impl->system.GetBodyInterface().ActivateBody(*body);
}

void World::sleep(uint32_t id) {
    if (const auto* body = impl->find(id))
        impl->system.GetBodyInterface().DeactivateBody(*body);
}

StepResult World::step(double dt, int maxSubsteps, double maxSubstep) {
    ANYM_PROFILE_ZONE_NAMED("Physics/Step bodies");
    if (dt <= 0) return StepResult::Ok;
    constexpr double fixed = 1.0 / 60.0;
    impl->accumulator += dt;
    int steps = 0;
    bool capacity = false;
    while (impl->accumulator + 1e-9 >= fixed && steps < maxSubsteps) {
        const double h = std::min({fixed, maxSubstep, impl->accumulator});
        const JPH::EPhysicsUpdateError error = impl->system.Update(
            float(h), 1, &impl->tempAllocator, &impl->jobSystem);
        if (error != JPH::EPhysicsUpdateError::None) {
            capacity = true;
            lastError_ = "Jolt capacity error: " +
                         std::to_string(static_cast<uint32_t>(error));
        }
        impl->accumulator -= h;
        ++steps;
    }
    // Bound catch-up work while retaining the remainder for the next frame.
    if (impl->accumulator > fixed * maxSubsteps)
        impl->accumulator = fixed * maxSubsteps;
    return capacity ? StepResult::CapacityExceeded : StepResult::Ok;
}

void World::setContactCallback(std::function<void(const ContactEvent&)> fn) {
    impl->callback = std::move(fn);
}

std::vector<ContactEvent> World::takeContacts() {
    std::lock_guard<std::mutex> lock(impl->listener.mutex);
    std::vector<ContactEvent> out = std::move(impl->pendingContacts);
    impl->pendingContacts.clear();
    return out;
}

std::optional<RayHit> World::castRay(Vec3 origin, Vec3 direction,
                                     double maxDistance) const {
    ANYM_PROFILE_ZONE_NAMED("Physics/Ray cast");
    if (maxDistance <= 0) return std::nullopt;
    const Vec3 normalized = direction.normalized();
    const JPH::RRayCast ray(toR(origin), toV(normalized * maxDistance));
    JPH::RayCastResult result;
    if (!impl->system.GetNarrowPhaseQuery().CastRay(ray, result))
        return std::nullopt;
    RayHit hit;
    hit.hit = true;
    hit.distance = result.mFraction * maxDistance;
    hit.point = origin + normalized * hit.distance;
    JPH::BodyLockRead lock(impl->system.GetBodyLockInterface(), result.mBodyID);
    if (lock.Succeeded()) {
        const JPH::Body& body = lock.GetBody();
        hit.normal = fromV(body.GetWorldSpaceSurfaceNormal(
            result.mSubShapeID2, ray.GetPointOnRay(result.mFraction)));
        hit.userData = body.GetUserData();
    }
    return hit;
}

std::optional<ShapeCastHit> World::castShape(const std::vector<SubShape>& shape,
                                             const Pose& pose, Vec3 direction,
                                             double maxDistance) const {
    BodySettings settings;
    settings.shapes = shape;
    auto joltShape = makeBodyShape(settings);
    if (!joltShape || maxDistance <= 0) return std::nullopt;
    const Vec3 normalized = direction.normalized();
    const JPH::RShapeCast cast(joltShape, JVec::sReplicate(1.0f),
                               JPH::RMat44::sRotationTranslation(
                                   toQ(pose.rotation), toR(pose.position)),
                               toV(normalized * maxDistance));
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    JPH::ShapeCastSettings castSettings;
    impl->system.GetNarrowPhaseQuery().CastShape(cast, castSettings,
                                                 toR(pose.position), collector);
    if (!collector.HadHit()) return std::nullopt;
    ShapeCastHit hit;
    hit.hit = true;
    hit.fraction = collector.mHit.mFraction;
    hit.point = pose.position + fromV(collector.mHit.mContactPointOn2);
    hit.normal = fromV(collector.mHit.mPenetrationAxis).normalized();
    JPH::BodyLockRead lock(impl->system.GetBodyLockInterface(),
                           collector.mHit.mBodyID2);
    if (lock.Succeeded()) hit.userData = lock.GetBody().GetUserData();
    return hit;
}

uint32_t World::bodyCount() const { return impl->system.GetNumBodies(); }

uint32_t World::activeBodyCount() const {
    return impl->system.GetNumActiveBodies(JPH::EBodyType::RigidBody);
}

struct World::Character::Impl {
    JPH::Ref<JPH::CharacterVirtual> character;
    CharacterSettings settings;
    double verticalSpeed = 0;
};

World::Character::Character() : impl(std::make_unique<Impl>()) {}

World::Character::~Character() = default;

Vec3 World::Character::feet() const {
    const Vec3 center = fromR(impl->character->GetPosition());
    return {center.x, center.y - impl->settings.height * .5, center.z};
}

void World::Character::setFeet(Vec3 value, bool preserveVerticalSpeed) {
    impl->character->SetPosition(
        toR(value + Vec3{0, impl->settings.height * .5, 0}));
    if (!preserveVerticalSpeed) impl->verticalSpeed = 0;
}

Vec3 World::Character::velocity() const {
    return fromV(impl->character->GetLinearVelocity());
}

bool World::Character::grounded() const {
    return impl->character->GetGroundState() ==
           JPH::CharacterBase::EGroundState::OnGround;
}

bool World::Character::supported() const {
    return impl->character->IsSupported();
}

Vec3 World::Character::groundNormal() const {
    return fromV(impl->character->GetGroundNormal());
}

std::unique_ptr<World::Character> World::createCharacter(
    const CharacterSettings& settings, Vec3 feet) {
    auto character = std::unique_ptr<Character>(new Character);
    JPH::CharacterVirtualSettings jolt;
    jolt.mShape = new JPH::BoxShape(JVec(float(settings.halfWidth),
                                         float(settings.height * .5),
                                         float(settings.halfWidth)));
    jolt.mMaxSlopeAngle = float(settings.maxSlopeAngleDegrees);
    jolt.mMass = float(settings.mass);
    jolt.mCharacterPadding = float(settings.characterPadding);
    jolt.mCollisionTolerance = float(settings.collisionTolerance);
    jolt.mPredictiveContactDistance = float(settings.predictiveDistance);
    character->impl->settings = settings;
    character->impl->character = new JPH::CharacterVirtual(
        &jolt, toR(feet + Vec3{0, settings.height * .5, 0}), JQuat::sIdentity(),
        &impl->system);
    return character;
}

void World::refreshCharacter(Character& character) {
    character.impl->character->RefreshContacts(
        impl->system.GetDefaultBroadPhaseLayerFilter(MovingLayer),
        impl->system.GetDefaultLayerFilter(MovingLayer), JPH::BodyFilter{},
        JPH::ShapeFilter{}, impl->tempAllocator);
}

void World::updateCharacter(Character& character,
                            Vec3 desiredHorizontalVelocity, double dt,
                            double gravity, double terminalSpeed) {
    ANYM_PROFILE_ZONE_NAMED("Physics/Update character");
    if (dt <= 0) return;
    auto& state = *character.impl;
    constexpr double fixed = 1.0 / 60.0;
    double remaining = std::min(dt, .25);
    while (remaining > 1e-6) {
        const double h = std::min(fixed, remaining);
        remaining -= h;
        const bool onGround = state.character->IsSupported();
        state.verticalSpeed = std::min(
            terminalSpeed, onGround ? 0.0 : state.verticalSpeed + gravity * h);
        // The developer probe historically keeps its full horizontal speed
        // while climbing a ramp. Jolt removes the into-surface component, so
        // compensate only when the desired direction points uphill.
        Vec3 horizontal = desiredHorizontalVelocity;
        if (onGround) {
            const Vec3 normal = fromV(state.character->GetGroundNormal());
            const Vec3 normalHorizontal{normal.x, 0, normal.z};
            const double nh2 = normalHorizontal.dot(normalHorizontal);
            if (nh2 > .01 && horizontal.dot(normalHorizontal) < -.02) {
                const double scale = std::min(4.0, 1.0 / (1.0 - nh2));
                horizontal = horizontal * scale;
            }
        }
        // When walking downhill, project onto the lower surface before the
        // horizontal sweep. Otherwise the box catches the vertical inside
        // face of the next ramp piece and slides to a stop.
        if (onGround) {
            const Vec3 normal = fromV(state.character->GetGroundNormal());
            const Vec3 normalHorizontal{normal.x, 0, normal.z};
            if (normalHorizontal.length() > .01 &&
                horizontal.dot(normalHorizontal) > .02)
                state.character->StickToFloor(
                    JVec(0, -.5f, 0),
                    impl->system.GetDefaultBroadPhaseLayerFilter(MovingLayer),
                    impl->system.GetDefaultLayerFilter(MovingLayer),
                    JPH::BodyFilter{}, JPH::ShapeFilter{}, impl->tempAllocator);
        }
        const Vec3 velocity{horizontal.x, -state.verticalSpeed, horizontal.z};
        state.character->SetLinearVelocity(toV(velocity));
        JPH::CharacterVirtual::ExtendedUpdateSettings settings;
        settings.mStickToFloorStepDown = JVec(0, -.5f, 0);
        settings.mWalkStairsStepUp = JVec(0, .4f, 0);
        const JVec gravityVector(0, -float(gravity), 0);
        state.character->ExtendedUpdate(
            float(h), gravityVector, settings,
            impl->system.GetDefaultBroadPhaseLayerFilter(MovingLayer),
            impl->system.GetDefaultLayerFilter(MovingLayer), JPH::BodyFilter{},
            JPH::ShapeFilter{}, impl->tempAllocator);
        if (state.character->IsSupported())
            state.verticalSpeed = 0;
        else
            state.verticalSpeed = std::max(
                0.0, -double(state.character->GetLinearVelocity().GetY()));
    }
}

}  // namespace physics
