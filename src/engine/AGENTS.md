# Engine Guidelines

See the [repository guidelines](../../AGENTS.md) for shared conventions.

## Responsibilities & Structure

This module contains shared contracts and utilities:

- `core/`: geometry, input, settings, signals, logging, and platform/asset interfaces.
- `render/`: render commands, targets, vertices, text layout, grid helpers, and `UIContext`. `model_asset.*`, `model_import.*`, and `model_cache.*` own the CPU glTF/OBJ model contract: validated geometry and materials, `COLLIDER_BOUNDS`/`COLLIDER_*` helper resolution, discrete meshoptimizer LODs, shared content-hash caching, and glTF skin/clip conversion into the animation assets. `item_icon.*` adds deterministic icon framing, SHA-256 content fingerprints and the atomic `cache/item_icons/` PNG/sidecar cache. They stay GPU-free; the renderer uploads the shared CPU results and generated icon textures.
- `audio/`: the audio service interface.
- `animation/`: tweens and animator implementation, plus the ozz-backed
  skeletal assets, poses, blending, locomotion and root-motion wrappers in
  `skeletal.*` and `locomotion.*`. The authoring contract is
  [docs/modding/animation.md](../../docs/modding/animation.md).
- `serialization/`: JSON file access, saveable objects, storage interfaces, little-endian `BinaryWriter`/`BinaryReader`, zstd `compression`, the tagged `SectionContainer` save format, and atomic file writes.
- `generation/` and `utils/`: noise, UTF-8, font, and enum helpers.

Many utilities are header-only; compiled implementations are listed explicitly in `CMakeLists.txt`.

## Making Changes

Keep shared abstractions here and concrete platform, rendering, and gameplay implementations in their modules. Coordinate interface changes with all implementations and callers. Preserve settings keys and serialized formats unless a migration is deliberately included. `SectionContainer` files start with `ANYM` plus a container version; each section has a fourcc tag and its own version. Never change an existing section's layout without bumping its version and keeping a decoder for the old one. Readers must throw `SerializationError` on malformed input rather than read out of bounds. Review callback captures and disconnect behavior when changing `Signal` consumers.

Rendering commands are collected into `RenderTarget` and consumed by the renderer; update both sides when changing command data. Keep text indices and UTF-8 handling consistent with UI and renderer expectations.

Use `stable_hash::fnv1a64` from `utils/stable_hash.hpp` when a byte-string
hash must reproduce across machines, such as a text world seed. FNV-1a runs
one multiply per byte with a dependency between successive bytes. That cost
suits occasional short inputs. Keep the existing container hashes for
in-memory lookup of custom keys, and use a cryptographic hash when a
security property depends on collision or preimage resistance.

## Build & Validation

From the repository root, run `cmake --build build --target engine --parallel`, then build `app` to catch downstream interface breakage. Exercise affected behavior, including settings save/reload, input dispatch, animations, text editing, or render-command submission. Serialization has headless CTest coverage: run `ctest --test-dir build -L engine`.
