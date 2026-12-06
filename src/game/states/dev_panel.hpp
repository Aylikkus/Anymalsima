#pragma once

#include <memory>

#include "render/idev_panel.hpp"

class GameplayState;
struct SDL_Window;

// DEV_BUILD in-world developer panel. Dear ImGui types stay in the
// implementation; the rest of the game only sees IDevPanel.
class DevPanel final : public IDevPanel {
   public:
    DevPanel(GameplayState& owner, SDL_Window* window);
    ~DevPanel() override;

    bool processEvent(const SDL_Event& event) override;
    bool isOpen() const override { return open; }
    bool isPinned() const override { return pinned; }
    bool ownsKeyboard() const override;
    void setOpen(bool value) override;
    void newFrame() override;
    void build() override;
    void render() override;
    void focusLost() override;

   private:
    void setPinned(bool value);
    // True while the pointer is over the last built panel rectangle.
    bool pointOverPanel(float x, float y) const;
    // True when a pinned panel should take a click at (x, y): the event
    // landed on the panel, or a popup or active widget is waiting for the
    // click to finish.
    bool pinnedOwnsClickAt(float x, float y) const;
    // True when a pinned panel should take a wheel event at (x, y). An active
    // text field does not take wheel input away from the game.
    bool pinnedOwnsWheelAt(float x, float y) const;
    // Feeds a pinned panel's pointer event to ImGui and returns whether the
    // game must not see it. Updates the per-button ownership masks.
    bool processPinnedPointer(const SDL_Event& event);
    // Forwards an event to the backend while tracking the buttons it sees.
    void feedImGuiEvent(const SDL_Event& event);
    // Sends button-up events for everything ImGui still holds down.
    void releaseImGuiButtons();
    // Drops queued input and cancels popups and text fields, so a panel that
    // is closed or pinned starts from a clean interaction state.
    void clearImGuiInput();
    void resetPointerOwnership();
    void buildPerformance();
    void buildInspect();
    void buildBuild();
    void buildItems();
    void buildTime();
    void buildWorldTools();

    struct Impl;
    GameplayState& owner;
    SDL_Window* window = nullptr;
    std::unique_ptr<Impl> impl;
    bool open = false;
    bool pinned = false;
    bool previousRelativeMouse = false;
};
