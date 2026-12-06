# Making animated models

This guide covers glTF skeletons and clips, named joint sockets, locomotion
blending and root motion for animated item, actor and creature assets. It
describes the asset-content contract and the engine runtime that consumes it.
For item definitions see `docs/modding/items.md`; for the design contract see
`docs/handoff/items.md` section 6.4.

> **Status:** the ozz-animation runtime, glTF skin/clip import, pose blending,
> locomotion controller, root-motion extraction and attachment transforms are
> implemented and covered by headless tests. Full skeletal protagonist/NPC
> gameplay belongs to the NPC work. Held items currently attach to the debug
> actor's `hand_right` socket; a protagonist rig will use the same named-joint
> API.

## What the engine owns

| Layer | Location | Owns |
| --- | --- | --- |
| Import | `src/engine/render/model_import.*` | glTF skins, inverse bind matrices, clips, validation and root-motion extraction |
| Runtime assets | `src/engine/animation/skeletal.*` | immutable `SkeletonAsset`/`AnimationClipAsset`, per-actor `Pose`, blend layers, joint lookup, attachment transforms, `RootMotionClip` |
| Locomotion | `src/engine/animation/locomotion.*` | In-place idle/walk/run blending from actual velocity and grounded state |
| Rendering/actors | `src/render/`, future actor code | GPU palettes, pose budgets and physics-driven character motion |

ozz-animation 0.17.0 stays behind the engine wrappers. Gameplay and rendering
code use only `animation::` neutral types; do not include ozz headers or store
ozz objects in saves.

## glTF skeleton requirements

Export one skinned mesh with one skin. The importer rejects multiple skins even
when only one is referenced, because skeleton and animation ownership would be
ambiguous.

- **Units and axes:** real-world metres, Y up. The importer performs one
  explicit axis/unit conversion; do not pre-rotate the model and also request
  a conversion.
- **Joint hierarchy:** glTF nodes referenced by `skin.joints`. Parents must be
  part of the hierarchy; cycles are rejected. The importer builds a
  parent-before-child joint order.
- **Inverse bind matrices:** when present, they must match the bind-time joint
  rest pose within tolerance.
- **Joint names:** unique and stable. Names are case-sensitive and are the
  socket contract for attachments. Give every joint a meaningful name; an
  unnamed node becomes `joint_<index>`, which is fine for internal bones but
  not for sockets.
- **Skin weights:** up to four influences per vertex. Weights are normalized;
  negative weights are rejected. Joint indices are 16-bit after remapping.
- **One skeleton per model:** a single glTF file can contain one skeleton and
  its clips. Split unrelated characters into separate files.
- **Static props:** a model without a skin allocates no pose and no animation
  assets. A model with clips but no skin is rejected.

The supported material subset and collider naming are described in
`docs/modding/items.md`. Collider helper nodes are never bones and never enter
render meshes or pose data.

## glTF clips

Clips are glTF animations stored in the same file as the skin. The importer
converts translation, rotation and scale channels that target a skeleton
joint. Other target paths are errors. At least one channel must target a joint
and the clip must have a positive duration.

- Rotation keys are normalized quaternions.
- Use `LINEAR` interpolation. `STEP` and `CUBICSPLINE` samplers are rejected.
- Sampler times must be strictly increasing and every output count must match
  its input count.
- Missing keys at time zero are filled from the first authored key so ozz can
  sample the whole clip.
- A clip is tied to its imported skeleton. Sampling it with a different
  skeleton is rejected instead of silently sampling the wrong joints.
- Clip names are stable and case-sensitive. Empty tracks keep a joint at its
  rest pose.
- The imported `ModelAsset::animations` preserves clip order and gives each
  clip its in-place `AnimationClipAsset` and optional `RootMotionClip`.
- Animated item instances of the same model currently share the first clip's
  looping presentation pose. Gameplay-critical animation belongs to the actor
  controller, not to render LOD state.

For a character locomotion set, export at least `idle`, `walk` and `run`
in-place cycles in one glTF. Use the same joint set and the same cycle phase
convention for walk and run so blending does not slide.

## Sockets and attachments

There is no separate socket file format. A socket is a **named joint** in the
skeleton. Resolve it case-sensitively:

- `Pose::jointModelTransform("hand_right")` returns the joint's model-space
  transform, or `nullopt` when the name is absent.
- `Pose::attachmentTransform("hand_right", local)` composes the joint with a
  local attachment transform and returns the model-space result.

For a held item, the item definition supplies `hand_transform` (position,
normalized quaternion rotation and positive scale). The actor supplies the
joint name. The debug actor currently uses `hand_right`. A future protagonist
rig can expose `hand_left`, back, waist or species-specific socket names
without changing item content.

Keep socket joint names stable once content and saves refer to them. Joints
that are missing from the skeleton make the attachment fail cleanly; do not
fall back to an arbitrary bone.

### Item model metadata

An item's model block may include optional stable tokens:

```json
"model": {
    "path": "models/items/iron_axe.glb",
    "skeleton": "humanoid_tools",
    "animation_set": "tools_v1"
}
```

