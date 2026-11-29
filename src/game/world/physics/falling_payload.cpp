#include "world/physics/falling_payload.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <set>
#include <tuple>
#include <unordered_map>

#include "items/block.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/editing/world_editor.hpp"

namespace falling {
namespace {

constexpr uint64_t PayloadTag = 0xFA11000000000000ull;
constexpr size_t MaxSubShapes = 4096;
constexpr int QuietSteps = 20;

uint64_t packCell(int x, int y, int z) {
    return (uint64_t(uint32_t(x)) << 42) | (uint64_t(uint16_t(y)) << 26) |
           uint64_t(uint32_t(z) & 0x3FFFFFF);
}

physics::Vec3 cellCenter(const Cell& cell) {
    return {cell.x + .5, cell.y + .5, cell.z + .5};
}

}  // namespace

Simulation::Simulation(ChunkManager& chunks, WorldEditor& editor,
                       const DataStorage<Block>& blocks)
    : chunks(chunks), editor(editor), blocks(blocks) {
    world = std::make_unique<physics::World>();
    world->setGravity({0, -9.81, 0});
    colliders = std::make_unique<VoxelCollision>(chunks);
}

Simulation::~Simulation() = default;

bool Simulation::isPayload(uint64_t userData) const {
    return (userData & 0xFFFF000000000000ull) == PayloadTag;
}

Simulation::Body* Simulation::find(uint64_t id) {
    for (auto& body : bodies)
        if (body.id == id) return &body;
    return nullptr;
}

const Simulation::Body* Simulation::find(uint64_t id) const {
    for (const auto& body : bodies)
        if (body.id == id) return &body;
    return nullptr;
}

uint64_t Simulation::spawn(Payload payload, const Spawn& spawn) {
    if (payload.cells.empty()) return 0;
    Body body;
    body.id = nextId++;
    body.payload = std::move(payload);
    body.payload.id = body.id;
    body.mass =
        std::max(1.0, double(body.payload.cells.size()) * body.payload.density);
    body.centerOfMass = {};
    for (const auto& cell : body.payload.cells)
        body.centerOfMass += cellCenter(cell);
    body.centerOfMass = body.centerOfMass / double(body.payload.cells.size());
    body.lastLinear = spawn.linearVelocity;
    body.lastAngular = spawn.angularVelocity;
    bodies.push_back(std::move(body));
    Body& stored = bodies.back();

    physics::BodySettings settings = makeBody(stored);
    settings.type = physics::BodyType::Dynamic;
    settings.mass = stored.mass;
    settings.linearCast = true;
    settings.allowSleep = true;
    settings.friction = .7;
    settings.restitution = 0;
    settings.userData = PayloadTag | stored.id;
    settings.pose.rotation = spawn.rotation;
    settings.pose.position =
        spawn.position + spawn.rotation.rotate(stored.centerOfMass);
    stored.handle = world->addBody(settings);
    if (!stored.handle) {
        bodies.pop_back();
        return 0;
    }
    world->setLinearVelocity(stored.handle, spawn.linearVelocity);
    world->setAngularVelocity(stored.handle, spawn.angularVelocity);
    if (spawn.tipImpulse.length() > 0) world->wake(stored.handle);
    return stored.id;
}

physics::BodySettings Simulation::makeBody(const Body& body) const {
    physics::BodySettings settings;
    const double comX = body.centerOfMass.x;
    const double comY = body.centerOfMass.y;
    const double comZ = body.centerOfMass.z;
    // Merge runs along X for compact compounds. A huge payload is coarsened
    // into 2x2x2 boxes; contacts still resolve against the exact payload
    // cells before terrain is removed.
    std::set<std::tuple<int, int, int>> cells;
    for (const auto& cell : body.payload.cells)
        cells.insert({cell.x, cell.y, cell.z});
    if (cells.size() <= MaxSubShapes) {
        for (auto it = cells.begin(); it != cells.end();) {
            const int y = std::get<1>(*it), z = std::get<2>(*it);
            int x0 = std::get<0>(*it), x1 = x0 + 1;
            auto next = it;
            ++next;
            while (next != cells.end() && std::get<1>(*next) == y &&
                   std::get<2>(*next) == z && std::get<0>(*next) == x1) {
                ++x1;
                ++next;
            }
            physics::SubShape sub;
            sub.shape = physics::Shape::box({double(x1 - x0) * .5, .5, .5});
            sub.local.position = {x0 + double(x1 - x0) * .5 - comX,
                                  y + .5 - comY, z + .5 - comZ};
            settings.shapes.push_back(std::move(sub));
            it = next;
        }
    } else {
        std::set<std::tuple<int, int, int>> coarse;
        for (const auto& [x, y, z] : cells)
            coarse.insert({x / 2, y / 2, z / 2});
        for (const auto& [cx, cy, cz] : coarse) {
            physics::SubShape sub;
            sub.shape = physics::Shape::box({1, 1, 1});
            sub.local.position = {double(cx) * 2 + 1 - comX,
                                  double(cy) * 2 + 1 - comY,
                                  double(cz) * 2 + 1 - comZ};
            settings.shapes.push_back(std::move(sub));
        }
    }
    return settings;
}

bool Simulation::has(uint64_t id) const { return find(id) != nullptr; }

bool Simulation::settled(uint64_t id) const {
    const auto* body = find(id);
    return body && body->done;
}

const std::vector<Impact>& Simulation::impacts(uint64_t id) const {
    static const std::vector<Impact> empty;
    const auto* body = find(id);
    return body ? body->impacts : empty;
}

const Payload* Simulation::payload(uint64_t id) const {
    const auto* body = find(id);
    return body ? &body->payload : nullptr;
}

std::optional<physics::Pose> Simulation::meshPose(uint64_t id) const {
    const auto* body = find(id);
    if (!body || body->done) return std::nullopt;
    const auto pose = world->pose(body->handle);
    return physics::Pose{
        pose.position - pose.rotation.rotate(body->centerOfMass),
        pose.rotation};
}

double Simulation::fractureCost(TilePos cell) const {
    const auto tile = chunks.solidCellAt(cell);
    if (!tile || !tile->cell.base.tile.isSolid()) return 1e30;
    const uint8_t id = tile->cell.base.tile.block_id;
    if (id == 0 || id > blocks.items.size()) return 1e30;
    const auto hardness = std::max(1, blocks.get(int(id)).properties.hardness);
    return double(hardness) * fractureJoulesPerHardness;
}

void Simulation::rebuildCollision(const physics::Vec3& center) {
    colliders->refresh(*world, center, 4);
}

void Simulation::resolveContacts() {
    auto contacts = world->takeContacts();
    if (contacts.empty()) return;
    std::set<std::tuple<uint64_t, int, int, int>> struck;
    for (const auto& contact : contacts) {
        if (contact.persisted || contact.closingSpeed <= 0) continue;
        const bool a = isPayload(contact.bodyA);
        const bool b = isPayload(contact.bodyB);
        if (a == b) continue;  // payload vs payload or world vs world
        const uint64_t id = a ? (contact.bodyA & 0x0000FFFFFFFFFFFFull)
                              : (contact.bodyB & 0x0000FFFFFFFFFFFFull);
        const uint64_t other = a ? contact.bodyB : contact.bodyA;
        Body* body = find(id);
        if (!body || body->done) continue;
        const auto hit = colliders->cellAt(other, contact.point);
        if (!hit.valid) continue;
        const TilePos cell{int(chunks.wrap().wrapTile(hit.pos.x)), hit.pos.y,
                           int(chunks.canonicalTileZ(hit.pos.z))};
        if (!struck.insert({id, cell.x, cell.y, cell.z}).second) continue;
        const double cost = fractureCost(cell);
        const double energy =
            .5 * body->mass * contact.closingSpeed * contact.closingSpeed;
        if (energy < cost) continue;
        const auto tile = chunks.solidCellAt(cell);
        const uint8_t before = tile && tile->cell.base.tile.isSolid()
                                   ? tile->cell.base.tile.block_id
                                   : 0;
        if (!before) continue;
        if (editor.removeBlock(cell) != EditStatus::Applied) continue;
        ++stats.damageCalls;
        ++stats.removed;
        body->impacts.push_back(
            {cell, before, energy, uint64_t(body->impacts.size() + 1)});
        // Carry the unspent part of a straight drop through a fully broken
        // surface; surviving surfaces still answer through Jolt.
        const double unspent = std::max(0.0, energy - cost);
        const double residual = std::sqrt(2 * unspent / body->mass);
        const auto velocity = world->linearVelocity(body->handle);
        if (velocity.y < 0)
            world->setLinearVelocity(
                body->handle,
                {velocity.x, std::min(velocity.y, -residual), velocity.z});
        const auto center = world->pose(body->handle).position;
        rebuildCollision(center);
    }
}

bool Simulation::supported(const Body& body) const {
    if (world->isSleeping(body.handle)) return true;
    const auto pose = world->pose(body.handle);
    const auto hit = world->castRay(pose.position + physics::Vec3{0, -.05, 0},
                                    {0, -1, 0}, .6);
    return hit.has_value();
}

void Simulation::settle(Body& body) {
    const auto pose = world->pose(body.handle);
    const auto origin = pose.position - pose.rotation.rotate(body.centerOfMass);
    const auto wrap = chunks.wrap();
    std::set<std::tuple<int, int, int>> placed;
    for (const auto& cell : body.payload.cells) {
        const auto p = origin + pose.rotation.rotate(cellCenter(cell));
        TilePos at{int(std::floor(p.x)), int(std::floor(p.y)),
                   int(std::floor(p.z))};
        at.x = int(wrap.wrapTile(at.x));
        at.z = wrap.wrapsZ() ? int(wrap.wrapTileZ(at.z)) : at.z;
        if (!placed.insert({at.x, at.y, at.z}).second) continue;
        const auto current = chunks.solidCellAt(at);
        if (current && current->cell.base.tile.isSolid()) continue;
        editor.placeBlock(at, cell.block);
    }
    world->removeBody(body.handle);
    body.handle = 0;
    body.done = true;
    ++stats.settled;
}

void Simulation::update(double dt) {
    if (bodies.empty()) return;
    const auto start = std::chrono::steady_clock::now();
    physics::Vec3 center{};
    size_t activeBodies = 0;
    for (const auto& body : bodies)
        if (!body.done) {
            center += world->pose(body.handle).position;
            ++activeBodies;
        }
    if (activeBodies == 0) return;
    center = center / double(activeBodies);
    rebuildCollision(center);
    world->step(dt);
    resolveContacts();

    for (auto& body : bodies) {
        if (body.done) continue;
        const auto linear = world->linearVelocity(body.handle);
        const auto angular = world->angularVelocity(body.handle);
        const bool quiet = linear.length() < .06 && angular.length() < .06;
        if (quiet && supported(body))
            ++body.quietSteps;
        else
            body.quietSteps = 0;
        if (body.quietSteps >= QuietSteps && supported(body)) settle(body);
        body.lastLinear = linear;
        body.lastAngular = angular;
    }
    // Keep the payloads of settled bodies until the caller has read them.
    stats.lastStepMs = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - start)
                           .count();
}

void Simulation::clear() {
    for (auto& body : bodies)
        if (!body.done && body.handle) world->removeBody(body.handle);
    bodies.clear();
    colliders->clear();
}

}  // namespace falling
