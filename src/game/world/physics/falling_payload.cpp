#include "world/physics/falling_payload.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "items/block.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/editing/world_editor.hpp"
#include "world/trees/tree_skeleton.hpp"

namespace falling {
namespace {

constexpr uint64_t PayloadTag = 0xFA11000000000000ull;
constexpr size_t MaxVoxelShapes = 256;
constexpr int QuietSteps = 20;
constexpr uint16_t SupportedSteps = 90;
constexpr int MeshRestSteps = 60;
constexpr int MeshSleepSteps = 15;
constexpr double MeshRestSpeed = .08;
constexpr double LandingSpeed = 1.5;
constexpr double SupportMargin = 1.0;
constexpr double MaxTrunkRestVertical = .65;
constexpr int PerchSteps = 36;
// A body that stops changing its pose for this long (and is not considered
// supported, e.g. wedged in a one-block hole) is settled anyway.
constexpr int StuckSteps = 150;
constexpr size_t DepositBatch = 256;
constexpr double DepositBudgetMs = 1.25;
constexpr double ColliderBuildBudgetMs = 1.5;
// A body spends the fracture on its first hard terrain strike. A wide trunk
// may touch many cells at once; bound the per-step work so the contact solve
// cannot remove an unbounded patch (and stall the frame).
constexpr size_t MaxImpactStrikes = 8;
constexpr int MaxSimulationSubsteps = 4;
// A hard impact breaks a crater around its strongest contact instead of a
// single tile. The radius grows with the available energy, up to the cap.
constexpr int MaxShockRadius = 3;
constexpr size_t MaxShockBreaks = 32;
constexpr double ShockFalloffPerBlock = 1.5;

// A trunk can pivot on the stump while its top is still near vertical.
bool uprightTrunk(const Payload& payload, const physics::Quat& rotation) {
    return payload.trunk && rotation.rotate({0, 1, 0}).y > .86;
}

physics::Vec3 position(TreeVec p) { return {p.x, p.y, p.z}; }

double rotationAngle(const physics::Quat& a, const physics::Quat& b) {
    const double dot = std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
    return 2 * std::acos(std::clamp(dot, 0.0, 1.0));
}

physics::Vec3 cellCenter(const Cell& cell) {
    return {cell.x + .5, cell.y + .5, cell.z + .5};
}

// The saved checkpoint is canonical. A sphere image's 180-degree turn also
// reflects the body's rotation and its horizontal motion.
physics::Pose checkpointPose(physics::Pose pose,
                             const SurfaceTopology& topology) {
    if (!topology.isSphere()) {
        const WorldWrap wrap = topology.wrap();
        pose.position.x = float(wrap.wrapX(pose.position.x));
        pose.position.z = float(wrap.wrapZ(pose.position.z));
        return pose;
    }
    const CanonicalSurfacePoint point =
        topology.canonicalPoint(pose.position.x, pose.position.z);
    pose.position.x = float(point.x);
    pose.position.z = float(point.z);
    if (point.turn == SurfaceTurn::Rotate180) {
        const physics::Quat turn =
            physics::Quat::axisAngle({0, 1, 0}, 3.14159265358979323846);
        pose.rotation = (turn * pose.rotation).normalized();
    }
    return pose;
}

physics::Vec3 checkpointVelocity(physics::Vec3 velocity,
                                 const SurfaceTopology& topology,
                                 SurfaceTurn turn) {
    if (!topology.isSphere() || turn != SurfaceTurn::Rotate180) return velocity;
    return {-velocity.x, velocity.y, -velocity.z};
}

}  // namespace

Simulation::Simulation(ChunkManager& chunks, WorldEditor& editor,
                       const DataStorage<Block>& blocks)
    : chunks(chunks), editor(editor), blocks(blocks) {
    world = std::make_unique<physics::World>();
    world->setGravity({0, -9.81, 0});
    colliders = std::make_unique<VoxelCollision>(chunks);
    colliders->setBuildBudget(ColliderBuildBudgetMs);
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

bool Simulation::hasTreeFall(uint64_t source, uint16_t cut, bool trunk) const {
    return source && std::ranges::any_of(bodies, [&](const Body& body) {
               return !body.done && body.payload.source == source &&
                      ((cut != 0 && body.payload.cut == cut) ||
                       (body.payload.trunk && trunk));
           });
}

Spawn Simulation::tipTrunk(const Body& body, physics::Pose pose,
                           physics::Vec3 direction, double speed) const {
    direction.y = 0;
    direction = direction.normalized();
    const auto axis = physics::Vec3{0, 1, 0}.cross(direction);
    // Find the downhill edge of the lowest wood. Rotating around that
    // edge lifts the uphill half off the stump instead of driving the
    // cutting disc into the wood that still supports it.
    std::vector<physics::Vec3> corners;
    corners.reserve(body.shapes.size() * 8);
    double bottom = 0;
    for (const auto& shape : body.shapes) {
        const auto h =
            shape.shape.kind == physics::Shape::Kind::Sphere
                ? physics::Vec3{shape.shape.radius, shape.shape.radius,
                                shape.shape.radius}
                : shape.shape.halfExtents;
        for (auto x : {-h.x, h.x})
            for (auto y : {-h.y, h.y})
                for (auto z : {-h.z, h.z}) {
                    const auto p = pose.rotation.rotate(
                        shape.local.position +
                        shape.local.rotation.rotate({x, y, z}));
                    corners.push_back(p);
                    bottom = std::min(bottom, p.y);
                }
    }
    double reach = 0;
    for (auto p : corners)
        if (p.y <= bottom + .5) reach = std::max(reach, direction.dot(p));

    const auto rim = direction * reach + physics::Vec3{0, bottom, 0};
    const double balance = std::atan2(reach, std::max(.1, -bottom));
    const auto tilt =
        physics::Quat::axisAngle(axis, std::clamp(balance + .035, .045, .27));
    // The centre moves with the rotation. A small horizontal impulse on
    // the centre alone mostly spends itself on friction at a wide stump.
    const auto offset = tilt.rotate(rim * -1);
    const auto angular = axis * std::max(speed, .26);
    return {.position = pose.position + rim + offset,
            .rotation = (tilt * pose.rotation).normalized(),
            .linearVelocity = angular.cross(offset),
            .angularVelocity = angular};
}

uint64_t Simulation::spawn(Payload payload, const Spawn& spawn) {
    if (payload.cells.empty() && !payload.crown) return 0;
    if (hasTreeFall(payload.source, payload.cut, payload.trunk)) return 0;
    Body body;
    body.id = payload.id ? payload.id : nextId;
    if (find(body.id) || isPayload(body.id) || body.id >> 48) return 0;
    nextId = std::max(nextId, body.id + 1);
    body.payload = std::move(payload);
    body.payload.id = body.id;
    double volume = double(body.payload.cells.size());
    for (const auto& cell : body.payload.cells)
        body.centerOfMass += cellCenter(cell);
    if (body.payload.crown) {
        for (const auto& segment : body.payload.crown->segments) {
            const double radius = (segment.r0 + segment.r1) * .5;
            if ((!body.payload.cells.empty() && radius >= TreeVoxelRadius) ||
                (segment.order > 0 && (segment.order > 2 || radius < .14)))
                continue;
            const auto a = position(segment.a), b = position(segment.b);
            const auto axis = b - a;
            if (axis.length() < .02 || radius < .01) continue;
            const auto center = (a + b) * .5;
            const double wood =
                std::numbers::pi * radius * radius * axis.length();
            volume += wood;
            body.centerOfMass += center * wood;
            const physics::Vec3 up{0, 1, 0};
            const auto direction = axis.normalized();
            const auto cross = up.cross(direction);
            const double angle =
                std::acos(std::clamp(up.dot(direction), -1., 1.));
            const auto rotation = physics::Quat::axisAngle(
                cross.length() < 1e-6 ? physics::Vec3{1, 0, 0} : cross, angle);
            const double half = std::max(.025, radius * .8);
            body.shapes.push_back(
                {physics::Shape::box({half, axis.length() * .5, half}),
                 {center, rotation}});
        }
    }
    if (volume <= 0 && body.payload.crown &&
        !body.payload.crown->segments.empty()) {
        // A twig still needs a falling pose. Its tiny proxy can land but
        // carries no gameplay collision against actors.
        const auto& twig = body.payload.crown->segments.front();
        volume = .001;
        body.centerOfMass =
            (position(twig.a) + position(twig.b)) * (.5 * volume);
        body.shapes.push_back(
            {physics::Shape::sphere(.035), {body.centerOfMass / volume, {}}});
        body.canHitActors = false;
    }
    if (volume <= 0) return 0;
    body.centerOfMass = body.centerOfMass / volume;
    body.mass = std::max(1.0, volume * body.payload.density);
    for (auto& shape : body.shapes)
        shape.local.position = shape.local.position - body.centerOfMass;
    physics::BodySettings settings = makeBody(body);
    if (settings.shapes.empty()) return 0;
    body.shapes = settings.shapes;
    using Bounds = std::pair<physics::Vec3, physics::Vec3>;
    std::unordered_map<TilePos, Bounds> groups;
    const auto slab = [](double p) {
        return int(std::floor(p / Chunk::SIZE_X));
    };
    for (const auto& shape : body.shapes) {
        const auto center = shape.local.position;
        auto& [low, high] =
            groups
                .try_emplace(
                    TilePos{slab(center.x), slab(center.y), slab(center.z)},
                    center, center)
                .first->second;
        const auto h =
            shape.shape.kind == physics::Shape::Kind::Sphere
                ? physics::Vec3{shape.shape.radius, shape.shape.radius,
                                shape.shape.radius}
                : shape.shape.halfExtents;
        for (auto x : {-h.x, h.x})
            for (auto y : {-h.y, h.y})
                for (auto z : {-h.z, h.z}) {
                    const auto p =
                        center + shape.local.rotation.rotate({x, y, z});
                    low = {std::min(low.x, p.x), std::min(low.y, p.y),
                           std::min(low.z, p.z)};
                    high = {std::max(high.x, p.x), std::max(high.y, p.y),
                            std::max(high.z, p.z)};
                }
    }
    for (const auto& [group, bounds] : groups) {
        const auto& [low, high] = bounds;
        auto& a = body.boundsMin;
        auto& b = body.boundsMax;
        a = {std::min(a.x, low.x), std::min(a.y, low.y), std::min(a.z, low.z)};
        b = {std::max(b.x, high.x), std::max(b.y, high.y),
             std::max(b.z, high.z)};
        body.collisionBounds.push_back(bounds);
    }
    bodies.push_back(std::move(body));
    Body& stored = bodies.back();

    settings.type = physics::BodyType::Dynamic;
    settings.mass = stored.mass;
    settings.linearCast = true;
    settings.allowSleep = true;
    settings.friction = .7;
    settings.restitution = 0;
    settings.userData = PayloadTag | stored.id;
    auto motion = spawn;
    motion.position += spawn.rotation.rotate(stored.centerOfMass);
    if (spawn.tipDirection && stored.payload.trunk &&
        spawn.tipDirection->length() > .01)
        motion = tipTrunk(stored, {motion.position, motion.rotation},
                          *spawn.tipDirection, spawn.angularVelocity.length());
    settings.pose = {motion.position, motion.rotation};
    stored.lastLinear = motion.linearVelocity;
    stored.lastAngular = motion.angularVelocity;
    stored.handle = world->addBody(settings);
    if (!stored.handle) {
        bodies.pop_back();
        return 0;
    }
    world->setLinearVelocity(stored.handle, motion.linearVelocity);
    world->setAngularVelocity(stored.handle, motion.angularVelocity);

    return stored.id;
}

physics::BodySettings Simulation::makeBody(const Body& body) const {
    physics::BodySettings settings;
    settings.shapes = body.shapes;
    // Keep the exact wood for rendering and settlement. Group dense voxel
    // trunks into a bounded compound for the solver.
    int width = 1;
    std::set<std::tuple<int, int, int>> cells;
    for (;;) {
        cells.clear();
        const auto band = [width](int x) {
            return int(std::floor(double(x) / width));
        };
        for (const auto& cell : body.payload.cells)
            cells.emplace(band(cell.y), band(cell.z), band(cell.x));
        if (cells.size() <= MaxVoxelShapes) break;
        width *= 2;
    }
    if (width > 1) {
        // Clip the coarse boxes to occupied cells. A full grid box can
        // extend metres below the sawn face or beneath the canopy.
        std::map<std::tuple<int, int, int>, std::pair<TilePos, TilePos>> bounds;
        const auto band = [width](int x) {
            return int(std::floor(double(x) / width));
        };
        for (const auto& cell : body.payload.cells) {
            const TilePos tile{cell.x, cell.y, cell.z};
            auto& [a, b] =
                bounds
                    .try_emplace(
                        std::tuple{band(cell.y), band(cell.z), band(cell.x)},
                        tile, tile)
                    .first->second;
            a = {std::min(a.x, tile.x), std::min(a.y, tile.y),
                 std::min(a.z, tile.z)};
            b = {std::max(b.x, tile.x), std::max(b.y, tile.y),
                 std::max(b.z, tile.z)};
        }
        for (const auto& [key, box] : bounds) {
            const auto& [a, b] = box;
            const physics::Vec3 half{(b.x - a.x + 1) * .5, (b.y - a.y + 1) * .5,
                                     (b.z - a.z + 1) * .5};
            const physics::Vec3 start{double(a.x), double(a.y), double(a.z)};
            settings.shapes.push_back({physics::Shape::box(half),
                                       {start + half - body.centerOfMass, {}}});
        }
        return settings;
    }
    for (auto it = cells.begin(); it != cells.end();) {
        const auto [y, z, first] = *it++;
        int end = first + 1;
        while (it != cells.end() && *it == std::tuple{y, z, end}) {
            ++end;
            ++it;
        }
        const physics::Vec3 half{double(end - first) * width * .5, width * .5,
                                 width * .5};
        const physics::Vec3 start{double(first) * width, double(y) * width,
                                  double(z) * width};
        settings.shapes.push_back({physics::Shape::box(half),
                                   {start + half - body.centerOfMass, {}}});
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
    if (body->settling) {
        // Keep drawing the resting wood while its cells wait for unloaded
        // chunks, so it does not vanish between physics and terrain LOD.
        const auto& pose = body->depositPose;
        return physics::Pose{
            pose.position - pose.rotation.rotate(body->centerOfMass),
            pose.rotation};
    }
    if (!body->handle) return std::nullopt;
    const auto pose = world->pose(body->handle);
    return physics::Pose{
        pose.position - pose.rotation.rotate(body->centerOfMass),
        pose.rotation};
}

void Simulation::resolveContacts() {
    auto contacts = world->takeContacts();
    stats.contacts += contacts.size();
    std::unordered_set<uint64_t> landed;
    struct Strike {
        Body* body = nullptr;
        double energy = 0;
        uint8_t block = 0;
    };
    std::unordered_map<TilePos, Strike> strikes;
    // Bound the number of contact cells a single body investigates per step.
    std::unordered_map<uint64_t, size_t> attempts;
    for (const auto& contact : contacts) {
        const bool a = isPayload(contact.bodyA);
        const bool b = isPayload(contact.bodyB);
        if (a == b || contact.separation > .05) continue;
        const uint64_t id =
            (a ? contact.bodyA : contact.bodyB) & 0x0000FFFFFFFFFFFFull;
        Body* body = find(id);
        if (!body || body->done) continue;
        const auto normal = contact.normal * (a ? 1.0 : -1.0);
        const auto point = a ? contact.pointB : contact.pointA;
        const double normalY = normal.y;
        if (normalY > .3 && contact.separation <= .025) {
            body->supported = true;
            if (body->payload.trunk && body->payload.depositsWood) {
                const auto up = body->beforeStep.rotation.rotate({0, 1, 0});
                const auto horizontal = physics::Vec3{up.x, 0, up.z};
                const double along = (point - body->beforeStep.position)
                                         .dot(horizontal.normalized());
                body->supportMin = std::min(body->supportMin, along);
                body->supportMax = std::max(body->supportMax, along);
            }
        }
        // A brush against the stump or a slow support contact does not
        // spend the strike. The first hard hit on terrain spends it, even
        // when the contacted material is too hard to fracture.
        if (!body->payload.depositsWood || body->impacted || normalY <= .3 ||
            contact.persisted || contact.closingSpeed < LandingSpeed ||
            uprightTrunk(body->payload, body->beforeStep.rotation))
            continue;
        const double energy = .5 * contact.effectiveMass *
                              contact.closingSpeed * contact.closingSpeed;
        // Hardness is at least one, so anything below this cannot break a
        // block. Filter before the (still bounded) cell lookup.
        if (energy < fractureJoulesPerHardness) continue;
        auto& attempted = attempts[id];
        if (attempted >= MaxImpactStrikes) continue;
        ++attempted;
        // Start inside the static face so an exact top or edge hit resolves
        // to the supporting voxel rather than the adjacent air cell.
        const auto hit = colliders->cellAt(a ? contact.bodyB : contact.bodyA,
                                           point - normal * .02);
        if (!hit.valid) continue;
        const auto tile = chunks.solidCellAt(hit.pos);
        if (!tile || !tile->cell.base.tile.isSolid()) continue;
        const uint8_t block = tile->cell.base.tile.block_id;
        if (!block || block > blocks.items.size() ||
            chunks.grownBlocks().test(block) ||
            chunks.rootAt(hit.pos.x, hit.pos.y, hit.pos.z))
            continue;
        landed.insert(id);
        const auto hardness =
            std::max(1, blocks.get(int(block)).properties.hardness);
        if (energy < hardness * fractureJoulesPerHardness) continue;
        ++stats.hardHits;
        auto& strike = strikes[hit.pos];
        if (energy > strike.energy) strike = {body, energy, block};
    }
    for (auto id : landed) find(id)->impacted = true;
    stats.strikes += strikes.size();

    // Spread the strongest strike of each body into a small crater. The
    // contact that breaks a tile spends part of the impact energy; nearby
    // cells break when the attenuated energy still exceeds their hardness.
    std::unordered_map<uint64_t, std::pair<TilePos, Strike>> strongest;
    for (const auto& [cell, strike] : strikes) {
        auto& best = strongest[strike.body->id];
        if (!best.second.body || strike.energy > best.second.energy)
            best = {cell, strike};
    }
    struct ShockHit {
        double distance = 0;
        TilePos pos;
        double energy = 0;
        uint8_t block = 0;
    };
    std::vector<std::pair<TilePos, Strike>> extra;
    const auto& topology = chunks.topology();
    for (const auto& [id, best] : strongest) {
        const auto& [center, strike] = best;
        const double centerHardness =
            std::max(1, blocks.get(int(strike.block)).properties.hardness) *
            fractureJoulesPerHardness;
        const double ratio = strike.energy / std::max(1.0, centerHardness);
        const int radius =
            std::clamp(int(std::cbrt(ratio) * .7), 0, MaxShockRadius);
        if (!radius) continue;
        std::vector<ShockHit> hits;
        for (int dy = -radius; dy <= radius; ++dy)
            for (int dz = -radius; dz <= radius; ++dz)
                for (int dx = -radius; dx <= radius; ++dx) {
                    const int distance2 = dx * dx + dy * dy + dz * dz;
                    if (!distance2 || distance2 > radius * radius) continue;
                    const double distance = std::sqrt(double(distance2));
                    const double energy =
                        strike.energy / (1 + distance * ShockFalloffPerBlock);
                    TilePos pos{center.x + dx, center.y + dy, center.z + dz};
                    if (topology.isSphere()) {
                        const TileImage image =
                            topology.canonicalTile(pos.x, pos.z, pos.y);
                        pos.x = image.canonical.x;
                        pos.z = image.canonical.z;
                    } else {
                        pos.x = int(topology.wrap().wrapTile(pos.x));
                        pos.z = int(topology.wrap().wrapTileZ(pos.z));
                    }
                    if (pos.x < 0 || pos.y < 0 || pos.z < 0) continue;
                    if (strikes.contains(pos)) continue;
                    const auto tile = chunks.solidCellAt(pos);
                    if (!tile || !tile->cell.base.tile.isSolid()) continue;
                    const uint8_t block = tile->cell.base.tile.block_id;
                    if (!block || block > blocks.items.size() ||
                        chunks.grownBlocks().test(block) ||
                        chunks.rootAt(pos.x, pos.y, pos.z))
                        continue;
                    const auto hardness =
                        std::max(1, blocks.get(int(block)).properties.hardness);
                    if (energy < hardness * fractureJoulesPerHardness) continue;
                    hits.push_back({distance, pos, energy, block});
                }
        std::sort(hits.begin(), hits.end(),
                  [](const ShockHit& a, const ShockHit& b) {
                      return a.distance < b.distance;
                  });
        size_t added = 0;
        for (const auto& hit : hits) {
            if (added >= MaxShockBreaks) break;
            extra.push_back({hit.pos, {strike.body, hit.energy, hit.block}});
            ++added;
        }
    }
    for (const auto& [pos, strike] : extra) {
        auto& placed = strikes[pos];
        if (strike.energy > placed.energy) placed = strike;
    }

    std::vector<EditRequest> requests;
    requests.reserve(strikes.size());
    for (const auto& [cell, strike] : strikes)
        requests.push_back(
            {.pos = cell, .mode = EditMode::Remove, .fallingImpact = true});
    const auto results = editor.apply(requests);
    for (size_t i = 0; i < requests.size(); ++i) {
        if (results[i] != EditStatus::Applied) continue;
        const auto pos = requests[i].pos;
        const auto [body, energy, block] = strikes.at(pos);
        edits.push_back(pos);
        ++stats.damageCalls;
        ++stats.removed;
        body->impacts.push_back(
            {pos, block, energy, uint64_t(body->impacts.size() + 1)});
    }
}

void Simulation::settle(Body& body) {
    const auto pose = world->pose(body.handle);
    body.depositPose = pose;
    body.depositCursor = 0;
    body.depositSeen.clear();
    body.deferred.clear();
    body.settling = true;
    world->removeBody(body.handle);
    body.handle = 0;
    body.enabled = false;
    if (!body.payload.depositsWood || body.payload.cells.empty()) {
        body.done = true;
        body.settling = false;
        ++stats.settled;
        return;
    }
    // A small first slice keeps a typical small branch instant while a huge
    // trunk spreads the write over the following updates.
    depositSome(body, DepositBudgetMs);
}

bool Simulation::depositSome(Body& body, double budgetMs) {
    if (body.done || !body.settling) return true;
    const auto start = std::chrono::steady_clock::now();
    const auto& topology = chunks.topology();
    std::vector<EditRequest> requests;
    requests.reserve(DepositBatch);
    const auto readyAt = [&](const TilePos& at) {
        return chunks.isReady({unsigned(at.x / Chunk::SIZE_X),
                               unsigned(at.y / Chunk::SIZE_Y),
                               unsigned(at.z / Chunk::SIZE_Z)});
    };
    const auto requestAt = [&](const TilePos& at) {
        const ChunkCoord coord{unsigned(at.x / Chunk::SIZE_X),
                               unsigned(at.y / Chunk::SIZE_Y),
                               unsigned(at.z / Chunk::SIZE_Z)};
        if (!chunks.isRegistered(coord)) {
            if (!requestSlab || !requestSlab(coord)) return false;
        }
        chunks.request(coord);
        return true;
    };
    const auto flush = [&]() {
        if (requests.empty()) return;
        const auto results = editor.apply(requests);
        for (size_t i = 0; i < requests.size(); ++i) {
            if (results[i] == EditStatus::Applied) {
                edits.push_back(requests[i].pos);
                ++stats.depositPlaced;
            } else if (results[i] == EditStatus::NotLoaded) {
                // Its chunk was unregistered between the check and the edit.
                body.deferred.push_back({requests[i].pos, requests[i].block});
            } else {
                ++stats.depositRejected;
            }
        }
        stats.depositRequests += requests.size();
        requests.clear();
    };
    const auto overBudget = [&] {
        return budgetMs < INFINITY &&
               std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now() - start)
                       .count() >= budgetMs;
    };

    // Cells that waited for their chunk in an earlier update.
    for (size_t i = 0; i < body.deferred.size();) {
        auto& cell = body.deferred[i];
        if (!readyAt(cell.pos)) {
            requestAt(cell.pos);
            if (overBudget()) break;
            ++i;
            continue;
        }
        requests.push_back(
            {.pos = cell.pos, .mode = EditMode::Place, .block = cell.block});
        body.deferred[i] = body.deferred.back();
        body.deferred.pop_back();
        if (requests.size() >= DepositBatch) flush();
        if (overBudget()) break;
    }

    // New cells from the payload, at the pose where the body came to rest.
    const auto& cells = body.payload.cells;
    const auto origin = body.depositPose.position -
                        body.depositPose.rotation.rotate(body.centerOfMass);
    while (body.depositCursor < cells.size() && !overBudget()) {
        const auto& cell = cells[body.depositCursor++];
        const auto p =
            origin + body.depositPose.rotation.rotate(cellCenter(cell));
        TilePos at{int(std::floor(p.x)), int(std::floor(p.y)),
                   int(std::floor(p.z))};
        if (topology.isSphere()) {
            const TileImage image = topology.canonicalTile(at.x, at.z, at.y);
            at.x = image.canonical.x;
            at.z = image.canonical.z;
        } else {
            const auto wrap = topology.wrap();
            at.x = int(wrap.wrapTile(at.x));
            at.z = wrap.wrapsZ() ? int(wrap.wrapTileZ(at.z)) : at.z;
        }
        if (!body.depositSeen.insert(at).second) {
            ++stats.depositDuplicate;
            continue;
        }
        if (at.y < 0 || at.z < 0 || at.x < 0) {
            ++stats.depositOutside;
            continue;
        }
        if (!readyAt(at)) {
            if (!requestAt(at)) {
                ++stats.depositOutside;
                continue;
            }
            body.deferred.push_back({at, cell.block});
            continue;
        }
        const auto current = chunks.solidCellAt(at);
        if (current && current->cell.base.tile.isSolid()) {
            ++stats.depositSolid;
            continue;
        }
        requests.push_back({.pos = at,
                            .mode = EditMode::Place,
                            .block = cell.block,
                            .fallingImpact = true});
        if (requests.size() >= DepositBatch) flush();
    }
    flush();

    // Deferred cells keep the body alive until their chunks are ready; an
    // unloaded destination therefore still becomes part of the world (and of
    // the distant terrain edits) instead of vanishing.
    if (body.depositCursor >= cells.size() && body.deferred.empty()) {
        body.depositSeen.clear();
        body.done = true;
        body.settling = false;
        ++stats.settled;
        stats.depositRemaining = 0;
        stats.depositDeferred = 0;
        return true;
    }
    stats.depositDeferred = body.deferred.size();
    stats.depositRemaining = cells.size() - body.depositCursor;
    return false;
}

namespace {

constexpr double Step = 1.0 / 60.0;

}  // namespace

void Simulation::sweptTerrain(Body& body) const {
    body.terrain.clear();
    const auto pose = world->pose(body.handle);
    const auto velocity =
        body.enabled ? world->linearVelocity(body.handle) : body.lastLinear;
    const auto angular =
        body.enabled ? world->angularVelocity(body.handle) : body.lastAngular;
    const physics::Pose next{
        pose.position + velocity * Step,
        physics::Quat::axisAngle(angular, angular.length() * Step) *
            pose.rotation};
    const auto slab = [](double p) {
        return int(std::floor(p / Chunk::SIZE_X));
    };
    std::unordered_set<TilePos> covered;
    // Sweeping the whole tree's rotated bounding box can stream a large
    // volume of empty slabs between a diagonal trunk and the ground.
    for (const auto& [first, last] : body.collisionBounds) {
        const auto p = pose.position + pose.rotation.rotate(first);
        auto low = p, high = p;
        for (const auto& sample : {pose, next})
            for (double x : {first.x, last.x})
                for (double y : {first.y, last.y})
                    for (double z : {first.z, last.z}) {
                        const auto corner =
                            sample.position + sample.rotation.rotate({x, y, z});
                        low = {std::min(low.x, corner.x),
                               std::min(low.y, corner.y),
                               std::min(low.z, corner.z)};
                        high = {std::max(high.x, corner.x),
                                std::max(high.y, corner.y),
                                std::max(high.z, corner.z)};
                    }
        for (int y = std::max(0, slab(low.y - .1));
             y <= std::min(slab(high.y + .05), Y_CHUNKS - 1); ++y)
            for (int z = slab(low.z - .05); z <= slab(high.z + .05); ++z)
                for (int x = slab(low.x - .05); x <= slab(high.x + .05); ++x)
                    if (covered.insert({x, y, z}).second)
                        body.terrain.push_back({double(x) * Chunk::SIZE_X,
                                                double(y) * Chunk::SIZE_Y,
                                                double(z) * Chunk::SIZE_Z});
    }
}

bool Simulation::acquireTerrain(const Body& body) {
    const auto& topology = chunks.topology();
    bool ready = true;
    for (const auto point : body.terrain) {
        if (colliders->readyAt(point)) continue;
        int64_t x = 0;
        int64_t z = 0;
        if (topology.isSphere()) {
            const ChunkImage image =
                topology.canonicalChunk(int64_t(point.x / Chunk::SIZE_X),
                                        int64_t(point.y / Chunk::SIZE_Y),
                                        int64_t(point.z / Chunk::SIZE_Z));
            x = image.canonical.x;
            z = image.canonical.z;
        } else {
            x = topology.wrap().wrapChunk(int(point.x / Chunk::SIZE_X));
            z = topology.wrap().wrapChunkZ(int(point.z / Chunk::SIZE_Z));
        }
        if (x < 0 || z < 0) continue;
        const ChunkCoord coord{unsigned(x), unsigned(point.y / Chunk::SIZE_Y),
                               unsigned(z)};
        if (!chunks.isRegistered(coord) &&
            (!requestSlab || !requestSlab(coord)))
            continue;
        chunks.request(coord);
        ready = false;
    }
    return ready;
}

void Simulation::hitActors(Body& body, physics::Pose before,
                           std::span<const Actor> actors) {
    const auto after = world->pose(body.handle);
    for (const auto& actor : actors) {
        if (actor.radius <= 0 || actor.height < actor.radius) continue;
        if (std::ranges::find(body.hitActors, actor.id) != body.hitActors.end())
            continue;
        auto feet = actor.feet;
        const auto& topology = chunks.topology();
        if (topology.isSphere()) {
            const PointImage image = topology.nearestPointImage(
                feet.x, feet.z, before.position.x, before.position.z);
            feet.x = image.x;
            feet.z = image.z;
        } else {
            const auto wrap = topology.wrap();
            feet.x = before.position.x + wrap.deltaX(feet.x, before.position.x);
            feet.z = before.position.z + wrap.deltaZ(feet.z, before.position.z);
        }
        const auto relative = feet - before.position;
        const double reach =
            std::max(body.boundsMin.length(), body.boundsMax.length());
        if (relative.length() > reach + actor.height + 4) continue;
        for (const auto& shape : body.shapes) {
            const auto offset = before.rotation.rotate(shape.local.position);
            const auto center = before.position + offset;
            const auto rotation = before.rotation * shape.local.rotation;
            const physics::Quat inverse{-rotation.x, -rotation.y, -rotation.z,
                                        rotation.w};
            const auto afterCenter =
                after.position + after.rotation.rotate(shape.local.position);
            const auto afterRotation = after.rotation * shape.local.rotation;
            const physics::Quat afterInverse{-afterRotation.x, -afterRotation.y,
                                             -afterRotation.z, afterRotation.w};
            const auto extents = shape.shape.halfExtents;
            bool hit = false;
            for (double height = actor.radius; height <= actor.height;
                 height += actor.radius) {
                const auto point = feet + physics::Vec3{0, height, 0};
                const auto velocity =
                    body.lastLinear +
                    body.lastAngular.cross(point - before.position);
                if (velocity.length() < 1.5) continue;
                const auto a = inverse.rotate(point - center);
                const auto b = afterInverse.rotate(point - afterCenter);
                // Intersect the actor sphere's relative sweep with the expanded
                // oriented wood box. This also catches the swing of a long tip.
                double enter = 0, leave = 1;
                const auto axis = [&](double start, double end, double half) {
                    half += actor.radius;
                    const double d = end - start;
                    if (std::abs(d) < 1e-8) return std::abs(start) <= half;
                    const double near = (-half - start) / d;
                    const double far = (half - start) / d;
                    enter = std::max(enter, std::min(near, far));
                    leave = std::min(leave, std::max(near, far));
                    return enter <= leave;
                };
                if (axis(a.x, b.x, extents.x) && axis(a.y, b.y, extents.y) &&
                    axis(a.z, b.z, extents.z)) {
                    hit = true;
                    break;
                }
            }
            if (!hit) continue;
            body.hitActors.push_back(actor.id);
            actorHits.push_back({actor.id, 5});
            break;
        }
    }
}

void Simulation::update(double dt, std::span<const Actor> actors) {
    if (active() == 0) {
        colliders->clear();
        accumulator = 0;
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto dynamic = std::ranges::any_of(
        bodies, [](const Body& body) { return !body.done && !body.settling; });
    if (dynamic) {
        accumulator = std::min(.12, accumulator + dt);
        int steps = 0;
        while (accumulator + 1e-9 >= Step && steps < MaxSimulationSubsteps) {
            ++steps;
            accumulator -= Step;
            std::vector<physics::Vec3> centers;
            for (auto& body : bodies) {
                if (body.done || body.settling) continue;
                sweptTerrain(body);
                centers.insert(centers.end(), body.terrain.begin(),
                               body.terrain.end());
            }
            const auto revision = colliders->revision();
            colliders->refresh(*world, centers, 0);
            stats.colliderSlabs = colliders->slabCount();
            stats.physicsBodies = world->bodyCount();
            const bool terrainChanged = colliders->revision() != revision;
            for (auto& body : bodies) {
                if (body.done || body.settling) continue;
                const bool ready = acquireTerrain(body);
                if (ready != body.enabled) {
                    if (!ready) {
                        body.lastLinear = world->linearVelocity(body.handle);
                        body.lastAngular = world->angularVelocity(body.handle);
                    }
                    world->setBodyEnabled(body.handle, ready);
                    body.enabled = ready;
                    if (ready) {
                        world->setLinearVelocity(body.handle, body.lastLinear);
                        world->setAngularVelocity(body.handle,
                                                  body.lastAngular);
                    }
                }
                if (!ready) continue;
                if (terrainChanged && world->isSleeping(body.handle))
                    world->wake(body.handle);
                body.lastLinear = world->linearVelocity(body.handle);
                body.lastAngular = world->angularVelocity(body.handle);
                body.beforeStep = world->pose(body.handle);
                body.supported = false;
                body.supportMin = std::numeric_limits<double>::infinity();
                body.supportMax = -body.supportMin;
            }
            world->step(Step);
            if (!actors.empty())
                for (auto& body : bodies)
                    if (!body.done && !body.settling && body.enabled &&
                        body.canHitActors)
                        hitActors(body, body.beforeStep, actors);
            resolveContacts();
            for (auto& body : bodies) {
                if (body.done || body.settling || !body.enabled) continue;
                const auto linear = world->linearVelocity(body.handle);
                const auto angular = world->angularVelocity(body.handle);
                const auto pose = world->pose(body.handle);
                if (pose.position.y < -2) {
                    settle(body);
                    continue;
                }
                // A piece can wedge itself into a one-block hole: no face is
                // classified as support and it never tilts, so the usual
                // quiet/supported rules leave it alive forever. A still pose
                // for a few seconds is enough to retire it.
                if ((pose.position - body.beforeStep.position).length() <
                        .001 &&
                    rotationAngle(pose.rotation, body.beforeStep.rotation) <
                        .001)
                    ++body.stuckSteps;
                else
                    body.stuckSteps = 0;
                if (body.stuckSteps >= StuckSteps) {
                    settle(body);
                    continue;
                }
                const bool supported =
                    body.supported ||
                    (body.wasSupported && world->isSleeping(body.handle));
                body.wasSupported = supported;
                if (body.supported) {
                    const bool behind = body.supportMax < -SupportMargin;
                    const bool ahead = body.supportMin > SupportMargin;
                    body.perched = body.payload.trunk &&
                                   body.payload.depositsWood &&
                                   (behind || ahead);
                    if (body.perched) body.perchSide = behind ? 1 : -1;
                }
                const double reach =
                    std::max(body.boundsMin.length(), body.boundsMax.length());
                const bool mesh = !body.payload.depositsWood;
                const bool quiet =
                    mesh || body.payload.trunk
                        ? linear.length() + angular.length() * reach <
                              MeshRestSpeed
                        : linear.length() < .06 && angular.length() < .06;
                const auto up = pose.rotation.rotate({0, 1, 0});
                const bool tipping =
                    body.payload.trunk &&
                    std::abs(up.y) > (mesh ? .86 : MaxTrunkRestVertical);
                if (tipping) {
                    body.supportedSteps = 0;
                    body.quietSteps = 0;
                }
                if (uprightTrunk(body.payload, pose.rotation)) {
                    // Old checkpoints can contain a trunk balanced on its
                    // original cut. Give it one new tip if it stops upright.
                    body.uprightQuietSteps =
                        quiet && supported ? body.uprightQuietSteps + 1 : 0;
                    if (body.uprightQuietSteps >= QuietSteps &&
                        !body.retriedTip) {
                        const physics::Vec3 lean{up.x, 0, up.z};
                        const auto shifted = tipTrunk(
                            body, pose,
                            lean.length() > .01 ? lean : physics::Vec3{1, 0, 0},
                            .35);
                        world->setPose(body.handle,
                                       {shifted.position, shifted.rotation});
                        world->setLinearVelocity(body.handle,
                                                 shifted.linearVelocity);
                        world->setAngularVelocity(body.handle,
                                                  shifted.angularVelocity);
                        body.retriedTip = true;
                        body.uprightQuietSteps = 0;
                    }
                    continue;
                }
                body.uprightQuietSteps = 0;
                if (supported && body.perched) {
                    body.supportedSteps = 0;
                    body.quietSteps = 0;
                    // A wedge at one end can keep an angled trunk stationary
                    // with its centre over empty space. Let it pull clear
                    // before accepting any rest or supported-slide
                    // settlement.
                    if (angular.length() < .22 && std::abs(linear.y) < .8)
                        ++body.perchSteps;
                    else
                        body.perchSteps = 0;
                    if (body.perchSteps >= PerchSteps) {
                        const auto away =
                            physics::Vec3{up.x, 0, up.z}.normalized() *
                            body.perchSide;
                        const double lift = 2.5 + body.perchAttempts;
                        world->setLinearVelocity(
                            body.handle,
                            away * 3.5 + physics::Vec3{0, lift, 0});
                        world->setAngularVelocity(
                            body.handle,
                            physics::Vec3{0, 1, 0}.cross(away) * .35);
                        body.perchAttempts =
                            std::min(body.perchAttempts + 1, 2);
                        body.perchSteps = 0;
                    }
                    continue;
                }
                body.perchSteps =
                    supported ? 0 : std::max(0, body.perchSteps - 1);
                if (tipping) continue;
                body.supportedSteps =
                    supported ? std::min<uint16_t>(body.supportedSteps + 1,
                                                   SupportedSteps)
                              : 0;
                body.quietSteps = quiet && supported ? body.quietSteps + 1 : 0;
                // Once this mesh has stopped on a surface, keep its final
                // pose visible. A collider revision can still wake it if
                // support is dug out.
                if (mesh && body.quietSteps == MeshSleepSteps &&
                    !world->isSleeping(body.handle))
                    world->sleep(body.handle);
                if (body.quietSteps >= (mesh ? MeshRestSteps : QuietSteps) ||
                    (!mesh && supported &&
                     body.supportedSteps >= SupportedSteps))
                    settle(body);
            }
        }
        // Bound catch-up work while keeping the remainder for the next frame.
        accumulator = std::min(accumulator, Step * MaxSimulationSubsteps);
    } else {
        colliders->clear();
        accumulator = 0;
    }
    // Settlement writes its wood in bounded slices, including cells whose
    // chunk was still unloaded at the moment the body came to rest.
    for (auto& body : bodies)
        if (!body.done && body.settling) depositSome(body, DepositBudgetMs);
    stats.lastStepMs = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - start)
                           .count();
}

size_t Simulation::active() const {
    return std::ranges::count_if(bodies,
                                 [](const Body& body) { return !body.done; });
}

void Simulation::forEachActive(
    const std::function<void(uint64_t, const Payload&, physics::Pose)>& fn)
    const {
    for (const auto& body : bodies)
        if (auto pose = meshPose(body.id)) fn(body.id, body.payload, *pose);
}

std::vector<Record> Simulation::checkpoint() const {
    std::vector<Record> result;
    const auto& topology = chunks.topology();
    for (const auto& body : bodies) {
        if (body.settling) {
            // Not all wood has reached a ready chunk yet. Save the final pose
            // so a reload finishes the deposit; occupied cells are skipped.
            auto pose = body.depositPose;
            pose = checkpointPose(pose, topology);
            result.push_back(
                {body.payload,
                 {pose.position - pose.rotation.rotate(body.centerOfMass),
                  pose.rotation,
                  {},
                  {}},
                 body.hitActors,
                 true,
                 SupportedSteps,
                 true});
            continue;
        }
        auto pose = meshPose(body.id);
        if (!pose) continue;
        SurfaceTurn turn = SurfaceTurn::Identity;
        if (topology.isSphere()) {
            const CanonicalSurfacePoint point =
                topology.canonicalPoint(pose->position.x, pose->position.z);
            turn = point.turn;
        }
        pose = checkpointPose(*pose, topology);
        const physics::Vec3 linear =
            body.enabled ? world->linearVelocity(body.handle) : body.lastLinear;
        const physics::Vec3 angular = body.enabled
                                          ? world->angularVelocity(body.handle)
                                          : body.lastAngular;
        result.push_back({body.payload,
                          {pose->position, pose->rotation,
                           checkpointVelocity(linear, topology, turn),
                           checkpointVelocity(angular, topology, turn)},
                          body.hitActors,
                          body.impacted,
                          body.supportedSteps});
    }
    return result;
}

void Simulation::restore(std::vector<Record> records) {
    for (auto& record : records) {
        if (hasTreeFall(record.payload.source, record.payload.cut,
                        record.payload.trunk))
            continue;
        const auto id = spawn(std::move(record.payload), record.motion);
        if (!id) throw std::runtime_error("cannot restore falling body");
        Body& body = bodies.back();
        body.hitActors = std::move(record.hitActors);
        body.impacted = record.impacted;
        body.supportedSteps = record.supportedSteps;
        if (!record.settling) continue;
        // Resume the deposit at the exact saved pose. Simulating the body
        // again would let it settle a fraction of a tile elsewhere and write
        // a second partial copy of wood that the first run already placed.
        body.depositPose = {
            record.motion.position +
                record.motion.rotation.rotate(body.centerOfMass),
            record.motion.rotation};
        body.depositCursor = 0;
        body.depositSeen.clear();
        body.deferred.clear();
        body.settling = true;
        body.done = false;
        if (body.handle) world->removeBody(body.handle);
        body.handle = 0;
        body.enabled = false;
    }
}

void Simulation::rebase(const SurfaceTransform& transform) {
    if (transform.turn == SurfaceTurn::Identity && transform.translateX == 0 &&
        transform.translateZ == 0)
        return;
    const auto rotate = [&](physics::Quat rotation) {
        if (transform.turn != SurfaceTurn::Rotate180) return rotation;
        const physics::Quat turn =
            physics::Quat::axisAngle({0, 1, 0}, 3.14159265358979323846);
        return (turn * rotation).normalized();
    };
    const auto move = [&](physics::Vec3& position) {
        const auto point = transform.point(position.x, position.z);
        position.x = float(point.x);
        position.z = float(point.z);
    };
    const auto vector = [&](physics::Vec3& value) {
        if (transform.turn != SurfaceTurn::Rotate180) return;
        value.x = -value.x;
        value.z = -value.z;
    };
    for (auto& body : bodies) {
        vector(body.lastLinear);
        vector(body.lastAngular);
        if (!body.settling) {
            if (body.handle) {
                auto pose = world->pose(body.handle);
                move(pose.position);
                pose.rotation = rotate(pose.rotation);
                world->setPose(body.handle, pose);
                auto linear = world->linearVelocity(body.handle);
                auto angular = world->angularVelocity(body.handle);
                vector(linear);
                vector(angular);
                world->setLinearVelocity(body.handle, linear);
                world->setAngularVelocity(body.handle, angular);
            }
            const auto before = transform.point(body.beforeStep.position.x,
                                                body.beforeStep.position.z);
            body.beforeStep.position.x = float(before.x);
            body.beforeStep.position.z = float(before.z);
            body.beforeStep.rotation = rotate(body.beforeStep.rotation);
        } else {
            const auto point = transform.point(body.depositPose.position.x,
                                               body.depositPose.position.z);
            body.depositPose.position.x = float(point.x);
            body.depositPose.position.z = float(point.z);
            body.depositPose.rotation = rotate(body.depositPose.rotation);
        }
    }
}

std::vector<ActorHit> Simulation::takeActorHits() {
    return std::exchange(actorHits, {});
}

void Simulation::discardSettled() {
    std::erase_if(bodies, [](const Body& body) { return body.done; });
    if (bodies.empty()) {
        colliders->clear();
        accumulator = 0;
    }
}

void Simulation::clear() {
    for (auto& body : bodies)
        if (!body.done && body.handle) world->removeBody(body.handle);
    bodies.clear();
    actorHits.clear();
    edits.clear();
    accumulator = 0;
    colliders->clear();
}

}  // namespace falling
