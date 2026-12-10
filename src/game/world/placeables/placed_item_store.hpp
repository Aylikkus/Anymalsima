#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/geometry.hpp"
#include "items/item_store.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world_wrap.hpp"

// Authoritative world-scope placed-object store (items.md, step 9).
//
// A placed record owns a canonical snapped or free pose, its transformed
// world AABB and a chunk bucket index. Queries always resolve the nearest
// wrapped image, so an object that crosses a chunk, region, X or Z seam is
// still found exactly once. Drawing and collision residency are derived from
// the covered chunks rather than the anchor's chunk alone.
//
// Construction sites reserve their footprint and remain queryable, but only a
// completed record contributes collision residency or full solid cells.
namespace anym::items {
class ItemRegistry;
}

namespace anym::placeables {

using PlacedItemId = uint64_t;

// Free poses that placed full cells must be aligned with this epsilon to be
// certified as filling world tiles.
inline constexpr double GridAlignEpsilon = 1e-6;
inline constexpr std::size_t PlacedMaxKeyBytes = 128;
inline constexpr std::size_t PlacedMaxPartBytes = 64;
inline constexpr std::size_t PlacedMaxDelivered = 256;

struct Rotation {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double w = 1.0;

    bool operator==(const Rotation&) const = default;
};

struct SnappedPose {
    // Canonical integer tile anchor. Y may be negative for future layers.
    int64_t x = 0;
    int64_t y = 0;
    int64_t z = 0;
    // Quarter turns around +Y, 0-3.
    uint8_t yaw = 0;

    // Bit 0 and bit 1 add half a tile to X and Z, respectively.
    uint8_t halfSteps = 0;

    Vec3d origin() const {
        return {double(x) + ((halfSteps & 1) ? .5 : 0.), double(y),
                double(z) + ((halfSteps & 2) ? .5 : 0.)};
    }

    bool operator==(const SnappedPose&) const = default;
};

struct FreePose {
    // Double-precision world position in tiles. X and Z are stored canonical.
    Vec3d position{0.0, 0.0, 0.0};
    // Normalized orientation quaternion in (x, y, z, w) order.
    Rotation rotation{};

    bool operator==(const FreePose&) const = default;
};

struct Pose {
    items::PlacementMode mode = items::PlacementMode::Snapped;
    SnappedPose snapped;
    FreePose free;

    static Pose anchored(int64_t x, int64_t y, int64_t z, uint8_t yaw = 0) {
        Pose pose;
        pose.mode = items::PlacementMode::Snapped;
        pose.snapped = {x, y, z, yaw};
        return pose;
    }
    static Pose freeAt(Vec3d position, Rotation rotation = {}) {
        Pose pose;
        pose.mode = items::PlacementMode::Free;
        pose.free.position = position;
        pose.free.rotation = rotation;
        return pose;
    }

    bool operator==(const Pose&) const = default;
};

struct WorldAabb {
    Vec3d min{};
    Vec3d max{};

    Vec3d center() const {
        return {(min.x + max.x) * 0.5, (min.y + max.y) * 0.5,
                (min.z + max.z) * 0.5};
    }
    bool valid() const {
        return min.x < max.x && min.y < max.y && min.z < max.z;
    }
    bool operator==(const WorldAabb&) const = default;
};

struct PlacedChunk {
    int32_t x = 0;
    int32_t y = 0;
    int32_t z = 0;

    auto operator<=>(const PlacedChunk&) const = default;
    bool operator==(const PlacedChunk&) const = default;
};

// A construction site is still a placed record: it reserves its footprint,
// but exposes only blueprint/staging state until complete. Work progress and
// delivered materials are plain data so an NPC can plan without a resident
// model, collider or Luau state.
enum class ConstructionPhase : uint8_t {
    Complete = 0,
    Blueprint = 1,
    Building = 2,
};

struct DeliveredMaterial {
    std::string definition;
    uint32_t count = 0;

    bool operator==(const DeliveredMaterial&) const = default;
};

struct ConstructionSite {
    double work_completed = 0.0;
    uint32_t completed_stages = 0;
    std::vector<DeliveredMaterial> delivered;

