#pragma once

// Loader for built-in item definitions written as Lua or JSON.
//
// V1 content lives beneath assets/data/items and is listed by the generated
// `item_definitions` (*.item.json) and `item_scripts` (*.lua) arrays in
// assets/definitions.json. A standalone Lua script returns a complete
// definition. A JSON definition is converted natively; when it names a
// behavior-only `script`, that script runs in its own environment and may
// supply only api_version, callbacks and ui. Every Luau execution gets a fresh
// environment inside one sandboxed state. The loader compiles bounded source,
// loads the resulting bytecode, and converts the result into bounded plain
// data; Luau values never reach save files and scripts never receive native
// pointers. ItemRegistry compiles these declarations into the native
// item/capability/action registry.
//
// Luau gives us a maintained sandbox (`luaL_sandbox`), typed source, and an
// optional native-codegen library for later hot paths. This loader opens only
// base, table, string, math, bit32 and utf8; os, debug, buffer, vector,
// coroutine, require and native modules are not exposed. The per-script
// environment is a fresh table, library copies are read-only, and completions
// are bounded by source/bytecode size, safepoint/time and memory budgets.
// Budget, output and conversion failures disable the individual script with a
// diagnostic; they do not abort loading other scripts. The registry and its
// Luau state are owner-thread only.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace anym::scripting {

// Bump only when the accepted definition shape changes. Saved content records
// the version that produced them; this loader rejects unknown versions.
inline constexpr int ItemScriptApiVersion = 1;

enum class ScriptValueKind {
    Nil,
    Boolean,
    Number,
    String,
    Array,
    Object,
    // A top-level Luau function. The callable itself is retained as a Luau
    // registry reference in ScriptDefinition::callbacks, never serialized.
    Function,
};

// Bounded nil/boolean/number/string/array/object data produced by a script.
// Object keys are sorted; array indices are contiguous from one.
struct ScriptValue {
    ScriptValueKind kind = ScriptValueKind::Nil;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<ScriptValue> array;
    std::map<std::string, ScriptValue> object;

    bool isNil() const { return kind == ScriptValueKind::Nil; }
    bool isObject() const { return kind == ScriptValueKind::Object; }
    bool isArray() const { return kind == ScriptValueKind::Array; }
    const ScriptValue* find(std::string_view key) const;
    const ScriptValue* at(std::size_t index) const;
};

struct ScriptDefinition {
    std::string id;
    int apiVersion = 0;
    std::string sourcePath;
    // Set only for a JSON definition whose behavior comes from a linked Luau
    // script. The declarative fields always live in the JSON file.
    std::string behaviorPath;
    ScriptValue value;
    // Top-level function fields keyed by their field name. These are Luau
    // registry references owned by ItemScriptRegistry; they are opaque to
    // callers and must never be serialized. Scripts in another environment
    // cannot reach them.
    std::map<std::string, int> callbacks;
};

// A loaded definition or an inert placeholder for a saved item whose script
// was removed or failed to load. Placeholders keep the stable key and expose
// no definition or capability.
struct ScriptEntry {
    std::string id;
    bool placeholder = false;
    ScriptDefinition definition;
};

enum class ScriptDiagnosticSeverity { Warning, Error };

struct ScriptDiagnostic {
    ScriptDiagnosticSeverity severity = ScriptDiagnosticSeverity::Error;
    std::string path;
    std::string message;
};

// One bounded event callback result. A callback that returns no value yields
// ScriptValueKind::Nil; a missing callback leaves `ok` false with `error`
// naming the absent field. Scripts never receive or return native handles.
struct ScriptCallResult {
    bool ok = false;
    ScriptValue value;
    std::string error;
};

struct ItemScriptLimits {
    std::size_t maxManifestBytes = 16 * 1024 * 1024;
    std::size_t maxSourceBytes = 256 * 1024;
    std::size_t maxJsonBytes = 1024 * 1024;
    std::size_t maxBytecodeBytes = 2 * 1024 * 1024;
    std::size_t maxManifestEntries = 4096;
    std::size_t maxScripts = 1024;
    std::size_t maxPathBytes = 512;
    std::size_t maxIdBytes = 128;
    std::size_t maxDiagnosticBytes = 4096;

