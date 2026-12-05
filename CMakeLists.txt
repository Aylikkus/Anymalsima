cmake_minimum_required(VERSION 3.30)
project(Anymalsima)

set(CMAKE_CXX_STANDARD 20)

include(CTest)

option(DEV_BUILD "Build the in-world Dear ImGui developer panel" OFF)

find_package(Intl REQUIRED)
find_package(Gettext REQUIRED)

add_library(BS_thread_pool INTERFACE)

option(TRACY_PROFILING "Enable Tracy profiling instrumentation" OFF)

# Project-owned targets link this interface target, never third-party
# libraries: TracyClient is built without PIC and must not end up inside a
# shared library such as SDL3.
add_library(anym_profile INTERFACE)

if(TRACY_PROFILING)
    message(STATUS "Compiling with Tracy profiling support")
    # TRACY_ENABLE compiles the client and Tracy.hpp; TRACY_PROFILING gates
    # this project's ANYM_PROFILE_* wrappers.
    set(TRACY_ENABLE ON CACHE BOOL "" FORCE)
    add_subdirectory(${CMAKE_SOURCE_DIR}/external/tracy-f2a4f25-0.15.0)
    target_compile_definitions(anym_profile INTERFACE
        TRACY_ENABLE
        TRACY_PROFILING
    )
    target_include_directories(anym_profile INTERFACE
        ${CMAKE_SOURCE_DIR}/external/tracy-f2a4f25-0.15.0/public
    )
    target_link_libraries(anym_profile INTERFACE TracyClient)
else()
    message(STATUS "Compiling with no Tracy profiling support")
endif()

target_include_directories(BS_thread_pool INTERFACE ${CMAKE_SOURCE_DIR}/external/thread-pool-5.1.0/include)

add_subdirectory(${CMAKE_SOURCE_DIR}/external/stb)

# Luau supplies the sandboxed runtime for built-in item definitions. Its CMake
# project builds the reusable VM/compiler libraries; the CLI, tests, web build
# and samples stay out of the default build. `EXCLUDE_FROM_ALL` keeps unused
# Luau targets (CLI/analysis/codegen/require) out unless something links them.
set(LUAU_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_WEB OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LUAU_EXTERN_C OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/luau-0.749
    ${CMAKE_BINARY_DIR}/external/luau EXCLUDE_FROM_ALL)

add_subdirectory(${CMAKE_SOURCE_DIR}/external/fmt-12.1.0)

add_subdirectory(${CMAKE_SOURCE_DIR}/external/json-3.12.0)

add_subdirectory(${CMAKE_SOURCE_DIR}/external/entt-3.16.0)

# glTF/OBJ import and mesh LOD generation. Only their libraries are built;
# sample loaders and command-line tools stay out of the default build.
set(TINYGLTF_BUILD_LOADER_EXAMPLE OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_GL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_VALIDATOR_EXAMPLE OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_BUILDER_EXAMPLE OFF CACHE BOOL "" FORCE)
set(TINYGLTF_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/tinygltf-2.9.0
    ${CMAKE_BINARY_DIR}/external/tinygltf)

set(TINYOBJLOADER_BUILD_TEST_LOADER OFF CACHE BOOL "" FORCE)
set(TINYOBJLOADER_BUILD_OBJ_STICHER OFF CACHE BOOL "" FORCE)
set(TINYOBJLOADER_WITH_PYTHON OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/tinyobjloader-2.0.0rc13
    ${CMAKE_BINARY_DIR}/external/tinyobjloader)

set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/meshoptimizer-0.25
    ${CMAKE_BINARY_DIR}/external/meshoptimizer)

# Skeletal animation runtime and offline builders. Disable the FBX/glTF tools,
# samples, howtos and tests: the engine imports glTF itself.
set(ozz_build_tools OFF CACHE BOOL "" FORCE)
set(ozz_build_fbx OFF CACHE BOOL "" FORCE)
set(ozz_build_gltf OFF CACHE BOOL "" FORCE)
set(ozz_build_data OFF CACHE BOOL "" FORCE)
set(ozz_build_samples OFF CACHE BOOL "" FORCE)
set(ozz_build_howtos OFF CACHE BOOL "" FORCE)
set(ozz_build_tests OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/ozz-animation-0.17.0
    ${CMAKE_BINARY_DIR}/external/ozz)

add_subdirectory(${CMAKE_SOURCE_DIR}/external/SDL3-3.4.8)

# Every non-empty chunk, distant terrain patch, structure slab and tree wood
# slab holds a dynamic vertex and index buffer: the default 4096 handles run
# out near big trees (docs/handoff/structures.md). Handles are 16-bit.
foreach(limit VERTEX_BUFFERS DYNAMIC_VERTEX_BUFFERS INDEX_BUFFERS
        DYNAMIC_INDEX_BUFFERS)
    set(BGFX_CONFIG_MAX_${limit} 16384 CACHE STRING "" FORCE)
endforeach()
add_subdirectory(${CMAKE_SOURCE_DIR}/external/bgfx.cmake-1.143-9241-532)

add_subdirectory(${CMAKE_SOURCE_DIR}/external/miniaudio-0.11.25)

# Jolt physics solver. Only the library is needed: the samples, viewers and
# unit tests are top-level-only upstream targets. Keep the vendored x86 cache
# defaults (AVX2 on), use double precision positions, and leave the optional
# GPU compute backends off. Packagers can pass -DUSE_AVX2=OFF (and the other
# instruction flags) in their own build directory.
set(DOUBLE_PRECISION ON CACHE BOOL "Use double precision positions" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
set(JPH_USE_CPU_COMPUTE OFF CACHE BOOL "" FORCE)
if(MSVC)
    # The application uses the default (dynamic) MSVC runtime.
    set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory(${CMAKE_SOURCE_DIR}/external/JoltPhysics-5.7.0/Build
    ${CMAKE_BINARY_DIR}/external/Jolt EXCLUDE_FROM_ALL)

# Save-file compression. Only the static library is built.
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/zstd-1.5.7/build/cmake
    ${CMAKE_BINARY_DIR}/external/zstd EXCLUDE_FROM_ALL)

if(DEV_BUILD)
    add_compile_definitions(ANYM_DEV_BUILD)
    add_subdirectory(${CMAKE_SOURCE_DIR}/src/dev)
endif()

add_subdirectory(src)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
