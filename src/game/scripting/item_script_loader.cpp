#include "scripting/item_script_loader.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <set>
#include <stdexcept>
#include <system_error>
#include <utility>

// clang-format off
#include "lua.h"
#include "luacode.h"
#include "lualib.h"
// clang-format on

#include "serialization/file_io.hpp"

namespace anym::scripting {
namespace {

using Clock = std::chrono::steady_clock;

struct RuntimeBudget {
    std::size_t hardLimit = 0;
    std::size_t used = 0;

    bool scriptActive = false;
    std::size_t scriptBaseline = 0;
    std::size_t scriptLimit = 0;

    bool fatal = false;
    bool hardLimitHit = false;
    bool scriptLimitHit = false;
    bool timeoutHit = false;
    bool outputLimitHit = false;

    std::uint64_t safepointLimit = 0;
    std::uint64_t safepoints = 0;
    Clock::time_point deadline = Clock::now();

    std::size_t outputLimit = 0;
    std::string output;

    void begin(const ItemScriptLimits& limits) {
        scriptActive = false;
        scriptBaseline = used;
        scriptLimit = limits.maxScriptMemoryBytes;

        fatal = false;
        hardLimitHit = false;
        scriptLimitHit = false;
        timeoutHit = false;
        outputLimitHit = false;

        safepointLimit = limits.maxSafepoints;
        safepoints = 0;
        deadline = Clock::now() + limits.maxScriptTime;

        outputLimit = limits.maxPrintBytes;
        output.clear();
    }
};

RuntimeBudget* budgetOf(lua_State* L) {
    void* userdata = nullptr;
    lua_getallocf(L, &userdata);
    return static_cast<RuntimeBudget*>(userdata);
}

int absoluteIndex(lua_State* L, int index) {
    if (index > 0 || index <= LUA_REGISTRYINDEX) return index;
    return lua_gettop(L) + index + 1;
}

void* allocateLua(void* userdata, void* pointer, std::size_t oldSize,
                  std::size_t newSize) {
    auto& budget = *static_cast<RuntimeBudget*>(userdata);
    if (newSize == 0) {
        std::free(pointer);
        budget.used = oldSize >= budget.used ? 0 : budget.used - oldSize;
        return nullptr;
    }

    const std::size_t old = pointer ? std::min(oldSize, budget.used) : 0;
    const std::size_t live = budget.used - old;
    if (newSize > budget.hardLimit || live > budget.hardLimit - newSize) {
        budget.hardLimitHit = true;
        budget.fatal = true;
        return nullptr;
    }
    const std::size_t next = live + newSize;
    if (budget.scriptActive && next > budget.scriptBaseline &&
        next - budget.scriptBaseline > budget.scriptLimit) {
        budget.scriptLimitHit = true;
        budget.fatal = true;
        return nullptr;
    }

    void* result = std::realloc(pointer, newSize);
    if (!result) return nullptr;
    budget.used = next;
    return result;
}

void interruptHook(lua_State* L, int gc) {
    // Negative gc values are ordinary VM safepoints; non-negative ones are
    // collector interrupts and must not consume the script budget.
    if (gc >= 0) return;
    RuntimeBudget* budget = budgetOf(L);
    if (!budget || !budget->scriptActive) return;
    ++budget->safepoints;

    const char* reason = nullptr;
    if (budget->safepoints > budget->safepointLimit) {
        reason = "item script safepoint budget exceeded";
    } else if (budget->used > budget->scriptBaseline &&
               budget->used - budget->scriptBaseline > budget->scriptLimit) {
        reason = "item script memory budget exceeded";
        budget->scriptLimitHit = true;
    } else if (Clock::now() >= budget->deadline) {
        reason = "item script time budget exceeded";
        budget->timeoutHit = true;
    }
    if (reason) {
        budget->fatal = true;
        budget->scriptActive = false;
        luaL_errorL(L, "%s", reason);
    }
}

int safePrint(lua_State* L) {
    RuntimeBudget* budget = budgetOf(L);
    if (!budget) return 0;

    std::string line;
    const int arguments = lua_gettop(L);
    for (int i = 1; i <= arguments; ++i) {
        if (i > 1) line += '\t';
        if (lua_isnil(L, i)) {
            line += "nil";
        } else if (lua_type(L, i) == LUA_TBOOLEAN) {
            line += lua_toboolean(L, i) ? "true" : "false";
        } else {
            std::size_t length = 0;
            const char* text = lua_tolstring(L, i, &length);
            if (text) {
                line.append(text, length);
            } else {
                line += luaL_typename(L, i);
            }
        }
        if (line.size() > budget->outputLimit) break;
    }
    line += '\n';
    if (budget->output.size() > budget->outputLimit ||
        line.size() > budget->outputLimit - budget->output.size()) {
        budget->outputLimitHit = true;
        budget->fatal = true;
        budget->scriptActive = false;
        line.clear();
        line.shrink_to_fit();
        luaL_errorL(L, "item script print output budget exceeded");
        return 0;
    }
    budget->output += line;
    return 0;
}

int safePcall(lua_State* L) {
    const int arguments = lua_gettop(L);
    if (arguments < 1) {
        luaL_errorL(L, "pcall expects a function and optional values");
        return 0;
    }

    RuntimeBudget* budget = budgetOf(L);
    const int status = lua_pcall(L, arguments - 1, LUA_MULTRET, 0);
    if (status != 0) {
        if (budget && budget->fatal) {
            const char* message = lua_tostring(L, -1);
            if (message) luaL_errorL(L, "%s", message);
            luaL_errorL(L, "item script aborted by budget");
            return 0;
        }
        lua_pushboolean(L, 0);
        lua_insert(L, 1);
        return 2;
    }

    lua_pushboolean(L, 1);
    lua_insert(L, 1);
    return lua_gettop(L);
}

constexpr const char* kBaseNames[] = {
    "_VERSION", "assert", "error",    "type",     "typeof",   "next",
    "pairs",    "ipairs", "select",   "tostring", "tonumber", "unpack",
    "rawget",   "rawset", "rawequal", "rawlen",
};

constexpr const char* kMathNames[] = {
    "abs",  "acos",  "asin",  "atan",  "atan2", "ceil",  "clamp",
    "cos",  "cosh",  "deg",   "exp",   "floor", "fmod",  "frexp",
    "huge", "ldexp", "log",   "log10", "max",   "min",   "modf",
    "pi",   "pow",   "rad",   "sin",   "sinh",  "sqrt",  "tan",
    "tanh", "sign",  "round", "lerp",  "isnan", "isinf", "isfinite",
};

constexpr const char* kStringNames[] = {
    "byte",  "char",  "find",  "format",   "gmatch",  "gsub",
    "len",   "lower", "match", "rep",      "reverse", "sub",
    "upper", "split", "pack",  "packsize", "unpack",
};

constexpr const char* kTableNames[] = {
    "concat", "foreach", "foreachi", "getn",     "maxn",  "insert",
    "remove", "sort",    "pack",     "unpack",   "move",  "create",
    "find",   "clear",   "freeze",   "isfrozen", "clone",
};

constexpr const char* kBitNames[] = {
    "arshift", "band",    "bnot",    "bor",     "bxor",
    "btest",   "extract", "lrotate", "lshift",  "replace",
    "rrotate", "rshift",  "countlz", "countrz", "byteswap",
};

constexpr const char* kUtf8Names[] = {
    "offset", "codepoint", "char", "len", "codes", "charpattern",
};

template <std::size_t N>
std::span<const char* const> names(const char* const (&array)[N]) {
    return {array, N};
}

void copyNamedFields(lua_State* L, int source, int destination,
                     std::span<const char* const> fields) {
    for (const char* field : fields) {
        lua_getfield(L, source, field);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
        } else {
            lua_setfield(L, destination, field);
        }
    }
}

int makeLibraryRef(lua_State* L, int source,
                   std::span<const char* const> fields) {
    lua_newtable(L);
    const int destination = lua_gettop(L);
    copyNamedFields(L, source, destination, fields);
    const int reference = lua_ref(L, -1);
    lua_pop(L, 1);
    return reference;
}

bool validItemId(std::string_view id, std::size_t maxBytes,
                 std::string& reason) {
    if (id.empty()) {
        reason = "item id must not be empty";
        return false;
    }
    if (id.size() > maxBytes) {
        reason = "item id is too long";
        return false;
    }
    const std::size_t colon = id.find(':');
    if (colon == std::string_view::npos || colon == 0 ||
        colon + 1 == id.size() ||
        id.find(':', colon + 1) != std::string_view::npos) {
        reason = "item id must be a single namespaced key like core:tool";
        return false;
    }
    for (char character : id) {
        const bool letter = (character >= 'a' && character <= 'z') ||
                            (character >= 'A' && character <= 'Z');
        const bool digit = character >= '0' && character <= '9';
        if (!letter && !digit && character != '_' && character != '-' &&
            character != '.' && character != ':') {
            reason = "item id contains an unsupported character";
            return false;
        }
    }
    return true;
}

bool validItemAssetPath(std::string_view path, std::size_t maxBytes,
                        std::string_view suffix, std::string& reason) {
    if (path.empty()) {
        reason = "item asset path must not be empty";
        return false;
    }
    if (path.size() > maxBytes) {
        reason = "item asset path is too long";
        return false;
    }
    if (path.find('\0') != std::string_view::npos) {
        reason = "item asset path contains a NUL byte";
        return false;
    }
    if (path.front() == '/' || path.find('\\') != std::string_view::npos ||
        (path.size() >= 2 && path[1] == ':')) {
        reason = "item asset path must be a relative POSIX path";
        return false;
    }
    constexpr std::string_view prefix = "assets/data/items/";
    if (!path.starts_with(prefix) || path.size() <= prefix.size() ||
        !path.ends_with(suffix)) {
        reason = "item asset path must be under assets/data/items and end in " +
                 std::string(suffix);
        return false;
    }

    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end =
            slash == std::string_view::npos ? path.size() : slash;
        const std::string_view segment = path.substr(start, end - start);
        if (segment.empty() || segment == "." || segment == "..") {
            reason =
                "item asset path must not contain empty, . or .. "
                "segments";
            return false;
        }
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

// Linked behavior paths are relative to assets/data/items/ but share the same
// manifest representation and containment rules as complete scripts.
bool validLinkedScriptPath(std::string_view relative, std::size_t maxBytes,
                           std::string& manifestPath, std::string& reason) {
    constexpr std::string_view prefix = "assets/data/items/";
    std::string path(relative);
    if (!path.starts_with(prefix)) path = std::string(prefix) + path;
    if (!validItemAssetPath(path, maxBytes, ".lua", reason)) return false;
    manifestPath = std::move(path);
    return true;
}

std::filesystem::path itemRoot(const std::filesystem::path& assetRoot) {
    return assetRoot.empty() ? std::filesystem::path("assets/data/items")
                             : assetRoot / "assets/data/items";
}

bool strictlyInside(const std::filesystem::path& root,
                    const std::filesystem::path& candidate);

// Reads a script or JSON file without letting a symlink escape the item root.
bool readItemAsset(const std::filesystem::path& assetRoot,
                   const std::string& relative, std::size_t limit,
                   std::string& text, std::string& error) {
    const std::filesystem::path fullPath = assetRoot.empty()
                                               ? std::filesystem::path(relative)
                                               : assetRoot / relative;
    std::error_code sizeError;
    const std::uintmax_t size = std::filesystem::file_size(fullPath, sizeError);
    if (sizeError) {
        error = "cannot stat item asset: " + sizeError.message();
        return false;
    }
    if (size > limit) {
        error = "item asset exceeds its byte limit";
        return false;
    }

    std::error_code rootError;
    const std::filesystem::path canonicalRoot =
        std::filesystem::weakly_canonical(itemRoot(assetRoot), rootError);
    std::error_code canonicalError;
    const std::filesystem::path canonicalPath =
        std::filesystem::canonical(fullPath, canonicalError);
    if (canonicalError) {
        error = "cannot resolve item asset: " + canonicalError.message();
        return false;
    }
    if (!rootError && !strictlyInside(canonicalRoot, canonicalPath)) {
        error = "item asset resolves outside the asset root";
        return false;
    }

    Bytes bytes;
    try {
        bytes = FileIO::readBytes(fullPath);
    } catch (const std::exception& readError) {
        error = "cannot read item asset: " + std::string(readError.what());
        return false;
    }
    if (bytes.size() > limit) {
        error = "item asset exceeds its byte limit";
        return false;
    }
    text.assign(bytes.size(), '\0');
    if (!bytes.empty()) std::memcpy(text.data(), bytes.data(), bytes.size());
    return true;
}

bool strictlyInside(const std::filesystem::path& root,
                    const std::filesystem::path& candidate) {
    auto rootPart = root.begin();
    auto candidatePart = candidate.begin();
    for (; rootPart != root.end(); ++rootPart, ++candidatePart) {
        if (candidatePart == candidate.end() || *candidatePart != *rootPart)
            return false;
    }
    return candidatePart != candidate.end();
}

std::string luaErrorText(lua_State* L) {
    if (lua_type(L, -1) == LUA_TSTRING || lua_type(L, -1) == LUA_TNUMBER) {
        std::size_t length = 0;
        const char* text = lua_tolstring(L, -1, &length);
        if (text) return std::string(text, length);
    }
    return std::string("Luau error object (") + luaL_typename(L, -1) + ")";
}

std::string budgetSuffix(const RuntimeBudget& budget) {
    if (budget.hardLimitHit) return " [Luau state memory limit exceeded]";
    if (budget.scriptLimitHit) return " [script memory budget exceeded]";
    if (budget.outputLimitHit) return " [print output budget exceeded]";
    if (budget.timeoutHit) return " [script time budget exceeded]";
    if (budget.safepoints > budget.safepointLimit)
        return " [safepoint budget exceeded]";
    return {};
}

void releaseCallbacks(lua_State* L, std::map<std::string, int>& callbacks) {
    if (!L) return;
    for (const auto& [_, reference] : callbacks) lua_unref(L, reference);
    callbacks.clear();
}

struct ConversionState {
    const ItemScriptLimits& limits;
    std::map<std::string, int>* callbacks = nullptr;
    std::size_t nodes = 0;
    std::size_t bytes = 0;
};

bool convertValue(lua_State* L, int index, int depth, ConversionState& state,
                  ScriptValue& out, std::string& error);

bool convertTable(lua_State* L, int tableIndex, int depth,
                  ConversionState& state, ScriptValue& out,
                  std::string& error) {
    if (!lua_checkstack(L, 6)) {
        error = "item definition table is too deep for the Luau stack";
        return false;
    }

    std::map<std::string, ScriptValue> object;
    std::map<std::uint64_t, ScriptValue> array;
    bool hasObject = false;
    bool hasArray = false;

    lua_pushnil(L);
    while (lua_next(L, tableIndex) != 0) {
        const int keyType = lua_type(L, -2);
        std::string keyString;
        std::uint64_t arrayKey = 0;

        if (keyType == LUA_TSTRING) {
            std::size_t keyLength = 0;
            const char* key = lua_tolstring(L, -2, &keyLength);
            if (!key) {
                error = "item definition table has an unreadable key";
                return false;
            }
            if (keyLength > state.limits.maxStringBytes) {
                error = "item definition key is too long";
                return false;
            }
            state.bytes += keyLength;
            keyString.assign(key, keyLength);
            hasObject = true;
        } else if (keyType == LUA_TNUMBER) {
            const double value = lua_tonumber(L, -2);
            if (!std::isfinite(value) || value < 1.0 ||
                std::floor(value) != value || value > 1'000'000.0) {
                error =
                    "item definition table array keys must be positive "
                    "contiguous integers";
                return false;
            }
            arrayKey = static_cast<std::uint64_t>(value);
            hasArray = true;
        } else {
            error =
                "item definition table keys must be strings or positive "
                "integers";
            return false;
        }

        if (hasObject && hasArray) {
            error = "item definition table mixes array and object keys";
            return false;
        }

        ScriptValue value;
        if (lua_type(L, -1) == LUA_TFUNCTION) {
            if (depth != 0 || keyType != LUA_TSTRING) {
                error =
                    "item definition functions are only supported as "
                    "named top-level fields";
                return false;
            }
            if (!state.callbacks) {
                error = "item definition functions are not accepted here";
                return false;
            }
            if (state.callbacks->size() >= state.limits.maxCallbacks) {
                error = "item definition has too many function fields";
                return false;
            }
            if (++state.nodes > state.limits.maxValueNodes) {
                error = "item definition has too many values";
                return false;
            }
            const int reference = lua_ref(L, -1);
            state.callbacks->emplace(keyString, reference);
            value.kind = ScriptValueKind::Function;
        } else if (!convertValue(L, -1, depth + 1, state, value, error)) {
            return false;
        }

        if (keyType == LUA_TSTRING) {
            object.emplace(std::move(keyString), std::move(value));
        } else {
            array.emplace(arrayKey, std::move(value));
        }
        if (state.bytes > state.limits.maxValueBytes) {
            error = "item definition exceeds the value byte limit";
            return false;
        }
        lua_pop(L, 1);
    }

    if (hasArray) {
        std::uint64_t expected = 1;
        out.kind = ScriptValueKind::Array;
        out.array.reserve(array.size());
        for (auto& [key, value] : array) {
            if (key != expected++) {
                error =
                    "item definition table array keys must be contiguous "
                    "from 1";
                return false;
            }
            out.array.push_back(std::move(value));
        }
    } else {
        out.kind = ScriptValueKind::Object;
        out.object = std::move(object);
    }
    return true;
}

bool convertValue(lua_State* L, int index, int depth, ConversionState& state,
                  ScriptValue& out, std::string& error) {
    if (depth > static_cast<int>(state.limits.maxValueDepth)) {
        error = "item definition is nested too deeply";
        return false;
    }
    if (++state.nodes > state.limits.maxValueNodes) {
        error = "item definition has too many values";
        return false;
    }

    switch (lua_type(L, index)) {
        case LUA_TNIL:
            out.kind = ScriptValueKind::Nil;
            return true;
        case LUA_TBOOLEAN:
            out.kind = ScriptValueKind::Boolean;
            out.boolean = lua_toboolean(L, index) != 0;
            state.bytes += 1;
            return true;
        case LUA_TNUMBER: {
            const double number = lua_tonumber(L, index);
            if (!std::isfinite(number)) {
                error = "item definition contains a non-finite number";
                return false;
            }
            out.kind = ScriptValueKind::Number;
            out.number = number;
            state.bytes += sizeof(double);
            return true;
        }
        case LUA_TSTRING: {
            std::size_t length = 0;
            const char* text = lua_tolstring(L, index, &length);
            if (!text) {
                error = "item definition contains an unreadable string";
                return false;
            }
            if (length > state.limits.maxStringBytes) {
                error = "item definition string exceeds the string byte limit";
                return false;
            }
            state.bytes += length;
            out.kind = ScriptValueKind::String;
            out.string.assign(text, length);
            return true;
        }
        case LUA_TTABLE:
            return convertTable(L, absoluteIndex(L, index), depth, state, out,
                                error);
        default:
            error = std::string("item definition contains an unsupported ") +
                    luaL_typename(L, index) + " value";
            return false;
    }
}

// Converts static JSON into the same bounded plain-data shape produced by a
// Luau definition. JSON goes through the native item_json validator later;
// this conversion only preserves values and enforces the shared budgets.
bool convertJsonValue(const Json& value, int depth, ConversionState& state,
                      ScriptValue& out, std::string& error) {
    if (depth > static_cast<int>(state.limits.maxValueDepth)) {
        error = "item definition is nested too deeply";
        return false;
    }
    if (++state.nodes > state.limits.maxValueNodes) {
        error = "item definition has too many values";
        return false;
    }

    if (value.is_null()) {
        out.kind = ScriptValueKind::Nil;
        return true;
    }
    if (value.is_boolean()) {
        out.kind = ScriptValueKind::Boolean;
        out.boolean = value.get<bool>();
        state.bytes += 1;
        return true;
    }
    if (value.is_number()) {
        const double number = value.get<double>();
        if (!std::isfinite(number)) {
            error = "item definition contains a non-finite number";
            return false;
        }
        out.kind = ScriptValueKind::Number;
        out.number = number;
        state.bytes += sizeof(double);
        return true;
    }
    if (value.is_string()) {
        const std::string& text = value.get_ref<const std::string&>();
        if (text.size() > state.limits.maxStringBytes) {
            error = "item definition string exceeds the string byte limit";
            return false;
        }
        state.bytes += text.size();
        out.kind = ScriptValueKind::String;
        out.string = text;
        return true;
    }
    if (value.is_array()) {
        out.kind = ScriptValueKind::Array;
        out.array.reserve(value.size());
        for (const auto& entry : value) {
            ScriptValue converted;
            if (!convertJsonValue(entry, depth + 1, state, converted, error))
                return false;
            out.array.push_back(std::move(converted));
            if (state.bytes > state.limits.maxValueBytes) {
                error = "item definition exceeds the value byte limit";
                return false;
            }
        }
        return true;
    }
    if (value.is_object()) {
        out.kind = ScriptValueKind::Object;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (it.key().size() > state.limits.maxStringBytes) {
                error = "item definition key is too long";
                return false;
            }
            state.bytes += it.key().size();
            ScriptValue converted;
            if (!convertJsonValue(it.value(), depth + 1, state, converted,
                                  error))
                return false;
            out.object.emplace(it.key(), std::move(converted));
            if (state.bytes > state.limits.maxValueBytes) {
                error = "item definition exceeds the value byte limit";
                return false;
            }
        }
        return true;
    }
    error = "item definition contains an unsupported JSON value";
    return false;
}

// Pushes bounded plain data as Luau values for an event context. This is the
// same data model the loader accepts from definitions; functions and native
// userdata never enter it.
bool pushScriptValue(lua_State* L, const ScriptValue& value, int depth,
                     const ItemScriptLimits& limits, std::string& error) {
    if (depth > static_cast<int>(limits.maxValueDepth)) {
        error = "event context is nested too deeply";
        return false;
    }
    switch (value.kind) {
        case ScriptValueKind::Nil:
            lua_pushnil(L);
            return true;
        case ScriptValueKind::Boolean:
            lua_pushboolean(L, value.boolean);
            return true;
        case ScriptValueKind::Number:
            if (!std::isfinite(value.number)) {
                error = "event context contains a non-finite number";
                return false;
            }
            lua_pushnumber(L, value.number);
            return true;
        case ScriptValueKind::String:
            if (value.string.size() > limits.maxStringBytes) {
                error = "event context string exceeds the string byte limit";
                return false;
            }
            lua_pushlstring(L, value.string.data(), value.string.size());
            return true;
        case ScriptValueKind::Array:
            if (!lua_checkstack(L, 4)) {
                error = "event context is too deep for the Luau stack";
                return false;
            }
            lua_createtable(L, static_cast<int>(value.array.size()), 0);
            for (std::size_t index = 0; index < value.array.size(); ++index) {
                if (!pushScriptValue(L, value.array[index], depth + 1, limits,
                                     error))
                    return false;
                lua_rawseti(L, -2, static_cast<int>(index + 1));
            }
            return true;
        case ScriptValueKind::Object:
            if (!lua_checkstack(L, 4)) {
                error = "event context is too deep for the Luau stack";
                return false;
            }
            lua_createtable(L, 0, static_cast<int>(value.object.size()));
            for (const auto& [key, entry] : value.object) {
                if (key.size() > limits.maxStringBytes) {
                    error = "event context key is too long";
                    return false;
                }
                if (entry.kind == ScriptValueKind::Function) {
                    error = "event context contains a function";
                    return false;
                }
                lua_pushlstring(L, key.data(), key.size());
                if (!pushScriptValue(L, entry, depth + 1, limits, error))
                    return false;
                lua_settable(L, -3);
            }
            return true;
        case ScriptValueKind::Function:
            error = "event context contains a function";
            return false;
    }
    error = "event context contains an unsupported value";
    return false;
}

bool jsonItemId(const Json& object, std::string& id, std::string& error,
                std::size_t maxBytes) {
    if (!object.is_object()) {
        error = "an item definition must be a JSON object";
        return false;
    }
    const auto it = object.find("id");
    if (it == object.end() || !it->is_string()) {
        error = "an item definition must declare a string id";
        return false;
    }
    id = it->get<std::string>();
    return validItemId(id, maxBytes, error);
}

bool isBehaviorField(std::string_view key) {
    return key == "api_version" || key == "on_placed" || key == "on_removed" ||
           key == "on_interact" || key == "on_ui" || key == "ui";
}

double apiVersionValue(const ScriptValue& value) {
    return value.kind == ScriptValueKind::Number ? value.number : -1.0;
}

struct ScriptSource {
    std::string path;
    std::string text;
};

}  // namespace

