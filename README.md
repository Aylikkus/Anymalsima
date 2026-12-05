# Voxel World

A C++ real-time 3D voxel world project built with SDL3, bgfx and Vulkan.

The project combines a custom rendering layer, UI system, procedural world generation and asynchronous voxel chunk processing. It is primarily a personal C++ project focused on real-time rendering, multithreading, procedural generation and engine architecture.

![Main menu](screenshots/screen1.png)
![Main menu (Russian)](screenshots/screen2.png)
![Generated 2D map](screenshots/screen3.png)
![Generated world](screenshots/screen4.png)

## Features

- Real-time 3D rendering using bgfx with Vulkan
- Procedural 2D world generation
  - Height maps
  - Biomes
  - Climate simulation
  - Air-flow simulation
- 3D voxel world generation
  - 32×32×32 voxel chunks
  - Dynamic chunk loading around the camera
  - Asynchronous chunk generation and meshing
  - Sunlight propagation
  - Voxel raycasting
  - Frustum culling
- Custom UI system
  - Hierarchical widget tree
  - Buttons, text, sliders, text boxes, scroll containers and dropdowns
  - Grid-based layout
  - Anchoring
  - Signals/events
  - UI animations and tweens
- Internationalization
  - English
  - Russian
  - Japanese
  - CJK font support
  - Runtime language switching
- Audio system
  - Master volume
  - Music volume
  - Sound effects volume
- Settings serialization
- Data-driven blocks, materials and world definitions
- Resource and asset management
- Multithreaded task processing using a thread pool
- Tracy profiling integration
- CMake-based build system

## Technology Stack

- **C++**
- **CMake**
- **SDL3** — windowing, input and platform integration
- **bgfx** — rendering abstraction
- **Vulkan** — graphics backend
- **EnTT** — entity/component utilities
- **fmt** — formatting
- **nlohmann/json** — JSON serialization and configuration
- **miniaudio** — audio playback
- **stb** — image and font processing
- **BS::thread_pool** — multithreaded task processing
- **Jolt Physics** — rigid-body simulation for falling wood and the debug walker
- **LuaJIT** — sandboxed runtime for built-in item content
- **LuaBridge3** — C++ bindings for LuaJIT
- **ozz-animation** — skeletal animation runtime and offline builders
- **tinygltf** and **tinyobjloader** — glTF and OBJ model import
- **meshoptimizer** — mesh LOD generation
- **Tracy** — profiling

## Project Structure

```text
src/
├── app/          Application entry point
├── audio/        Audio system
├── engine/       Core engine systems
│   ├── animation/
│   ├── audio/
│   ├── core/
│   ├── generation/
│   ├── render/
│   ├── serialization/
│   └── utils/
├── game/         Game-specific systems
│   ├── components/
│   ├── items/
│   ├── states/
│   └── world/
├── i18n/         Internationalization
├── platform/     Platform and window management
├── render/       Rendering implementation
└── ui/           Custom UI system
```

The game/world module contains the main voxel world implementation, including chunks, world generation, chunk meshing, streaming, raycasting and lighting.

Assets and game data are stored separately from the source code:

```text
assets/
├── audio/
├── data/
├── fonts/
├── i18n/
├── materials/
├── shaders/
└── textures/
```

# Dependencies

The project includes `stb` with a local CMake wrapper. Download the other
third-party source dependencies with Python 3.12 or newer (no Python packages
or Git installation required). On POSIX, LuaJIT also needs GNU Make for its
native build; on Windows, configure from a Visual Studio Developer Command
Prompt so `msvcbuild.bat` can find the MSVC toolchain:

```bash
python3 download_dependencies.py
```

The script installs the pinned versions below into `external/`. It can also be
invoked from another working directory using the path to the script. Internet
access to GitHub is required for downloads; subsequent builds use local sources.

For the optional in-world developer panel, install its pinned Dear ImGui
dependency as well:

```bash
python3 download_dependencies.py --dev
```

This adds `ocornut/imgui` tag `v1.93.1` at `external/imgui-1.93.1/`. Without
`--dev` the downloader leaves it absent, and a normal build never needs it.

Existing dependency directories are checked for required files and skipped,
without verifying their versions or overwriting local changes. To download a
dependency again, remove its directory explicitly and rerun the script. Failed
or interrupted downloads are cleaned up; rerun to continue with missing libraries.
The bundled `stb` directory is never downloaded or modified.

Expected source layout:

```text
external/
├── bgfx.cmake-1.143-9241-532
├── entt-3.16.0
├── fmt-12.1.0
├── JoltPhysics-5.7.0
├── json-3.12.0
├── LuaBridge3-3.0-rc16
├── LuaJIT-2.1-b82d612
├── meshoptimizer-0.25
├── miniaudio-0.11.25
├── ozz-animation-0.17.0
├── SDL3-3.4.8
├── stb
├── thread-pool-5.1.0
├── tinygltf-2.9.0
├── tinyobjloader-2.0.0rc13
├── tracy-f2a4f25-0.15.0
└── zstd-1.5.7
```

