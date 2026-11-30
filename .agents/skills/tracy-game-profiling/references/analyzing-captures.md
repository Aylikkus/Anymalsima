# Analysing a Tracy capture

How to turn a `.tracy` file into "this code is the bottleneck, and here is the
number". Written for a coding agent working headless: no GUI, no profiler
window, only text.

Contents

1. Prerequisites — the tool bundle
2. The workflow at a glance
3. The three exported tables, and their traps
4. Reading the numbers correctly
5. Zone map for this project
6. Bottleneck signatures with reference numbers
7. From finding to fix
8. Limitations

---

## 1. Prerequisites — the tool bundle

`tracy-profiler` is a GUI and is not useful headless. What is needed is
**`tracy-csvexport`**, which ships in the same official release bundle.

The tool version must match the capture's protocol version. This project
vendors the Tracy client at `external/tracy-f2a4f25-0.15.0`, so use the
**0.15.0** bundle.

Ask the user first. They usually already have it — a download is 26-31 MB of
unsigned binaries and is not always welcome.

1. **Prefer a path the user gives you**, e.g.
   `/home/<user>/Downloads/linux-0.15.0/` or `~/Загрузки/linux-0.15.0/`.
   Pass it as `--tools DIR` or export `TRACY_TOOLS=DIR`.
2. If `tracy-csvexport` is on `$PATH`, that is used automatically.
3. Only if none of that exists, **ask the user** whether to download, then run
   with `--download` (or fetch by hand) from the official release:

   <https://github.com/wolfpld/tracy/releases/tag/v0.15.0>

   Assets (verified sizes): `linux-0.15.0.zip` 30.0 MB,
   `macos-0.15.0.zip` 26.5 MB, `windows-0.15.0.zip` 31.0 MB, and `tracy.pdf`
   1.1 MB (the manual, a better reference than the wiki). The asset URL is
   `https://github.com/wolfpld/tracy/releases/download/v0.15.0/<asset>`.

The bundle contains `tracy-csvexport`, `tracy-capture`, `tracy-profiler`
(AppImage on Linux), `tracy-merge`, `tracy-import-chrome`,
`tracy-import-fuchsia`, `tracy-update` and `tracy-monitor`.
`tracy-capture` is only needed to record from a running app when the profiler
GUI is not available; a user-made capture is normal here.

Linux notes:

- The binaries often unpack **without the execute bit**. `chmod +x` them, or
  let the extractor copy them to a writable directory first — a read-only
  mount gives you `bash: ./tracy-csvexport: Permission denied`.
- The `.tracy` path may contain non-ASCII or spaces; always quote it.

The capture itself comes from a build with `-DTRACY_PROFILING=ON` (see
`SKILL.md`); `tracy-profiler` is what the user runs to record and save it.

## 2. The workflow at a glance

```bash
S=.agents/skills/tracy-game-profiling/scripts
D=/tmp/capture.analysis

# 1. export (idempotent, ~15 s for 325 MB / 2.5 M events)
python3 $S/tracy_extract.py ~/captures/30112026.tracy --tools ~/Downloads/linux-0.15.0 --out $D

# 2. what costs what
python3 $S/tracy_report.py summary  --dir $D

# 3. is the frame time bimodal, and where are the spikes?
python3 $S/tracy_report.py frames   --dir $D
python3 $S/tracy_report.py spikes   --dir $D --limit 5

# 4. which gameplay regime is bad (zones change per zone of the world)
python3 $S/tracy_report.py timeline --dir $D 20
python3 $S/tracy_report.py region   --dir $D 150 230     # zoom into a regime

# 5. drill into one hitch: every main-thread zone in that window
python3 $S/tracy_report.py window   --dir $D 160.38 0.080

# 6. is the worker pool saturated, or are threads blocked on each other?
python3 $S/tracy_report.py threads  --dir $D 1 --step 20

# 7. queue depths and subsystem counters over time
python3 $S/tracy_report.py plots    --dir $D "Chunks/Mesh queue,LOD/Queue" 30
```

Then read the source at the reported `src_file:src_line` (both exports carry
it) and decide. `spikes`/`summary` are the entry points; everything else
answers "why".

The order matters:

1. **Total per zone** finds the heavy hitters.
2. **Frame distribution and spikes** separates "uniformly slow" from "hitches".
3. **Timeline** shows that a single average hides several regimes (this project
   has distinct biomes; an average over the whole capture is meaningless).