void openSelectedLibraries(lua_State* L) {
    static const luaL_Reg libraries[] = {
        {"", luaopen_base},
        {LUA_TABLIBNAME, luaopen_table},
        {LUA_STRLIBNAME, luaopen_string},
        {LUA_MATHLIBNAME, luaopen_math},
        {LUA_BITLIBNAME, luaopen_bit32},
        {LUA_UTF8LIBNAME, luaopen_utf8},
        {nullptr, nullptr},
    };
    for (const luaL_Reg* library = libraries; library->func; ++library) {
        lua_pushcfunction(L, library->func, library->name);
        lua_pushstring(L, library->name);
        lua_call(L, 1, 0);
    }
}

struct ItemScriptRegistry::Impl {
    explicit Impl(const ItemScriptLimits& limits) : budget{} {
        budget.hardLimit = limits.maxStateBytes;
        L = lua_newstate(&allocateLua, &budget);
        if (!L)
            throw std::runtime_error(
                "cannot create the Luau item-script state within the "
                "configured memory limit");

        openSelectedLibraries(L);
        // Luau's sandbox freezes the opened library tables, the string
        // metatable and the global environment. The per-script environments
        // below are separate and remain writable so scripts can declare
        // locals/globals of their own.
        luaL_sandbox(L);
        lua_callbacks(L)->interrupt = interruptHook;
        lua_callbacks(L)->userdata = &budget;

        safeBase = makeLibraryRef(L, LUA_GLOBALSINDEX, names(kBaseNames));

        lua_getglobal(L, "math");
        safeMath = makeLibraryRef(L, lua_gettop(L), names(kMathNames));
        lua_pop(L, 1);

        lua_getglobal(L, "string");
        safeString = makeLibraryRef(L, lua_gettop(L), names(kStringNames));
        lua_pop(L, 1);

        lua_getglobal(L, "table");
        safeTable = makeLibraryRef(L, lua_gettop(L), names(kTableNames));
        lua_pop(L, 1);

        lua_getglobal(L, "bit32");
        safeBit = makeLibraryRef(L, lua_gettop(L), names(kBitNames));
        lua_pop(L, 1);

        lua_getglobal(L, "utf8");
        safeUtf8 = makeLibraryRef(L, lua_gettop(L), names(kUtf8Names));
        lua_pop(L, 1);

        lua_gc(L, LUA_GCCOLLECT, 0);
    }

