#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "actions/action_target.hpp"
#include "items/carry.hpp"
#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "world/placeables/placed_item_store.hpp"
#include "world/tile_pos.hpp"

// Shared mine, chop and cook execution (docs/handoff/items.md, step 17).
//
// The service owns persistent action IDs, work progress, next deadlines and
// target claims. A tool or station definition supplies the capability and
// recipe; this module supplies the native executor. Breaking does not happen
// immediately: the actor advances work against the target's hardness, modified
// by skill, strength, health, stamina, injuries and the tool's tier/work rate.
// Mining and chopping commit through WorldEditor, so the existing tree cut
// rules see the removed living wood. Cooking consumes its inputs and creates
// its outputs atomically in the item store.
//
// Every advance and commit re-reads the live target, its revision, the tool
// reservation and the input claims. A stale target or a lost claim fails the
// action instead of committing a duplicated or unrelated result.
namespace anym::actions {

inline constexpr double ActionWorkBaselineRate = 1.0;  // work units per second
inline constexpr double ActionBreakWorkBase = 1.0;
inline constexpr double ActionBreakWorkPerHardness = 1.0;
inline constexpr double ActionBaselineStrengthKg = 40.0;
inline constexpr double ActionMaxSkillLevel = 100.0;
inline constexpr double ActionToolTierBonus = 0.15;

// A fake actor used by headless tests and a future NPC executor. It contains
// only durable IDs and plain data: the carry profile supplies anatomy,
// strength and body condition; skills are learned levels from 0 to 100.
struct ActionActor {
    items::ActorCarryProfile profile;
    std::map<std::string, double, std::less<>> skills;

    items::ActorId id() const { return profile.id; }
    double skill(std::string_view name) const {
        const auto it = skills.find(name);
        return it == skills.end() ? 0.0 : it->second;
    }
};

// Individual terms that make up an actor's break work rate. Exposed so a
// future UI or AI can explain why an actor is slow, and so tests can check the
// rule instead of restating one aggregate number.
struct WorkPower {
    double skill = 1.0;
    double strength = 1.0;
    double health = 1.0;
    double stamina = 1.0;
    double injuries = 1.0;
    double tool = 1.0;

    double total() const;
};

// Total work for a block/tree target. Hardness is native block data.
double breakWork(const ActionTarget& target);
// Work per second for a mining or chopping capability.
double breakWorkRate(const ActionActor& actor,
                     const items::ActionDefinition& action,
                     const ActionTarget& target);
// Work per second for a cooking recipe. Cooking depends on skill and body
// condition, not on raw lifting strength.
double recipeWorkRate(const ActionActor& actor, const items::Recipe& recipe);
WorkPower breakPower(const ActionActor& actor,
                     const items::ActionDefinition& action,
                     const ActionTarget& target);
WorkPower recipePower(const ActionActor& actor, const items::Recipe& recipe);

enum class ActionKind : uint8_t { Break = 0, Recipe = 1 };

enum class ActionStatus : uint8_t {
    Reserved = 0,
    Active = 1,
    Interrupted = 2,
    Completed = 3,
    Cancelled = 4,
    Failed = 5,
};

const char* actionStatusText(ActionStatus status);

enum class ActionFailure : uint8_t {
    None = 0,
    UnknownAction,
    UnknownTool,
    UnknownDefinition,
    UnknownTarget,
    UnknownRecipe,
    TargetMismatch,
    TargetChanged,
    ToolReserved,
    TargetClaimed,
    WrongTool,
    WrongStatus,
    NotReady,
    InvalidAdvance,
    ActorMismatch,
    ActorUnavailable,
    NoStamina,
    PermissionDenied,
    OutOfReach,
    NoEnvironment,
    NoPlacedStore,
    InventoryMissing,
    StationUnavailable,
    StationRevision,
    RecipeNotDeclared,
    InputsMissing,
    OutputUnavailable,
    StoreRejected,
    WorldRejected,
};

const char* actionFailureText(ActionFailure failure);

struct ActionOutput {
    std::string definition;
    uint32_t count = 0;

    bool operator==(const ActionOutput&) const = default;
};

struct ActionConsumption {
    items::ItemId item = 0;
    uint32_t count = 0;

