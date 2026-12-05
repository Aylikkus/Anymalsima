# Third-Party Notices

Anymalsima is built with the open-source components listed below.
This file records their versions, copyright holders, licenses and upstream
projects, and reproduces the license notices required for redistribution.

The software components are either bundled in this repository
(`external/stb/`) or downloaded at pinned revisions by
`download_dependencies.py` into `external/`. That directory is not tracked by
Git, so the upstream license files are not part of a source checkout until the
downloader has been run. Bundled assets with their own licenses are covered in
[Bundled assets](#bundled-assets). Keep this file with every source or binary
distribution of the game together with `LICENSE` and
`LICENSE-CC-BY-NC-SA`.

Nothing in this file changes the terms of any third-party license. If this
summary conflicts with an upstream license, the upstream license controls.
Third-party code is not covered by the project's GPLv3 licensing.

The world-creation preview also thanks the projects whose map-drawing
approaches inspired independently written code. Those acknowledgements are in
[Inspiration and acknowledgements](#inspiration-and-acknowledgements); they are
not bundled components and no source code from them is compiled into the game.

## Summary

| Component | Version | License | Used for |
| --- | --- | --- | --- |
| [bgfx](#bgfx-bx-and-bimg) | v1.143.9241-532 | BSD-2-Clause | Rendering abstraction |
| [bx](#bgfx-bx-and-bimg) | v1.143.9241-532 | BSD-2-Clause | bgfx base utilities |
| [bimg](#bgfx-bx-and-bimg) | v1.143.9241-532 | BSD-2-Clause | Image loading and processing |
| [bgfx.cmake](#bgfxcmake) | v1.143.9241-532 | CC0-1.0 | CMake integration for bgfx |
| [EnTT](#entt) | 3.16.0 | MIT | Entity/component system |
| [{fmt}](#fmt) | 12.1.0 | MIT | Text formatting |
| [Dear ImGui](#dear-imgui-optional) | 1.93.1 | MIT | Optional developer panel |
| [Jolt Physics](#jolt-physics) | 5.7.0 | MIT | Rigid-body physics |
| [LuaBridge3](#luabridge3) | 3.0-rc16 | MIT | Lua C++ bindings |
| [LuaJIT](#luajit) | 2.1 (commit `b82d612`) | MIT | Sandboxed Lua runtime |
| [meshoptimizer](#meshoptimizer) | 0.25 | MIT | Mesh LOD generation |
| [nlohmann/json](#nlohmannjson) | 3.12.0 | MIT | JSON serialization |
| [miniaudio](#miniaudio) | 0.11.25 | Unlicense | Audio playback |
| [ozz-animation](#ozz-animation) | 0.17.0 | MIT | Skeletal animation |
| [SDL3](#sdl3) | 3.4.8 | Zlib | Windowing, input, platform |
| [stb](#stb) | stb_image 2.30, stb_truetype 1.26 | MIT or Unlicense | Image and font decoding |
| [BS::thread_pool](#bsthread_pool) | 5.1.0 | MIT | Worker thread pool |
| [tinygltf](#tinygltf) | 2.9.0 | MIT | glTF import |
| [tinyobjloader](#tinyobjloader) | 2.0.0rc13 | MIT | OBJ import |
| [Tracy](#tracy) | 0.15.0 (commit `f2a4f25`) | BSD-3-Clause | Profiling (opt-in) |
| [zstd](#zstd) | 1.5.7 | BSD-3-Clause | Save-file compression |
| [Noto fonts](#noto-fonts) | Noto Sans, Go Noto CJK | OFL-1.1 | UI and CJK text fonts |

Optional and bundled libraries that are compiled as part of the components
above are covered in [Transitive and bundled components](#transitive-and-bundled-components).

## Component attributions

### bgfx, bx and bimg

- **Upstream:** <https://github.com/bkaradzic/bgfx>,
  <https://github.com/bkaradzic/bx>, <https://github.com/bkaradzic/bimg>
- **Version:** bgfx.cmake release `v1.143.9241-532`
- **Copyright:** Copyright 2010-2026 Branimir Karadzic
- **License:** BSD-2-Clause
- **Local sources:** `external/bgfx.cmake-1.143-9241-532/bgfx/`,
  `external/bgfx.cmake-1.143-9241-532/bx/`,
  `external/bgfx.cmake-1.143-9241-532/bimg/`

### bgfx.cmake

- **Upstream:** <https://github.com/bkaradzic/bgfx.cmake>
- **Version:** `v1.143.9241-532`
- **Copyright:** Written in 2017 by Joshua Brookover
  &lt;<joshua.al.brookover@gmail.com>&gt; and bgfx.cmake contributors. No
  copyright is asserted.
- **License:** CC0-1.0
- **Local sources:** `external/bgfx.cmake-1.143-9241-532/CMakeLists.txt`
  and `external/bgfx.cmake-1.143-9241-532/cmake/`

CC0 applies only to the CMake build scripts. The bgfx, bx and bimg
builds remain under BSD-2-Clause.

### EnTT

- **Upstream:** <https://github.com/skypjack/entt>
- **Version:** 3.16.0
- **Copyright:** Copyright (c) 2017-2025 Michele Caini, author of EnTT
- **License:** MIT
- **Local sources:** `external/entt-3.16.0/`

### {fmt}

- **Upstream:** <https://github.com/fmtlib/fmt>
- **Version:** 12.1.0
- **Copyright:** Copyright (c) 2012 - present, Victor Zverovich and {fmt}
  contributors
- **License:** MIT, with the optional exception reproduced below
- **Local sources:** `external/fmt-12.1.0/`

### Dear ImGui (optional)

- **Upstream:** <https://github.com/ocornut/imgui>
- **Version:** 1.93.1
- **Copyright:** Copyright (c) 2014-2026 Omar Cornut
- **License:** MIT
- **Local sources:** `external/imgui-1.93.1/`
- **Built only when:** `DEV_BUILD=ON`; not part of a default build

Dear ImGui bundles `imstb_rectpack.h`, `imstb_textedit.h` and
`imstb_truetype.h`, which are covered by the stb license terms below.

### Jolt Physics

- **Upstream:** <https://github.com/jrouwe/JoltPhysics>
- **Version:** 5.7.0
- **Copyright:** Copyright 2021 Jorrit Rouwe
- **License:** MIT
- **Local sources:** `external/JoltPhysics-5.7.0/`

### LuaBridge3

- **Upstream:** <https://github.com/kunitoki/LuaBridge3>
- **Version:** 3.0-rc16
- **Copyright:** Copyright 2020, kunitoki; Copyright 2019, Dmitry Tarakanov;
  Copyright 2012, Vinnie Falco; Copyright 2007, Nigel Atkinson; Copyright
  2007, Nathan Reed
- **License:** MIT
- **Local sources:** `external/LuaBridge3-3.0-rc16/`
- **Built:** header-only bindings; tests and benchmarks are disabled

### LuaJIT

- **Upstream:** <https://github.com/LuaJIT/LuaJIT>
- **Version:** 2.1, commit `b82d612fe6d4d9901e63cb9fb9d7ddd201b03180`
- **Copyright:** Copyright (C) 2005-2026 Mike Pall. All rights reserved.
- **License:** MIT
- **Local sources:** `external/LuaJIT-2.1-b82d612/`
- **Built with:** FFI disabled, GC64 required on 64-bit targets

The upstream `COPYRIGHT` file also reproduces the notices for code LuaJIT
includes from Lua 5.1/5.2 and dlmalloc; those notices remain in the downloaded
source tree.

### meshoptimizer

- **Upstream:** <https://github.com/zeux/meshoptimizer>
- **Version:** 0.25
- **Copyright:** Copyright (c) 2016-2025 Arseny Kapoulkine
- **License:** MIT
- **Local sources:** `external/meshoptimizer-0.25/`

### nlohmann/json

- **Upstream:** <https://github.com/nlohmann/json>
- **Version:** 3.12.0
- **Copyright:** Copyright (c) 2013-2025 Niels Lohmann
- **License:** MIT
- **Local sources:** `external/json-3.12.0/`

### ozz-animation

- **Upstream:** <https://github.com/guillaumeblanc/ozz-animation>
- **Version:** 0.17.0, commit
  `744eb9d99f606eda849acb0b1204f7a3dc20bca1`
- **Copyright:** Copyright (c) 2020 Guillaume Blanc
- **License:** MIT
- **Local sources:** `external/ozz-animation-0.17.0/`
- **Built:** runtime, offline and geometry libraries only; tools, samples,
  howtos, tests, FBX and glTF tooling are disabled

### miniaudio

- **Upstream:** <https://github.com/mackron/miniaudio>
- **Version:** 0.11.25
- **Author:** David Reid (mackron)
- **License:** Unlicense or MIT-0, at the user's choice. This project relies on
  the Unlicense (public-domain) alternative.
- **Local sources:** `external/miniaudio-0.11.25/`

The amalgamated header embeds `dr_wav`, `dr_flac` and `dr_mp3` from the
same author. Those libraries use the same public-domain/MIT-0 choice.

### SDL3

- **Upstream:** <https://github.com/libsdl-org/SDL>
- **Version:** 3.4.8
- **Copyright:** Copyright (C) 1997-2026 Sam Lantinga
  &lt;<slouken@libsdl.org>&gt;
- **License:** Zlib
- **Local sources:** `external/SDL3-3.4.8/`

The SDL3 source tree contains additional platform-specific code and
third-party components with their own copyright notices and compatible
licenses. Those notices remain in the corresponding files and in
`external/SDL3-3.4.8/LICENSE.txt` and `external/SDL3-3.4.8/CREDITS.md`.

### stb

- **Upstream:** <https://github.com/nothings/stb>
- **Version:** stb_image 2.30, stb_truetype 1.26
- **Author:** Sean Barrett and stb contributors
- **Copyright:** Copyright (c) 2017 Sean Barrett
- **License:** MIT or Unlicense, at the user's choice. The MIT alternative is
  reproduced below for attribution.
- **Local sources:** `external/stb/` (bundled; not downloaded)

The project's local `stb` wrapper and the copies embedded in Dear ImGui are
covered by the same dual license.

### BS::thread_pool

- **Upstream:** <https://github.com/bshoshany/thread-pool>
- **Version:** 5.1.0
- **Copyright:** Copyright (c) 2021-2026 Barak Shoshany
- **License:** MIT
- **Local sources:** `external/thread-pool-5.1.0/`

### tinygltf

- **Upstream:** <https://github.com/syoyo/tinygltf>
- **Version:** 2.9.0
- **Copyright:** Copyright (c) 2017 Syoyo Fujita, Aurélien Chatelain and many
  contributors
- **License:** MIT
- **Local sources:** `external/tinygltf-2.9.0/`
- **Built:** import library only; the sample loader is disabled

tinygltf bundles `json.hpp` and `stb_image.h`. Their upstream notices remain
in the downloaded source tree.

### tinyobjloader

- **Upstream:** <https://github.com/tinyobjloader/tinyobjloader>
- **Version:** 2.0.0rc13
- **Copyright:** Copyright (c) 2012-2019 Syoyo Fujita and many contributors
- **License:** MIT
- **Local sources:** `external/tinyobjloader-2.0.0rc13/`
- **Built:** import library only; test and Python loaders are disabled

### Tracy

- **Upstream:** <https://github.com/wolfpld/tracy>
- **Version:** 0.15.0, commit `f2a4f2529e7e71844c9e434b877770a21ecf7587`
- **Copyright:** Copyright (c) 2017-2026, Bartosz Taudul
  &lt;<wolf@nereid.pl>&gt;
- **License:** BSD-3-Clause
- **Local sources:** `external/tracy-f2a4f25-0.15.0/`
- **Built only when:** `TRACY_PROFILING=ON`

### zstd

- **Upstream:** <https://github.com/facebook/zstd>
- **Version:** 1.5.7
- **Copyright:** Copyright (c) Meta Platforms, Inc. and affiliates
- **License:** BSD-3-Clause or GPL-2.0, at the user's choice. This project
  relies on the BSD-3-Clause alternative.
- **Local sources:** `external/zstd-1.5.7/`

## Inspiration and acknowledgements

The world-creation preview's surface palette, shore outline, river paths and
atlas symbols were written for Anymalsima. The projects below inspired parts of
that approach. **No source code from any of them is copied, translated or
compiled into the game, and none of their data or art is shipped**, so their
license texts are not reproduced in the component sections above. Each entry
records the upstream file and revision that was inspected, the local behaviour
that was independently implemented, and the thanks owed to the authors.

### Choochoo FantasyMapGenerator

- **Upstream:** <https://github.com/Choochoo/FantasyMapGenerator>
- **Revision inspected:**
  `ddc5305cb29521d6987234dd88d2327fc7ba2e80` (2025-05-30)
- **Source inspected:**
  <https://github.com/Choochoo/FantasyMapGenerator/blob/ddc5305cb29521d6987234dd88d2327fc7ba2e80/Terrain/Terrain.cs>
  (`Terrain/Terrain.cs`), methods `Contour`, `MergeSegments`, `GetRivers` and
  `RelaxPath`
- **License:** the `README.md` at that revision states the MIT License. No
  `LICENSE` file exists at that revision, so this project treats the code as
  inspiration only.
- **Inspiration:** finding connected boundary and river segments, joining
  them into continuous paths, keeping separate branches separate, and smoothing
  only interior points while pinning the endpoints.
- **Independent implementation:** `preview_symbols::stitchRiverPaths`
  (`src/game/world/preview/preview_symbols.cpp`) joins published hydrology
  reach spans into continuous polylines across both world seams. A reach's
  confluences and delta distributaries remain separate paths, and reach
  endpoints are not moved. The atlas shoreline is drawn from the sampled
  wet/dry mask in `preview_raster` instead of traced as a path.
- **Thanks:** to Choochoo, and to Martin O'Leary for the terrain work the
  project credits.

### Ryan L. Guy FantasyMapGenerator

- **Upstream:** <https://github.com/rlguy/FantasyMapGenerator>
- **Revision inspected:**
  `8539eab56b188b4b546b9ab00ca04fded82e9a56` (2017-02-26)
- **Source inspected:**
  <https://github.com/rlguy/FantasyMapGenerator/blob/8539eab56b188b4b546b9ab00ca04fded82e9a56/src/mapgenerator.cpp>
  (`src/mapgenerator.cpp`), methods `_initializeLabelContourScores`,
  `_computeContourScores` and `_getSlopeSegments`
- **License:** the zlib-style notice with copyright 2016 Ryan L. Guy. It
  requires preserving the notice only when source is adapted or redistributed.
  Anymalsima copies no code from this project, so the notice is not reproduced
  here; this entry is a conceptual acknowledgement.
- **Inspiration:** indexing contour points spatially and scoring a
  candidate label rectangle by the features it would overlap; and reading
  slope direction and strength to place discrete relief marks.
- **Independent implementation:** `preview_raster::bboxFits` and the shared
  `occupied` grid (`src/game/world/preview/preview_raster.cpp`) reject an atlas
  symbol whose footprint would cover water or an earlier mark. Three discrete
  relief tones in `preview_raster::surfaceColor` and the ridge-maximum accents
  in `drawPeaks` come from neighbouring generated heights.
- **Thanks:** to Ryan L. Guy for publishing the map generator and its label
  placement notes.

### Martin O'Leary (mewo2/terrain)

- **Upstream:** <https://github.com/mewo2/terrain>
- **Revision inspected:**
  `a2511d6b673ae92f5983f3343365ba9326c03b63` (2016-08-15)
- **Source inspected:**
  <https://github.com/mewo2/terrain/blob/a2511d6b673ae92f5983f3343365ba9326c03b63/LICENSE.md>
  and the README's description of the fantasy-map algorithm and its credits;
  both projects above credit this work.
- **License:** MIT. The `LICENSE.md` at that revision carries
  "Copyright (c) 2016: Martin O'Leary". No code from it is copied or compiled
  into Anymalsima, so the full text is not reproduced.
- **Inspiration:** presenting generated geography as a readable map with
  broad colour shapes and restrained relief marks instead of dense hatching.
- **Independent implementation:** the shared palette and raster rules in
  `src/game/world/preview/preview_raster.*`, used by the atlas, regional and
  start-site views.
- **Thanks:** to Martin O'Leary for the terrain-map work that both reference
  projects build on.

## Bundled assets

### Noto fonts

- **Upstream:** <https://github.com/notofonts> and
  <https://github.com/satbyy/go-noto-universal>
- **Files:** `assets/fonts/noto_regular.ttf`, `assets/fonts/noto_bold.ttf`,
  `assets/fonts/noto_universal_cjk_regular.ttf`,
  `assets/fonts/noto_universal_cjk_bold.ttf`
- **Copyright:** Copyright 2018, 2022 The Noto Project Authors. Noto is a
  trademark of Google LLC.
- **License:** SIL Open Font License, Version 1.1 (OFL-1.1)
- **Full license:** `assets/fonts/LICENSE-NOTO`, distributed with the fonts

The fonts are part of the game's assets and are covered by their own license,
not by the project's CC BY-NC-SA asset license.

## Transitive and bundled components

The following components are compiled into or shipped with the dependencies
above. They are listed here because their notices must accompany the combined
work; they are not separate downloads.

### LZ4 (bundled in Tracy)

- **Upstream:** <https://github.com/lz4/lz4>
- **Copyright:** Copyright (C) 2011-2020 Yann Collet
- **License:** BSD-2-Clause
- **Files:** `external/tracy-f2a4f25-0.15.0/public/common/tracy_lz4*`

Tracy includes an adapted copy of LZ4 in its client library. The adaptation is
marked in the source files. In the default build Tracy is disabled.

### xxHash (bundled in zstd)

- **Upstream:** <https://github.com/Cyan4973/xxHash>
- **Copyright:** Copyright (c) Yann Collet - Meta Platforms, Inc
- **License:** BSD-2-Clause or GPL-2.0, at the user's choice. This project
  relies on the BSD-2-Clause alternative.
- **Files:** `external/zstd-1.5.7/lib/common/xxhash.h`

### ARM ASTC Encoder (bundled in bimg)

- **Upstream:** <https://github.com/ARM-software/astc-encoder>
- **Version:** bundled revision shipped with bgfx.cmake `v1.143.9241-532`
- **Copyright:** Copyright 2011-2024 Arm Limited
- **License:** Apache-2.0
- **Files:** `external/bgfx.cmake-1.143-9241-532/bimg/3rdparty/astc-encoder/`

### miniz (bundled in bimg)

- **Upstream:** <https://github.com/richgel999/miniz>
- **Version:** 2.2.0, bundled revision shipped with bgfx.cmake
  `v1.143.9241-532`
- **Copyright:** Copyright 2013-2014 RAD Game Tools and Valve Software;
  Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC
- **License:** MIT
- **Files:** `external/bgfx.cmake-1.143-9241-532/bimg/3rdparty/tinyexr/deps/miniz/`

### HIDAPI (bundled in SDL3)

- **Upstream:** <https://github.com/libusb/hidapi>
- **Copyright:** Copyright (c) 2010, Alan Ott, Signal 11 Software
- **License:** BSD-3-Clause, GPL-3.0 or the original HIDAPI license, at the
  user's choice. This project relies on the BSD-3-Clause alternative.
- **Files:** `external/SDL3-3.4.8/src/hidapi/`

### yuv2rgb (bundled in SDL3)

- **Upstream:** <https://github.com/descampsa/yuv2rgb>
- **Copyright:** Copyright (c) 2016, Adrien Descamps
- **License:** BSD-3-Clause
- **Files:** `external/SDL3-3.4.8/src/video/yuv2rgb/`

Other dependency trees may contain additional third-party files whose
copyright notices remain in place in the downloaded sources. Such files are
distributed under their own permissive licenses, and their notices take
precedence over this summary.

The `shaderc` build tool and its compiler libraries (glslang, SPIRV-Cross,
SPIRV-Tools and fcpp) are used only to compile shaders at build time. They are
not linked into the game binary. Their license files remain under
`external/bgfx.cmake-1.143-9241-532/bgfx/3rdparty/`.

## System and build-time dependencies

These are not downloaded into `external/` and are not distributed by this
repository, but the project requires them:

- **Vulkan loader and driver** (Apache-2.0 and vendor licenses) — the bgfx
  Vulkan backend at runtime.
- **GNU gettext / libintl** (LGPL-2.1-or-later) — translation catalogs at build
  time and runtime.
- **CMake** (BSD-3-Clause), a **C++20 compiler and standard library**, and
  **Python 3.12+** (PSF-2.0) — build tooling.
- **Platform libraries** used by SDL3 and bgfx, such as X11, Wayland, ALSA,
  PulseAudio, PipeWire and the OS graphics APIs — linked from the host system
  and licensed by their respective providers.

Consult the installed system packages for their exact license texts.

## License texts

The copyright notices for each component are listed in
[Component attributions](#component-attributions) and
[Transitive and bundled components](#transitive-and-bundled-components).

### MIT License

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

#### {fmt} optional exception

As an exception, if, as a result of your compiling your source code, portions
of this Software are embedded into a machine-executable object form of such
source code, you may redistribute such embedded portions in such object form
without including the above copyright and permission notices.

### BSD 2-Clause License

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.

### BSD 3-Clause License

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from this
   software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.

### zlib License (SDL3)

Copyright (C) 1997-2026 Sam Lantinga &lt;<slouken@libsdl.org>&gt;

This software is provided 'as-is', without any express or implied warranty.
In no event will the authors be held liable for any damages arising from the
use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not claim
   that you wrote the original software. If you use this software in a
   product, an acknowledgment in the product documentation would be
   appreciated but is not required.

2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.

3. This notice may not be removed or altered from any source distribution.

### The Unlicense (miniaudio, stb alternative)

This is free and unencumbered software released into the public domain.

Anyone is free to copy, modify, publish, use, compile, sell, or distribute
this software, either in source code form or as a compiled binary, for any
purpose, commercial or non-commercial, and by any means.

In jurisdictions that recognize copyright laws, the author or authors of this
software dedicate any and all copyright interest in the software to the
public domain. We make this dedication for the benefit of the public at large
and to the detriment of our heirs and successors. We intend this dedication
to be an overt act of relinquishment in perpetuity of all present and future
rights to this software under copyright law.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

For more information, please refer to <https://unlicense.org/>.

### CC0 1.0 Universal (bgfx.cmake)

The bgfx.cmake build scripts are dedicated to the public domain under CC0 1.0
Universal. To the extent possible under law, the authors have waived all
copyright and related or neighboring rights to this work. No attribution is
required; the component is listed here for completeness.

The full legal text is available at
<https://creativecommons.org/publicdomain/zero/1.0/legalcode>.

### Apache License 2.0 (ARM ASTC Encoder)

The ARM ASTC Encoder is licensed under the Apache License, Version 2.0.

```text
                                 Apache License
                           Version 2.0, January 2004
                        http://www.apache.org/licenses/

TERMS AND CONDITIONS FOR USE, REPRODUCTION, AND DISTRIBUTION

   1. Definitions.

      "License" shall mean the terms and conditions for use, reproduction,
      and distribution as defined by Sections 1 through 9 of this document.

      "Licensor" shall mean the copyright owner or entity authorized by
      the copyright owner that is granting the License.

      "Legal Entity" shall mean the union of the acting entity and all
      other entities that control, are controlled by, or are under common
      control with that entity. For the purposes of this definition,
      "control" means (i) the power, direct or indirect, to cause the
      direction or management of such entity, whether by contract or
      otherwise, or (ii) ownership of fifty percent (50%) or more of the
      outstanding shares, or (iii) beneficial ownership of such entity.

      "You" (or "Your") shall mean an individual or Legal Entity
      exercising permissions granted by this License.

      "Source" form shall mean the preferred form for making modifications,
      including but not limited to software source code, documentation
      source, and configuration files.

      "Object" form shall mean any form resulting from mechanical
      transformation or translation of a Source form, including but
      not limited to compiled object code, generated documentation,
      and conversions to other media types.

      "Work" shall mean the work of authorship, whether in Source or
      Object form, made available under the License, as indicated by a
      copyright notice that is included in or attached to the work
      (an example is provided in the Appendix below).

      "Derivative Works" shall mean any work, whether in Source or Object
      form, that is based on (or derived from) the Work and for which the
      editorial revisions, annotations, elaborations, or other modifications
      represent, as a whole, an original work of authorship. For the purposes
      of this License, Derivative Works shall not include works that remain
      separable from, or merely link (or bind by name) to the interfaces of,
      the Work and Derivative Works thereof.

      "Contribution" shall mean any work of authorship, including
      the original version of the Work and any modifications or additions
      to that Work or Derivative Works thereof, that is intentionally
      submitted to Licensor for inclusion in the Work by the copyright owner
      or by an individual or Legal Entity authorized to submit on behalf of
      the copyright owner. For the purposes of this definition, "submitted"
      means any form of electronic, verbal, or written communication sent
      to the Licensor or its representatives, including but not limited to
      communication on electronic mailing lists, source code control systems,
      and issue tracking systems that are managed by, or on behalf of, the
      Licensor for the purpose of discussing and improving the Work, but
      excluding communication that is conspicuously marked or otherwise
      designated in writing by the copyright owner as "Not a Contribution."

      "Contributor" shall mean Licensor and any individual or Legal Entity
      on behalf of whom a Contribution has been received by Licensor and
      subsequently incorporated within the Work.

   2. Grant of Copyright License. Subject to the terms and conditions of
      this License, each Contributor hereby grants to You a perpetual,
      worldwide, non-exclusive, no-charge, royalty-free, irrevocable
      copyright license to reproduce, prepare Derivative Works of,
      publicly display, publicly perform, sublicense, and distribute the
      Work and such Derivative Works in Source or Object form.

   3. Grant of Patent License. Subject to the terms and conditions of
      this License, each Contributor hereby grants to You a perpetual,
      worldwide, non-exclusive, no-charge, royalty-free, irrevocable
      (except as stated in this section) patent license to make, have made,
      use, offer to sell, sell, import, and otherwise transfer the Work,
      where such license applies only to those patent claims licensable
      by such Contributor that are necessarily infringed by their
      Contribution(s) alone or by combination of their Contribution(s)
      with the Work to which such Contribution(s) was submitted. If You
      institute patent litigation against any entity (including a
      cross-claim or counterclaim in a lawsuit) alleging that the Work
      or a Contribution incorporated within the Work constitutes direct
      or contributory patent infringement, then any patent licenses
      granted to You under this License for that Work shall terminate
      as of the date such litigation is filed.

   4. Redistribution. You may reproduce and distribute copies of the
      Work or Derivative Works thereof in any medium, with or without
      modifications, and in Source or Object form, provided that You
      meet the following conditions:

      (a) You must give any other recipients of the Work or
          Derivative Works a copy of this License; and

      (b) You must cause any modified files to carry prominent notices
          stating that You changed the files; and

      (c) You must retain, in the Source form of any Derivative Works
          that You distribute, all copyright, patent, trademark, and
          attribution notices from the Source form of the Work,
          excluding those notices that do not pertain to any part of
          the Derivative Works; and

      (d) If the Work includes a "NOTICE" text file as part of its
          distribution, then any Derivative Works that You distribute must
          include a readable copy of the attribution notices contained
          within such NOTICE file, excluding those notices that do not
          pertain to any part of the Derivative Works, in at least one
          of the following places: within a NOTICE text file distributed
          as part of the Derivative Works; within the Source form or
          documentation, if provided along with the Derivative Works; or,
          within a display generated by the Derivative Works, if and
          wherever such third-party notices normally appear. The contents
          of the NOTICE file are for informational purposes only and
          do not modify the License. You may add Your own attribution
          notices within Derivative Works that You distribute, alongside
          or as an addendum to the NOTICE text from the Work, provided
          that such additional attribution notices cannot be construed
          as modifying the License.

      You may add Your own copyright statement to Your modifications and
      may provide additional or different license terms and conditions
      for use, reproduction, or distribution of Your modifications, or
      for any such Derivative Works as a whole, provided Your use,
      reproduction, and distribution of the Work otherwise complies with
      the conditions stated in this License.

   5. Submission of Contributions. Unless You explicitly state otherwise,
      any Contribution intentionally submitted for inclusion in the Work
      by You to the Licensor shall be under the terms and conditions of
      this License, without any additional terms or conditions.
      Notwithstanding the above, nothing herein shall supersede or modify
      the terms of any separate license agreement you may have executed
      with Licensor regarding such Contributions.

   6. Trademarks. This License does not grant permission to use the trade
      names, trademarks, service marks, or product names of the Licensor,
      except as required for reasonable and customary use in describing the
      origin of the Work and reproducing the content of the NOTICE file.

   7. Disclaimer of Warranty. Unless required by applicable law or
      agreed to in writing, Licensor provides the Work (and each
      Contributor provides its Contributions) on an "AS IS" BASIS,
      WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or
      implied, including, without limitation, any warranties or conditions
      of TITLE, NON-INFRINGEMENT, MERCHANTABILITY, or FITNESS FOR A
      PARTICULAR PURPOSE. You are solely responsible for determining the
      appropriateness of using or redistributing the Work and assume any
      risks associated with Your exercise of permissions under this License.

   8. Limitation of Liability. In no event and under no legal theory,
      whether in tort (including negligence), contract, or otherwise,
      unless required by applicable law (such as deliberate and grossly
      negligent acts) or agreed to in writing, shall any Contributor be
      liable to You for damages, including any direct, indirect, special,
      incidental, or consequential damages of any character arising as a
      result of this License or out of the use or inability to use the
      Work (including but not limited to damages for loss of goodwill,
      work stoppage, computer failure or malfunction, or any and all
      other commercial damages or losses), even if such Contributor
      has been advised of the possibility of such damages.

   9. Accepting Warranty or Additional Liability. While redistributing
      the Work or Derivative Works thereof, You may choose to offer,
      and charge a fee for, acceptance of support, warranty, indemnity,
      or other liability obligations and/or rights consistent with this
      License. However, in accepting such obligations, You may act only
      on Your own behalf and on Your sole responsibility, not on behalf
      of any other Contributor, and only if You agree to indemnify,
      defend, and hold each Contributor harmless for any liability
      incurred by, or claims asserted against, such Contributor by reason
      of your accepting any such warranty or additional liability.
```