    ~Impl() {
        if (L) lua_close(L);
    }

    int pushEnvironment() {
        lua_newtable(L);
        const int environment = lua_gettop(L);

        lua_rawgeti(L, LUA_REGISTRYINDEX, safeBase);
        copyNamedFields(L, lua_gettop(L), environment, names(kBaseNames));
        lua_pop(L, 1);

        auto addLibrary = [&](int reference, const char* name,
                              std::span<const char* const> fields) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, reference);
            const int source = lua_gettop(L);
            lua_newtable(L);
            const int destination = lua_gettop(L);
            copyNamedFields(L, source, destination, fields);
            lua_setreadonly(L, destination, 1);
            lua_setfield(L, environment, name);
            lua_pop(L, 1);
        };

        addLibrary(safeMath, "math", names(kMathNames));
        addLibrary(safeString, "string", names(kStringNames));
        addLibrary(safeTable, "table", names(kTableNames));
        addLibrary(safeBit, "bit32", names(kBitNames));
        addLibrary(safeUtf8, "utf8", names(kUtf8Names));

        lua_pushcfunction(L, safePrint, "print");
        lua_setfield(L, environment, "print");
        lua_pushcfunction(L, safePcall, "pcall");
        lua_setfield(L, environment, "pcall");

        return environment;
    }

    lua_State* L = nullptr;
    RuntimeBudget budget;
    int safeBase = 0;
    int safeMath = 0;
    int safeString = 0;
    int safeTable = 0;
    int safeBit = 0;
    int safeUtf8 = 0;
};

