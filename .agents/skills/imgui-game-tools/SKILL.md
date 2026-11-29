---
name: imgui-game-tools
description: Integrate or extend Anymalsima's DEV_BUILD-only Dear ImGui panel, including SDL3 input ownership, bgfx draw submission and in-world diagnostic tools.
---

# Dear ImGui game tools

Use the [integration handoff](../../../docs/handoff/imgui.md) for the intended
panel behavior. Check the current implementation before extending it.

## Build and ownership

- Use the project's pinned `external/imgui-1.93.1/` headers and SDL3
  backend. bgfx also vendors Dear ImGui for its examples. Mixing their
  headers, compile settings or object files can break the draw-data ABI.
- Gate sources, includes, links, call sites and embedded shader data on
  `DEV_BUILD` in every configuration. Keep shared gameplay APIs free of
  ImGui types. Check both Debug and Release app builds with the flag OFF
  and the standalone dependency absent after changing this boundary.

## Input and rendering

- Pass raw events from `Platform::pollEvents` to the SDL3 backend before
  translation loses UTF-8 or repeat information. F3 is edge-triggered.
  While open and unpinned, the panel has exclusive player input even outside
  its window. Account for the platform's synthesized holds and gameplay's
  cached drag state. Preserve quit, window events and the previous mouse mode.
- Pinning (F4 while open) hands input back to the game while keeping the panel
  visible. A pinned panel only takes pointer input that lands on it: hovering,
  clicking, dragging and scrolling over the panel go to ImGui and are consumed,
  while the game keeps keys and pointer events elsewhere. Once a panel button
  is pressed, keep consuming that drag until release even outside the window,
  and treat an open popup or active widget as owning the next click so it can
  be dismissed. Track the last built window rectangle in ImGui/window pixels.
  Keyboard stays with the game except while a panel text field is active
  (`io.WantTextInput`); then feed keys and text input to ImGui, consume them,
  and stop synthesizing held keys for the game. Gate gameplay separately
  through `devPanelPinned`, and clear cached drag/walk state whenever keyboard
  or pointer ownership changes. The panel header must say how to use and
  unpin it.
- Keep the app's single bgfx frame boundary. Submit indexed ImGui commands
  to a sequential view ordered after the game UI, honoring texture IDs,
  draw offsets and callbacks. Convert clip rectangles with `DisplayPos` and
  `FramebufferScale`, then clamp to drawable pixels. Check transient buffer
  capacity before allocating.
- Implement the pinned backend texture create/update/destroy protocol for
  font uploads. Copy transient pixel data into bgfx-owned memory, and
  release the adapter's GPU handles while the renderer is alive.
  [Backend contract](https://github.com/ocornut/imgui/blob/v1.93.1/docs/BACKENDS.md)

## Current layout

- `src/dev/` is the separate `imgui_dev` target: pinned core, SDL3 backend,
  `imgui_bgfx.cpp` adapter and embedded SPIR-V arrays. `src/game/states/
  dev_panel.cpp` owns the tabs and is a friend of `GameplayState`; shared
  headers only expose `IDevPanel`.
- Rename adapter uniforms away from bgfx predefined names. `u_proj` is
  predefined and `createUniform("u_proj")` asserts; the adapter uses
  `u_imgui_proj` and `u_imgui_tex`.
- Font atlases gain glyphs after the first build. Create bgfx textures
  mutable (no initial memory) and upload through `updateTexture2D`, otherwise
  later glyph updates are silently ignored and letters disappear.
- The panel draws in `RenderViews::Dev` (sequential, after `Ui`). Keep the
  view in `RenderViews::applyOrder`; it also owns the gap before `ShadowBase`.
- A close button inside the panel can hide it during build. Track whether
  `NewFrame()` started and finish `Render()`/draw submission either way; do
  not leave the ImGui frame open for the next toggle.

## World panels

- Write English UI strings directly, including diagnostics and action
  feedback. Keep them out of gettext extraction. Prefer stable block keys
  or IDs for selections across filtering or registry iteration.
- Query costly tile, lighting and streaming details inside the active tab.
  Read published world data on its owning thread. Keep simulation and
  placement previews running independently of the panel's visibility.
- Arm the selected tool in the panel and let the next world click use the
  existing placement checks and edit tracking. Preview placement while the
  panel is pinned too. Route time controls through the world clock and
  environmental catch-up logic. Editing a numeric field should only advance
  time when the user applies the command.
