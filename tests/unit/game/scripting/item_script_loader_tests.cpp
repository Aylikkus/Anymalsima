#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "scripting/item_script_loader.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"

using namespace anym::scripting;

namespace {

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("scripting_" + std::string(name));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "assets/data/items");
    }

    ~Scratch() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    void write(std::string_view relative, std::string_view text) const {
        const std::filesystem::path path = root / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(text.data(), std::streamsize(text.size()));
        CHECK(output.good());
    }

    void manifest(const std::vector<std::string>& paths,
                  const std::vector<std::string>& definitions = {}) const {
        Json json = Json::object();
        json["item_definitions"] = definitions;
        json["item_scripts"] = paths;
        FileIO::writeJson((root / "assets/definitions.json").string(), json);
    }

    void load(ItemScriptRegistry& registry) const {
        registry.loadFromManifest(root / "assets/definitions.json", root);
    }

    std::filesystem::path root;
};

std::size_t errorCount(const ItemScriptRegistry& registry) {
    std::size_t count = 0;
    for (const ScriptDiagnostic& diagnostic : registry.diagnostics())
        if (diagnostic.severity == ScriptDiagnosticSeverity::Error) ++count;
    return count;
}

bool mentions(const ItemScriptRegistry& registry, std::string_view text) {
    for (const ScriptDiagnostic& diagnostic : registry.diagnostics())
        if (diagnostic.message.find(text) != std::string::npos) return true;
    return false;
}

const ScriptValue& field(const ScriptEntry& entry, std::string_view key) {
    const ScriptValue* value = entry.definition.value.find(key);
    CHECK(value != nullptr);
    return *value;
}

std::string stringField(const ScriptEntry& entry, std::string_view key) {
    const ScriptValue& value = field(entry, key);
    CHECK(value.kind == ScriptValueKind::String);
    return value.string;
}

double numberField(const ScriptEntry& entry, std::string_view key) {
    const ScriptValue& value = field(entry, key);
    CHECK(value.kind == ScriptValueKind::Number);
    return value.number;
}

bool boolField(const ScriptEntry& entry, std::string_view key) {
    const ScriptValue& value = field(entry, key);
    CHECK(value.kind == ScriptValueKind::Boolean);
    return value.boolean;
}

constexpr std::string_view kAlpha = R"LUA(
local stack_size: number = 1
local item = {
    api_version = 1,
    id = "core:alpha",
    name = "item.alpha.name",
    stack_size = stack_size,
    tags = { "tool", "metal" },
    nested = { answer = 42, enabled = true, label = "ok" },
    capabilities = {
        { action = "core:mine", target_tags = { "rock" }, tier = 2 }
    },
    on_interact = function(context) return context end
}
return item
)LUA";

constexpr std::string_view kBeta = R"LUA(
local item = {
    api_version = 1,
    id = "core:beta",
    name = "item.beta.name",
    stack_size = 16
}
return item
)LUA";

