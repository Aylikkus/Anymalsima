#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "items/item_definition.hpp"
#include "world/placeables/placed_item_store.hpp"

// Placement validation and the support graph (docs/handoff/items.md, step 10).
//
// Both placement modes go through one candidate result. `previewPlacement`
// and `commitPlacement` run the same validation against the same store and
// terrain revisions, so a rejected preview and a rejected commit report the
// same reason. Supported objects record the supporting placed ID and collider
// part; terrain support records no link. Attachment links are ordinary saved
// record data, so unloading the supporter's chunk does not invalidate them.
namespace anym::placeables {

enum class PlacementFailure : uint8_t {
    None = 0,
    UnknownDefinition,
    UnresolvedBounds,
    PlacementModeMismatch,
    InvalidPose,
    MissingItem,
    TerrainOverlap,
    ItemOverlap,
    TerrainUnloaded,
    LiquidDisplacement,
    UnsupportedFloor,
    UnsupportedWall,
    UnsupportedCeiling,
    SupportCycle,
    WorldChanged,
    StoreRejected,
};

// Stable, human-readable failure text. UI and tests compare the enum plus this
// string; the text never contains a transient pointer or address.
const char* placementFailureText(PlacementFailure failure);

// The world cells a placement validator may read. Return nullopt when the
// containing chunk is not resident, so a caller can distinguish "air" from
// "not known yet". The base terrain is a full cube per solid cell.
class PlacementTerrain {
   public:
    virtual ~PlacementTerrain() = default;

    // Global stamp for the terrain view. Zero disables the commit-time
    // revision comparison; a non-zero stamp must change whenever a solid cell
    // that could affect validation changes.
    virtual uint64_t revision() const = 0;

    // Canonical tile coordinates, Y up. The validator wraps X and Z through
    // the store's WorldWrap before asking.
    virtual std::optional<bool> solidAt(int64_t x, int64_t y,
                                        int64_t z) const = 0;
    // Whether a cell currently contains liquid. A certified full-cell item
    // may not overwrite liquid without an explicit accounted displacement
    // operation, which V1 does not have. std::nullopt means the cell is not
    // resident. Partial-cell items do not call this.
    virtual std::optional<bool> liquidAt(int64_t, int64_t, int64_t) const {
        return false;
    }
};

// Every cell is known air. Useful for placed-only content and tests.
class EmptyPlacementTerrain final : public PlacementTerrain {
   public:
    uint64_t revision() const override { return 1; }
    std::optional<bool> solidAt(int64_t, int64_t, int64_t) const override {
        return false;
    }
};

struct PlacementSupport {
    items::SupportKind kind = items::SupportKind::None;
    // Zero for terrain. A non-zero value is a stable placed ID and is saved on
    // the dependent record as its support attachment.
    PlacedItemId supporter = 0;
    // Supporter collider part name for model/manual collider support.
    std::string part;
    // World-space contact point and outward support normal.
    Vec3d point{};
    Vec3d normal{};

    bool operator==(const PlacementSupport&) const = default;
};

struct PlacementRequest {
    std::string definition;
    // Required for a completed record. A blueprint may omit it until its
    // construction completes.
    items::ItemId item = 0;
    Pose pose;
    items::OwnerId owner = 0;
    ConstructionPhase phase = ConstructionPhase::Complete;
    ConstructionSite construction;
    // Set only when this record is one part of a composite group. The anchor is
    // a separately placed record with no composite link of its own.
    PlacedItemId composite = 0;
    std::string composite_part;
};

struct PlacementResult {
    bool valid = false;
    PlacementFailure failure = PlacementFailure::None;
    std::string reason;
    // Canonicalized pose returned by both preview and commit.
    Pose pose;
    WorldAabb world_bounds;
    PlacementSupport support;
    // Non-zero only after a successful commit.
    PlacedItemId id = 0;
    uint64_t store_revision = 0;
    uint64_t terrain_revision = 0;

    explicit operator bool() const { return valid; }
};

// Revalidates only the support requirements of an existing placed record.
// Collision and overlap are not checked: support loss must not fail because
// the record is already at its own pose. `failure` distinguishes a genuinely
// unsupported record from one whose terrain is merely unloaded, so a cascade
// can leave an unloaded attachment untouched.
struct RecordSupport {
    bool supported = false;
    PlacementFailure failure = PlacementFailure::None;
    PlacementSupport support;
};

RecordSupport checkRecordSupport(const PlacedItemStore& store,
                                 const PlacementTerrain& terrain,
                                 const PlacedItemRecord& record);

// A picked world surface. Step 11's unified tile/item raycast can build this
// without exposing ChunkManager or an entity handle to item content.
struct PlacementSurface {
    enum class Kind : uint8_t { TerrainTile, PlacedCollider };

    Kind kind = Kind::TerrainTile;
    // TerrainTile: the solid tile that was hit.
    std::optional<WorldCell> terrain_tile;
    // PlacedCollider: the supporting record and collider part.
    PlacedItemId supporter = 0;
    std::string part;

    // World-space hit point and outward support normal.
    Vec3d point{};
    Vec3d normal{0.0, 1.0, 0.0};
    // Floor/wall when the hit identifies an authored support region.
    items::SupportRole role = items::SupportRole::None;
};

// Aligns an item's local attachment face to a picked surface and returns the
// pose a placement request should carry. Free items receive a continuous pose;
// snapped items use a grid anchor and quarter turn. The yaw is
// applied around the surface's up axis. Returns nullopt for non-finite input or
// an unknown support normal.
std::optional<Pose> alignToSurface(const items::ItemDefinition& item,
                                   const PlacementSurface& surface,
                                   double yaw_radians,
                                   std::string* error = nullptr);

// Pure validation. Never mutates the store.
PlacementResult previewPlacement(const PlacedItemStore& store,
                                 const PlacementTerrain& terrain,
                                 const PlacementRequest& request);

// Same geometry checks for callers that will create the instance on commit.
PlacementResult previewNewPlacement(const PlacedItemStore& store,
                                    const PlacementTerrain& terrain,
                                    const PlacementRequest& request);

// Validates again against the current store and terrain revisions, then
// creates the record atomically with its support attachment.
PlacementResult commitPlacement(PlacedItemStore& store,
                                const PlacementTerrain& terrain,
                                const PlacementRequest& request,
                                std::string* error = nullptr);

}  // namespace anym::placeables
