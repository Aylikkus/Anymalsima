#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "items/item_definition.hpp"
#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "world/placeables/placed_item_store.hpp"

// Native interaction sessions and declarative local UI (docs/handoff/items.md,
// step 16).
//
// A session binds one actor, one completed placed item, the item's current
// revision, a unique action claim and the panel shown for that pairing. Every
// event revalidates actor liveness, the item/revision, interaction range, the
// caller's permission and line of sight before it can return a declared
// action request. Luau returns only bounded plain data (labels, buttons,
// progress values, item slots and an optional request); it never receives a
// widget, native handle or another session's actor/item target.
namespace anym::actions {

inline constexpr double InteractionDefaultReachM = 3.0;
inline constexpr double InteractionMaxRangeM = 64.0;

enum class InteractionFailure : uint8_t {
    None = 0,
    NoSession,
    SessionClosed,
    InvalidActor,
    ActorDead,
    ActorIncapacitated,
    ForgedActor,
    UnknownTarget,
    TargetInactive,
    UnknownDefinition,
    UnknownItem,
    ItemMismatch,
    RevisionMismatch,
    InvalidPoint,
    OutOfRange,
    NoLineOfSight,
    PermissionDenied,
    UiRevisionMismatch,
    UnknownControl,
    DisabledControl,
    UndeclaredAction,
    UndeclaredRecipe,
    ForgedRequest,
    ScriptError,
};

const char* interactionFailureText(InteractionFailure failure);

// The caller's current view of the interacting actor. Only durable IDs and
// plain values cross the boundary; there is no ECS or player pointer.
struct InteractionActor {
    items::ActorId id = 0;
    Vec3d eye{};
    double reach_m = InteractionDefaultReachM;
    bool alive = true;
    bool incapacitated = false;
    items::OwnerId owner = 0;
};

// World checks that must run on the simulation owner. The default permits
// everything and is unobstructed; gameplay supplies a voxel line-of-sight
// adapter and can add ownership/claim policy.
class InteractionEnvironment {
   public:
    virtual ~InteractionEnvironment() = default;
    virtual bool lineOfSight(const Vec3d& from, const Vec3d& to) const {
        (void)from;
        (void)to;
        return true;
    }
    virtual bool canUse(const InteractionActor& actor,
                        const placeables::PlacedItemRecord& record) const {
        (void)actor;
        (void)record;
        return true;
    }
};

class OpenInteractionEnvironment final : public InteractionEnvironment {};

struct InteractionOpenRequest {
    InteractionActor actor;
    placeables::PlacedItemId placed = 0;
    // The revision the caller observed. A different current revision refuses
    // the session instead of silently addressing a moved object.
    uint64_t revision = 0;
    // Optional interaction point id. Empty selects the station use point, or
    // the first authored point, or the object's world bounds centre.
    std::string point;
    // Native storage panel source. Zero shows an empty storage panel.
    items::InventoryId storage_inventory = 0;
};

enum class InteractionRequestKind : uint8_t {
    Action,
    Recipe,
    StorageItem,
};

// A validated request for a later action service. This module never mutates
// world state; step 17 consumes these requests through the shared executor.
struct InteractionActionRequest {
    InteractionRequestKind kind = InteractionRequestKind::Action;
    std::string action;
    std::string recipe;
    std::string definition;
    items::ItemId item = 0;
    items::InventoryId inventory = 0;
    // Target/claim captured by the validated session. A later executor must
    // compare these against the live store before committing.
    placeables::PlacedItemId placed = 0;
    uint64_t revision = 0;
    items::ActionId claim = 0;
};

struct InteractionEvent {
    std::string control;
    // Revision of the panel the control was built from. A click from an old
    // panel is rejected rather than applied to a replacement panel.
    uint64_t ui_revision = 0;
    double value = 0.0;
};

struct InteractionResult {
    bool ok = false;
    InteractionFailure failure = InteractionFailure::None;
    std::string reason;