TEST(item_scripts_load_deterministically) {
    Scratch scratch("deterministic");
    scratch.write("assets/data/items/beta.lua", kBeta);
    scratch.write("assets/data/items/alpha.lua", kAlpha);
    scratch.manifest(
        {"assets/data/items/beta.lua", "assets/data/items/alpha.lua"});

    ItemScriptRegistry registry;
    scratch.load(registry);
    EQUAL(errorCount(registry), std::size_t(0), "no script errors");
    EQUAL(registry.entries().size(), std::size_t(2), "two definitions");
    EQUAL(registry.entries()[0].id, std::string("core:beta"),
          "manifest order is preserved");
    EQUAL(registry.entries()[1].id, std::string("core:alpha"),
          "manifest order is preserved");

    const ScriptEntry* alpha = registry.find("core:alpha");
    CHECK(alpha != nullptr);
    CHECK(!alpha->placeholder);
    EQUAL(alpha->definition.apiVersion, ItemScriptApiVersion, "api version");
    EQUAL(alpha->definition.sourcePath,
          std::string("assets/data/items/alpha.lua"), "source path");
    EQUAL(stringField(*alpha, "name"), std::string("item.alpha.name"), "name");
    EQUAL(numberField(*alpha, "stack_size"), 1.0, "stack size");

    const ScriptValue& tags = field(*alpha, "tags");
    CHECK(tags.kind == ScriptValueKind::Array);
    EQUAL(tags.array.size(), std::size_t(2), "tag count");
    EQUAL(tags.array[0].string, std::string("tool"), "first tag");
    EQUAL(tags.array[1].string, std::string("metal"), "second tag");

    const ScriptValue& nested = field(*alpha, "nested");
    CHECK(nested.kind == ScriptValueKind::Object);
    const ScriptValue* answer = nested.find("answer");
    CHECK(answer != nullptr);
    EQUAL(answer->number, 42.0, "nested number");
    const ScriptValue* enabled = nested.find("enabled");
    CHECK(enabled != nullptr);
    EQUAL(enabled->boolean, true, "nested boolean");

    CHECK(registry.hasCapabilities("core:alpha"));
    CHECK(!registry.hasCapabilities("core:beta"));
    EQUAL(alpha->definition.callbacks.size(), std::size_t(1),
          "top-level function is retained");
    CHECK(alpha->definition.callbacks.contains("on_interact"));
    CHECK(field(*alpha, "on_interact").kind == ScriptValueKind::Function);

    ItemScriptRegistry second;
    scratch.load(second);
    EQUAL(second.entries().size(), std::size_t(2), "second load entry count");
    EQUAL(second.entries()[0].id, std::string("core:beta"),
          "second load order");
    EQUAL(second.entries()[1].id, std::string("core:alpha"),
          "second load order");
    EQUAL(stringField(second.entries()[1], "name"),
          std::string("item.alpha.name"), "second load value");
}

TEST(item_scripts_sandbox_forbids_native_access) {
    Scratch scratch("sandbox");
    scratch.write("assets/data/items/sandbox.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:sandbox",
    os_type = type(os),
    io_type = type(io),
    package_type = type(package),
    debug_type = type(debug),
    ffi_type = type(ffi),
    jit_type = type(jit),
    coroutine_type = type(coroutine),
    require_type = type(require),
    load_type = type(load),
    loadstring_type = type(loadstring),
    dofile_type = type(dofile),
    loadfile_type = type(loadfile),
    getfenv_type = type(getfenv),
    setfenv_type = type(setfenv),
    getmetatable_type = type(getmetatable),
    setmetatable_type = type(setmetatable),
    collectgarbage_type = type(collectgarbage),
    global_type = type(_G),
    string_dump_type = type(string.dump),
    string_method_dump_type = type(("").dump),
    string_method_sub_type = type(("").sub),
    require_ffi = select(1, pcall(require, "ffi")),
    bit_band = bit32.band(6, 3),
    math_pi_works = math.pi > 3,
    leaked_type = type(leaked_global)
}
return item
)LUA");
    scratch.manifest({"assets/data/items/sandbox.lua"});

    ItemScriptRegistry registry;
    scratch.load(registry);
    EQUAL(errorCount(registry), std::size_t(0), "sandbox probe loads");
    const ScriptEntry* entry = registry.find("core:sandbox");
    CHECK(entry != nullptr);

    for (const char* name : {"os_type",
                             "io_type",
                             "package_type",
                             "debug_type",
                             "ffi_type",
                             "jit_type",
                             "coroutine_type",
                             "require_type",
                             "load_type",
                             "loadstring_type",
                             "dofile_type",
                             "loadfile_type",
                             "getfenv_type",
                             "setfenv_type",
                             "getmetatable_type",
                             "setmetatable_type",
                             "collectgarbage_type",
                             "global_type",
                             "string_dump_type",
                             "string_method_dump_type",
                             "leaked_type"}) {
        EQUAL(stringField(*entry, name), std::string("nil"), name);
    }
    EQUAL(stringField(*entry, "string_method_sub_type"),
          std::string("function"), "string methods still work");
    EQUAL(boolField(*entry, "require_ffi"), false, "ffi require fails");
    EQUAL(numberField(*entry, "bit_band"), 2.0, "bit32 library is available");
    EQUAL(boolField(*entry, "math_pi_works"), true,
          "math library is available");
}