const ScriptValue* ScriptValue::find(std::string_view key) const {
    if (kind != ScriptValueKind::Object) return nullptr;
    const auto it = object.find(std::string(key));
    return it == object.end() ? nullptr : &it->second;
}

const ScriptValue* ScriptValue::at(std::size_t index) const {
    if (kind != ScriptValueKind::Array || index >= array.size()) return nullptr;
    return &array[index];
}

ItemScriptRegistry::ItemScriptRegistry(ItemScriptLimits limits)
    : impl_(std::make_unique<Impl>(limits)), limits_(limits) {}

ItemScriptRegistry::~ItemScriptRegistry() { reset(); }

ItemScriptRegistry::ItemScriptRegistry(ItemScriptRegistry&&) noexcept = default;

ItemScriptRegistry& ItemScriptRegistry::operator=(
    ItemScriptRegistry&&) noexcept = default;

void ItemScriptRegistry::addDiagnostic(ScriptDiagnosticSeverity severity,
                                       std::string path, std::string message) {
    if (message.size() > limits_.maxDiagnosticBytes)
        message.resize(limits_.maxDiagnosticBytes);
    diagnostics_.push_back(ScriptDiagnostic{.severity = severity,
                                            .path = std::move(path),
                                            .message = std::move(message)});
}

