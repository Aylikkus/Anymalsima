# Project-owned build adapter for the pinned LuaJIT source.
#
# LuaJIT's upstream build does not support out-of-source builds. Copy the
# pinned tree beneath the build directory, then use upstream's native build
# (src/Makefile on POSIX, src/msvcbuild.bat on MSVC) there. The adapter exposes
# a static imported target and keeps FFI compiled out.
#
# Consumers link the `luajit` interface target, which carries the include
# directory, compile definitions, platform libraries and the native-build
# dependency. Do not link LuaJIT::luajit directly unless the native build is
# already complete.

include_guard(GLOBAL)

set(ANYM_LUAJIT_COMMIT "b82d612fe6d4d9901e63cb9fb9d7ddd201b03180")
set(ANYM_LUAJIT_SOURCE_DIR
    "${CMAKE_SOURCE_DIR}/external/LuaJIT-2.1-b82d612")

if(NOT EXISTS "${ANYM_LUAJIT_SOURCE_DIR}/src/lj_arch.h")
    message(FATAL_ERROR
        "LuaJIT source is missing at ${ANYM_LUAJIT_SOURCE_DIR}. "
        "Run 'python3 download_dependencies.py' from the repository root.")
endif()

set(ANYM_LUAJIT_BUILD_DIR "${CMAKE_BINARY_DIR}/external/LuaJIT")
set(ANYM_LUAJIT_SOURCE_COPY "${ANYM_LUAJIT_BUILD_DIR}/source")
file(MAKE_DIRECTORY "${ANYM_LUAJIT_BUILD_DIR}")
file(COPY "${ANYM_LUAJIT_SOURCE_DIR}/"
    DESTINATION "${ANYM_LUAJIT_SOURCE_COPY}")

# The native build and the project must agree on FFI and GC64. Check the
# copied headers with the same definition the native build receives. LuaJIT
# enables GC64 by default on x64, arm64 and other supported 64-bit targets.
include(CheckCXXSourceCompiles)
set(_anym_saved_required_includes "${CMAKE_REQUIRED_INCLUDES}")
set(_anym_saved_required_definitions "${CMAKE_REQUIRED_DEFINITIONS}")
set(CMAKE_REQUIRED_INCLUDES "${ANYM_LUAJIT_SOURCE_COPY}/src")
set(CMAKE_REQUIRED_DEFINITIONS "-DLUAJIT_DISABLE_FFI")
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(ANYM_LUAJIT_REQUIRE_GC64 1)
else()
    set(ANYM_LUAJIT_REQUIRE_GC64 0)
endif()
unset(ANYM_LUAJIT_HEADERS_OK CACHE)
check_cxx_source_compiles("
#include \"lj_arch.h\"
#if LJ_HASFFI
#error \"LuaJIT must be built without FFI\"
#endif
#if ${ANYM_LUAJIT_REQUIRE_GC64}
#if !LJ_GC64
#error \"LuaJIT must use LJ_GC64 on 64-bit targets\"
#endif
#endif
int main() { return 0; }
" ANYM_LUAJIT_HEADERS_OK)
set(CMAKE_REQUIRED_INCLUDES "${_anym_saved_required_includes}")
set(CMAKE_REQUIRED_DEFINITIONS "${_anym_saved_required_definitions}")
if(NOT ANYM_LUAJIT_HEADERS_OK)
    message(FATAL_ERROR
        "The pinned LuaJIT headers do not provide the required configuration "
        "(FFI disabled, LJ_GC64 on 64-bit targets). Check the compiler target "
        "and ${ANYM_LUAJIT_SOURCE_COPY}/src/lj_arch.h.")
endif()

if(MSVC)
    if(NOT DEFINED ENV{INCLUDE})
        message(FATAL_ERROR
            "LuaJIT's native MSVC build needs a Visual Studio Developer "
            "Command Prompt (the INCLUDE environment variable is not set). "
            "Configure the project from such a prompt, or install the "
            "LuaJIT dependencies without a project build.")
    endif()
    set(ANYM_LUAJIT_LIBRARY "${ANYM_LUAJIT_SOURCE_COPY}/src/lua51.lib")
    set(_anym_luajit_workdir "${ANYM_LUAJIT_SOURCE_COPY}/src")
    # msvcbuild.bat has no FFI option. The CL environment variable appends
    # /D flags to every compiler invocation, including the FFI-disabled
    # target objects.
    set(_anym_luajit_cl "$ENV{CL} /DLUAJIT_DISABLE_FFI")
    string(STRIP "${_anym_luajit_cl}" _anym_luajit_cl)
    set(_anym_luajit_native_build
        "${CMAKE_COMMAND}" -E env "CL=${_anym_luajit_cl}"
        cmd /c msvcbuild.bat static)
else()
    # LuaJIT's Makefile requires GNU Make, not the outer generator's build
    # program (which may be Ninja).
    find_program(ANYM_LUAJIT_MAKE NAMES gmake make
        DOC "GNU Make used for LuaJIT's native build")
    if(NOT ANYM_LUAJIT_MAKE)
        message(FATAL_ERROR
            "GNU Make is required to build the pinned LuaJIT source. Install "
            "make (or gmake) and reconfigure.")
    endif()
    set(ANYM_LUAJIT_LIBRARY
        "${ANYM_LUAJIT_SOURCE_COPY}/src/libluajit.a")
    set(_anym_luajit_workdir "${ANYM_LUAJIT_SOURCE_COPY}/src")
    # Build only the static library, not upstream's luajit command-line
    # executable. The library already contains every runtime module.
    set(_anym_luajit_native_build
        "${ANYM_LUAJIT_MAKE}" -C "${_anym_luajit_workdir}"
        libluajit.a
        BUILDMODE=static
        "XCFLAGS=-DLUAJIT_DISABLE_FFI"
        "CC=${CMAKE_C_COMPILER}")
endif()

add_custom_command(
    OUTPUT "${ANYM_LUAJIT_LIBRARY}"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${ANYM_LUAJIT_SOURCE_DIR}" "${ANYM_LUAJIT_SOURCE_COPY}"
    COMMAND ${_anym_luajit_native_build}
    WORKING_DIRECTORY "${_anym_luajit_workdir}"
    COMMENT "Building LuaJIT 2.1 (${ANYM_LUAJIT_COMMIT}, static, FFI disabled)"
    VERBATIM)

add_custom_target(anym_luajit_build DEPENDS "${ANYM_LUAJIT_LIBRARY}")

add_library(LuaJIT::luajit STATIC IMPORTED GLOBAL)
set_target_properties(LuaJIT::luajit PROPERTIES
    IMPORTED_LOCATION "${ANYM_LUAJIT_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${ANYM_LUAJIT_SOURCE_COPY}/src"
    INTERFACE_COMPILE_DEFINITIONS "LUAJIT_DISABLE_FFI")

if(UNIX)
    set_property(TARGET LuaJIT::luajit PROPERTY
        INTERFACE_LINK_LIBRARIES "m;${CMAKE_DL_LIBS}")
endif()

# Consumers link this target so the native build runs first. Dependencies on
# an INTERFACE library propagate to the targets that link it.
add_library(luajit INTERFACE)
target_link_libraries(luajit INTERFACE LuaJIT::luajit)
add_dependencies(luajit anym_luajit_build)