    bool operator==(const ActionConsumption&) const = default;
};

struct ActionEffectSummary {
    bool removes_block = false;
    bool tree_wood = false;
    std::string block_key;
    std::string species;
    TilePos tile{};
    std::vector<ActionConsumption> consumes;
    std::vector<ActionOutput> outputs;
};

// A compact plan or progress summary. The same shape describes an action
// before reservation, an in-flight action and a completed one.
struct ActionWorkSummary {
    items::ActionId id = 0;
    ActionKind kind = ActionKind::Break;
    ActionStatus status = ActionStatus::Reserved;
    std::string action;
    std::string target;
    std::vector<std::string> target_tags;
    std::string tool;
    int tool_tier = 0;
    std::string skill;
    double total_work = 0.0;
    double completed_work = 0.0;
    double remaining_work = 0.0;
    double progress = 0.0;
    double work_rate = 0.0;
    double progress_per_second = 0.0;
    double seconds_remaining = 0.0;
    double next_deadline = 0.0;
    double stamina_cost = 0.0;
    bool ready = false;
    ActionEffectSummary effects;
};

// The subset of an action that is persisted. Stable keys are stored, never
// pointers or capability indices.
struct ActionRecord {
    items::ActionId id = 0;
    ActionKind kind = ActionKind::Break;
    ActionStatus status = ActionStatus::Reserved;
    items::ActorId actor = 0;
    std::string action;

    // Break target.
    items::ItemId tool = 0;
    std::string tool_definition;
    std::string target_key;
    std::string target_block;
    std::string target_species;
    std::vector<std::string> target_tags;
    TilePos tile{};
    int target_hardness = 0;
    uint64_t target_revision = 0;
    bool tree_wood = false;

    // Recipe target.
    placeables::PlacedItemId station = 0;
    uint64_t station_revision = 0;
    std::string station_definition;
    std::string recipe;
    items::InventoryId inventory = 0;
    items::OwnerId owner = 0;
    std::vector<ActionConsumption> consumptions;
    std::vector<ActionOutput> outputs;

    // Progress and planning data.
    double total_work = 0.0;
    double completed_work = 0.0;
    double work_rate = 0.0;
    double stamina_cost = 0.0;
    double next_deadline = 0.0;
    int tool_tier = 0;
    std::string skill;
    uint32_t segments = 0;
    uint64_t revision = 1;

    bool operator==(const ActionRecord&) const = default;
};

struct ActionSnapshot {
    uint64_t next_action_id = 1;
    uint64_t revision = 1;
    std::vector<ActionRecord> actions;

    bool operator==(const ActionSnapshot&) const = default;
};

// Structural validation shared by the runtime service and actions.dat codec.
inline constexpr std::size_t ActionMaxKeyBytes = 256;
inline constexpr std::size_t ActionMaxTags = 32;
inline constexpr std::size_t ActionMaxOutputs = 64;
inline constexpr std::size_t ActionMaxActions = 1u << 20;
std::string validateActionSnapshot(const ActionSnapshot& snapshot);

// Live world access needed by break actions. The default environment refuses
// every target, so a service used only for recipes needs no world. The
// concrete EditorActionEnvironment calls WorldEditor.
class ActionEnvironment {
   public:
    virtual ~ActionEnvironment() = default;
    // Canonicalizes a wrapped tile and returns its current target, or nullopt
    // when the cell is unloaded or not a breakable solid.
    virtual std::optional<ActionTarget> breakTarget(TilePos tile,
                                                    std::string& reason) const {
        (void)tile;
        reason = "no world action environment";
        return std::nullopt;
    }
    virtual TilePos canonicalTile(TilePos tile) const { return tile; }
    // Removes the block through the authoritative world editor.
    virtual bool breakBlock(TilePos tile, std::string& reason) {
        (void)tile;
        reason = "no world action environment";
        return false;
    }
};

struct ActionReserveRequest {
    ActionKind kind = ActionKind::Break;
    items::ActorId actor = 0;
    items::ItemId tool = 0;
    TilePos tile{};
    // Optional break action key. Empty chooses the first matching capability.
    std::string action;
    placeables::PlacedItemId station = 0;
    uint64_t station_revision = 0;
    std::string recipe;
    items::InventoryId inventory = 0;
    items::OwnerId owner = 0;
    // A caller-supplied world check (reach, line of sight, permission). They
    // remain separate from the item/action contracts.
    bool reachable = true;
    bool permitted = true;
    double now = 0.0;
};

struct ActionResult {
    bool ok = false;
    ActionFailure failure = ActionFailure::None;
    std::string reason;
    items::ActionId action = 0;
    std::optional<ActionWorkSummary> summary;

    explicit operator bool() const { return ok; }
};

struct ActionAdvanceResult {
    bool ok = false;
    ActionFailure failure = ActionFailure::None;
    std::string reason;
    items::ActionId action = 0;
    double work_added = 0.0;
    double completed_work = 0.0;
    double remaining_work = 0.0;
    double work_rate = 0.0;
    double next_deadline = 0.0;
    bool ready = false;