void ItemScriptRegistry::rebuildIndex() {
    index_.clear();
    for (std::size_t i = 0; i < entries_.size(); ++i)
        index_[entries_[i].id] = i;
}

void ItemScriptRegistry::unrefCallbacks() {
    if (!impl_ || !impl_->L) return;
    for (auto& entry : entries_)
        releaseCallbacks(impl_->L, entry.definition.callbacks);
}

void ItemScriptRegistry::reset() {
    unrefCallbacks();
    entries_.clear();
    diagnostics_.clear();
    savedKeys_.clear();
    index_.clear();
    if (impl_ && impl_->L) lua_gc(impl_->L, LUA_GCCOLLECT, 0);
}

void ItemScriptRegistry::setSavedKeyList(std::span<const std::string> keys) {
    std::set<std::string> unique;
    for (const std::string& key : keys) {
        if (key.empty() || key.size() > limits_.maxIdBytes ||
            key.find('\0') != std::string::npos) {
            addDiagnostic(ScriptDiagnosticSeverity::Warning, {},
                          "ignoring an invalid saved item key");
            continue;
        }
        unique.insert(key);
    }
    savedKeys_.assign(unique.begin(), unique.end());
}

void ItemScriptRegistry::resolveSavedKeys() {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [](const ScriptEntry& entry) {
                                      return entry.placeholder;
                                  }),
                   entries_.end());
    rebuildIndex();
    for (const std::string& key : savedKeys_) {
        if (index_.contains(key)) continue;
        ScriptEntry entry;
        entry.id = key;
        entry.placeholder = true;
        entry.definition.id = key;
        index_[key] = entries_.size();
        entries_.push_back(std::move(entry));
    }
}