4. **Region/window** narrows to the frame that hurt.
5. **Threads** answers "was that CPU work or waiting" — the step most often
   skipped, and the one that found the biggest bug in this project.

Re-export only when the capture changes; the analysis step is a few seconds
because the events are cached in `events.v*.pkl.gz`.

Keep the export out of the repository: `/tmp/<name>.analysis`, or
`build/tracy-analysis/<name>` if it must survive a reboot. A 325 MB capture
exports to ~260 MB, and the cached pickle adds ~12 MB.

## 3. The three exported tables, and their traps

`tracy_extract.py` runs `tracy-csvexport` three times:

| file | command | shape |
|---|---|---|
| `zones.csv` | `tracy-csvexport capture` | one row per zone: `name, src_file, src_line, total_ns, total_perc, counts, mean_ns, min_ns, max_ns, std_ns` |
| `frames.csv` | `-F -S -t 99` | one row per *frame set*; this project has exactly one set, so it is just totals |
| `events.csv.gz` | `-u -p` | one row per zone event **and** per plot sample: `name, src_file, src_line, ns_since_start, exec_time_ns, thread, value` |

Traps, all of which cost time in real use:

- **Rows are not fixed width.** `ANYM_PROFILE_ZONE_TEXT_FMT("patch %d,%d spacing %d", ...)`
  appends extra fields *after* column 6, unquoted, and the text may contain
  commas. Parse `row[:6]` and treat the rest as the zone text.
- **Plot samples** have an empty `src_file`, `thread` and `exec_time_ns`; the
  sample value is the **last** field. They arrive at the plot's own rate (often
  1 Hz), not the frame rate.
- **`-F` alone is useless here** because there is one frame set; it gives total
  capture statistics and nothing per frame. Per-frame data comes from `-u`.
- **`ns_since_start` is the zone's *start*.** Frame boundaries must be
  reconstructed from a once-per-frame zone.
- **A capture of 325 MB produced 256 MB of CSV and 2.5 M rows.** Always pipe it
  through gzip, and never load the whole file twice.
- `tracy-csvexport` exits non-zero with its message on stderr for a corrupt or
  foreign file; check the return code, do not trust an empty CSV.
- Exporting needs no display, no GPU and no running game.

## 4. Reading the numbers correctly

These rules prevent most wrong conclusions.

- **Zones nest.** `Frame/Game update` contains `Gameplay/Update`, which contains
  `Flora/Simulation update`. Summing a column of zone totals double counts.
  Compare a child with its own parent, never the total of everything.
- **Wall time, not CPU time.** A Tracy zone measures the span between its start
  and end, so a thread blocked on a mutex, a future, or `bgfx::frame()` reads as
  *fully busy*. Always confirm blocking separately (see §6).
- **Worker totals can exceed 100 % of wall.** `Worker/Terrain LOD patch` reached
  436 % of the capture's wall time across 16 threads. That is normal for a
  parallel zone and says nothing by itself.
- **A big "frame" is often not a hitch.** Reconstruct frame windows from a
  once-per-frame zone and compare the window with the sum of the `Frame/*`
  zones inside it. If little work happened, the game was in a menu, minimised,
  alt-tabbed or the process was swapped out: an idle gap. `frames` flags this
  as `busy < 30 %`.
- **`Render/End frame` is `bgfx::frame()`.** A large value is the swapchain,
  VSync or the driver, not game code. Check `src/render/renderer.cpp`: with
  `BGFX_RESET_VSYNC` the wait is inside this zone, so expect a floor at the
  refresh interval and multi-frame stalls when the window is occluded. Always
  state which reset mode the capture was taken with.
- **Absent plots mean "did not run".** Plots are emitted only from the code
  path that owns them, so a missing series is information (e.g. `Flora/Drawn
  plants` stopping means no plants were in view).
- **`min_ns` is meaningless for once-per-frame zones** (some frame did nothing);
  use median/max.
- The profiler adds a few percent overhead and inflates the first frames after
  connect. Ignore the first ~1 s.

## 5. Zone map for this project

The frame loop, main thread (the thread that draws `Frame/*`):

```
Frame/Platform poll        -> Platform/Poll events
Frame/Input handling
Frame/Game update          -> Gameplay/Update
Frame/Game render          -> Gameplay/Render
Frame/Render submission    -> Render/Begin frame, Render/Sky,
                              Render/Command replay + renderer draws,
                              Render/End frame      (bgfx::frame -> VSync)
Frame/Audio update         -> Audio/Update
```

`Gameplay/Update`, in source order — this is the order to suspect when update
time grows:

