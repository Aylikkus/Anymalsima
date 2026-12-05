#include <cstdlib>
#include <cstring>
#include <string>

// Luau's C API headers. The VM target provides `lua.h`/`lualib.h`; the
// compiler target provides `luacode.h` for source-to-bytecode compilation.
#include "lua.h"
#include "luacode.h"
#include "lualib.h"
#include "ozz/animation/offline/raw_skeleton.h"
#include "ozz/animation/offline/skeleton_builder.h"
#include "ozz/animation/runtime/skeleton.h"
#include "ozz/base/memory/unique_ptr.h"
#include "test.hpp"

static int add(lua_State* L) {
    const double a = luaL_checknumber(L, 1);
    const double b = luaL_checknumber(L, 2);
    lua_pushnumber(L, a + b);
    return 1;
}

TEST(luau_ozz_baseline) {
    lua_State* lua = luaL_newstate();
    CHECK(lua != nullptr);
    luaL_openlibs(lua);

    lua_pushcfunction(lua, add, "add");
    lua_setglobal(lua, "add");

    const char* source =
        "local result: number = add(20, 22)\n"
        "return result\n";
    lua_CompileOptions options = {};
    options.optimizationLevel = 1;
    options.debugLevel = 1;
    options.typeInfoLevel = 1;
    size_t bytecodeSize = 0;
    char* bytecode =
        luau_compile(source, std::strlen(source), &options, &bytecodeSize);
    CHECK(bytecode != nullptr);
    CHECK(bytecodeSize > 0);

    const int loadStatus =
        luau_load(lua, "@baseline.luau", bytecode, bytecodeSize, 0);
    std::free(bytecode);
    EQUAL(loadStatus, 0, "Luau loads the compiled typed chunk");

    const int callStatus = lua_pcall(lua, 0, 1, 0);
    EQUAL(callStatus, 0, "Luau executes the chunk");
    EQUAL(int(lua_tonumber(lua, -1)), 42, "typed Luau code calls C++");
    lua_pop(lua, 1);

    lua_getglobal(lua, "require");
    CHECK(lua_isnil(lua, -1));
    lua_pop(lua, 1);

    // luaL_sandbox freezes the globals and built-in metatables. Writes from a
    // sandboxed chunk must fail instead of replacing a library.
    luaL_sandbox(lua);
    const char* writeSource = "bad = 1\n";
    bytecode = luau_compile(writeSource, std::strlen(writeSource), &options,
                            &bytecodeSize);
    CHECK(bytecode != nullptr);
    const int writeLoad =
        luau_load(lua, "@sandbox.luau", bytecode, bytecodeSize, 0);
    std::free(bytecode);
    EQUAL(writeLoad, 0, "sandboxed chunk loads");
    CHECK(lua_pcall(lua, 0, 0, 0) != LUA_OK);
    CHECK(lua_tostring(lua, -1) != nullptr);
    lua_pop(lua, 1);

    lua_close(lua);

    ozz::animation::offline::RawSkeleton raw;
    raw.roots.resize(1);
    raw.roots[0].name = "root";

    ozz::animation::offline::SkeletonBuilder builder;
    ozz::unique_ptr<ozz::animation::Skeleton> skeleton = builder(raw);
    CHECK(skeleton != nullptr);
    EQUAL(skeleton->num_joints(), 1, "ozz skeleton joint count");
    EQUAL(std::string(skeleton->joint_names()[0]), std::string("root"),
          "ozz preserves joint names");
}