    // One state is shared by every built-in script. The script budget covers
    // allocations made while that script executes, measured from its own
    // baseline. The hard limit covers the state plus all retained callbacks.
    std::size_t maxStateBytes = 32 * 1024 * 1024;
    std::size_t maxScriptMemoryBytes = 4 * 1024 * 1024;

    // Luau interrupts run at VM safepoints (loop back edges, calls and
    // returns), which is the deterministic instruction-like budget available
    // through its public C API.
    std::uint64_t maxSafepoints = 1'000'000;
    std::chrono::milliseconds maxScriptTime{250};

    std::size_t maxValueDepth = 32;
    std::size_t maxValueNodes = 65536;
    std::size_t maxCallbacks = 16;
    std::size_t maxStringBytes = 64 * 1024;
    std::size_t maxValueBytes = 4 * 1024 * 1024;
    std::size_t maxPrintBytes = 4 * 1024;
};

// Owns the Luau state and the converted definitions. Loaded entries follow
// manifest order; placeholders follow in stable key order. Pointers returned
// by find/entries stay valid until the next load/reset or destruction.
class ItemScriptRegistry {
   public:
    explicit ItemScriptRegistry(ItemScriptLimits limits = {});
    ~ItemScriptRegistry();

    ItemScriptRegistry(const ItemScriptRegistry&) = delete;
    ItemScriptRegistry& operator=(const ItemScriptRegistry&) = delete;
    ItemScriptRegistry(ItemScriptRegistry&&) noexcept;
    ItemScriptRegistry& operator=(ItemScriptRegistry&&) noexcept;

    // Reads assets/definitions.json, validates every item_scripts path, then
    // runs the scripts in manifest order. A malformed manifest is a fatal
    // configuration error (throws); individual script failures are
    // diagnostics. Saved keys set before the call are preserved and resolved
    // again afterwards.
    void loadFromManifest(const std::filesystem::path& manifestPath,
                          const std::filesystem::path& assetRoot = {});

    // Stable item keys present in an existing save. Keys without a successful
    // definition become inert placeholders. May be called before or after a
    // load; duplicate keys are ignored.
    void setSavedKeys(std::span<const std::string> keys);

    // Drops definitions, diagnostics and saved-key placeholders. Luau objects
    // retained for callbacks are released.
    void reset();

    const ScriptEntry* find(std::string_view id) const;
    // True for a loaded definition that retained this top-level callback.
    bool hasCallback(std::string_view id, std::string_view callback) const;
    // Invokes one retained top-level callback with bounded plain-data
    // arguments and converts its result back to bounded plain data. Scripts
    // are never called by the registry during loading or by NPC queries; the
    // interaction session calls these only after native validation.
    ScriptCallResult call(std::string_view id, std::string_view callback,
                          const ScriptValue& context);
    std::span<const ScriptEntry> entries() const { return entries_; }
    std::span<const ScriptDiagnostic> diagnostics() const {
        return diagnostics_;
    }
    // True only for a loaded definition whose declarative `capabilities`
    // array/object is non-empty. Placeholders always return false.
    bool hasCapabilities(std::string_view id) const;

    const ItemScriptLimits& limits() const { return limits_; }

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    void loadScript(const std::string& path, std::string_view source,
                    const ScriptValue* behaviorBase = nullptr,
                    const std::string& sourcePath = {});
    void addEntry(ScriptEntry entry, const std::string& path);
    void setSavedKeyList(std::span<const std::string> keys);
    void resolveSavedKeys();
    void rebuildIndex();
    void addDiagnostic(ScriptDiagnosticSeverity severity, std::string path,
                       std::string message);
    void unrefCallbacks();

    ItemScriptLimits limits_;
    std::vector<ScriptEntry> entries_;
    std::vector<ScriptDiagnostic> diagnostics_;
    std::vector<std::string> savedKeys_;
    std::map<std::string, std::size_t> index_;
};

}  // namespace anym::scripting
