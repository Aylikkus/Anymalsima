#pragma once
#include <chrono>
#include <future>
#include <memory>

#include "composite/dropdown.hpp"
#include "composite/text_button.hpp"
#include "core/measurement.hpp"
#include "game.hpp"
#include "game_state.hpp"
#include "main_menu_state.hpp"
#include "ui_manager.hpp"
#include "widgets/base_widget.hpp"
#include "widgets/button.hpp"
#include "widgets/scroll_bar.hpp"
#include "widgets/scroll_container.hpp"
#include "widgets/slider.hpp"
#include "widgets/text.hpp"
#include "widgets/text_box.hpp"
#include "world/generation/world_generation_task.hpp"
#include "world/save/save_catalog.hpp"
#include "world_entry.hpp"

class WorldPreview;

class CreateWorldState : public IGameState {
   public:
    CreateWorldState(Game& game, UIContext& context);

    virtual void handleInput(Game& game, const InputEvent& e,
                             UIContext& context, float dt) override;
    virtual void update(Game& game, float dt) override;
    virtual void render(RenderTarget& target, UIContext& context) override;

   private:
    struct PreparedWorld {
        SaveSlot slot;
        WorldEntry entry;
    };
    UIContext& context;
    TextButton* chooseButton = nullptr;
    TextButton* backButton = nullptr;
    TextButton* generateButton = nullptr;
    Slider* widthSlider = nullptr;
    Slider* heightSlider = nullptr;
    TextBox* seedBox = nullptr;
    Text* currentSeed = nullptr;
    Text* widthLabel = nullptr;
    Text* heightLabel = nullptr;
    Text* projectionLabel = nullptr;
    Dropdown<WorldShape>* shapeDropdown = nullptr;
    WorldPreview* worldPreview = nullptr;
    // The preview's regional worker borrows this world. Declare it before the
    // UI manager so the widgets (and that worker) are destroyed first.
    std::shared_ptr<World> world;
    std::unique_ptr<UIManager> ui_manager;
    Text* status = nullptr;
    WorldGenTask world_gen;

    bool generating = false;
    std::shared_ptr<anym::measure::Trace> runTrace;
    bool firstReliefMarked = false;
    // Width and height thumb values are coupled: the axis last touched is the
    // one whose value drives the other. Programmatic slider updates must not
    // re-enter the snapping handler.
    bool syncingDimensions = false;
    bool dimensionsWidthActive = true;
    // One settings model for both shapes. The selector at the top of the
    // panel changes this value for the next run.
    WorldShape worldShape = WorldShape::Torus;
    std::chrono::steady_clock::time_point chooseStart{};
    // Destroy the future before the preview world it borrows.
    std::future<PreparedWorld> entering;

    void onDimensionEdited(bool widthActive);
    void onShapeChanged(WorldShape shape);
    void setDimensionValues(int width, int height);
    void updateDimensionLabels();
    void updateProjectionLabel();
    void refreshActions();
};