    bool operator==(const ConstructionSite&) const = default;
};

struct PlacedItemRecord {
    PlacedItemId id = 0;
    // Unique world item instance, or zero while a blueprint has not produced
    // its completed instance yet.
    items::ItemId item = 0;
    std::string definition;
    Pose pose;
    items::OwnerId owner = 0;
    // Support/composite links are stable placed IDs, never ECS handles. The
    // support graph rules land in step 10; the codec already round-trips them.
    PlacedItemId support = 0;
    std::string support_part;
    PlacedItemId composite = 0;
    std::string composite_part;
    // Monotonic revision used by physics/presentation invalidation.
    uint64_t revision = 0;
    ConstructionPhase phase = ConstructionPhase::Complete;
    ConstructionSite construction;

    bool active() const { return phase == ConstructionPhase::Complete; }
    bool reservesPlacement() const { return true; }
    bool hasFullCells() const { return active(); }

    bool operator==(const PlacedItemRecord&) const = default;
};

struct PlacedItemSnapshot {
    uint64_t next_placed_id = 1;
    // Monotonic revision covering every placement mutation and the published
    // full-cell snapshot.
    uint64_t revision = 1;
    std::vector<PlacedItemRecord> records;

    bool operator==(const PlacedItemSnapshot&) const = default;
};

// Empty on success, otherwise a human-readable reason. Shared by the store,
// codec and tests so a malformed file cannot create a half-valid graph.
std::string validatePlacedItemSnapshot(const PlacedItemSnapshot& snapshot);

struct PlacedItemInit {
    std::string definition;
    items::ItemId item = 0;
    Pose pose;
    items::OwnerId owner = 0;
    ConstructionPhase phase = ConstructionPhase::Complete;
    ConstructionSite construction;
    PlacedItemId support = 0;
    std::string support_part;
    PlacedItemId composite = 0;
    std::string composite_part;
};

struct WorldCell {
    int64_t x = 0;
    int64_t y = 0;
    int64_t z = 0;

    auto operator<=>(const WorldCell&) const = default;
    bool operator==(const WorldCell&) const = default;
};

struct FullCell {
    WorldCell cell;
    PlacedItemId owner = 0;

    bool operator==(const FullCell&) const = default;
};

struct FullCellSnapshot {
    uint64_t revision = 0;
    // Sorted by cell coordinate. Duplicate cells keep the lowest placed ID so
    // an unresolved authoring overlap still produces one occupancy answer.
    std::vector<FullCell> cells;

    bool operator==(const FullCellSnapshot&) const = default;
};

// Presentation and collision sets for a group of resident chunks. IDs are
// unique and sorted; a record spanning several chunks appears once. Chunk Y
// is the vertical slab, so a tall rotated object does not collapse into one
// horizontal bucket.
struct Residency {
    std::vector<PlacedItemId> presentation;
    std::vector<PlacedItemId> collision;
    std::vector<PlacedItemId> full_cells;

    bool operator==(const Residency&) const = default;
};

// One visible signed image of a placed record. `pose` is the anchor pose in
// the caller's unwrapped chart; a Rotate180 image turns the whole object about
// its own anchor (two snapped quarter turns, pi radians for free poses).
// `bounds` are the oriented image bounds, not the canonical pose's AABB.
//
// The same canonical record is one saved object. Distinct required images at
// an octahedral side midpoint share `id` and are not duplicate records.
struct PlacedItemImage {
    PlacedItemId id = 0;
    uint64_t revision = 0;
    FreePose pose;
    WorldAabb bounds;
    SurfaceTurn turn = SurfaceTurn::Identity;

    bool operator==(const PlacedItemImage&) const = default;
};

// Presentation/collision residency per signed image. The same placed ID may
// appear once per required image at a side midpoint; `imageX/imageZ` are the
// image's anchor tile. The saved record remains unique.
struct ResidencyImage {
    PlacedItemId id = 0;
    int64_t imageX = 0;
    int64_t imageZ = 0;
    SurfaceTurn turn = SurfaceTurn::Identity;