TEST(item_scripts_rejects_bytecode_and_escaping_paths) {
    Scratch scratch("paths");
    scratch.write("outside.lua", kAlpha);
    scratch.write("assets/data/items/ok.lua", kBeta);
    std::vector<std::string> paths = {
        "assets/data/items/../../outside.lua",
        "/etc/passwd",
        "assets/data/items/ok.txt",
        "assets\\data\\items\\ok.lua",
        "assets/data/items/./ok.lua",
        "assets/data/items/ok.lua",
    };
    std::error_code linkError;
    std::filesystem::create_symlink("../../../outside.lua",
                                    scratch.root / "assets/data/items/link.lua",
                                    linkError);
    if (!linkError) paths.push_back("assets/data/items/link.lua");
    scratch.manifest(paths);

    ItemScriptRegistry registry;
    scratch.load(registry);
    EQUAL(registry.entries().size(), std::size_t(1),
          "only the safe path loads");
    EQUAL(registry.entries()[0].id, std::string("core:beta"), "safe script id");
    CHECK(errorCount(registry) >= 5);
    if (!linkError) CHECK(mentions(registry, "outside the asset root"));

    Scratch bytecode("bytecode");
    bytecode.write("assets/data/items/byte.lua",
                   std::string_view("\x1bLJ\x02\x00", 5));
    bytecode.manifest({"assets/data/items/byte.lua"});
    ItemScriptRegistry bytes;
    bytecode.load(bytes);
    EQUAL(bytes.entries().size(), std::size_t(0), "bytecode is rejected");
    CHECK(mentions(bytes, "bytecode"));
}

TEST(item_scripts_budgets_disable_only_the_script) {
    Scratch scratch("budgets");
    scratch.write("assets/data/items/loop.lua", R"LUA(
while true do end
)LUA");
    scratch.write("assets/data/items/good.lua", kBeta);
    scratch.manifest(
        {"assets/data/items/loop.lua", "assets/data/items/good.lua"});

    ItemScriptLimits limits;
    limits.maxSafepoints = 50'000;
    limits.maxScriptTime = std::chrono::milliseconds(5000);
    ItemScriptRegistry registry(limits);
    scratch.load(registry);
    EQUAL(errorCount(registry), std::size_t(1), "loop script fails");
    CHECK(mentions(registry, "safepoint"));
    EQUAL(registry.entries().size(), std::size_t(1), "good script still loads");
    EQUAL(registry.entries()[0].id, std::string("core:beta"), "good script id");

    Scratch swallowing("swallowing");
    swallowing.write("assets/data/items/loop.lua", R"LUA(
while true do
    pcall(function() while true do end end)
end
)LUA");
    swallowing.manifest({"assets/data/items/loop.lua"});
    ItemScriptRegistry swallowed(limits);
    swallowing.load(swallowed);
    EQUAL(swallowed.entries().size(), std::size_t(0), "pcall cannot hide");
    CHECK(mentions(swallowed, "safepoint"));

    Scratch memory("memory");
    memory.write("assets/data/items/big.lua", R"LUA(
local item = { api_version = 1, id = "core:big" }
item.payload = string.rep("x", 200000)
return item
)LUA");
    memory.manifest({"assets/data/items/big.lua"});
    ItemScriptLimits small = limits;
    small.maxSafepoints = 1'000'000;
    small.maxScriptMemoryBytes = 64 * 1024;
    small.maxStringBytes = 512 * 1024;
    ItemScriptRegistry big(small);
    memory.load(big);
    EQUAL(big.entries().size(), std::size_t(0), "memory budget stops script");
    CHECK(mentions(big, "memory budget"));

    Scratch noisy("print");
    noisy.write("assets/data/items/noisy.lua", R"LUA(
local item = { api_version = 1, id = "core:noisy" }
for i = 1, 1000 do print("noise") end
return item
)LUA");
    noisy.manifest({"assets/data/items/noisy.lua"});
    ItemScriptLimits quiet = limits;
    quiet.maxSafepoints = 1'000'000;
    quiet.maxPrintBytes = 64;
    ItemScriptRegistry printing(quiet);
    noisy.load(printing);
    EQUAL(printing.entries().size(), std::size_t(0),
          "print budget stops script");
    CHECK(mentions(printing, "print output"));
}