    explicit operator bool() const { return ok; }
};

struct ActionCommitResult {
    bool ok = false;
    ActionFailure failure = ActionFailure::None;
    std::string reason;
    items::ActionId action = 0;
    ActionEffectSummary effects;
    std::vector<items::ItemId> produced;
    double stamina_cost = 0.0;
    uint32_t segment = 0;

    explicit operator bool() const { return ok; }
};

// Owner-thread native executor. It never runs Luau and never stores ECS,
// Jolt, bgfx or script handles.
class ActionService {
   public:
    ActionService(items::ItemRegistry& registry, items::ItemStore& items,
                  placeables::PlacedItemStore* placed = nullptr,
                  ActionEnvironment* environment = nullptr);
    ~ActionService() = default;

    ActionService(const ActionService&) = delete;
    ActionService& operator=(const ActionService&) = delete;

    // Validates the tool/station, target, recipe, inventory inputs and claims,
    // then stores a Reserved action. No world or inventory state changes
    // except the tool/input/target claims.
    ActionResult reserve(const ActionReserveRequest& request,
                         const ActionActor& actor);

    // Reserved -> Active. The work rate and next deadline are captured here.
    ActionResult start(items::ActionId action, const ActionActor& actor,
                       double now);

    // Adds work for `seconds` and revalidates the live target and claims.
    // Repeated small steps and one large step produce the same progress.
    ActionAdvanceResult advance(items::ActionId action,
                                const ActionActor& actor, double now,
                                double seconds);

    // Stops progress, releases every claim and keeps completed work so a
    // later resume can continue. The record survives a save.
    ActionResult interrupt(items::ActionId action, std::string reason = {});

    // Re-acquires the target and item claims after an interruption and
    // continues the saved progress.
    ActionResult resume(items::ActionId action, const ActionActor& actor,
                        double now);

    // Requires full progress, revalidates again, then performs the effect
    // exactly once. Claims are released on success and on failure.
    ActionCommitResult commit(items::ActionId action);

    // Terminal cancellation. Unlike interrupt, the record is not resumable.
    ActionResult cancel(items::ActionId action, std::string reason = {});
    // The explicit claim-release seam used by callers that abandon work.
    ActionResult release(items::ActionId action, std::string reason = {}) {
        return cancel(action, std::move(reason));
    }

    const ActionRecord* find(items::ActionId action) const;
    std::optional<ActionWorkSummary> summary(items::ActionId action) const;
    std::vector<ActionWorkSummary> summaries() const;
    // Records in Reserved/Active state that own a tile or placed target.
    std::vector<items::ActionId> activeActions() const;

    ActionSnapshot snapshot() const;
    // Returns an empty string on success, otherwise a validation or claim
    // conflict reason. Existing claims are replaced.
    std::string restore(const ActionSnapshot& snapshot);

    uint64_t revision() const { return revision_; }

   private:
    void touch(ActionRecord& record);
    void fail(ActionRecord& record, ActionFailure failure, std::string reason);
    void releaseClaims(ActionRecord& record);
    bool acquireTargetClaim(ActionRecord& record, std::string& reason);
    void releaseTargetClaim(const ActionRecord& record);
    const items::ItemDefinition* stationDefinition(
        const ActionRecord& record) const;
    ActionFailure resolveBreak(const ActionRecord& record,
                               const items::ActionDefinition*& action,
                               std::string& reason) const;
    ActionFailure resolveRecipe(const ActionRecord& record,
                                const items::Recipe*& recipe,
                                const items::ItemDefinition*& station,
                                std::string& reason) const;
    ActionFailure planRecipeInputs(ActionRecord& record, std::string& reason);
    bool reserveRecipeInputs(ActionRecord& record, std::string& reason);
    ActionFailure revalidateClaims(const ActionRecord& record,
                                   std::string& reason) const;
    ActionWorkSummary summarize(const ActionRecord& record) const;

    items::ItemRegistry& registry_;
    items::ItemStore& items_;
    placeables::PlacedItemStore* placed_ = nullptr;
    ActionEnvironment* environment_ = nullptr;
    std::map<items::ActionId, ActionRecord> records_;
    std::unordered_map<TilePos, items::ActionId> tileClaims_;
    std::unordered_map<placeables::PlacedItemId, items::ActionId> placedClaims_;
    uint64_t next_action_id_ = 1;
    uint64_t revision_ = 1;
    std::string last_failure_;
};

}  // namespace anym::actions