| zone | what it does | notes |
|---|---|---|
| `Gameplay/Edits and region streaming` | `Regions/Update` | region open/close; **synchronous** |
| `Gameplay/Clock and snow season` | `Snow/Update season` | |
| `Gameplay/LOD structures` | `LOD/Update` -> `LOD/Collect finished patches`, `LOD/Request patches`, `LOD/Structures update` | main-thread LOD bookkeeping only |
| `Gameplay/Chunk streaming` | `Chunks/Update` -> `Chunks/Collect finished jobs`, `Chunks/Dispatch generation`, `Chunks/Dispatch tree jobs`, `Chunks/Update structure baselines`, `Chunks/Dispatch meshes` | documented 2 ms budget |
| `Gameplay/Ice projection` | `Snow/Project streaming ice` -> `Snow/Refresh environment` | reconstructs environment geometry |
| `Gameplay/Sky height map` | `Sky/*` | |
| `Gameplay/Lighting update` | `Sunlight/Update` -> `Sunlight/Collect jobs`, `Sunlight/Dispatch sweeps`, `Sunlight/Snapshot column`; `Block light/Update` | |
| `Gameplay/Ice update` | `Snow/Update ice` | throttled, skipped above 1x speed |
| `Gameplay/Snow advance and projection` | `Snow/Rebuild columns`, `Snow/Publish surface`, `Snow/Advance settlement` | |
| `Gameplay/Water flow` | `Chunks/Advance water` | |
| `Gameplay/Flora simulation` | `Flora/Simulation update` | main thread, per-chunk resolve |
| `Gameplay/Tree simulation` | `Trees/Simulation update` | |
| `Gameplay/Save structures` | | autosave slices |
| `Gameplay/Room air` | | throttled to 4 Hz |

`Gameplay/Render`: `Gameplay/Uploads`, `Gameplay/Render lighting setup`
(`Lighting/Far lights update`, `Lighting/Shadow casters`),
`Gameplay/Terrain LOD draw` (`LOD/Render`), `Gameplay/Weather draw`
(`Weather/Render` -> `Weather/Update map`, `Weather/Distant curtain`),
`Gameplay/Chunk draw`, `Gameplay/Flora draw`, `Gameplay/Tree draw`,
`Gameplay/Falling tree draw`, `Gameplay/Glare and preview`.

Worker pool (`Worker/*`, one zone per job, so per-second coverage shows
scheduling):

`Worker/Chunk generation`, `Worker/Chunk mesh` (wrapping
`Mesh/Chunk greedy mesher`), `Worker/Sunlight spread`,
`Worker/Sunlight column sweep`, `Worker/Terrain LOD patch`,
`Worker/Structure LOD slabs`, `Worker/Structure LOD chunk`,
`Worker/Tree crown mesh`, `Worker/Sky tile build`, `Worker/Region read`,
`Worker/Region write`, `Worker/Falling tree mesh`.

World creation on the main thread before gameplay: `World generation/*`
(`Height`, `Temperature`, `Humidity`, `Hydrology`, `Rivers`, `Features`,
`Generate`, `Worker task`), plus `Resources/*` for asset loading.

Plots worth watching: `Frame/Time (ms)`, `Frame/FPS`, `Render/Commands`,
`Chunks/{Generation,Mesh,Tree,Structure} queue|jobs|Ready meshes`,
`LOD/{Queue,Jobs,Drawn patches,Uploaded this frame,Resident bytes}`,
`Sunlight/{Pending columns,Pending chunks,Jobs}`,
`Block light/{Pending chunks,Jobs}`, `Sky/{Queued columns,Jobs}`,
`Flora/{Loaded backlog,Cover backlog,Regenerations,Drawn plants,CPU ms}`,
`Trees/{Simulation sweep,Drawn,Draw calls,CPU ms}`,
`Weather/{Near particles,Far slices,Wet regions}`,
`Lighting/{Visible far lights,Active lights}`, `Regions/{Loaded,Opening,Unloading}`.

Use `tracy_report.py zones` to list what a capture actually contains instead of
guessing names.

## 6. Bottleneck signatures with reference numbers

From `30112026.tracy` (16 635 frames, 317 s, 325 MB): median frame 14.0 ms,
mean 19.4 ms, p99 44.4 ms. `Frame/Game update` 51.8 % of wall, `Frame/Game
render` 26.8 %, `Frame/Render submission` 15.9 %.

**Synchronous region load.** `Regions/Update` at 57-67 ms on single frames
(37 frames above 5 ms). Looks like a random hitch; it is a file open + decode
on the main thread. Verify with `window`.