TEST(item_scripts_bounded_state_conversion) {
    Scratch scratch("conversion");

    scratch.write("assets/data/items/deep.lua", R"LUA(
local item = { api_version = 1, id = "core:deep" }
local cursor = item
for i = 1, 20 do
    cursor.child = {}
    cursor = cursor.child
end
return item
)LUA");
    scratch.write("assets/data/items/wide.lua", R"LUA(
local item = { api_version = 1, id = "core:wide", values = {} }
for i = 1, 100 do item.values[i] = i end
return item
)LUA");
    scratch.write("assets/data/items/long.lua", R"LUA(
local item = { api_version = 1, id = "core:long" }
item.value = string.rep("a", 200)
return item
)LUA");
    scratch.manifest({"assets/data/items/deep.lua",
                      "assets/data/items/wide.lua",
                      "assets/data/items/long.lua"});

    ItemScriptLimits limits;
    limits.maxValueDepth = 4;
    limits.maxValueNodes = 15;
    limits.maxStringBytes = 64;
    ItemScriptRegistry registry(limits);
    scratch.load(registry);
    EQUAL(registry.entries().size(), std::size_t(0), "bounded data rejected");
    CHECK(mentions(registry, "nested too deeply"));
    CHECK(mentions(registry, "too many values"));
    CHECK(mentions(registry, "string"));

    Scratch callbacks("callbacks");
    callbacks.write("assets/data/items/functions.lua", R"LUA(
local item = { api_version = 1, id = "core:functions" }
for i = 1, 3 do item["fn" .. i] = function() return i end end
return item
)LUA");
    callbacks.manifest({"assets/data/items/functions.lua"});
    ItemScriptLimits callbackLimits;
    callbackLimits.maxCallbacks = 2;
    ItemScriptRegistry functions(callbackLimits);
    callbacks.load(functions);
    EQUAL(functions.entries().size(), std::size_t(0),
          "callback bound enforced");
    CHECK(mentions(functions, "too many function fields"));
}

TEST(item_scripts_isolate_script_globals) {
    Scratch scratch("isolation");
    scratch.write("assets/data/items/alpha.lua", R"LUA(
leaked_global = "secret"
local item = {
    api_version = 1,
    id = "core:alpha",
    name = "item.alpha.name"
}
return item
)LUA");
    scratch.write("assets/data/items/beta.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:beta",
    name = "item.beta.name",
    leaked_type = type(leaked_global),
    leaked_value = tostring(leaked_global)
}
return item
)LUA");
    scratch.manifest(
        {"assets/data/items/alpha.lua", "assets/data/items/beta.lua"});

    ItemScriptRegistry registry;
    scratch.load(registry);
    EQUAL(errorCount(registry), std::size_t(0), "both scripts load");
    const ScriptEntry* beta = registry.find("core:beta");
    CHECK(beta != nullptr);
    EQUAL(stringField(*beta, "leaked_type"), std::string("nil"),
          "another script's global is invisible");
    EQUAL(stringField(*beta, "leaked_value"), std::string("nil"),
          "cross-script global is nil");

    const ScriptEntry* alpha = registry.find("core:alpha");
    CHECK(alpha != nullptr);
    EQUAL(stringField(*alpha, "name"), std::string("item.alpha.name"),
          "script environment intact");
}

TEST(item_scripts_api_version_and_duplicates) {
    Scratch scratch("versions");
    scratch.write("assets/data/items/first.lua", kBeta);
    scratch.write("assets/data/items/duplicate.lua", R"LUA(
local item = { api_version = 1, id = "core:beta", name = "dup" }
return item
)LUA");
    scratch.write("assets/data/items/future.lua", R"LUA(
local item = { api_version = 2, id = "core:future" }
return item
)LUA");
    scratch.write("assets/data/items/noid.lua", R"LUA(
local item = { api_version = 1, name = "missing id" }
return item
)LUA");
    scratch.manifest(
        {"assets/data/items/first.lua", "assets/data/items/duplicate.lua",
         "assets/data/items/future.lua", "assets/data/items/noid.lua"});

    ItemScriptRegistry registry;
    scratch.load(registry);
    EQUAL(registry.entries().size(), std::size_t(1), "only the first id wins");
    EQUAL(registry.entries()[0].id, std::string("core:beta"), "first id");
    CHECK(errorCount(registry) >= 3);
    CHECK(mentions(registry, "duplicate"));
    CHECK(mentions(registry, "api_version"));
    CHECK(mentions(registry, "id"));
    EQUAL(registry.find("core:future"), nullptr, "future version absent");
}

