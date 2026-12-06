#pragma once

#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "actions/action_target.hpp"
#include "items/item_definition.hpp"
#include "scripting/item_script_loader.hpp"

// Native item, placeable, capability and recipe catalog compiled from the
// built-in Lua and JSON definitions. It never invokes Luau and never exposes
// script callbacks: queries operate on validated plain data (items.md, steps
// 4-5). Main/simulation owner thread only, like ItemScriptRegistry.
namespace anym::render {
class ModelCache;
struct ModelAsset;
}  // namespace anym::render

namespace anym::items {

enum class RegistryDiagnosticSeverity { Warning, Error };

struct RegistryDiagnostic {
    RegistryDiagnosticSeverity severity = RegistryDiagnosticSeverity::Error;
    std::string path;
    std::string item;
    std::string message;
};

struct CapabilityMatch {
    const ItemDefinition* item = nullptr;
    const Capability* capability = nullptr;
    const ActionDefinition* action = nullptr;
};

class ItemRegistry {
   public:
    ItemRegistry() = default;
    ~ItemRegistry() = default;

    ItemRegistry(const ItemRegistry&) = delete;
    ItemRegistry& operator=(const ItemRegistry&) = delete;
    ItemRegistry(ItemRegistry&&) noexcept = default;
    ItemRegistry& operator=(ItemRegistry&&) noexcept = default;

    // Loads assets/definitions.json through ItemScriptRegistry, then compiles
    // every successful script. Script-level failures keep their saved-key
    // placeholders; native validation failures leave an inert record too.
    void loadFromManifest(const std::filesystem::path& manifestPath,
                          const std::filesystem::path& assetRoot = {});

    // Compiles already-loaded script entries. Pointers in items() remain
    // valid until the next compile/load/reset.
    void compile(std::span<const scripting::ScriptEntry> entries);

    // Imports each item model through the shared CPU cache and resolves the
    // world-facing contracts that were deferred by step 5: gameplay bounds
    // from COLLIDER_BOUNDS, model collision, support containment, and the
    // mandatory-construction rule for resolved oversized bounds. Import or
    // validation failures leave the item inert with a diagnostic. Call after
    // load/compile and before item queries that need world geometry.
    void resolveModels(render::ModelCache& cache,
                       const std::filesystem::path& assetRoot = {});

    // Immutable imported model for a valid item, or null for inert/invalid
    // content. Owned by this registry and stable until the next reset/load.
    const render::ModelAsset* model(std::string_view key) const;
    std::shared_ptr<const render::ModelAsset> modelRef(
        std::string_view key) const;

    // Stable item keys present in an existing save. Unknown keys are compiled
    // as inert records with no capabilities, preserving them for a later
    // content update. Recompiles the current script entries.
    void setSavedKeys(std::span<const std::string> keys);

    void reset();

    // Returns placeholders and invalid definitions as inert records. Query
    // methods ignore them. Stable keys and source paths remain available.
    const ItemDefinition* find(std::string_view key) const;
    std::span<const ItemDefinition> items() const { return items_; }
    std::span<const RegistryDiagnostic> diagnostics() const {
        return diagnostics_;
    }
    const scripting::ItemScriptRegistry& scripts() const { return scripts_; }
    // The interaction session invokes validated event callbacks. Everything
    // else queries only the compiled plain-data catalog.
    scripting::ItemScriptRegistry& scripts() { return scripts_; }

    std::span<const ActionDefinition* const> actions() const {
        return actions_;
    }
    std::vector<const ActionDefinition*> findActions(
        std::string_view action) const;
    const Recipe* findRecipe(std::string_view id) const;

    // Tool capabilities whose target tags accept the world target. The first
    // overload considers every valid definition; the second only the given
    // actor-owned items and returns nothing for an empty span.
    std::vector<CapabilityMatch> findCapabilities(
        const actions::ActionTarget& target) const;
    std::vector<CapabilityMatch> findCapabilities(
        const actions::ActionTarget& target,
        std::span<const ItemDefinition* const> available) const;

    // Recipes referenced by any station capability of the item, in
    // declaration order and without duplicates.
    std::vector<const Recipe*> recipesForStation(
        const ItemDefinition& station) const;

    // The interaction point a station capability names, or its first point
    // when the capability names none. Null when the item is not a station or
    // has no points.
    const InteractionPoint* stationUsePoint(const ItemDefinition& station,
                                            std::string_view action = {}) const;

    const FoodDefinition* food(std::string_view itemKey) const;

    // Deterministic tag lookup for data-only construction salvage: returns the
    // valid definition with the lowest stable key that carries every tag.
    const ItemDefinition* findFirstWithTags(
        std::span<const std::string> tags) const;

   private:
    void addDiagnostic(RegistryDiagnosticSeverity severity, std::string path,
                       std::string item, std::string message);
    void invalidate(ItemDefinition& item, std::string message);
    void validateReferences();
    void buildCatalogs();
    void appendCapabilities(const ItemDefinition& item,
                            const actions::ActionTarget& target,
                            std::vector<CapabilityMatch>& result) const;

    scripting::ItemScriptRegistry scripts_;
    std::vector<ItemDefinition> items_;
    std::map<std::string, std::shared_ptr<const render::ModelAsset>,
             std::less<>>
        models_;
    std::vector<RegistryDiagnostic> diagnostics_;
    std::map<std::string, std::size_t> index_;
    std::vector<const ActionDefinition*> actions_;
    std::map<std::string, std::vector<const ActionDefinition*>> actionsById_;
    std::map<std::string, const Recipe*> recipesById_;
    std::vector<std::string> savedKeys_;
};

}  // namespace anym::items