**Ice/snow projection burst.** `Snow/Refresh environment` up to 47 ms, mean
0.44 ms: the tail is a whole lake freezing at once, merged into the
environment map. `spikes` names it immediately.

**Swapchain stall.** `Render/End frame` 12 ms floor, 69 ms and 212 ms spikes,
with `Frame/Game update` small in the same frames. Not game code.

**Window-manager stall.** `Frame/Platform poll` 330 ms on one frame; the OS
was blocked. Only worth reporting, not fixing.

**Serialised worker pool — the one that matters.** Signature:

- `threads` shows several workers at ~1000 ms of zone span per 1000 ms for tens
  of seconds, while the main thread is not the bottleneck.
- A worker zone's `mean_ms` grows by 10-100x compared with the same zone in a
  quiet part of the capture (`Worker/Terrain LOD patch`: mean 49 ms in the
  early window, mean 18.8 s in the saturated one, max 158 s).
- Total worker time for one zone exceeds the pool size × wall time.

That combination means threads are *blocked*, not computing. Confirm with a
benchmark that runs the same workload at 1 thread and at the pool size (§7);
if the wall time does not improve, a global mutex or a shared cache is the
cause. In this project it was `GeneratedHydrology::surveyConnectedOcean`
holding one mutex across a tile-level flood fill: 6 threads took 1 188 ms where
1 thread took 1 192 ms.

**Duplicate work instead of blocking.** Same symptom, different cause: if the
per-thread totals rise but the wall time does not, and a counter you added (see
below) shows work repeated rather than waited on, look for cache keys that are
not registered while in flight.

**Main-thread hotspot that scales with game speed.** `Gameplay/Flora
simulation` 2.0 ms at 1x but 6.5-7.2 ms at accelerated time: the simulation
replays one seeding cycle per elapsed day, so cost tracks days per frame, not
frames. Reproduce that in a benchmark by parameterising days-per-update.

## 7. From finding to fix

A capture tells you where; it cannot tell you whether your fix worked. Do not
ask for a re-capture to iterate.

1. **Write or extend a headless benchmark** that runs the production code path
   with the same input the capture showed. Existing examples:
   `tests/benchmarks/flora_benchmark.cpp`,
   `tests/benchmarks/lod_save_benchmark.cpp` (replays `TerrainLod::build`
   against a real save), `lighting_benchmark`, `lod_benchmark`,
   `falling_benchmark`, `tree_benchmark`. Register with
   `EXCLUDE_FROM_ALL` and document it in `tests/README.md`; never link Tracy
   into tests, and keep them device-free.
2. Make the benchmark reproduce the capture's number before trusting it.
   If the capture says 6.5 ms and the benchmark says 0.3 ms, it is not measuring
   the same path.
3. Add **counters, not just timers**, for shared caches: hits, misses,
   in-flight joins, evictions, duplicated work. A `struct XStats` returned by a
   method is cheap and is what distinguishes "slow" from "wasted". The
   precedent is `GeneratedHydrology::FootprintStats` (hydrology miscounts were
   the difference between "the surveys are expensive" and "the surveys are
   serialised"), printed by `lod_save_benchmark`. `perf` attributes CPU but
   cannot see blocking.
4. Use `perf record -g` on the benchmark to attribute CPU by symbol when the
   zone granularity is too coarse — that is how `inFootprint`/`crowd` were found
   under one `Flora/Simulation update` zone. Note `perf` cannot see time spent
   blocked on a mutex.
5. **Measure concurrency explicitly.** Run the benchmark at 1 thread and at the
   real pool size; a 6-thread wall time that equals the 1-thread wall time is
   the bug. Also run a second pass to separate cold-cache cost from steady
   state.
6. Only then change code, re-measure, and re-run the CTest suite.
7. Add sub-zones only where the existing granularity blocks a decision, and
   keep the names listed in §5 stable — they are load-bearing for this
   workflow.
8. Optional final check: the user re-captures and you confirm the zone dropped.

## 8. Limitations

`tracy-csvexport` gives time only. Use `tracy-profiler` (GUI) for:

- call stacks per zone (allocating, sampling, or instrumented stacks),
- GPU zone timing, if bgfx is configured to report it,
- frame images and screenshots,
- memory allocation graphs and lock contention graphs,
- message log and crash handling.

`tracy-merge` combines captures, and `tracy-csvexport -f NAME` filters by zone
name if a full export is too slow on a very large file.