TEST(item_scripts_saved_key_placeholders) {
    Scratch scratch("placeholders");
    scratch.write("assets/data/items/gone.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:gone",
    name = "item.gone.name",
    capabilities = { { action = "core:mine" } }
}
return item
)LUA");
    scratch.manifest({"assets/data/items/gone.lua"});

    const std::vector<std::string> saved = {"core:gone", "core:never"};
    ItemScriptRegistry first;
    first.setSavedKeys(saved);
    scratch.load(first);
    const ScriptEntry* gone = first.find("core:gone");
    CHECK(gone != nullptr);
    CHECK(!gone->placeholder);
    CHECK(first.hasCapabilities("core:gone"));
    const ScriptEntry* never = first.find("core:never");
    CHECK(never != nullptr);
    CHECK(never->placeholder);
    CHECK(!first.hasCapabilities("core:never"));

    const std::vector<std::string> late = {"core:late", "core:gone"};
    first.setSavedKeys(late);
    CHECK(first.find("core:late")->placeholder);
    CHECK(!first.find("core:gone")->placeholder);
    CHECK(first.find("core:never") == nullptr);

    scratch.write("assets/data/items/broken.lua", R"LUA(
this is not lua
)LUA");
    scratch.manifest({"assets/data/items/broken.lua"});
    ItemScriptRegistry second;
    const std::vector<std::string> secondSaved = {"core:gone", "core:never",
                                                  "core:broken"};
    second.setSavedKeys(secondSaved);
    scratch.load(second);
    CHECK(mentions(second, "broken.lua"));

    const ScriptEntry* removed = second.find("core:gone");
    CHECK(removed != nullptr);
    CHECK(removed->placeholder);
    CHECK(removed->definition.value.kind == ScriptValueKind::Nil);
    CHECK(!second.hasCapabilities("core:gone"));
    CHECK(second.find("core:never")->placeholder);
    CHECK(second.find("core:broken")->placeholder);
    EQUAL(second.entries().size(), std::size_t(3), "three placeholders");
}

TEST(item_scripts_json_static_and_linked_definitions) {
    Scratch scratch("json");
    scratch.write("assets/data/items/static.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:static",
    "name": "item.static.name",
    "mass_kg": 1.0,
    "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" }
}
)JSON");
    scratch.write("assets/data/items/behaved.item.json", R"JSON(
[
  {
    "api_version": 1,
    "id": "core:behaved",
    "name": "item.behaved.name",
    "mass_kg": 1.0,
    "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "script": "behavior.lua"
  }
]
)JSON");
    scratch.write("assets/data/items/behavior.lua", R"LUA(
return {
    api_version = 1,
    ui = { title = "item.behaved.name" },
    on_interact = function() return nil end
}
)LUA");
    scratch.manifest({"assets/data/items/complete.lua"},
                     {"assets/data/items/static.item.json",
                      "assets/data/items/behaved.item.json"});
    scratch.write("assets/data/items/complete.lua", R"LUA(
return {
    api_version = 1,
    id = "core:complete",
    name = "item.complete.name"
}
)LUA");

    ItemScriptRegistry registry;
    scratch.load(registry);
    EQUAL(errorCount(registry), std::size_t(0), "JSON definitions load");
    EQUAL(registry.entries().size(), std::size_t(3), "three definitions");
    EQUAL(registry.entries()[0].id, std::string("core:static"),
          "JSON manifest order first");
    EQUAL(registry.entries()[1].id, std::string("core:behaved"),
          "linked JSON order second");
    EQUAL(registry.entries()[2].id, std::string("core:complete"),
          "complete script last");

    const ScriptEntry* staticItem = registry.find("core:static");
    CHECK(staticItem != nullptr);
    CHECK(staticItem->definition.callbacks.empty());
    CHECK(staticItem->definition.behaviorPath.empty());
    CHECK(staticItem->definition.value.find("placeable") != nullptr);

    const ScriptEntry* behaved = registry.find("core:behaved");
    CHECK(behaved != nullptr);
    CHECK(behaved->definition.callbacks.contains("on_interact"));
    CHECK(behaved->definition.value.find("ui") != nullptr);
    CHECK(behaved->definition.value.find("script") == nullptr);
    EQUAL(behaved->definition.sourcePath,
          std::string("assets/data/items/behaved.item.json"),
          "linked source is the JSON file");
    EQUAL(behaved->definition.behaviorPath,
          std::string("assets/data/items/behavior.lua"),
          "linked behavior path");

    // A reused behavior script gets a fresh environment every time.
    Scratch reused("json_reused");
    reused.write("assets/data/items/behavior.lua", R"LUA(
leaked = "other"
return { api_version = 1, on_interact = function() end }
)LUA");
    reused.write("assets/data/items/one.item.json", R"JSON(
{
    "api_version": 1, "id": "core:one", "name": "item.one.name",
    "mass_kg": 1.0, "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "script": "behavior.lua"
}
)JSON");
    reused.write("assets/data/items/two.item.json", R"JSON(
{
    "api_version": 1, "id": "core:two", "name": "item.two.name",
    "mass_kg": 1.0, "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "script": "behavior.lua"
}
)JSON");
    reused.manifest({}, {"assets/data/items/one.item.json",
                         "assets/data/items/two.item.json"});
    ItemScriptRegistry shared;
    reused.load(shared);
    EQUAL(errorCount(shared), std::size_t(0), "shared behavior loads twice");
    EQUAL(shared.entries().size(), std::size_t(2), "two items share a script");
}