    auto operator<=>(const ResidencyImage&) const = default;
    bool operator==(const ResidencyImage&) const = default;
};

struct ImageResidency {
    std::vector<ResidencyImage> presentation;
    std::vector<ResidencyImage> collision;
    std::vector<ResidencyImage> full_cells;

    bool operator==(const ImageResidency&) const = default;
};

Rotation yawRotation(uint8_t yaw);
FreePose resolvedPose(const Pose& pose);
Rotation normalizedRotation(Rotation rotation);
bool finiteRotation(const Rotation& rotation);
bool normalizedRotationValid(const Rotation& rotation, double epsilon = 1e-4);
Vec3d rotatePoint(const Rotation& rotation, const Vec3d& point);

// World cells a definition certifies as full at a canonical pose. Snapped
// poses always qualify; a free pose qualifies only when its rotation is a
// quarter turn and its position is integral within GridAlignEpsilon. Returns
// an empty list otherwise, so a freely rotating object cannot claim a whole
// world tile. Results are unique and deterministic.
std::vector<WorldCell> fullCellWorldCells(
    const items::PlaceableDefinition& definition, const Pose& pose,
    const WorldWrap& wrap);
// Canonical cells for the shape-aware topology. A sphere canonicalizes every
// authored cell with the joint integer rule, so a rotated image cannot write
// a different full cell.
std::vector<WorldCell> fullCellWorldCells(
    const items::PlaceableDefinition& definition, const Pose& pose,
    const SurfaceTopology& topology);

// Authoritative main/simulation-owner placed store. No EnTT, Jolt, bgfx or
// Luau handle ever enters a record or snapshot.
class PlacedItemStore {
   public:
    explicit PlacedItemStore(const items::ItemRegistry* registry = nullptr);
    ~PlacedItemStore() = default;

    PlacedItemStore(const PlacedItemStore&) = delete;
    PlacedItemStore& operator=(const PlacedItemStore&) = delete;
    PlacedItemStore(PlacedItemStore&&) noexcept = default;
    PlacedItemStore& operator=(PlacedItemStore&&) noexcept = default;

    void setRegistry(const items::ItemRegistry* registry);
    const items::ItemRegistry* registry() const { return registry_; }

    // The wrap must be set before restore so saved canonical coordinates are
    // interpreted in the same periodic domain. Torus callers keep the old
    // shorthand; sphere callers pass World::topology().
    void setWorldWrap(WorldWrap wrap);
    void setTopology(SurfaceTopology topology);
    const SurfaceTopology& topology() const { return topology_; }
    WorldWrap worldWrap() const { return topology_.wrap(); }

    // Canonical saved pose. A sphere free pose reflects its rotation when the
    // continuous canonical point lands in a Rotate180 image, and a snapped
    // pose gains two quarter turns. The closed upper alias N is kept.
    Pose canonicalPose(const Pose& pose) const;

    PlacedItemId create(PlacedItemInit init, std::string* error = nullptr);
    bool remove(PlacedItemId id);
    bool updatePose(PlacedItemId id, const Pose& pose,
                    std::string* error = nullptr);
    bool setConstructionPhase(PlacedItemId id, ConstructionPhase phase,
                              std::string* error = nullptr);
    bool setConstructionSite(PlacedItemId id, ConstructionSite site,
                             std::string* error = nullptr);
    // Assigns the unique item instance produced by a completed blueprint. The
    // record stays inactive until setConstructionPhase activates it.
    bool assignItem(PlacedItemId id, items::ItemId item,
                    std::string* error = nullptr);
    bool setLinks(PlacedItemId id, PlacedItemId support,
                  std::string support_part, PlacedItemId composite,
                  std::string composite_part, std::string* error = nullptr);

    const PlacedItemRecord* find(PlacedItemId id) const;
    PlacedItemRecord* find(PlacedItemId id);
    std::span<const PlacedItemRecord* const> records() const {
        return recordView_;
    }
    const std::map<PlacedItemId, PlacedItemRecord>& recordMap() const {
        return records_;
    }

