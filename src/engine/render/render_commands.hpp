#pragma once
#include <SFML/Graphics.hpp>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <variant>

#include "core/color.hpp"
#include "core/geometry.hpp"
#include "renderer_api.hpp"
#include "text_layout_state.hpp"
#include "vertex.hpp"

using FontId = uint32_t;

enum class DrawLayer {
    UI,
    GAME,
    // World-space additive glow (light glare): drawn after GAME in its own
    // view, depth-tested against the world but never writing depth.
    GAME_GLOW,
    GAME_TRANSLUCENT,
    GAME_DISTANT_WEATHER,
    // Near weather particles: world-space, depth-tested, alpha blended and
    // never writing depth. Drawn after the world and before glow.
    GAME_WEATHER,
    // Shadow caster pass into an offscreen atlas; the command names its view.
    SHADOW
};

struct DrawRectCmd {
    Rect rect;
    Color color;
};

struct DrawTextCmd {
    std::string text;
    Rect rect;
    FontRole font;
    uint32_t size;
    TextAlign alignH;
    VerticalAlign alignV;
    Color color;
};

struct DrawSpriteCmd {
    Rect rect;
    Rect uv;
    const std::string* texture;
    Color tint;
    // A runtime texture owned by the caller. When valid it replaces the
    // resource key; the handle and pixels must stay alive until the frame is
    // submitted.
    bgfx::TextureHandle runtimeTexture = BGFX_INVALID_HANDLE;
    Vec2u runtimeSize{};
};

struct DrawTextLayoutCmd {
    TextLayoutState layout;
    Color textColor;
};

struct ClipRectCmd {
    Rect rect;
};

enum class BufferType { Triangles, Lines, TriangleStrip };

struct DrawVertexBufferCmd {
    MeshVariant mesh;
    const std::string* shader;
    std::vector<ShaderProperty*> uniforms;
    bool isStaticMesh;
    std::array<float, 16> transform;
    DrawLayer layer = DrawLayer::UI;
    // DrawLayer::SHADOW: the bgfx view to submit to.
    uint16_t view = 0;
    // Optional per-instance data; must stay valid until the frame is drawn.
    const bgfx::InstanceDataBuffer* instances = nullptr;
    // GPU-written instance data (a compute shader fills it this frame). Used
    // instead of `instances` by indirect draws.
    bgfx::DynamicVertexBufferHandle instanceBuffer = BGFX_INVALID_HANDLE;
    uint32_t instanceStart = 0;
    uint32_t instanceCount = 0;
    // Optional indexed indirect draw (bgfx::submit with a draw list).
    bgfx::IndirectBufferHandle indirect = BGFX_INVALID_HANDLE;
    uint32_t indirectStart = 0;
    uint32_t indirectCount = 1;
    bgfx::DynamicVertexBufferHandle vertexOverride = BGFX_INVALID_HANDLE;
    uint32_t firstIndex = 0;
    uint32_t indexCount = UINT32_MAX;
    uint32_t sortDepth = 0;
    uint64_t stateSet = 0;
};

// Draw into the preview's private color/depth target before the UI samples it.
struct DrawAtlasPlanetCmd {
    bgfx::FrameBufferHandle framebuffer;
    Vec2u size;
    StaticMesh surface;
    bgfx::TextureHandle atlas;
    bgfx::TextureHandle relief;
    Vec2u atlasSize;
    std::array<float, 4> orientation;
    Vec2 projectionScale;
    float cameraDistance;
    std::array<float, 4> skySeed;
    std::array<float, 4> eyeAndSkyDrift;
    std::array<float, 4> sun;
    std::array<float, 4> moon;
    std::array<float, 4> shape;
    // SphereOctahedral previews share the command and uniforms but draw the
    // octahedral sphere mesh with the sphere program.
    bool spherical = false;
};

struct SetCameraCmd {
    Camera* camera;
};

enum class CommandType {
    Rect,
    Sprite,
    Text,
    TextLayout,
    DrawVertexBuffer,
    DrawAtlasPlanet,
    PushClip,
    PopClip
};

using CommandVariant = std::variant<DrawRectCmd, DrawSpriteCmd, DrawTextCmd,
                                    DrawTextLayoutCmd, DrawVertexBufferCmd,
                                    DrawAtlasPlanetCmd,
                                    ClipRectCmd  // PushClip/PopClip
                                    >;

struct Command {
    CommandType type;
    CommandVariant data;
};