These are content metadata for a future shared skeleton/animation-set
resolver. The current importer derives the skeleton from the glTF skin and
converts clips embedded in that file. Keep the tokens stable and descriptive
if you author them; do not use them as filesystem paths.

## Locomotion blending

`animation::LocomotionController` blends in-place idle, walk and run clips from
the actor's actual horizontal velocity and grounded state. It never writes a
physics body.

```cpp
animation::LocomotionSettings settings;
settings.walk_speed = 1.6f;       // m/s
settings.run_speed = 5.0f;        // m/s
settings.cycle_distance = 2.0f;   // metres per full cycle
settings.idle_playback_speed = 1.0f;

animation::LocomotionController controller(
    skeleton, idleClip, walkClip, runClip, settings);

animation::LocomotionInput input;
input.velocity = controllerVelocity;
input.grounded = grounded;
controller.update(dt, input);
controller.evaluate(pose);
```

Rules:

- Only horizontal XZ speed drives the walk/run blend.
- All three clips share one locomotion phase so walk and run do not slide
  against each other.
- Grounded motion advances the cycle. Airborne motion keeps the last pose
  phase while still reflecting horizontal speed in the blend weights.
- Non-finite or negative `dt` and velocities are clamped to zero.
- Identical inputs produce identical poses; worker count never changes the
  result.
- Physics moves the capsule. The animation controller supplies the visual pose
  and, for root-motion content, a motion delta the character controller
  applies.

Near actors should evaluate poses; distant actors should not. Animation LOD
must not alter action timing, collision, stamina or any simulation outcome.

## Root motion

By default, use in-place clips: the authored pose stays centred and gameplay
code moves the capsule from physics velocity. For clips that genuinely carry
the character, extract root motion offline:

- The importer calls `RootMotionClip::extract` when the model import options
  request root motion. It returns an in-place clip plus a `RootMotionClip`.
  The current item schema does not expose a per-item root-motion flag; the
  actor/character asset path owns that decision.
- `RootMotionExtractionSettings` selects the root joint and which axes
  contribute translation and yaw rotation, plus loop/cyclic behaviour.
- `RootMotionClip::delta(from, to, wrap)` returns the motion between two
  normalized clip ratios. A looping track can include the full cycle
  displacement across the seam.
- `cycleDelta()` is the total displacement of one full cycle; it is zero for a
  loopified track.

Apply the delta through the character controller's fixed-step sweep. Never
teleport the render transform, bypass collision, or let a render LOD change
gameplay motion. Root-motion gameplay must remain deterministic and
independent of the animation update budget.

ozz does not replace the UI tween `Animator`, NPC decisions, Jolt controllers or
a future character state machine. It supplies skeletal and motion primitives
that those systems consume.

## Limits and validation

| Limit | Value |
| --- | --- |
| Joints per skin | 512, and at most 65,535 for 16-bit indices |
| Skins per model | 1 |
| Clips per model | 256 |
| Channels/tracks per clip | 65,536 |
| Skin influences per vertex | 4 |
| Vertices per model | 2,000,000 |
| Indices per model | 8,000,000 |
| Materials | 256 |
| Images | 512 |
| Texture dimensions | up to 8192 × 8192 |
| Texture bytes | 64 MiB per image |
| Source model bytes | 64 MiB |
| External dependency bytes | 128 MiB |

The importer rejects non-finite values, invalid accessors, missing skin
attributes, skin indices outside the skin, duplicate joint names, multiple
skins, zero-duration clips, unsupported interpolation paths and skeleton
mismatches. A failed import leaves the item inert with a diagnostic rather than
partially loaded.

Pose buffers are per active actor; immutable skeleton and clip assets are
shared. Static items allocate no pose. A clip's tracks are stored once, not per
instance.

## Authoring checklist

1. Model at real scale, Y up, metres. Put the origin where the actor or actor
   controller expects it.
2. Use one skin and stable, unique joint names. Name sockets such as
   `hand_right` intentionally.
3. Export idle, walk and run in-place cycles with the same joint set and a
   shared phase convention, or export a single authored clip for a prop.
4. Keep game-critical root motion separate from render-only motion. If you use
   root motion, verify the fixed-step sweep on slopes, steps and seams.
5. Include the required item collider helpers and a bounds marker; bones and
   helpers are not render geometry.
6. Run the model and animation tests and, with a display, the item smoke scene:

```bash
ctest --test-dir build --output-on-failure -R 'engine.model|engine.animation'
cmake --build build --target item_world_smoke --parallel 8
build/tests/item_world_smoke /tmp/anym-item-smoke
```

The device smoke renders an animated mesh and placement ghost when a Vulkan
display is available. The default CTest suite stays headless.

## Current gameplay boundaries

- Full skeletal character gameplay, NPC pose budgets and protagonist animation
  state machines are future NPC/protagonist work.
- Item instances may carry imported clips, but gameplay item actions are
  native data and do not depend on animation playback.
- Rendering may cull or lower animation detail at distance; simulation and
  action timing must not depend on that choice.
- Collision never depends on render LOD, pose or clip state.
