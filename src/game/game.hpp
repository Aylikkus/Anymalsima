#pragma once
#include <core/input_system.hpp>
#include <memory>

#include "render/idev_panel.hpp"
#include "render/render_target.hpp"
#include "render/ui_context.hpp"

class IGameState;

class Game {
   public:
    Game(UIContext& context);
    ~Game();
    void handleInput(const InputEvent& e, UIContext& context, float dt);
    void update(float dt, UIContext& context);
    template <typename T, typename... Args>
    void changeState(Args&&... args);
    void render(RenderTarget& target, UIContext& context);
    void close();
    void frameEnd();

    // DEV_BUILD integration: the active gameplay panel, if any.
    IDevPanel* devPanel();
    void clearHeldInput();

   private:
    std::unique_ptr<IGameState> currentState;
    std::unique_ptr<IGameState> nextState;
    bool switchState = false;
};

template <typename T, typename... Args>
void Game::changeState(Args&&... args) {
    if (currentState) {
        nextState = std::make_unique<T>(std::forward<Args>(args)...);
        switchState = true;
    } else {
        currentState = std::make_unique<T>(std::forward<Args>(args)...);
    }
}
