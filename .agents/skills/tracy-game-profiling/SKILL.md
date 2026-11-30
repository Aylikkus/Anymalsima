---
name: tracy-game-profiling
description: 'Profile frame time, voxel generation, meshing, lighting, resource uploads, and worker scheduling with the vendored Tracy 0.15.0 integration, and analyse saved .tracy capture files headless with tracy-csvexport.'
---

# Tracy Game Profiling

Two jobs: instrument the game, and read a capture the user gives you.

## Analysing a capture file

A `.tracy` capture is analysed **without the GUI**, by exporting it with
`tracy-csvexport` and querying the result. Follow
[references/analyzing-captures.md](references/analyzing-captures.md); it holds
the whole workflow, the zone map, how to read wall time versus CPU time, the
bottleneck signatures and reference numbers, and the trap list for the CSV
format. Scripts live beside this file:

```sh
S=.agents/skills/tracy-game-profiling/scripts
python3 $S/tracy_extract.py capture.tracy --tools <bundle-dir> --out /tmp/cap.analysis
python3 $S/tracy_report.py summary  --dir /tmp/cap.analysis
python3 $S/tracy_report.py frames   --dir /tmp/cap.analysis
python3 $S/tracy_report.py spikes   --dir /tmp/cap.analysis --limit 5
python3 $S/tracy_report.py timeline --dir /tmp/cap.analysis 20
python3 $S/tracy_report.py region   --dir /tmp/cap.analysis 150 230
python3 $S/tracy_report.py window   --dir /tmp/cap.analysis 160.38 0.080
python3 $S/tracy_report.py threads  --dir /tmp/cap.analysis 1
python3 $S/tracy_report.py plots    --dir /tmp/cap.analysis "Chunks/Mesh queue"
```

`tracy-csvexport` ships in the official Tracy release bundle, not in this
repository. **Ask the user for the path to an unpacked 0.15.0 bundle first**
(matching `external/tracy-f2a4f25-0.15.0`, and matching the client that made the
capture). Only if they have none, ask whether to download it, then use
`--download` or fetch from
<https://github.com/wolfpld/tracy/releases/tag/v0.15.0> (assets
`linux-0.15.0.zip`, `macos-0.15.0.zip`, `windows-0.15.0.zip`, plus
`tracy.pdf`). Never download silently.

Absolute rules learned from real captures:

- Zones measure **wall time**: a thread blocked on a mutex or on `bgfx::frame()`
  reads as fully busy. Confirm blocking with a 1-thread versus N-thread
  comparison of the same workload before calling it CPU-bound.
- Reconstruct frame boundaries from a once-per-frame zone, and compare the
  window with the work inside it. A huge "frame" with little work is an idle gap
  (menu, minimised window), not a hitch.
- Never quote a whole-capture average for this game. It has distinct regimes;
  use `timeline` and `region` per zone of the world.
- Iterate on a headless benchmark, not on captures. Add counters for shared
  caches (hits, in-flight joins, evictions) so "blocked" and "duplicated" can be
  told apart. Never link Tracy into tests.

## Project Map

Read `external/tracy-f2a4f25-0.15.0/README.md`, `manual/tracy.tex`, and
`public/tracy/Tracy.hpp` when changing instrumentation. The root CMake file
owns the `TRACY_PROFILING` option. When it is on, it builds `TracyClient` and
defines both `TRACY_ENABLE` and `TRACY_PROFILING` on the `anym_profile` interface
target. Project libraries link `anym_profile`; third-party libraries do not, so
`TracyClient` never ends up inside a shared dependency such as SDL3.

All game instrumentation goes through `src/engine/core/profiling.hpp`. Tracy
types and headers live only inside its `#ifdef TRACY_PROFILING` block. Game code
uses the `ANYM_PROFILE_*` macros, which expand to no-ops in ordinary builds:

- `ANYM_PROFILE_ZONE()` / `ANYM_PROFILE_ZONE_NAMED("Area/Work")` for scopes.
- `ANYM_PROFILE_ZONE_TEXT_FMT("chunk %u,%u,%u", x, y, z)` for per-job detail;
  arguments are not evaluated when profiling is disabled.
- `ANYM_PROFILE_PLOT("Chunks/Mesh queue", value)` for counters and timings.
- `ANYM_PROFILE_FRAME()` for the once-per-frame marker.
- `ANYM_PROFILE_THREAD_NAME()` for the main or dedicated world-generation
  thread.

`src/app/main.cpp` marks the frame and plots frame time/FPS. Chunk, mesh,
sunlight, block-light, LOD, flora, tree, weather, UI, physics and region jobs
have matching `Area/Work` zone names and `Pools/*` or `Chunks/*` plots.

Build profiling in a separate build directory so the normal cache is untouched:

```sh
cmake -S . -B build-tracy -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DDEV_BUILD=ON -DTRACY_PROFILING=ON
cmake --build build-tracy --target app --parallel 3
```

Use a low parallel count: a full `--parallel` build is memory-heavy on this
project. Do not claim instrumentation is active from a cache flag alone; check
that the binary links `TracyClient` and that the profiler receives zones.

## Measurement Decisions

- Start from a reproducible gameplay workload: record build configuration, seed, world settings, camera route, and warm-up. Use an optimized build with symbols for performance comparisons; keep VSync/FPS cap and asset state consistent.
- Prefer coarse CPU zones around generation phases, chunk meshing, sunlight columns, completion processing, uploads, and frame update/render. Separate queue wait from execution time. Avoid a zone for every voxel; instrumentation volume can dominate the work being measured.
- Keep zone names stable and grouped (`Gameplay/`, `Chunks/`, `Mesh/`, `Sunlight/`, `LOD/`, `Worker/`). Use `ZoneText`/`ZoneValue` for per-job coordinates or sizes instead of creating unbounded names. Multiple zones in one scope require nested blocks or named-zone variants. Keep zone construction/destruction on the same thread.
- Worker jobs are zones, not extra main frames. `Chunks/*` and `LOD/*` plots show queues and in-flight work; `Worker/*` zones show what the pool is executing. Keep the once-per-frame marker.
- CPU submission time is not GPU execution time. bgfx owns the graphics backend/context, so do not insert raw Vulkan Tracy macros into arbitrary game code. Check bgfx's profiler support and ownership before integrating GPU timing.
- When adding plots or memory tracking, use consistent units and pair allocation/free events. Do not turn sampled counters or collection overhead into gameplay dependencies. Keep instrumentation compilable with profiling disabled and avoid relying on macro argument side effects.
- Headers that are included widely should not include `core/profiling.hpp`; include it at the end of a `.cpp` include block so Tracy's system headers (for example `sys/param.h`, which defines `HZ`) cannot rewrite project declarations.

## Validation & Sources

Build with profiling disabled and enabled after any integration change. Connect a compatible Tracy profiler, confirm zones, plots and frame markers appear, and capture the target workload. Compare frame-time spikes and worker utilization before/after; state whether the bottleneck is CPU work, waiting, upload/submission, or measured GPU work.

Primary sources: [Tracy project documentation](https://github.com/wolfpld/tracy) and [upstream manual](https://github.com/wolfpld/tracy/blob/master/manual/tracy.tex). Resolve macro and build details against the vendored 0.15.0 sources.
