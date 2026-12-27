# The terrestrial torus in the world atlas

The 3D world overview shows the planet described in [the world geography](../../IDEA.md#world-geography-and-history). From the equator it looks nearly round. Rotating a pole toward the viewer reveals land continuing over the lip and down the inside. The player turns the planet until the part of the Ice Grave they want is visible, clicks that surface, and inspects the location for landing. Every Ice Grave tile must be reachable this way, including the rows where north meets south.

The main-menu settings offer **3D planet** and **Flat map**. Read the preference when opening the preview and keep it for that visit. Both presentations show the same generated world and use the existing regional and site views for precise landing. Rotation and a click from outside the planet must suffice to reach any part of the polar passage.

## Implementation order

1. **Prototype the shape with a numbered map.** Revolve a closed cross-section around the polar axis. Give it a rounded outer arc, two flared mouths and a short waist with a positive radius. Draw X column and Z row numbers on a small rectangular atlas. Put the join between the last and first Z rows at the waist. Following one X column should take you around one lip, through the waist, out of the other opening and back to the equator. Give the polar rows enough space on the inner profile to be distinguishable. Map the surface independently of climate. Warm worlds and gaps in the Ice Grave still have a passage and should display the terrain generated there. See [Ice Grave generation](ice-grave.md).

2. **Prove visibility before polishing the shape.** With the intended exterior camera, rotate every numbered inner cell into view and click it. Verify that the cell is the first surface the ray reaches. Looking straight down the axis can leave the waist edge-on. At a slight tilt, the player should see enough of its far wall to click it. If the near lip hides entire rows, widen the opening, shorten the waist or redistribute the rows. Test the smallest supported viewport. On production-size worlds, where multiple terrain tiles fit inside one pixel, the overview identifies the area and the existing drill-down supplies exact tile precision.

3. **Use one mapping for drawing and picking.** Map canonical X around the axis and canonical Z around the closed cross-section, using the world's actual width and depth independently. Duplicate mesh vertices at the two texture joins with matching positions and normals and UV endpoints of zero and one. Interpolate UVs within the hit triangle before wrapping into canonical coordinates. Filter the texture periodically on both axes. Check an asymmetric landmark against the flat atlas to catch flipped axes. Consult [WorldWrap](../../src/game/world/world_wrap.hpp) for versioned wrapping. If the overview is reused for a legacy world with bounded Z, present its flat atlas.

4. **Build the artwork from the existing atlas data.** Reuse the terrain raster and world-anchored features published by the [atlas streamer](../../src/game/world/preview/preview_atlas.hpp). Give volcanoes, mountains and large trees overhead variants for the planet. Centre crater rims, ridgelines and crowns on their actual locations. Draw wrapped copies of symbols that straddle a texture edge. Preserve the flat atlas artwork and regional backdrop. Cache the planet texture across rotations and follow the generation ownership and resource lifetime in [WorldPreview](../../src/ui/widgets/world_preview.hpp).

5. **Connect rotation, sky and input.** Use a trackball rotation that can carry either pole through the centre of the viewport. Use the existing logical-pixel drag threshold to distinguish a turn from a click. Derive the space background from the stars in the [terrain sky shader](../../shaders/terrain_sky/terrain_sky.frag). Apply the same orbit orientation to planet and sky, omitting translation for the sky. Keep both draws inside the widget. For hover and click, use the draw's viewport, projection and orientation. Resolve the nearest visible mesh hit. A ray through the open centre that meets only sky must produce no selection.

6. **Connect landing and the preference.** Feed the hit's continuous map coordinates into [preview navigation](../../src/game/world/preview/preview_navigation.hpp) where a flat World click currently opens Regional. Preserve the Site pin and Choose action, which passes the canonical tile to [world creation](../../src/game/states/create_world_state.cpp). Restore the orbit when backing out to World so the same opening is still in view. Persist the translated main-menu option through the [settings system](../../src/engine/core/settings.hpp). Handle settings files written before the preference existed. The default for an unset preference is open.

## Acceptance checks

- On the numbered fixture, recover **every polar cell** from at least one exterior orientation with the production nearest-hit picker and a ray through an actual viewport pixel. Include the waist, both lips and both texture joins. Record any missed or incorrectly returned cells.
- On a generated rectangular world, choose sites on the first and last Z rows at the same X. Confirm that regional detail and saved start tiles agree with the flat map and that walking across the Z boundary connects those rows. Repeat near the X join. Check a warm world for ordinary terrain around the opening.
- Capture the equatorial silhouette, a tilted view into each opening and the site view of a picked inner-rim landmark. Check the overhead artwork, both texture joins and the co-rotating stars while dragging. At the smallest supported preview size, verify that each inner region can be targeted and every tile within it can receive the landing pin.
- Reopen the preview in each menu setting, regenerate while an atlas is building, and return from Site to World. Verify the saved preference, selection and texture lifetime through those transitions. Run the affected preview and wrapping tests and build the app with bounded parallelism.

## Implementation

**3D planet** is the default when the settings file has no overview
preference. The preview reads the option when it opens. Generation progress
uses the existing flat stage views. Finished worlds with bounded Z open in the
flat atlas.

The torus uses the atlas streamer's terrain pixels and a second composition
with overhead artwork. The renderer draws the stars and terrain into a
depth-tested target the size of the preview panel. The texture stays cached
while the player turns the planet. The picker intersects the same mesh and
passes continuous region coordinates to the shared landing navigation. Back
restores the previous orbit.

## Validation

The numbered fixture uses 16 columns and 32 rows in a 346 × 480 pixel viewport.
All 512 cells, including both lips and both sides of each join, were the first
hit along a ray through a viewport pixel. There were zero missed cells. The
512 × 256 regression compares both presentations at the four seam corners,
checks every tile in the four target regions, and round-trips the chosen start
column through world metadata. The wrapping suite also crosses the polar
boundary with the grounded player probe.
The app built with eight build jobs and all 118 focused preview, wrapping,
Ice Grave and world-dimension tests passed. The seed-42 app run saved a picked
site, and the northern opening looked identical after returning from Site.

For a visual reproduction, choose 3D planet and generate seed 42 at 512 × 256
regions. Drag upward or downward across the middle of the atlas to see the
openings. Tilt slightly away from the axis to expose the wall of the waist.
Click the passage, open a Site and place a pin. Back twice returns to the
same tilted view. Use **Save** in the main-menu settings before reopening the
preview in Flat map mode.

## Shape, zoom and lighting

The atlas uses an elliptical torus with a wider opening for wider maps and a
taller cross-section for deeper maps. The X and Z periods still map to one
complete turn each. Z follows the arc length of the section with a small bias
toward the waist so the Ice Grave rows stay distinct without a sudden change
in scale. Scroll over the planet to zoom. Rotation, picking and zoom use the
same camera, and the zoom is preserved when returning from a landing view.

The atlas worker publishes the colour and packed relief textures at
1536–2048 pixels on the long side, with periodic mip levels. The relief channels hold the tangent
normal, height and upland mask. Water and ice have zero relief. Hills and
mountains use preview-only shading and parallax, so the landing coordinates
continue to follow the same surface triangles.

The preview uses the in-game star and galaxy functions with a slow sky drift.
The Sun winds once around each axis of the torus every 210 seconds of preview
time. The Moon trails by half a cycle. Both bodies share the planet's depth
test and the picker accounts for their occlusion. Ambient light keeps the
night side readable.

Torus time zones follow the major-angle component of this orbit: the inner
rim, outer rim and every tube position at one major angle share the same local
time, so the offset is independent of the tube angle/Z. X runs once around the
major circle with X=0/W as the reference meridian; `world_time::offsetHours`
is `-X/W` turns in hours, wrapped to [-12, 12), and is continuous across the X
seam. At global noon the reference meridian is lit and the opposite side
(X=W/2) is at local midnight. `world_climate` daily temperature, weather
daylight, the camera sky and the shaders' per-draw/per-vertex sun use the same
local major-angle time; `skyAtTime` remains the X=0 reference sky. The torus
keeps its original tilted great-circle sun path, shifted by the local major
angle (`world_solar::torusLocalDirection`, `shaders/torus_sun.sh`).

The pixel-picking regression covers every numbered cell at 1:2, 1:1 and
2:1, with 1,280 cells recovered in total. The focused preview, wrapping,
Ice Grave and dimension run passed all 121 tests.
