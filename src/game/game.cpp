#include "game.hpp"

#include "states/game_state.hpp"
#include "states/main_menu_state.hpp"

Game::Game(UIContext& context) { changeState<MainMenuState>(*this, context); }

void Game::handleInput(const InputEvent& e, UIContext& context, float dt) {
    if (currentState) currentState->handleInput(*this, e, context, dt);
}

void Game::update(float dt, UIContext& context) {
    if (currentState) currentState->update(*this, dt);
}

void Game::render(RenderTarget& target, UIContext& context) {
    if (currentState) currentState->render(target, context);
}

IDevPanel* Game::devPanel() {
    return currentState ? currentState->devPanel() : nullptr;
}

void Game::clearHeldInput() {
    if (currentState) currentState->clearHeldInput();
}

void Game::frameEnd() {
    if (switchState) {
        currentState = std::move(nextState);
        switchState = false;
    }
}

void Game::close() {
    currentState.reset();
    nextState.reset();
}

Game::~Game() { close(); }
