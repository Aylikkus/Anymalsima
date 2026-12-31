#pragma once

#include <span>
#include <string>
#include <vector>

#include "core/color.hpp"
#include "core/geometry.hpp"
#include "render_commands.hpp"

class RenderTarget {
   public:
    std::vector<Command> commands;

    void drawMesh(DrawVertexBufferCmd draw);

    void drawRect(const Rect& r, const Color& c);

    void drawText(const std::string& text, const Rect& rect, FontRole role,
                  uint32_t size, TextAlign alignH, VerticalAlign alignV,
                  const Color& color);

    void drawSprite(const Rect& r, const Rect& uv, const std::string* texture,
                    const Color& tint = {255, 255, 255, 255});

    // Draws a caller-owned runtime texture. The caller keeps the handle valid
    // through submission and owns its lifetime.
    void drawTexture(const Rect& r, const Rect& uv, bgfx::TextureHandle texture,
                     Vec2u textureSize,
                     const Color& tint = {255, 255, 255, 255});

    void drawTextLayout(const TextLayoutState& layout, const Color& textColor);

    void drawVertexBuffer(MeshVariant mesh, const std::string* shader,
                          std::vector<ShaderProperty*>&& uniforms,
                          bool isStatic, std::array<float, 16>&& transform,
                          DrawLayer layer = DrawLayer::UI);

    // A shadow caster draw into the given bgfx view (DrawLayer::SHADOW).
    void drawShadowCaster(MeshVariant mesh, const std::string* shader,
                          std::vector<ShaderProperty*>&& uniforms,
                          bool isStatic, std::array<float, 16>&& transform,
                          uint16_t view,
                          const bgfx::InstanceDataBuffer* instances = nullptr);

    // An instanced draw; `instances` must outlive the frame's submission.
    void drawInstanced(MeshVariant mesh, const std::string* shader,
                       std::vector<ShaderProperty*>&& uniforms, bool isStatic,
                       std::array<float, 16>&& transform, DrawLayer layer,
                       const bgfx::InstanceDataBuffer* instances);

    // An indirect instanced draw fed by a compute-written instance buffer.
    // `instances` is the whole output range; the indirect command selects the
    // per-batch slice.
    void drawIndirect(MeshVariant mesh, const std::string* shader,
                      std::vector<ShaderProperty*>&& uniforms,
                      std::array<float, 16>&& transform, DrawLayer layer,
                      bgfx::DynamicVertexBufferHandle instances,
                      uint32_t instanceStart, uint32_t instanceCount,
                      bgfx::IndirectBufferHandle indirect,
                      uint32_t indirectStart, uint32_t indirectCount = 1);

    void pushClip(const Rect& r);

    void popClip();

    void clear();
};