#pragma once
#include <bgfx/bgfx.h>
#include <bgfx/platform.h>
#include <bx/math.h>

#include <memory>
#include <queue>
#include <utility>

#include "audio_system.hpp"
#include "item_icon_renderer.hpp"
#include "platform.hpp"
#include "render/render_target.hpp"
#include "render/render_views.hpp"
#include "render/renderer_api.hpp"
#include "render/ui_context.hpp"
#include "render/vertex.hpp"
#include "render_cache.hpp"
#include "resource_manager.hpp"
#include "sky_renderer.hpp"

struct Line {
    std::vector<int32_t> codepoints;
    size_t start;
    size_t end;
    int raw_line_index;
    float minX;
    float maxX;
};

class Renderer : public IRenderer {
   public:
    Renderer(Platform& platform);
    bool isOpen();

    // Recreates the swapchain with or without BGFX_RESET_VSYNC. Callers keep
    // the platform frame limiter disabled while VSync is on.
    void setVsync(bool enabled);

    void beginFrame();
    void draw(const RenderTarget& target);
    void endFrame();

    void scheduleDelete(const MeshVariant& mesh);

    const float* getViewMatrix();
    const float* getProjMatrix();

    void clear();

    ResourceManager& getResources();
    AudioSystem& getAudioSystem();
    anym::render::ItemIconRenderer& itemIcons();
    bgfx::TextureHandle itemIcon(
        std::string_view key, std::string_view icon,
        std::shared_ptr<const anym::render::ModelAsset> model) override;
    void rebuild(TextLayoutState& state) const;
    void rebuildIncrementally(TextLayoutState& state) const;
    Vec2 caretPosition(TextLayoutState& state, size_t index,
                       bool raw = false) const;
    size_t caretAtPoint(const TextLayoutState& state, Vec2 point) const;
    void buildSelectionRects(TextLayoutState& state, size_t selStart,
                             size_t selEnd) const;
    float measureText(const std::string& text, FontRole font,
                      uint32_t size) override;

   private:
    Platform& platform;
    ResourceManager resources;
    AudioSystem audio_system;
    void clearTextCaches();
    std::vector<Line> wrapText(const std::vector<int32_t>& codepoints,
                               float maxWidth, FontRole font, uint32_t size);
    std::vector<Line> wrapText(const std::vector<int32_t>& codepoints,
                               float maxWidth, FontRole font,
                               uint32_t size) const;
    float measureTextWidth(const std::vector<int32_t>& codepoints,
                           FontRole font, uint32_t size) const;
    std::pair<const Glyph*, FontRole> textGlyph(FontRole font, uint32_t size,
                                                int32_t codepoint) const;
    void drawText(const DrawTextCmd& cmd);
    void drawTextLayout(const DrawTextLayoutCmd& cmd);
    void drawRect(const DrawRectCmd& cmd);
    void drawSprite(const DrawSpriteCmd& cmd);
    void drawAtlasPlanet(const DrawAtlasPlanetCmd& cmd);
    void drawVB(const DrawVertexBufferCmd& cmd);
    void applyClip();
    std::unordered_map<WrapKey, std::vector<Line>> wrapCache;
    std::vector<Rect> clipStack;

    std::vector<MeshVariant> pendingDeletes;

    // Reset flags used for the swapchain, reused when the window resizes.
    uint32_t resetFlags = BGFX_RESET_NONE;

    void createRectMesh();
    void createRectUVMesh();
    void createAtlasBodyMesh();

    float view_g[16];
    float proj_g[16];

    bgfx::UniformHandle u_atlasProjection;
    bgfx::UniformHandle u_atlasOrbit;
    bgfx::UniformHandle u_atlasPass;
    bgfx::UniformHandle u_atlasRelief;
    bgfx::UniformHandle u_atlasSkySeed;
    bgfx::UniformHandle u_atlasEye;
    bgfx::UniformHandle u_atlasSun;
    bgfx::UniformHandle u_atlasMoon;
    bgfx::UniformHandle u_atlasShape;
    bgfx::UniformHandle u_color;
    bgfx::UniformHandle u_tex;
    bgfx::UniformHandle u_uvRect;
    std::unique_ptr<SkyRenderer> skyRenderer;
    std::unique_ptr<anym::render::ItemIconRenderer> itemIcons_;
    MeshHandle rect;
    MeshHandle uv_rect;
    MeshHandle atlasBody;
};