void ItemScriptRegistry::setSavedKeys(std::span<const std::string> keys) {
    setSavedKeyList(keys);
    resolveSavedKeys();
}

void ItemScriptRegistry::loadScript(const std::string& path,
                                    std::string_view source,
                                    const ScriptValue* behaviorBase,
                                    const std::string& sourcePath) {
    lua_State* L = impl_->L;
    const std::size_t headroom =
        std::min<std::size_t>(256 * 1024, impl_->budget.hardLimit / 8);
    if (impl_->budget.used > impl_->budget.hardLimit - headroom) {
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      "Luau state memory headroom is exhausted");
        return;
    }

    static const char* const disabledBuiltins[] = {"pcall", "xpcall", nullptr};
    lua_CompileOptions options = {};
    options.optimizationLevel = 1;
    options.debugLevel = 1;
    options.typeInfoLevel = 1;
    options.disabledBuiltins = disabledBuiltins;

    std::size_t bytecodeSize = 0;
    char* bytecode = nullptr;
    try {
        bytecode =
            luau_compile(source.data(), source.size(), &options, &bytecodeSize);
    } catch (const std::exception& error) {
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      "Luau compiler failed: " + std::string(error.what()));
        return;
    }
    if (!bytecode) {
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      "Luau compiler exhausted memory");
        return;
    }
    if (bytecodeSize > limits_.maxBytecodeBytes) {
        std::free(bytecode);
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      "item script exceeds the compiled bytecode limit");
        return;
    }

    const int stackBase = lua_gettop(L);
    impl_->budget.begin(limits_);
    const int environment = impl_->pushEnvironment();

    impl_->budget.scriptBaseline = impl_->budget.used;
    impl_->budget.scriptActive = true;

    const std::string chunkName = "@" + path;
    int status =
        luau_load(L, chunkName.c_str(), bytecode, bytecodeSize, environment);
    std::free(bytecode);
    if (status != 0) {
        std::string message = luaErrorText(L) + budgetSuffix(impl_->budget);
        impl_->budget.scriptActive = false;
        lua_settop(L, stackBase);
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      std::move(message));
        lua_gc(L, LUA_GCCOLLECT, 0);
        return;
    }

    status = lua_pcall(L, 0, 1, 0);
    impl_->budget.scriptActive = false;

    if (status != 0) {
        std::string message = luaErrorText(L) + budgetSuffix(impl_->budget);
        lua_settop(L, stackBase);
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      std::move(message));
        lua_gc(L, LUA_GCCOLLECT, 0);
        return;
    }

    std::map<std::string, int> callbacks;
    ConversionState conversion{limits_, &callbacks};
    ScriptValue value;
    std::string error;
    if (!convertValue(L, -1, 0, conversion, value, error)) {
        releaseCallbacks(L, callbacks);
        lua_settop(L, stackBase);
        addDiagnostic(ScriptDiagnosticSeverity::Error, path, std::move(error));
        lua_gc(L, LUA_GCCOLLECT, 0);
        return;
    }
    lua_settop(L, stackBase);

    if (!value.isObject()) {
        releaseCallbacks(L, callbacks);
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      behaviorBase ? "linked behavior script must return a "
                                     "table"
                                   : "item script must return a definition "
                                     "table");
        lua_gc(L, LUA_GCCOLLECT, 0);
        return;
    }

    const ScriptValue* apiVersion = value.find("api_version");
    if (!apiVersion || apiVersion->kind != ScriptValueKind::Number ||
        !std::isfinite(apiVersion->number) ||
        std::floor(apiVersion->number) != apiVersion->number ||
        apiVersion->number != static_cast<double>(ItemScriptApiVersion)) {
        releaseCallbacks(L, callbacks);
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      "unsupported or missing item script api_version "
                      "(expected " +
                          std::to_string(ItemScriptApiVersion) + ")");
        lua_gc(L, LUA_GCCOLLECT, 0);
        return;
    }

    ScriptEntry entry;
    entry.definition.apiVersion = ItemScriptApiVersion;
    if (behaviorBase) {
        // A linked behavior script owns only api_version, the allowed
        // callbacks and ui. Declarative fields stay in the JSON definition;
        // overlapping fields are errors rather than a merge precedence.
        const ScriptValue* baseId = behaviorBase->find("id");
        if (!baseId || baseId->kind != ScriptValueKind::String) {
            releaseCallbacks(L, callbacks);
            addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                          "linked JSON definition has no item id");
            lua_gc(L, LUA_GCCOLLECT, 0);
            return;
        }
        entry.id = baseId->string;
        entry.definition.id = baseId->string;
        entry.definition.sourcePath = sourcePath.empty() ? path : sourcePath;
        entry.definition.behaviorPath = path;
        entry.definition.value = *behaviorBase;

        const ScriptValue* baseApiVersion =
            entry.definition.value.find("api_version");
        if (!baseApiVersion) {
            entry.definition.value.object.emplace("api_version", *apiVersion);
        } else if (apiVersionValue(*baseApiVersion) !=
                   static_cast<double>(ItemScriptApiVersion)) {
            releaseCallbacks(L, callbacks);
            addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                          "linked JSON definition has a mismatched "
                          "api_version");
            lua_gc(L, LUA_GCCOLLECT, 0);
            return;
        }

        for (auto& [key, field] : value.object) {
            if (key == "api_version") continue;
            if (!isBehaviorField(key)) {
                releaseCallbacks(L, callbacks);
                addDiagnostic(
                    ScriptDiagnosticSeverity::Error, path,
                    "linked behavior script may not declare '" + key +
                        "'; the JSON definition owns declarative fields");
                lua_gc(L, LUA_GCCOLLECT, 0);
                return;
            }
            if (entry.definition.value.object.contains(key)) {
                releaseCallbacks(L, callbacks);
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              "field '" + key +
                                  "' is declared by both the JSON definition "
                                  "and its linked behavior script");
                lua_gc(L, LUA_GCCOLLECT, 0);
                return;
            }
            entry.definition.value.object.emplace(key, std::move(field));
        }
        entry.definition.callbacks = std::move(callbacks);
    } else {
        const ScriptValue* id = value.find("id");
        std::string idError;
        if (!id || id->kind != ScriptValueKind::String ||
            !validItemId(id->string, limits_.maxIdBytes, idError)) {
            releaseCallbacks(L, callbacks);
            addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                          idError.empty()
                              ? "item script must declare a string id"
                              : idError);
            lua_gc(L, LUA_GCCOLLECT, 0);
            return;
        }
        entry.id = id->string;
        entry.definition.id = id->string;
        entry.definition.sourcePath = path;
        entry.definition.value = std::move(value);
        entry.definition.callbacks = std::move(callbacks);
    }

    addEntry(std::move(entry), path);
    lua_gc(L, LUA_GCCOLLECT, 0);
}

