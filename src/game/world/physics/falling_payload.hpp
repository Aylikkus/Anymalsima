#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "physics/physics.hpp"
#include "world/physics/voxel_collision.hpp"
#include "world/tile_pos.hpp"

class ChunkManager;
class WorldEditor;
template <typename T>
class DataStorage;
struct Block;

namespace falling {

// One material-labelled payload voxel, in payload-local cell coordinates
// (0,0,0 is the payload's mesh origin corner).
struct Cell {
    int x = 0, y = 0, z = 0;
    uint8_t block = 0;
};

struct Payload {
    uint64_t id = 0;
    // Material density in kg/m3. Wood defaults to 600; a fixture may set any
    // value to straddle the fracture threshold.
    double density = 600;
    std::vector<Cell> cells;
    // Tree metadata is retained by the producer; the fall only needs stable
    // material ids and a payload id.
    uint64_t source = 0;
};

struct Spawn {
    // World position of the payload's local origin.
    physics::Vec3 position;
    physics::Quat rotation;
    physics::Vec3 linearVelocity;
    physics::Vec3 angularVelocity;
    // A balanced upright trunk gets a small reproducible tipping impulse.
    physics::Vec3 tipImpulse;
};

struct Impact {
    TilePos cell;
    uint8_t before = 0;
    double energy = 0;
    uint64_t sequence = 0;
};

// A falling piece of wood (or any test payload) on the shared physics world.
// Impact handling removes blocks through WorldEditor; the piece keeps its
// body through hits, bounces, tipping and sliding and is converted back to
// tiles only when it is supported and naturally at rest.
class Simulation {
   public:
    Simulation(ChunkManager& chunks, WorldEditor& editor,
               const DataStorage<Block>& blocks);
    ~Simulation();
    Simulation(const Simulation&) = delete;
    Simulation& operator=(const Simulation&) = delete;

    // Convert normal impact energy to the work needed to remove one cell:
    // hardness (the existing BlockProperties value) times this scale, times
    // the occupied volume (1 m3 per cell). A soft block therefore breaks
    // where a harder one survives.
    void setFractureJoulesPerHardness(double value) {
        fractureJoulesPerHardness = value;
    }
    double fractureScale() const { return fractureJoulesPerHardness; }

    uint64_t spawn(Payload payload, const Spawn& spawn);
    // Fixed half-step count; call every gameplay frame. Bodies step even
    // outside the camera region.
    void update(double dt);
    void clear();

    size_t active() const { return bodies.size(); }
    bool has(uint64_t id) const;
    bool settled(uint64_t id) const;
    const std::vector<Impact>& impacts(uint64_t id) const;
    // Mesh origin and rotation of an active body, for a moving draw.
    std::optional<physics::Pose> meshPose(uint64_t id) const;
    const Payload* payload(uint64_t id) const;

    struct Counters {
        size_t damageCalls = 0;
        size_t removed = 0;
        size_t settled = 0;
        double lastStepMs = 0;
    };
    const Counters& counters() const { return stats; }

   private:
    struct Body {
        uint64_t id = 0;
        uint32_t handle = 0;
        Payload payload;
        physics::Vec3 centerOfMass;  // payload-local
        double mass = 1;
        physics::Vec3 lastLinear, lastAngular;
        int quietSteps = 0;
        bool done = false;
        std::vector<Impact> impacts;
    };

    bool isPayload(uint64_t userData) const;
    Body* find(uint64_t id);
    const Body* find(uint64_t id) const;
    physics::BodySettings makeBody(const Body& body) const;
    void rebuildCollision(const physics::Vec3& center);
    void resolveContacts();
    bool supported(const Body& body) const;
    void settle(Body& body);
    double fractureCost(TilePos cell) const;

    ChunkManager& chunks;
    WorldEditor& editor;
    const DataStorage<Block>& blocks;
    std::unique_ptr<physics::World> world;
    std::unique_ptr<VoxelCollision> colliders;
    std::vector<Body> bodies;
    double fractureJoulesPerHardness = 1000.0;
    uint64_t nextId = 1;
    Counters stats;
};

}  // namespace falling
