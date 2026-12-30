# Gate E effects and materials

Started clean at `ce0960f1afab4514980e35ef97fa3e93ae91e066` (Gate D
complete). The assets tree was
`1e9a9e86e99c910bb5f28a18c7b96265fbcb5894`. Both generators use version 92,
Torus projection 0 and Sphere projection 1. The local Ninja Release build
uses Clang 22.1.8, CMake 4.4.0, C++20 `-O3 -DNDEBUG`, `DEV_BUILD=ON` and
`BUILD_TESTING=ON`. Gate A fingerprints stay fixed.

## Plan

1. Add ordered data-driven vegetation, ground-cover, soil and flora
   operations plus surface patches and bumps, with strict schema and
   capability validation. Evaluate them from the immutable catalog in world,
   terrain, flora, tree, chunk, LOD and preview consumers while retaining the
   context-free native probes used by older fixtures.
2. Move ash, basalt, volcanic vent, salt crust, permafrost and glacier
   bindings into feature material slots, and frozen water/snow deposit into
   the world material definition. Route every generated chunk, LOD, snow,
   surface ice and lava conversion reader through those resolved identities;
   reject incompatible inert, thermal and phase blocks.
3. Verify exact Torus/Sphere parity with the frozen Gate A reference, add
   alternate-material, invalid-binding, threshold and cross-consumer tests,
   and update the authoring guide and this log.