`imgui-1.93.1` appears only after `python3 download_dependencies.py --dev`.

The exact versions used by the project are listed above.

Downloaded dependencies are kept out of version control to limit repository
size. The downloader uses fixed upstream revisions, including Tracy commit
`f2a4f2529e7e71844c9e434b877770a21ecf7587`, LuaJIT commit
`b82d612fe6d4d9901e63cb9fb9d7ddd201b03180`, ozz-animation commit
`744eb9d99f606eda849acb0b1204f7a3dc20bca1`, LuaBridge3 tag `3.0-rc16`, and
the bgfx source release containing its matching `bgfx`, `bx`, and `bimg`
sources. Upstream license files remain in the downloaded source trees.

LuaJIT is not installed system-wide. The project copies its pinned source into
the build tree and runs the upstream native build there with FFI disabled. The
adapter exports the `luajit` CMake target and checks the copied headers for
`LJ_GC64` on 64-bit targets, so an unsupported LuaJIT configuration fails at
configure or compile time. LuaBridge3's pinned source is used as-is as a
header-only target; its tests and benchmarks are disabled. LuaBridge3 requires
the Lua headers to be included before its own, so scripting code should include
`lua.hpp` first.

# Building

Install CMake 3.30+, a C++20 compiler, GNU Make (for LuaJIT's native POSIX
build), Intl/Gettext, and the platform development libraries required by SDL3
and bgfx. On Windows, configure from a Visual Studio Developer Command Prompt
for the LuaJIT build. After downloading dependencies, configure and build from
the repository root:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel 8
```

Run
`./build/src/app/app` from the repository root so relative asset paths resolve.

The developer panel is an optional build, independent of the CMake build type.
With the `--dev` dependency installed, configure a separate tree:

```bash
cmake -S . -B build-dev -DCMAKE_BUILD_TYPE=Debug -DDEV_BUILD=ON
cmake --build build-dev --target app --parallel 8
```

`DEV_BUILD=OFF` (the default) configures without the ImGui download, excludes
the panel from compile and link inputs, and packages no panel assets.

The project is currently developed and built using Visual Studio Code with the CMake Tools extension.

After running the dependency downloader, open the project in VS Code and configure it using the CMake Tools extension. Select the desired CMake build configuration and build the project from the CMake Tools interface (build was tested on recent versions of GCC and Clang).

## Device targets

Build `lod_render_smoke` to run the opt-in Vulkan smoke tests. They need a GPU
and a display environment. From the repository root, capture the tile-shape
lighting scene to check the shadow depth with a fixed light.

```bash
cmake --build build --target lod_render_smoke
build/tests/lod_render_smoke /tmp/shape-lighting 1600 shape_lighting
build/tests/lod_render_smoke /tmp/natural 900 natural
```

# Controls

The current gameplay camera uses:

* `W` / `A` / `S` / `D` — camera movement
* `Shift` — move faster
* `Right mouse button` — rotate camera
* `Mouse wheel` — zoom
* `Ctrl` + `mouse wheel` — adjust camera height
* `F3` — open or close the in-world developer panel (`DEV_BUILD` only)

# Development Status

This is an ongoing personal project. The current implementation focuses on the underlying engine and world-generation systems rather than on a complete game experience.

Major areas currently implemented include rendering, procedural world generation, voxel chunk management, asynchronous processing, UI, audio, localization and basic gameplay state management.

## AI Disclosure

* **Art, Music & Idea:** All visual assets, sprites, sound effects, music in this project are created without diffusion models or image-generation AI. 
* **Visuals, shaders and procedural art:** Altough assets wasn't created with the use of classic generative AI, game's visual appearance are still mostly implemented by AI. For example some textures were created by AI writing procedural Python scripts to "draw" an image, with minimal corrections from my side. Shaders were also written by AI. Altough it required a lot of iterations and manual testing to achieve look that satisifes me. I plan to redraw manually all art that was created procedurally by AI in the future. Music is the only thing that is going to be made entirely by me (with the use of Bitwig DAW).
* **Code & Development:** The codebase is actively developed using AI coding agents (such as Claude Code, Codex and Opencode) under strict human direction, architecture, review, and manual editing. Every feature, system design, and final commit is reviewed and tested.

## License

* **Source Code (everything except `assets/` and `external/`):** Licensed under the [GNU GPL v3.0](LICENSE). You may fork, modify, and redistribute the code under GPLv3, and you may create and distribute open-source mods/plugins.
* **Assets (`assets/`):** All artwork, sprites, audio, music are licensed under [CC BY-NC-SA 4.0](LICENSE-CC-BY-NC-SA).
* **Third-party components (`external/`):** Licenses and attribution for all bundled dependencies are listed in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
