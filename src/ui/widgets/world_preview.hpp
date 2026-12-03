#pragma once
#include "base_widget.hpp"
#include "render/renderer_api.hpp"
#include "render/vertex.hpp"
#include "world/preview/preview_navigation.hpp"
#include "world/preview/preview_transform.hpp"
#include "world/world.hpp"

class WorldPreview : public BaseWidget {
   public:
    WorldPreview(const UIContext& context);
    ~WorldPreview();

    Signal<const Region&> onRegionHovered;
    Signal<const Region&> onRegionSelected;
    // The view, pin or interaction state changed; actions may need resyncing.
    Signal<> onSelectionChanged;

    std::optional<const Region*> getSelectedRegion();

    void setWorld(const World* w);
    void resetSelection();
    void setInteractive(bool value);
    bool canChoose() const;
    PreviewView view() const;
    // Restores the previous view, like a right click.
    bool back();

    virtual void draw(RenderTarget& target, const UIContext& context) override;
    virtual bool handleInput(const InputEvent& e,
                             const UIContext& context) override;

   private:
    const World* world = nullptr;
    std::string preview_shader = "map_preview";
    std::string river_shader = "river_preview";

    PreviewNavigation navigation;
    bool cacheDirty = true;

    void buildCache(RenderTarget& target);
    void updateHover(int mx, int my);
    void drawRegionHighlight(RenderTarget& target,
                             const PreviewTransform& transform, int regionX,
                             int regionZ, const Color& color);
    void drawSiteTile(RenderTarget& target, int tileX, int tileZ,
                      const Color& color, float minimumSize);

    MeshHandle terrainMesh;
    MeshHandle riverMesh;

    std::vector<TerrainVertex> terrain_verts;
    std::vector<uint32_t> terrain_indices;

    std::vector<RiverVertex> river_verts;
    std::vector<uint32_t> river_indices;

    ShaderProperty u_time;
    ShaderProperty u_zoom;
    ShaderProperty u_min_temp_c;
    ShaderProperty u_max_temp_c;
    ShaderProperty u_world_width;

    const Region* hoveredRegion = nullptr;
    int hoveredX = -1;
    int hoveredY = -1;

    bool debugHighlight = true;

    uint64_t lastRebuildTime = 0;
    uint64_t builtRevision = 0;
    Rect builtViewport{};
};
