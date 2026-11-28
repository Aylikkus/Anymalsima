#pragma once

#include <cstdint>

struct ImDrawData;

namespace devui {

// Initializes the embedded adapter shader and uniforms. Requires bgfx to be
// initialized. Safe to call again after shutdown().
bool init();
// Releases the program, uniforms and every backend texture that Dear ImGui
// still owns. Must run while bgfx is alive.
void shutdown();
// Submits one Dear ImGui frame to `view`, a sequential view after the game
// UI. The caller owns ImGui::NewFrame()/Render().
void render(const ImDrawData* drawData, uint16_t view);

}  // namespace devui
