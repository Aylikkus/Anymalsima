#include <string>

// LuaBridge3 requires the Lua headers to be included first.
// clang-format off
#include "lua.hpp"
#include "LuaBridge/LuaBridge.h"
// clang-format on

// This header is generated from the same copied LuaJIT sources that the native
// build compiles. Keep the checks here so a build with FFI or without GC64
// fails at compile time, not at runtime.
#include "lj_arch.h"
#include "ozz/animation/offline/raw_skeleton.h"
#include "ozz/animation/offline/skeleton_builder.h"
#include "ozz/animation/runtime/skeleton.h"
#include "ozz/base/memory/unique_ptr.h"
#include "test.hpp"

static_assert(LJ_HASFFI == 0, "LuaJIT must be built with LUAJIT_DISABLE_FFI");
#if LJ_ARCH_BITS == 64
static_assert(LJ_GC64 == 1, "64-bit LuaJIT must be built with LJ_GC64");
#endif

TEST(luajit_ozz_baseline) {
    lua_State* lua = luaL_newstate();
    CHECK(lua != nullptr);
    luaL_openlibs(lua);

    luabridge::getGlobalNamespace(lua).addFunction(
        "add", [](int a, int b) { return a + b; });

    const int script = luaL_dostring(lua,
                                     "result = add(20, 22); "
                                     "local ok = pcall(require, 'ffi'); "
                                     "ffi_available = ok");
    EQUAL(script, 0, "LuaJIT evaluates Lua 5.1 source");

    auto answer = luabridge::getGlobal(lua, "result").cast<int>();
    CHECK(answer);
    EQUAL(answer.value(), 42, "LuaBridge3 binds a C++ function");

    // The FFI library is compiled out, so requiring it must fail.
    auto ffi = luabridge::getGlobal(lua, "ffi_available").cast<bool>();
    CHECK(ffi);
    EQUAL(ffi.value(), false, "LuaJIT FFI module is unavailable");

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