void ItemScriptRegistry::addEntry(ScriptEntry entry, const std::string& path) {
    if (index_.contains(entry.id)) {
        releaseCallbacks(impl_->L, entry.definition.callbacks);
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      "duplicate item id '" + entry.id + "'");
        return;
    }
    if (entries_.size() >= limits_.maxScripts) {
        releaseCallbacks(impl_->L, entry.definition.callbacks);
        addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                      "too many item definitions");
        return;
    }
    index_[entry.id] = entries_.size();
    entries_.push_back(std::move(entry));
}

void ItemScriptRegistry::loadFromManifest(
    const std::filesystem::path& manifestPath,
    const std::filesystem::path& assetRoot) {
    const std::vector<std::string> savedKeys = savedKeys_;
    reset();
    setSavedKeyList(savedKeys);

    std::error_code manifestSizeError;
    const std::uintmax_t manifestSize =
        std::filesystem::file_size(manifestPath, manifestSizeError);
    if (!manifestSizeError && manifestSize > limits_.maxManifestBytes)
        throw std::runtime_error("item script manifest '" +
                                 manifestPath.string() +
                                 "' exceeds the manifest byte limit");

    Json manifest;
    try {
        manifest = FileIO::readJson(manifestPath.string());
    } catch (const std::exception& error) {
        throw std::runtime_error("cannot read item script manifest '" +
                                 manifestPath.string() + "': " + error.what());
    }
    if (!manifest.is_object())
        throw std::runtime_error("item script manifest must be a JSON object");

    const auto definitions = manifest.find("item_definitions");
    const auto scripts = manifest.find("item_scripts");
    if (definitions != manifest.end() && !definitions->is_array())
        throw std::runtime_error(
            "item_definitions in the item manifest must be an array");
    if (scripts != manifest.end() && !scripts->is_array())
        throw std::runtime_error(
            "item_scripts in the script manifest must be an array");
    if (definitions == manifest.end() && scripts == manifest.end()) {
        resolveSavedKeys();
        return;
    }

    struct PendingJson {
        std::string path;
        Json object;
        std::string id;
        std::string script;
    };
    std::vector<PendingJson> pending;
    std::set<std::string> pendingIds;
    std::set<std::string> linkedScripts;
    std::size_t processed = 0;

    const auto addJsonObject = [&](const std::string& path, Json object) {
        std::string id;
        std::string idError;
        if (!jsonItemId(object, id, idError, limits_.maxIdBytes)) {
            addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                          std::move(idError));
            return;
        }
        if (!pendingIds.insert(id).second) {
            addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                          "duplicate item id '" + id + "'");
            return;
        }

        std::string script;
        if (object.contains("script")) {
            if (!object.at("script").is_string()) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              "item script link must be a string path");
                pendingIds.erase(id);
                return;
            }
            const std::string relative = object.at("script").get<std::string>();
            object.erase("script");
            std::string pathError;
            if (!validLinkedScriptPath(relative, limits_.maxPathBytes, script,
                                       pathError)) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              std::move(pathError));
                pendingIds.erase(id);
                return;
            }
            linkedScripts.insert(script);
        }
        pending.push_back(PendingJson{.path = path,
                                      .object = std::move(object),
                                      .id = id,
                                      .script = std::move(script)});
    };

    if (definitions != manifest.end()) {
        std::set<std::string> seenPaths;
        for (const Json& entry : *definitions) {
            if (processed >= limits_.maxManifestEntries) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, {},
                              "too many item manifest entries");
                break;
            }
            ++processed;
            if (!entry.is_string()) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, {},
                              "item_definitions entries must be strings");
                continue;
            }
            const std::string path = entry.get<std::string>();
            std::string pathError;
            if (!validItemAssetPath(path, limits_.maxPathBytes, ".item.json",
                                    pathError)) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              std::move(pathError));
                continue;
            }
            if (!seenPaths.insert(path).second) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              "duplicate item definition path");
                continue;
            }

            std::string text;
            std::string readError;
            if (!readItemAsset(assetRoot, path, limits_.maxJsonBytes, text,
                               readError)) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              std::move(readError));
                continue;
            }

            Json json;
            try {
                json = Json::parse(text);
            } catch (const std::exception& error) {
                addDiagnostic(
                    ScriptDiagnosticSeverity::Error, path,
                    "cannot parse item JSON: " + std::string(error.what()));
                continue;
            }
            if (json.is_array()) {
                for (const Json& object : json) addJsonObject(path, object);
            } else {
                addJsonObject(path, std::move(json));
            }
        }
    }

    // JSON definitions load first in manifest order. A linked behavior script
    // runs in behavior mode with a fresh environment; a static JSON item does
    // not start Luau at all.
    for (PendingJson& item : pending) {
        if (entries_.size() >= limits_.maxScripts) {
            addDiagnostic(ScriptDiagnosticSeverity::Error, item.path,
                          "too many item definitions");
            break;
        }
        ConversionState conversion{limits_, nullptr};
        ScriptValue value;
        std::string error;
        if (!convertJsonValue(item.object, 0, conversion, value, error)) {
            addDiagnostic(ScriptDiagnosticSeverity::Error, item.path,
                          std::move(error));
            continue;
        }
        if (!value.isObject()) {
            addDiagnostic(ScriptDiagnosticSeverity::Error, item.path,
                          "an item definition must be a JSON object");
            continue;
        }

        if (item.script.empty()) {
            ScriptEntry entry;
            entry.id = item.id;
            entry.definition.id = item.id;
            entry.definition.sourcePath = item.path;
            if (const ScriptValue* api = value.find("api_version");
                api && api->kind == ScriptValueKind::Number)
                entry.definition.apiVersion = static_cast<int>(api->number);
            entry.definition.value = std::move(value);
            addEntry(std::move(entry), item.path);
            continue;
        }

        std::string text;
        std::string readError;
        if (!readItemAsset(assetRoot, item.script, limits_.maxSourceBytes, text,
                           readError)) {
            addDiagnostic(ScriptDiagnosticSeverity::Error, item.script,
                          std::move(readError));
            continue;
        }
        if (text.find('\0') != std::string::npos ||
            (!text.empty() && text.front() == '\x1b')) {
            addDiagnostic(ScriptDiagnosticSeverity::Error, item.script,
                          "linked behavior script must be Lua source text, not "
                          "bytecode");
            continue;
        }
        loadScript(item.script, text, &value, item.path);
    }

    if (scripts != manifest.end()) {
        std::set<std::string> seenPaths;
        for (const Json& entry : *scripts) {
            if (processed >= limits_.maxManifestEntries) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, {},
                              "too many item manifest entries");
                break;
            }
            ++processed;

            if (!entry.is_string()) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, {},
                              "item_scripts entries must be strings");
                continue;
            }
            const std::string path = entry.get<std::string>();
            std::string pathError;
            if (!validItemAssetPath(path, limits_.maxPathBytes, ".lua",
                                    pathError)) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              std::move(pathError));
                continue;
            }
            if (!seenPaths.insert(path).second) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              "duplicate item script path");
                continue;
            }
            if (linkedScripts.contains(path)) {
                addDiagnostic(
                    ScriptDiagnosticSeverity::Error, path,
                    "linked behavior script must not also be listed in "
                    "item_scripts");
                continue;
            }

            std::string text;
            std::string readError;
            if (!readItemAsset(assetRoot, path, limits_.maxSourceBytes, text,
                               readError)) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              std::move(readError));
                continue;
            }
            if (text.find('\0') != std::string::npos ||
                (!text.empty() && text.front() == '\x1b')) {
                addDiagnostic(ScriptDiagnosticSeverity::Error, path,
                              "item script must be Lua source text, not "
                              "bytecode");
                continue;
            }

            loadScript(path, text);
        }
    }

    resolveSavedKeys();
}

