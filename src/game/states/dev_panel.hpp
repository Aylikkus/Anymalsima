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
    void setOpen(bool value) override;
    void newFrame() override;
    void build() override;
    void render() override;
    void focusLost() override;

   private:
    void setPinned(bool value);
    void buildPerformance();
    void buildInspect();
    void buildBuild();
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