    explicit operator bool() const { return ok; }
};

struct InteractionEventResult {
    bool accepted = false;
    InteractionFailure failure = InteractionFailure::None;
    std::string reason;
    // True when the panel was replaced and callers must rebuild widgets.
    bool ui_changed = false;
    // Present only for a declared action/recipe/storage request. It is not
    // committed here; the caller validates current conditions again.
    std::optional<InteractionActionRequest> request;

    explicit operator bool() const { return accepted; }
};

struct InteractionSessionState {
    bool active = false;
    items::ActorId actor = 0;
    placeables::PlacedItemId placed = 0;
    items::ItemId item = 0;
    std::string definition;
    std::string point;
    uint64_t revision = 0;
    uint64_t ui_revision = 0;
    // Request offered by on_interact while the panel was built. It is never
    // committed here; callers inspect it or use the next control event.
    std::optional<InteractionActionRequest> pending_request;
    // Last validation failure, retained after the session closes so callers
    // and tests can report why it ended.
    InteractionFailure failure = InteractionFailure::None;
    std::string failure_reason;
    // Unique claim reserved for the session's future action. Zero when no
    // session is active.
    items::ActionId claim = 0;
    items::InventoryId storage_inventory = 0;
    items::InteractionUi ui;
};

// One active local interaction. `open` and `handle` are owner-thread only.
class InteractionSession {
   public:
    InteractionSession(items::ItemRegistry& registry, items::ItemStore& items,
                       placeables::PlacedItemStore& placed,
                       InteractionEnvironment& environment);
    ~InteractionSession() = default;

    InteractionSession(const InteractionSession&) = delete;
    InteractionSession& operator=(const InteractionSession&) = delete;

    // Closes any previous session, validates the target and asks the item's
    // on_interact callback for a panel. A missing script callback falls back
    // to the definition's declarative ui and then native capability controls.
    InteractionResult open(const InteractionOpenRequest& request);

    // Revalidates range, line of sight, permission, item/revision and actor
    // liveness. A failure closes the session.
    InteractionResult update(const InteractionActor& actor);

    // Revalidates, then processes one control event. Buttons may name a
    // declared action/recipe; on_ui may return a replacement panel and request.
    InteractionEventResult handle(const InteractionActor& actor,
                                  const InteractionEvent& event);

    InteractionResult close(
        InteractionFailure failure = InteractionFailure::None,
        std::string reason = {});
    // User/script cancellation is an ordinary close with no failure unless a
    // caller supplies one.
    InteractionResult cancel(std::string reason = {}) {
        return close(InteractionFailure::None, std::move(reason));
    }

    bool active() const { return state_.active; }
    const InteractionSessionState& state() const { return state_; }

   private:
    InteractionResult fail(InteractionFailure failure, std::string reason,
                           bool close_session);
    InteractionResult revalidate(const InteractionActor& actor);
    std::optional<Vec3d> pointWorld(const InteractionActor& actor,
                                    const items::ItemDefinition& definition,
                                    const placeables::PlacedItemRecord& record,
                                    std::string_view point,
                                    double* radius) const;
    const items::InteractionPoint* findPoint(
        const items::ItemDefinition& definition, std::string_view id) const;
    void buildPanel();
    void appendNativeControls();
    bool declaredAction(const items::ItemDefinition& definition,
                        std::string_view action) const;
    const items::Recipe* declaredRecipe(const items::ItemDefinition& definition,
                                        std::string_view recipe) const;
    std::optional<InteractionActionRequest> validateRequest(
        const items::ItemDefinition& definition,
        const scripting::ScriptValue& request, std::string& failure);
    void applyScriptResult(const scripting::ScriptValue& value,
                           bool allow_request, InteractionEventResult& result);
    scripting::ScriptValue contextValue(
        const std::string& event, const InteractionEvent* event_data) const;

    items::ItemRegistry& registry_;
    items::ItemStore& items_;
    placeables::PlacedItemStore& placed_;
    InteractionEnvironment& environment_;
    InteractionSessionState state_;
};

}  // namespace anym::actions