const ScriptEntry* ItemScriptRegistry::find(std::string_view id) const {
    const auto it = index_.find(std::string(id));
    return it == index_.end() ? nullptr : &entries_[it->second];
}

bool ItemScriptRegistry::hasCapabilities(std::string_view id) const {
    const ScriptEntry* entry = find(id);
    if (!entry || entry->placeholder) return false;
    const ScriptValue* capabilities =
        entry->definition.value.find("capabilities");
    if (!capabilities) return false;
    if (capabilities->kind == ScriptValueKind::Array)
        return !capabilities->array.empty();
    if (capabilities->kind == ScriptValueKind::Object)
        return !capabilities->object.empty();
    return false;
}

bool ItemScriptRegistry::hasCallback(std::string_view id,
                                     std::string_view callback) const {
    const ScriptEntry* entry = find(id);
    if (!entry || entry->placeholder) return false;
    return entry->definition.callbacks.contains(std::string(callback));
}

ScriptCallResult ItemScriptRegistry::call(std::string_view id,
                                          std::string_view callback,
                                          const ScriptValue& context) {
    ScriptCallResult result;
    const ScriptEntry* entry = find(id);
    if (!entry || entry->placeholder) {
        result.error = "item definition is unavailable";
        return result;
    }
    const auto it = entry->definition.callbacks.find(std::string(callback));
    if (it == entry->definition.callbacks.end()) {
        result.error =
            "item definition has no '" + std::string(callback) + "' callback";
        return result;
    }

    lua_State* L = impl_->L;
    const int stackBase = lua_gettop(L);
    impl_->budget.begin(limits_);
    impl_->budget.scriptBaseline = impl_->budget.used;
    impl_->budget.scriptActive = true;

    std::string pushError;
    if (!pushScriptValue(L, context, 0, limits_, pushError)) {
        impl_->budget.scriptActive = false;
        lua_settop(L, stackBase);
        result.error = std::move(pushError);
        return result;
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, it->second);
    lua_insert(L, -2);

    const int status = lua_pcall(L, 1, 1, 0);
    impl_->budget.scriptActive = false;
    if (status != 0) {
        result.error = luaErrorText(L) + budgetSuffix(impl_->budget);
        lua_settop(L, stackBase);
        lua_gc(L, LUA_GCCOLLECT, 0);
        return result;
    }

    ConversionState conversion{limits_, nullptr};
    ScriptValue value;
    std::string conversionError;
    if (!convertValue(L, -1, 0, conversion, value, conversionError)) {
        result.error = std::move(conversionError);
        lua_settop(L, stackBase);
        lua_gc(L, LUA_GCCOLLECT, 0);
        return result;
    }
    lua_settop(L, stackBase);
    lua_gc(L, LUA_GCCOLLECT, 0);
    result.ok = true;
    result.value = std::move(value);
    return result;
}

}  // namespace anym::scripting
