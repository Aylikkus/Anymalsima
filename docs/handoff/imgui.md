# In-world developer panel

Enter a world with a clean HUD. In a development build, F3 opens a tabbed
Dear ImGui panel and F3 closes it. While open it owns the pointer and keyboard:
movement, camera and world edits are suspended. F4 (or the Pin button) pins the
panel instead: it stays visible and the game keeps control again, so you can walk,
travel, rotate and use armed tools while watching the frame-time plot. A pinned
panel still takes input that lands on it: move the pointer over it to click
tabs and controls, drag its sliders or title bar, scroll it, or click a text
field and type. Pointer input elsewhere and gameplay hotkeys stay with the
game. Press F4 to unpin and use its controls with the whole window. World
simulation continues at the selected speed. Write all panel labels, units,
tooltips and diagnostic messages in English, independent of the game locale.
Keep these strings outside gettext and translation catalogs.

## Implementation order

1. **Download the pinned dependency.** Extend `download_dependencies.py` with
   a `--dev` option that installs `ocornut/imgui` tag `v1.93.1` into
   `external/imgui-1.93.1/` alongside the usual dependencies. Use the existing
   archive validation for the core sources, header and SDL3 backend. Document
   the command in the README. [Pinned release](https://github.com/ocornut/imgui/releases/tag/v1.93.1)
2. **Isolate the build.** Add root CMake option `DEV_BUILD`, default OFF,
   independent of `CMAKE_BUILD_TYPE`. Inside `if(DEV_BUILD)`, build the core
   sources, SDL3 backend and project bgfx adapter, and add the panel sources
   and integration hooks to their owning targets. Keep ImGui types private.
   OFF must configure without the download and exclude all panel code, link
   dependencies and resources from the game. Embed the adapter shaders in
   the dev target since `copy_assets` ships the entire asset tree. Avoid
   linking bgfx's example-common and its separate copy of ImGui.
3. **Wire one frame and one input owner.** In `Platform::pollEvents`, feed
   original SDL events to the SDL3 backend. Toggle on a fresh F3 key-down in
   gameplay only; F4 toggles pinning while open. Opening releases the mouse and
   suspends movement, camera and world edits, including synthesized key holds.
   Clear pending drags and held input on focus changes. Closing restores the
   previous pointer mode. Continue handling resize and quit. A pinned panel
   takes only the pointer that lands on its last built window rectangle (plus
   open popups and active widgets); feed those events to ImGui, consume them,
   and let the game keep everything else. Keep feeding mouse motion for hover,
   keep a game drag that crosses the panel alive, and keep the held-key
   synthesis off while a panel text field owns the keyboard. Clear cached drags
   on either ownership change. In the app loop, start the ImGui frame after
   polling and submit draw data after `renderer.draw()`, before `endFrame()`.
   Reserve a sequential bgfx view after `RenderViews::Ui`. Close the panel on
   world exit and release backend resources before SDL and bgfx shut down.
4. **Migrate the tools.** Remove the button grid and tile text from
   `GameplayState` and the FPS widget and update from `Game`. Extract actions
   from button callbacks before deleting the widgets. Keep block lookup,
   simulation updates and edit previews independent of widget lifetimes.
   Replace the per-frame debug string with queries for the visible tab.

   | Tab | Information and actions |
   | --- | --- |
   | Performance | Frame time in ms, recent frame-time plot, FPS, loaded chunks, mesh and lighting work, LOD jobs and resident memory. |
   | Inspect | Camera and region coordinates, walk/orbit mode, last pointed-at tile, block and piece IDs, soil quality (percent, natural or assigned, growth multiplier), shape, light, flora and tree state. Retain the world target when the pointer moves onto the panel. |
   | Build | Select a placeable block from the loaded block registry and choose cube, slab, ramp, wall, layer or ramp infill. Show only applicable facing, thickness, elevation, ramp and target options. Arm place/remove or light placement, close F3, then preview and click through the existing validated world editor. |
   | Time & environment | Current day, time, weather, snow, ice and thermal readings. Enter a fractional duration in game hours or days and apply once. Edit the speed multiplier independently (0 pauses, 1 resumes normal speed). Validate finite, representable forward values. Reuse the clock and snow catch-up path behind `skipWeatherTime` and retain its fixture hold behavior. Budget large catch-ups across frames. |
   | World tools | Plant and harvest, walk probe and fixture-specific travel, weather overrides, ice loads and thermal controls. Expose each fixture's actions under its existing availability conditions. |

5. **Verify the boundary and the workflow.** Build the `app` target in fresh
   Debug and Release directories with the flag both OFF and ON. For both OFF
   builds, omit the ImGui download and inspect the app's compile/link inputs
   and packaged files for ImGui code or assets. F3 should have no effect.
   With ON, create and reload a world, check the clean HUD, toggle while
   moving, type a fractional time jump, pause/resume, and verify the resulting
   day after save/reload. Pin the panel, walk and rotate with it visible, arm a
   tool and click the world, then move the pointer onto the panel, switch tabs,
   drag a slider and type into a field without unpinning. Then unpin with F4
   and confirm the controls work again. Select a block and shaped piece, close
   the panel, place and remove it. Check a fixture tab, resize, leave and
   re-enter the world, and confirm that panel clicks never edit terrain.