TEST(item_scripts_json_rejects_escaping_and_duplicate_content) {
    Scratch scratch("json_bad");
    scratch.write("outside.lua", R"LUA(return { api_version = 1 })LUA");
    scratch.write("assets/data/items/escape.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:escape",
    "name": "item.escape.name",
    "mass_kg": 1.0,
    "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "script": "../../outside.lua"
}
)JSON");
    scratch.write("assets/data/items/duplicate.item.json", R"JSON(
[
  { "api_version": 1, "id": "core:dup", "name": "one" },
  { "api_version": 1, "id": "core:dup", "name": "two" }
]
)JSON");
    scratch.write("assets/data/items/missing_id.item.json", R"JSON(
{ "api_version": 1, "name": "no id" }
)JSON");
    scratch.write("assets/data/items/complete.lua", kBeta);
    scratch.manifest({"assets/data/items/complete.lua"},
                     {"assets/data/items/escape.item.json",
                      "assets/data/items/duplicate.item.json",
                      "assets/data/items/missing_id.item.json"});

    ItemScriptRegistry registry;
    scratch.load(registry);
    CHECK(mentions(registry, "segments"));
    CHECK(mentions(registry, "duplicate item id"));
    CHECK(mentions(registry, "string id"));
    CHECK(registry.find("core:escape") == nullptr);
    EQUAL(registry.find("core:dup")->id, std::string("core:dup"),
          "first duplicate wins");

    Scratch linked("json_link_duplicate");
    linked.write("assets/data/items/behavior.lua", R"LUA(
return { api_version = 1, ui = { title = "script" } }
)LUA");
    linked.write("assets/data/items/item.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:linked",
    "name": "item.linked.name",
    "mass_kg": 1.0,
    "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "ui": { "title": "json" },
    "script": "behavior.lua"
}
)JSON");
    linked.manifest({}, {"assets/data/items/item.item.json"});
    ItemScriptRegistry duplicateFields;
    linked.load(duplicateFields);
    CHECK(duplicateFields.find("core:linked") == nullptr);
    CHECK(mentions(duplicateFields, "declared by both"));
}

TEST(item_scripts_shipped_manifest) {
    const Json manifest = FileIO::readJson(ITEM_MANIFEST_PATH);
    CHECK(manifest.contains("item_scripts"));
    CHECK(manifest["item_scripts"].is_array());
    const std::vector<std::string> paths =
        manifest["item_scripts"].get<std::vector<std::string>>();
    CHECK(std::is_sorted(paths.begin(), paths.end()));
    for (const std::string& path : paths) {
        CHECK(path.starts_with("assets/data/items/"));
        CHECK(path.ends_with(".lua"));
    }

    CHECK(manifest.contains("item_definitions"));
    CHECK(manifest["item_definitions"].is_array());
    const auto definitions =
        manifest["item_definitions"].get<std::vector<std::string>>();
    CHECK(std::is_sorted(definitions.begin(), definitions.end()));
    for (const std::string& path : definitions) {
        CHECK(path.starts_with("assets/data/items/"));
        CHECK(path.ends_with(".item.json"));
        CHECK(std::find(paths.begin(), paths.end(), path) == paths.end());
    }

    ItemScriptRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    EQUAL(errorCount(registry), std::size_t(0),
          "shipped item scripts and JSON load without errors");
}

}  // namespace
