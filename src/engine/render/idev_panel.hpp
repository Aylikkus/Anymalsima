#pragma once

#include <SDL3/SDL_events.h>

// The developer panel's non-ImGui contract. The platform forwards raw SDL
// events here before they are translated into InputEvents; the app drives one
// ImGui frame through these calls. Dear ImGui types stay in the panel and
// adapter translation units.
class IDevPanel {
   public:
    virtual ~IDevPanel() = default;

    // True when the panel consumed the event and the game must not see it.
    // Quit, window close and resize events always return false so the platform
    // keeps handling them.
    virtual bool processEvent(const SDL_Event& event) = 0;
    virtual bool isOpen() const = 0;
    // A pinned panel stays visible but lets the game keep input that does not
    // land on it. Pointer events over the panel, and keys while one of its
    // text fields is active, still go to the panel.
    virtual bool isPinned() const = 0;
    // True when the panel expects keyboard events. This is true while it is
    // open and unpinned, and while a pinned panel edits a text field. The
    // platform uses it to stop synthesizing held keys for the game.
    virtual bool ownsKeyboard() const = 0;
    virtual void setOpen(bool open) = 0;
    virtual void newFrame() = 0;
    virtual void build() = 0;
    virtual void render() = 0;
    virtual void focusLost() = 0;
};
