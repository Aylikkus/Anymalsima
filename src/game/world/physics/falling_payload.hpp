#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

#include "physics/physics.hpp"
#include "world/physics/voxel_collision.hpp"
#include "world/tile_pos.hpp"
#include "world/topology/surface_topology.hpp"

class ChunkManager;
struct ChunkCoord;
class WorldEditor;
template <typename T>
class DataStorage;
struct Block;
struct TreeSkeleton;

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
    uint16_t cut = 0;
    bool trunk = false;
    bool depositsWood = true;
    std::string species;
    std::shared_ptr<const TreeSkeleton> crown;
};

struct Spawn {
    // World position of the payload's local origin.
    physics::Vec3 position;
    physics::Quat rotation;
    physics::Vec3 linearVelocity;
    physics::Vec3 angularVelocity;
    // A newly severed trunk tips around the downhill rim of its cut.
    // Checkpoints already contain the resulting pose and velocities.
    std::optional<physics::Vec3> tipDirection = std::nullopt;
};

struct Record {
    Payload payload;
    Spawn motion;
    std::vector<uint64_t> hitActors;
    bool impacted = false;
    uint16_t supportedSteps = 0;
    // True when the checkpoint was taken after the body stopped and began
    // writing its cells back as tiles. A reload resumes that deposit at the
    // saved pose instead of simulating the body again, so no cell is written
    // twice at a slightly different rest pose.
    bool settling = false;
};

struct Actor {
    uint64_t id;
    physics::Vec3 feet;
    double radius, height;
};

struct ActorHit {
    uint64_t actor;
    unsigned damage;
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
    bool hasTreeFall(uint64_t source, uint16_t cut, bool trunk) const;
    void update(double dt, std::span<const Actor> actors = {});
    std::vector<Record> checkpoint() const;
    void restore(std::vector<Record> records);
    std::vector<ActorHit> takeActorHits();
    void discardSettled();
    const std::vector<TilePos>& terrainChanges() const { return edits; }
    void clearTerrainChanges() { edits.clear(); }
    void forEachActive(const std::function<void(uint64_t, const Payload&,
                                                physics::Pose)>& fn) const;
    std::function<bool(const ChunkCoord&)> requestSlab;
    // Apply one deliberate signed-chart transform to every live body (pose,
    // velocity and settling deposit). Used when the player camera rebases.
    void rebase(const SurfaceTransform& transform);
    void clear();

    size_t active() const;
    bool has(uint64_t id) const;
    bool settled(uint64_t id) const;
    const std::vector<Impact>& impacts(uint64_t id) const;
    // Mesh origin and rotation for a moving or settling body, for a draw.
    std::optional<physics::Pose> meshPose(uint64_t id) const;
    const Payload* payload(uint64_t id) const;

    struct Counters {
        size_t damageCalls = 0;
        size_t removed = 0;
        size_t settled = 0;
        size_t depositRequests = 0;
        size_t depositPlaced = 0;
        size_t depositDuplicate = 0;
        size_t depositSolid = 0;
        size_t depositOutside = 0;
        size_t depositRejected = 0;
        size_t depositDeferred = 0;
        size_t depositRemaining = 0;
        size_t contacts = 0;
        size_t hardHits = 0;
        size_t strikes = 0;
        size_t colliderSlabs = 0;
        size_t physicsBodies = 0;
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
        bool retriedTip = false;
        uint16_t supportedSteps = 0;
        bool supported = false;
        bool wasSupported = false;
        int uprightQuietSteps = 0;
        double supportMin = 0, supportMax = 0;
        int perchSteps = 0;
        int perchSide = 1;
        int perchAttempts = 0;
        int stuckSteps = 0;
        bool perched = false;
        bool impacted = false;
        bool enabled = true;
        bool canHitActors = true;
        physics::Vec3 boundsMin, boundsMax;
        std::vector<std::pair<physics::Vec3, physics::Vec3>> collisionBounds;
        std::vector<physics::SubShape> shapes;
        std::vector<physics::Vec3> terrain;
        physics::Pose beforeStep;
        std::vector<uint64_t> hitActors;
        bool done = false;
        std::vector<Impact> impacts;
        // Settlement deposits the wood over several updates so a huge fall
        // does not stall one frame. `deferred` cells wait for their chunk.
        struct Deposit {
            TilePos pos;
            uint8_t block = 0;
        };
        physics::Pose depositPose;
        std::vector<Deposit> deferred;
        std::unordered_set<TilePos> depositSeen;
        size_t depositCursor = 0;
        bool settling = false;
    };

    bool isPayload(uint64_t userData) const;
    Body* find(uint64_t id);
    const Body* find(uint64_t id) const;
    physics::BodySettings makeBody(const Body& body) const;
    Spawn tipTrunk(const Body& body, physics::Pose pose,
                   physics::Vec3 direction, double speed) const;
    void sweptTerrain(Body& body) const;
    bool acquireTerrain(const Body& body);
    void hitActors(Body& body, physics::Pose before,
                   std::span<const Actor> actors);
    void resolveContacts();
    void settle(Body& body);
    // Deposits a bounded slice of a settling body's wood. Returns true when
    // every cell has been applied (or discarded as occupied/out of world).
    bool depositSome(Body& body, double budgetMs);

    ChunkManager& chunks;
    WorldEditor& editor;
    const DataStorage<Block>& blocks;
    std::unique_ptr<physics::World> world;
    std::unique_ptr<VoxelCollision> colliders;
    std::vector<Body> bodies;
    double fractureJoulesPerHardness = 1000.0;
    uint64_t nextId = 1;
    Counters stats;
    double accumulator = 0;
    std::vector<ActorHit> actorHits;
    std::vector<TilePos> edits;
};

}  // namespace falling
