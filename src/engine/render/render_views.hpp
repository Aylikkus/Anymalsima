#pragma once

#include <bgfx/bgfx.h>

#include <cstdint>

// bgfx view ids shared by the renderer and world systems.
namespace RenderViews {
inline constexpr bgfx::ViewId World = 0;  // camera-relative world
inline constexpr bgfx::ViewId Ui = 1;
inline constexpr bgfx::ViewId Sky = 2;
inline constexpr bgfx::ViewId Glow = 3;  // additive light glare
// Near rain/snow: drawn after the world, before glow, without depth writes.
inline constexpr bgfx::ViewId Weather = 4;
inline constexpr bgfx::ViewId DistantWeather = 5;
// DEV_BUILD in-world panel, after the game UI.
inline constexpr bgfx::ViewId Dev = 6;
// Offscreen generated-item-icon capture and its readback blit. Both use
// their own framebuffer or texture and never draw into the visible frame.
inline constexpr bgfx::ViewId ItemIcon = 7;
inline constexpr bgfx::ViewId ItemIconReadback = 8;
// Shadow caster passes (one cube face each) use ids from here on.
inline constexpr bgfx::ViewId Translucent = 9;
inline constexpr bgfx::ViewId AtlasPlanet = 10;
// Cloud volume composites against world depth, including from above.
inline constexpr bgfx::ViewId Clouds = 11;
inline constexpr bgfx::ViewId Liquid = 12;
inline constexpr bgfx::ViewId ShadowBase = 16;
// Shadow views reserved every frame (LightShadows budgets stay below).
inline constexpr uint16_t MaxShadowViews = 16;

// Processing order: shadow passes first (the world samples them in the same
// frame), then sky, world, clouds, distant weather, near weather, glow and UI.
// bgfx::setViewOrder needs
// a permutation of every remapped id, so ids between are listed too.
// Rendering into the shadow atlas after a view sampled it in the same frame
// breaks on real drivers (a crash in vkCmdBeginRenderPass on RADV), so the
// renderer applies this order with MaxShadowViews every frame.
// From above, draw the rain first so transparent cloud edges reveal it.
// Both layers test against terrain without occluding each other in depth.
inline void applyOrder(uint16_t shadowViews, bool aboveRain = false) {
    bgfx::ViewId order[256];
    uint16_t n = 0;
    for (uint16_t i = 0; i < shadowViews; ++i)
        order[n++] = bgfx::ViewId(ShadowBase + i);
    for (bgfx::ViewId id : {Sky, World, Liquid, Translucent}) order[n++] = id;
    if (!aboveRain) order[n++] = Clouds;
    order[n++] = DistantWeather;
    order[n++] = Weather;
    if (aboveRain) order[n++] = Clouds;
    for (bgfx::ViewId id : {Glow, AtlasPlanet, Ui, Dev}) order[n++] = id;
    for (bgfx::ViewId id = Dev + 1; id < ShadowBase; ++id)
        if (id != Translucent && id != AtlasPlanet && id != Clouds &&
            id != Liquid)
            order[n++] = id;
    bgfx::setViewOrder(0, n, order);
}
}  // namespace RenderViews