    // Immutable definition geometry. Unresolved or unknown definitions return
    // null and contribute no query result, collision or full cells.
    const items::PlaceableDefinition* placeable(
        const PlacedItemRecord& record) const;
    std::optional<items::LocalBounds> localBounds(
        const PlacedItemRecord& record) const;
    std::optional<WorldAabb> worldBounds(const PlacedItemRecord& record) const;
    std::optional<WorldAabb> worldBounds(PlacedItemId id) const;
    std::vector<PlacedChunk> coveredChunks(PlacedItemId id) const;

    // Exact transformed-AABB overlap. Results are unique and sorted by placed
    // ID: one saved object is returned once even when two required images
    // reach the query area.
    std::vector<PlacedItemId> query(const WorldAabb& area) const;
    std::vector<PlacedItemId> queryChunk(PlacedChunk chunk) const;
    std::vector<PlacedItemId> queryChunk(int64_t chunkX, int64_t chunkY,
                                         int64_t chunkZ) const;
    // Every vertical chunk in a canonical chunk column.
    std::vector<PlacedItemId> queryColumn(int64_t chunkX, int64_t chunkZ) const;
    std::vector<PlacedItemId> queryRegion(PlacedChunk region) const;
    std::vector<PlacedItemId> queryRegion(int64_t regionX,
                                          int64_t regionZ) const;

    // Deterministic nearest signed image of one record for ordinary consumers
    // (a single draw, interaction distance, a probe focus). Correctness-
    // critical coverage must use `images`.
    std::optional<PlacedItemImage> nearestImage(const PlacedItemRecord& record,
                                                double focusX,
                                                double focusZ) const;
    std::optional<PlacedItemImage> nearestImage(PlacedItemId id, double focusX,
                                                double focusZ) const;
    // Every required signed image whose transformed bounds overlap `area`.
    // Deduplicated by full signed image, never only by canonical ID. On a
    // sphere a side-midpoint object can legitimately return two images with
    // the same `id`.
    std::vector<PlacedItemImage> images(const WorldAabb& area,
                                        bool includeBlueprints = true) const;
    std::vector<PlacedItemImage> imagesInChunk(
        PlacedChunk chunk, bool includeBlueprints = true) const;

    Residency residencyFor(std::span<const PlacedChunk> chunks) const;
    // Per-image presentation/collision residency. Use this on a sphere so a
    // side-midpoint record contributes its distinct required images while
    // storage and mutation still see one ID.
    ImageResidency imageResidencyFor(std::span<const PlacedChunk> chunks) const;

    // Sparse full-cell occupancy for sky/light/fluid consumers. Only complete
    // records whose final pose is grid-aligned contribute. Local cells are
    // integer offsets from the snapped anchor, or from a free pose's rounded
    // position when its rotation is a quarter turn and its position is
    // integral within GridAlignEpsilon.
    FullCellSnapshot fullCellSnapshot() const;
    uint64_t revision() const { return revision_; }

    PlacedItemSnapshot snapshot() const;
    // Replaces the whole store. Throws SerializationError on malformed
    // snapshots. Unknown definition keys stay preserved but are not indexed.
    void restore(const PlacedItemSnapshot& snapshot);
    void clear();

   private:
    void advanceRevision();
    void bumpRevision(PlacedItemRecord& record);
    void canonicalize(Pose& pose) const;
    void reindex(PlacedItemId id);
    void dropIndex(PlacedItemId id);
    void rebuildIndex();
    void rebuildRecordView();
    void clearDanglingLinks(PlacedItemId removed);
    bool validatePose(const Pose& pose, std::string* error) const;

    PlacedItemImage imageFor(const PlacedItemRecord& record,
                             const PointImage& image) const;
    std::vector<PlacedItemId> candidates(const WorldAabb& area) const;

    const items::ItemRegistry* registry_ = nullptr;
    SurfaceTopology topology_{};
    std::map<PlacedItemId, PlacedItemRecord> records_;
    std::map<PlacedItemId, WorldAabb> bounds_;
    std::map<PlacedItemId, std::vector<PlacedChunk>> coverage_;
    std::map<PlacedChunk, std::set<PlacedItemId>> chunks_;
    std::vector<const PlacedItemRecord*> recordView_;
    uint64_t next_placed_id_ = 1;
    uint64_t revision_ = 1;
};

}  // namespace anym::placeables
