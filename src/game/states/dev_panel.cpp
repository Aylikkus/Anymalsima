#include "dev_panel.hpp"

#include <SDL3/SDL.h>
#include <fmt/format.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gameplay_state.hpp"
#include "imgui_bgfx.hpp"
#include "items/block.hpp"
#include "render/render_views.hpp"
#include "world/climate/local_time.hpp"
#include "world/climate/world_calendar.hpp"
#include "world/climate/world_climate.hpp"
#include "world/editing/terrain_edits.hpp"
#include "world/flora/flora_simulation.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/placeables/item_presentation.hpp"
#include "world/placeables/world_items.hpp"
#include "world/voxels/tile_shape.hpp"
#include "world/weather/weather_history.hpp"
#include "world/weather/world_weather.hpp"

namespace {

constexpr const char* ShapeNames[] = {"Cube", "Slab",  "Ramp",
                                      "Wall", "Layer", "Ramp infill"};
constexpr const char* FacingNames[] = {"+Z", "+X", "-Z", "-X"};
constexpr const char* RampFormNames[] = {"Straight", "Outer corner",
                                         "Inner corner"};
constexpr const char* SiteNames[] = {"START", "NORTH POLE", "EQUATOR",
                                     "SOUTH POLE", "X SEAM"};
constexpr int WallThickness[] = {10, 25, 50, 75};
constexpr int LayerSizes[] = {5, 10, 25, 50, 75, 100};

std::string shapeDescription(TileShape shape) {
    const auto profile = shape.profile();
    const char* facing = FacingNames[unsigned(shape.facing()) & 3];
    if (profile == TileShapeProfile::Cube) return "Cube";
    if (profile == TileShapeProfile::Slab) return "Slab";
    if (profile >= TileShapeProfile::Wall10 &&
        profile <= TileShapeProfile::Wall75) {
        const int thickness =
            WallThickness[int(profile) - int(TileShapeProfile::Wall10)];
        return fmt::format("Wall, {} cm, {}", thickness, facing);
    }
    if (profile == TileShapeProfile::DiagonalRamp)
        return fmt::format("Corner ramp, {}", facing);
    static constexpr TileShapeProfile RampProfiles[][6] = {
        {TileShapeProfile::Ramp, TileShapeProfile::RampHalfLow,
         TileShapeProfile::RampHalfHigh, TileShapeProfile::RampThirdLow,
         TileShapeProfile::RampThirdMiddle, TileShapeProfile::RampThirdHigh},
        {TileShapeProfile::OuterCorner, TileShapeProfile::OuterHalfLow,
         TileShapeProfile::OuterHalfHigh, TileShapeProfile::OuterThirdLow,
         TileShapeProfile::OuterThirdMiddle, TileShapeProfile::OuterThirdHigh},
        {TileShapeProfile::InnerCorner, TileShapeProfile::InnerHalfLow,
         TileShapeProfile::InnerHalfHigh, TileShapeProfile::InnerThirdLow,
         TileShapeProfile::InnerThirdMiddle, TileShapeProfile::InnerThirdHigh},
    };
    for (unsigned form = 0; form < 3; ++form) {
        unsigned index = 0;
        for (unsigned run = 1; run <= 3; ++run)
            for (unsigned segment = 1; segment <= run; ++segment, ++index)
                if (RampProfiles[form][index] == profile)
                    return fmt::format("{} ramp, {} m, piece {}, {}",
                                       RampFormNames[form], run, segment,
                                       facing);
    }
    return fmt::format("Profile {} code {}", unsigned(profile),
                       unsigned(shape.code()));
}

std::string pieceStatus(CellPieceEdit status) {
    switch (status) {
        case CellPieceEdit::Applied:
            return "Ready";
        case CellPieceEdit::Overlap:
            return "Pieces overlap";
        case CellPieceEdit::Blocked:
            return "Blocked by a plant";
        case CellPieceEdit::NotLoaded:
            return "Tile unavailable";
        case CellPieceEdit::Stale:
            return "Tile changed";
        case CellPieceEdit::TooMany:
            return "Piece limit reached";
        case CellPieceEdit::Invalid:
            return "Invalid piece or tile";
    }
    return "Unknown";
}

std::string blockLabel(const IAssets* assets, uint8_t id) {
    if (!assets) return fmt::format("block {}", unsigned(id));
    const auto& blocks = assets->getStorage<Block>();
    if (id == 0 || id > blocks.items.size())
        return fmt::format("block {}", unsigned(id));
    const auto& name = blocks.get(id).name;
    return name.starts_with("blocks.") ? name.substr(7) : name;
}

std::string memoryLabel(size_t bytes) {
    if (bytes >= 1024ull * 1024ull)
        return fmt::format("{:.1f} MiB", double(bytes) / (1024.0 * 1024.0));
    return fmt::format("{:.1f} KiB", double(bytes) / 1024.0);
}

size_t residentProcessBytes() {
#ifdef __linux__
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (!line.starts_with("VmRSS:")) continue;
        const auto first = line.find_first_of("0123456789");
        if (first == std::string::npos) break;
        return size_t(std::strtoull(line.c_str() + first, nullptr, 10)) * 1024;
    }
#endif
    return 0;
}

bool envEnabled(const char* name) {
    const char* value = std::getenv(name);
    return value && std::string_view(value) == "1";
}

bool isPointerEvent(const SDL_Event& event) {
    return event.type == SDL_EVENT_MOUSE_MOTION ||
           event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
           event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
           event.type == SDL_EVENT_MOUSE_WHEEL;
}

bool isKeyboardEvent(const SDL_Event& event) {
    return event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP ||
           event.type == SDL_EVENT_TEXT_INPUT;
}

uint32_t buttonBit(uint8_t button) {
    return button >= 1 && button <= 32 ? uint32_t(1) << (button - 1) : 0;
}

std::pair<float, float> pointerPosition(const SDL_Event& event) {
    switch (event.type) {
        case SDL_EVENT_MOUSE_MOTION:
            return {event.motion.x, event.motion.y};
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            return {event.button.x, event.button.y};
        case SDL_EVENT_MOUSE_WHEEL:
            return {event.wheel.mouse_x, event.wheel.mouse_y};
        default:
            return {0.f, 0.f};
    }
}

const char* toolLabel(int tool) {
    switch (tool) {
        case 0:
            return "none";
        case 1:
            return "place piece";
        case 2:
            return "remove piece";
        case 3:
            return "place light";
        case 4:
            return "harvest";
        case 5:
            return "plant tree";
        case 6:
            return "cut grass";
        case 7:
            return "uproot grass";
        case 8:
            return "sow grass";
    }
    return "unknown";
}

}  // namespace

struct DevPanel::Impl {
    std::array<float, 240> frameTimes{};
    int frameCursor = 0;
    double jumpAmount = 1.0;
    int jumpUnit = 0;  // 0 = game hours, 1 = game days
    double speed = 1.0;
    std::string feedback;
    ImGuiTextFilter itemFilter;

    // Rectangle of the last built window, in ImGui/window pixels. Pointer
    // events over it belong to a pinned panel.
    ImVec2 panelPos{};
    ImVec2 panelSize{};
    bool panelRectValid = false;
    // Mouse buttons whose press went to the panel and whose release must also
    // stay there, even outside the window while dragging.
    uint32_t panelButtons = 0;
    // Mouse buttons the game is currently holding. Motion keeps flowing to the
    // game so camera drags that started in the world survive crossing the
    // panel.
    uint32_t gameButtons = 0;
    // Mouse buttons the SDL backend currently believes are down. Ownership
    // changes release these so ImGui cannot keep an OS mouse capture or a
    // stale drag.
    uint32_t imguiButtons = 0;
};

DevPanel::DevPanel(GameplayState& owner, SDL_Window* window)
    : owner(owner), window(window), impl(std::make_unique<Impl>()) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // Do not scatter imgui.ini beside the executable or into saves/.
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().WindowRounding = 4.0f;
    ImGui_ImplSDL3_InitForOther(window);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures |
                       ImGuiBackendFlags_RendererHasVtxOffset;
    devui::init();
}

DevPanel::~DevPanel() {
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplSDL3_Shutdown();
        devui::shutdown();
        ImGui::DestroyContext();
    }
}

bool DevPanel::processEvent(const SDL_Event& event) {
    const bool windowEvent = event.type == SDL_EVENT_QUIT ||
                             event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                             event.type == SDL_EVENT_WINDOW_RESIZED ||
                             event.type == SDL_EVENT_WINDOW_FOCUS_LOST;

    const bool pointerEvent = isPointerEvent(event);
    const bool keyboardEvent = isKeyboardEvent(event);
    bool consumed = false;

    if (!open) {
        // Only F3, handled below, can reopen the panel.
    } else if (!pinned) {
        // Unpinned, the panel owns the whole session, including events outside
        // its window.
        feedImGuiEvent(event);
    } else if (!pointerEvent && !keyboardEvent) {
        // Focus and mouse enter/leave keep ImGui's own state coherent even
        // while the game owns the pointer.
        feedImGuiEvent(event);
    } else if (pointerEvent) {
        consumed = processPinnedPointer(event);
    } else if (ownsKeyboard()) {
        // A pinned panel only takes keys while one of its text fields is
        // active, so gameplay hotkeys stay with the game otherwise.
        feedImGuiEvent(event);
        consumed = true;
    }

    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        resetPointerOwnership();
        owner.clearHeldInput();
        return false;
    }
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
        if (event.key.scancode == SDL_SCANCODE_F3) {
            setOpen(!open);
            return true;
        }
        if (open && event.key.scancode == SDL_SCANCODE_F4) {
            setPinned(!pinned);
            return true;
        }
    }
    if (!open) return false;
    if (pinned) return consumed;
    return !windowEvent;
}

bool DevPanel::ownsKeyboard() const {
    if (!open) return false;
    if (!pinned) return true;
    return ImGui::GetIO().WantTextInput;
}

bool DevPanel::pointOverPanel(float x, float y) const {
    if (!impl->panelRectValid) return false;
    return x >= impl->panelPos.x && x <= impl->panelPos.x + impl->panelSize.x &&
           y >= impl->panelPos.y && y <= impl->panelPos.y + impl->panelSize.y;
}

bool DevPanel::pinnedOwnsClickAt(float x, float y) const {
    // An open combo popup or an active widget (a slider drag, a focused text
    // field) owns the click that dismisses it, even outside the window.
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) return true;
    if (ImGui::IsAnyItemActive()) return true;
    return pointOverPanel(x, y);
}

bool DevPanel::pinnedOwnsWheelAt(float x, float y) const {
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) return true;
    return pointOverPanel(x, y);
}

bool DevPanel::processPinnedPointer(const SDL_Event& event) {
    const auto [x, y] = pointerPosition(event);
    switch (event.type) {
        case SDL_EVENT_MOUSE_MOTION:
            // Hover tracking must stay current even while the game owns the
            // pointer, or the first click after pinning can miss the panel.
            feedImGuiEvent(event);
            if (impl->panelButtons != 0) return true;
            return impl->gameButtons == 0 && pointOverPanel(x, y);

        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            const uint32_t bit = buttonBit(event.button.button);
            if (impl->panelButtons != 0 || pinnedOwnsClickAt(x, y)) {
                ImGui::GetIO().AddMousePosEvent(x, y);
                feedImGuiEvent(event);
                impl->panelButtons |= bit;
                return true;
            }
            impl->gameButtons |= bit;
            return false;
        }

        case SDL_EVENT_MOUSE_BUTTON_UP: {
            const uint32_t bit = buttonBit(event.button.button);
            if (impl->panelButtons & bit) {
                impl->panelButtons &= ~bit;
                ImGui::GetIO().AddMousePosEvent(x, y);
                feedImGuiEvent(event);
                return true;
            }
            impl->gameButtons &= ~bit;
            return false;
        }

        case SDL_EVENT_MOUSE_WHEEL:
            if (impl->panelButtons != 0 || pinnedOwnsWheelAt(x, y)) {
                ImGui::GetIO().AddMousePosEvent(x, y);
                feedImGuiEvent(event);
                return true;
            }
            return false;

        default:
            return false;
    }
}

void DevPanel::feedImGuiEvent(const SDL_Event& event) {
    if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
        impl->imguiButtons |= buttonBit(event.button.button);
    else if (event.type == SDL_EVENT_MOUSE_BUTTON_UP)
        impl->imguiButtons &= ~buttonBit(event.button.button);
    ImGui_ImplSDL3_ProcessEvent(&event);
}

void DevPanel::releaseImGuiButtons() {
    if (!window || impl->imguiButtons == 0) return;
    const SDL_WindowID windowID = SDL_GetWindowID(window);
    for (uint8_t button = 1; button <= 32; ++button) {
        if (!(impl->imguiButtons & buttonBit(button))) continue;
        SDL_Event release{};
        release.type = SDL_EVENT_MOUSE_BUTTON_UP;
        release.button.windowID = windowID;
        release.button.button = button;
        ImGui_ImplSDL3_ProcessEvent(&release);
    }
    impl->imguiButtons = 0;
}

void DevPanel::clearImGuiInput() {
    ImGuiIO& io = ImGui::GetIO();
    io.ClearEventsQueue();
    io.ClearInputKeys();
    io.ClearInputMouse();
    // Cancel an open combo popup, slider drag or focused text field. The
    // events are processed at the next ImGui frame.
    io.AddKeyEvent(ImGuiKey_Escape, true);
    io.AddKeyEvent(ImGuiKey_Escape, false);
}

void DevPanel::resetPointerOwnership() {
    releaseImGuiButtons();
    impl->panelButtons = 0;
    impl->gameButtons = 0;
}

void DevPanel::setOpen(bool value) {
    if (open == value) return;
    if (!value) setPinned(false);
    open = value;
    resetPointerOwnership();
    impl->panelRectValid = false;
    if (open) {
        previousRelativeMouse =
            window && SDL_GetWindowRelativeMouseMode(window);
        if (window) SDL_SetWindowRelativeMouseMode(window, false);
        SDL_ShowCursor();
        owner.onDevPanelOpen();
    } else {
        if (window)
            SDL_SetWindowRelativeMouseMode(window, previousRelativeMouse);
        clearImGuiInput();
        owner.onDevPanelClose();
    }
}

void DevPanel::setPinned(bool value) {
    if (pinned == value) return;
    pinned = value;
    resetPointerOwnership();
    if (pinned) {
        // Hand the panel's remaining interaction state back: no held button
        // or key, popup or text field may survive into play.
        clearImGuiInput();
    }
    // Never carry a camera drag or walk input across the ownership change.
    owner.onDevPanelPin(pinned);
}

void DevPanel::focusLost() {
    resetPointerOwnership();
    owner.clearHeldInput();
}

void DevPanel::newFrame() {
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    build();
}

void DevPanel::render() {
    // The caller only invokes this for a frame that newFrame() started. A
    // close button may have set `open` false during build(), so finish the
    // frame even when the panel is closing.
    ImGui::Render();
    devui::render(ImGui::GetDrawData(), RenderViews::Dev);
}

void DevPanel::build() {
    if (!open) {
        impl->panelRectValid = false;
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    impl->frameTimes[impl->frameCursor] = io.DeltaTime * 1000.0f;
    impl->frameCursor = (impl->frameCursor + 1) % impl->frameTimes.size();

    ImGui::SetNextWindowPos(ImVec2(32, 32), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(640, 700), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(460, 360),
                                        ImVec2(FLT_MAX, FLT_MAX));
    const bool visible = ImGui::Begin("Developer panel");
    impl->panelPos = ImGui::GetWindowPos();
    impl->panelSize = ImGui::GetWindowSize();
    impl->panelRectValid = true;
    if (!visible) {
        ImGui::End();
        return;
    }
    if (pinned) {
        ImGui::TextDisabled("Pinned: game input stays active.");
        ImGui::TextDisabled(
            "Point here to use the panel. F4 unpins, F3 closes.");
    } else {
        if (ImGui::Button("Pin panel (F4)")) setPinned(true);
        ImGui::SameLine();
        ImGui::TextDisabled("Panel input never edits the world. F3 closes.");
    }
    ImGui::Separator();

    ImGui::Checkbox("Night vision", &owner.nightVision);
    // While pinned, only pointer input that lands on the panel reaches these
    // controls; keys reach them while a text field is active.
    if (ImGui::BeginTabBar("##dev-tabs")) {
        if (ImGui::BeginTabItem("Performance")) {
            buildPerformance();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Inspect")) {
            buildInspect();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Build")) {
            buildBuild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Items")) {
            buildItems();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Time & environment")) {
            buildTime();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("World tools")) {
            buildWorldTools();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    if (!impl->feedback.empty()) {
        ImGui::Separator();
        ImGui::TextWrapped("%s", impl->feedback.c_str());
    }
    if (!owner.lastBuildAction.empty())
        ImGui::TextWrapped("Last action: %s", owner.lastBuildAction.c_str());
    ImGui::End();
}

void DevPanel::buildPerformance() {
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::Text("Frame time: %.2f ms", io.DeltaTime * 1000.0f);
    ImGui::Text("FPS: %.1f (platform %.1f)", io.Framerate,
                owner.uiContext && owner.uiContext->platform
                    ? owner.uiContext->platform->getFps()
                    : 0.0);
    ImGui::PlotLines("Recent frame time (ms)", impl->frameTimes.data(),
                     int(impl->frameTimes.size()), impl->frameCursor, nullptr,
                     0.0f, 100.0f, ImVec2(0, 70));

    ImGui::SeparatorText("Chunks and meshing");
    ImGui::Text("Loaded mesh chunks: %zu", owner.chunkManager->meshedCount());
    ImGui::Text("Generation: %zu queued, %zu in flight",
                owner.chunkManager->pendingGeneration(),
                owner.chunkManager->generationInFlight());
    ImGui::Text("Meshing: %zu in flight", owner.chunkManager->meshInFlight());
    ImGui::Text("Tree sets: %zu building, %zu waiting",
                owner.chunkManager->treeJobsInFlight(),
                owner.chunkManager->pendingTreeSets());

    ImGui::SeparatorText("Lighting");
    ImGui::Text("Sunlight sweeps: %zu in flight",
                owner.sunLight ? owner.sunLight->inFlightCount() : 0);
    ImGui::Text("Block-light jobs: %zu in flight",
                owner.blockLight ? owner.blockLight->inFlightCount() : 0);
    ImGui::Text("Light volumes: %zu pages, %zu slots",
                owner.lightVolumes ? owner.lightVolumes->pageCount() : 0,
                owner.lightVolumes ? owner.lightVolumes->slotCount() : 0);
    ImGui::Text("Far lights: %d active, %d shadowed, %d glare",
                owner.lightRenderer ? owner.lightRenderer->lightCount() : 0,
                owner.lightRenderer ? owner.lightRenderer->shadowedCount() : 0,
                owner.lightRenderer ? owner.lightRenderer->glareCount() : 0);

    ImGui::SeparatorText("LOD and memory");
    ImGui::Text(
        "LOD: %zu patches, %zu jobs, %zu terrain / %zu structure pending",
        owner.terrainLod->patchCount(), owner.terrainLod->jobCount(),
        owner.terrainLod->terrainBacklog(),
        owner.terrainLod->structureBacklog());
    ImGui::Text("LOD resident: %s, uploaded: %s",
                memoryLabel(owner.terrainLod->residentBytes()).c_str(),
                memoryLabel(owner.terrainLod->uploadedBytes()).c_str());
    ImGui::Text("Edited columns: %zu, structure slabs: %zu",
                owner.edits->size(), owner.terrainLod->structureCount());
    ImGui::Text("Process resident memory: %s",
                memoryLabel(residentProcessBytes()).c_str());
    if (owner.measureSnow) {
        ImGui::SeparatorText("Measured snow work");
        ImGui::Text(
            "Replay %.2f ms, projection %.2f ms, LOD %.2f ms, chunks %.2f ms",
            owner.snowWork.replayMs, owner.snowWork.projectionMs,
            owner.snowWork.lodMs, owner.snowWork.chunkMs);
        ImGui::Text(
            "Water %.2f ms, flora %.2f ms, trees %.2f ms, season %.2f ms",
            owner.snowWork.waterMs, owner.snowWork.floraMs,
            owner.snowWork.treeMs, owner.snowWork.seasonMs);
    }
}

void DevPanel::buildInspect() {
    const auto& camera = owner.camera;
    const auto eye = camera.eye();
    ImGui::Text("Camera eye: [%.3f, %.3f, %.3f]", eye.x, eye.y, eye.z);
    ImGui::Text("Camera target: [%.3f, %.3f, %.3f]  yaw %.3f  pitch %.3f",
                camera.position.x, camera.position.y, camera.position.z,
                camera.yaw, camera.pitch);
    ImGui::Text("Region: [%u, %u]  focus [%u, %u]",
                unsigned(camera.position.x) / WorldWrap::RegionSize,
                unsigned(camera.position.z) / WorldWrap::RegionSize,
                owner.focusRegion ? owner.focusRegion->x : 0,
                owner.focusRegion ? owner.focusRegion->y : 0);
    if (owner.probe)
        ImGui::Text("Mode: %s  orbit distance %.1f",
                    owner.probe->grounded() ? "walking" : "falling",
                    owner.orbitDistance);
    else
        ImGui::Text("Mode: orbit  distance %.1f", camera.distance);
    if (owner.devPanelOpen)
        ImGui::TextDisabled(
            "The world target is retained while the pointer is over the "
            "panel.");

    ImGui::SeparatorText("Pointed-at world target");
    if (!owner.inspectTarget) {
        ImGui::TextUnformatted(
            "No loaded tile. Point at the world, then open the panel.");
        return;
    }
    const auto& hit = *owner.inspectTarget;
    ImGui::Text("Tile: [%d, %d, %d]  hit distance %.2f m", hit.tx, hit.ty,
                hit.tz, hit.distance);
    const std::string blockName =
        hit.tile.block_id
            ? blockLabel(owner.uiContext->assets, hit.tile.block_id)
            : (hit.tile.isLiquid() ? std::string("Liquid")
                                   : std::string("Air"));
    ImGui::Text("Block: %s (id %u), piece %u", blockName.c_str(),
                unsigned(hit.tile.block_id), unsigned(hit.pieceId));
    const TilePos support{hit.tx, hit.ty, hit.tz};
    if (const auto q = owner.chunkManager->soilQualityAt(support)) {
        const auto t = owner.chunkManager->topology()
                           .canonicalTile(hit.tx, hit.tz)
                           .canonical;
        const bool assigned = owner.edits->snapshot()
                                  ->soilAt({int(t.x), hit.ty, int(t.z)})
                                  .has_value();
        ImGui::Text("Soil quality: %d%% (%s)   Growth: %.2fx", *q,
                    assigned ? "placed or modified" : "natural",
                    soil_quality::growthRate(*q));
    } else {
        ImGui::TextDisabled("Soil quality: N/A");
    }
    ImGui::Text("Shape: code %u, %s", unsigned(hit.shape.code()),
                shapeDescription(hit.shape).c_str());
    ImGui::Text("Light: sun %u, artificial %u, liquid %u",
                unsigned(hit.tile.lightLevel.sun_exposure),
                unsigned(hit.tile.lightLevel.artificial_light),
                unsigned(hit.tile.liquid));
    const auto [dx, dy, dz] = hit.placementOffset;
    const int airY = hit.ty + dy;
    const auto top = owner.skyMap->top(hit.tx + dx, hit.tz + dz);
    const auto sky = owner.skyMap->directSky(hit.tx + dx, airY, hit.tz + dz);
    const std::string topLabel =
        top ? (*top == sky::None ? std::string("none") : std::to_string(*top))
            : std::string("-");
    const std::string skyLabel =
        sky ? std::to_string(int(*sky)) : std::string("-");
    ImGui::Text("Sky height top: %s, direct sky: %s", topLabel.c_str(),
                skyLabel.c_str());

    ImGui::SeparatorText("Flora and trees");
    const auto plants =
        owner.floraSim->plantsAt({hit.tx, hit.ty, hit.tz}, owner.clock.days());
    if (plants.empty()) ImGui::TextUnformatted("No plants at this tile.");
    for (const auto& info : plants) {
        const char* stage = "seed";
        if (info.state.alive) {
            static constexpr const char* StageNames[] = {
                "seedling",  "young",    "mature",
                "flowering", "fruiting", "withering"};
            stage = StageNames[int(info.state.stage)];
        }
        ImGui::Text(
            "%s: %s %d%%, age %d d%s", info.species->name.c_str(), stage,
            int(info.state.progress * 100),
            int(owner.clock.days() - info.plant.birthDay),
            info.plant.flags & FloraInstance::Harvested ? ", harvested" : "");
    }
    if (!owner.lastHarvest.empty())
        ImGui::TextUnformatted(("Harvest: " + owner.lastHarvest).c_str());
    const auto tree =
        owner.treeSim->describe({hit.tx, hit.ty, hit.tz}, owner.clock.days());
    ImGui::TextWrapped("%s", tree.empty() ? "No tree here." : tree.c_str());
    if (!owner.lastTreeAction.empty())
        ImGui::TextUnformatted(owner.lastTreeAction.c_str());

    ImGui::SeparatorText("Weather and climate");
    const auto date = world_calendar::fromDays(owner.clock.days());
    const auto weather = owner.weatherAt(
        {float(hit.tx) + .5f, float(hit.ty) + .5f, float(hit.tz) + .5f});
    const auto climate = world_climate::at(
        *owner.world, double(hit.tx) + .5, double(hit.tz) + .5,
        owner.clock.days(), double(hit.ty) + .5);
    const auto local =
        world_time::at(owner.world->topology(), owner.clock.days(),
                       double(hit.tx) + .5, double(hit.tz) + .5);
    const double localHours = local.timeOfDay * 24.0;
    ImGui::Text("D%d/M%d/Y%lld  local %02d:%02d", date.day, date.month,
                static_cast<long long>(date.year), int(localHours),
                int((localHours - int(localHours)) * 60.0));
    ImGui::Text("%.1f C (baseline %.1f, weather %+.1f)", weather.temperatureC,
                climate.temperatureC, weather.temperatureOffsetC);
    ImGui::Text("%s, cloud %.0f%%, precipitation %.1f mm/h, wind %.1f m/s",
                world_weather::conditionName(weather.condition),
                weather.cloudCover * 100.f, weather.precipitationRate,
                weather.windSpeed);
    if (owner.thermalQuery) {
        const auto local = owner.thermalQuery->at(
            {double(hit.tx) + .5 + dx, double(hit.ty) + .5 + dy,
             double(hit.tz) + .5 + dz},
            owner.clock.days());
        ImGui::Text("Local temperature: %.1f C (ambient %.1f, sources %+.1f)",
                    local.temperatureC, local.ambientC, local.detailedC);
        if (local.indoors)
            ImGui::Text(
                "Room air %.1f C, wall %.1f C, %.1f m3, command %+.1f C",
                local.roomC, local.wallC, local.roomVolume, local.roomCommandC);
    }
}

void DevPanel::buildBuild() {
    const auto& blocks = owner.uiContext->assets->getStorage<Block>();
    ImGui::TextDisabled(
        "Arm a tool, then click the world. Pin with F4 to keep this panel "
        "visible.");
    ImGui::Text("Current tool: %s", toolLabel(int(owner.tool)));

    const std::string current =
        blockLabel(owner.uiContext->assets, owner.buildBlockId);
    if (ImGui::BeginCombo("Placeable block", current.c_str())) {
        for (const auto& block : blocks.items) {
            if (block.id == 0 || block.properties.natural_growth) continue;
            const bool selected = block.id == owner.buildBlockId;
            const auto name = blockLabel(owner.uiContext->assets, block.id);
            if (ImGui::Selectable(name.c_str(), selected))
                owner.buildBlockId = block.id;
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    int shape = int(owner.shapeKind);
    if (ImGui::Combo("Shape", &shape, ShapeNames, int(std::size(ShapeNames))))
        owner.shapeKind = GameplayState::ShapeKind(unsigned(shape));
    const bool infill = owner.shapeKind == GameplayState::ShapeKind::RampInfill;
    const bool ramp =
        infill || owner.shapeKind == GameplayState::ShapeKind::Ramp;
    const bool wall = owner.shapeKind == GameplayState::ShapeKind::Wall;
    const bool layer = owner.shapeKind == GameplayState::ShapeKind::Layer;

    if (ramp || wall) {
        int facing = int(owner.facing % 4);
        if (ImGui::Combo("Facing", &facing, FacingNames, 4))
            owner.facing = unsigned(facing);
    }
    if (wall) {
        int thickness = int(
            std::min<unsigned>(owner.thickness, std::size(WallThickness) - 1));
        if (ImGui::Combo("Thickness", &thickness,
                         "10 cm\0"
                         "25 cm\0"
                         "50 cm\0"
                         "75 cm\0"))
            owner.thickness = unsigned(thickness);
    }
    if (layer) {
        int thickness = int(std::min<unsigned>(owner.layerThickness,
                                               std::size(LayerSizes) - 1));
        if (ImGui::Combo("Layer thickness", &thickness,
                         "5 cm\0"
                         "10 cm\0"
                         "25 cm\0"
                         "50 cm\0"
                         "75 cm\0"
                         "100 cm\0"))
            owner.layerThickness = unsigned(thickness);
    }
    if (ramp) {
        int form = int(owner.rampForm % 3);
        if (ImGui::Combo("Ramp form", &form, RampFormNames, 3))
            owner.rampForm = unsigned(form);
        int run = int(owner.rampRun);
        if (ImGui::SliderInt("Run (m)", &run, 1, 3)) {
            owner.rampRun = unsigned(run);
            owner.rampSegment = std::min(owner.rampSegment, owner.rampRun);
        }
        int segment = int(std::max<unsigned>(1, owner.rampSegment));
        if (ImGui::SliderInt("Piece", &segment, 1, int(owner.rampRun)))
            owner.rampSegment = unsigned(segment);
    }
    if (infill) {
        int height = int(owner.infillHeight) * 5;
        if (ImGui::SliderInt("Fill height (cm)", &height, 5, 100)) {
            height = std::clamp(height / 5 * 5, 5, 100);
            owner.infillHeight = unsigned(height / 5);
        }
    }
    int elevation = int(owner.elevation) * 5;
    if (ImGui::SliderInt("Elevation (cm)", &elevation, 0, 95)) {
        elevation = std::clamp(elevation / 5 * 5, 0, 95);
        owner.elevation = unsigned(elevation / 5);
    }
    int target = owner.sameTile ? 1 : 0;
    if (ImGui::Combo("Target", &target, "Next tile\0This tile\0"))
        owner.sameTile = target == 1;

    ImGui::Separator();
    if (ImGui::Button("Arm place")) {
        owner.setTool(GameplayState::EditTool::Place);
        impl->feedback =
            "Place armed. Press F3 to close, then click the world.";
    }
    ImGui::SameLine();
    if (ImGui::Button("Arm remove")) {
        owner.setTool(GameplayState::EditTool::Remove);
        impl->feedback = "Remove armed. Press F3 to close, then click a piece.";
    }
    ImGui::SameLine();
    if (ImGui::Button("Arm light")) {
        if (owner.testLightId) {
            owner.setTool(GameplayState::EditTool::PlaceLight);
            impl->feedback =
                "Light placement armed. Press F3 to close, then click the "
                "world.";
        } else {
            impl->feedback = "blocks.test_light is not loaded.";
        }
    }
    ImGui::SameLine();
    if (owner.tool != GameplayState::EditTool::None &&
        ImGui::Button("Disarm")) {
        owner.setTool(GameplayState::EditTool::None);
        impl->feedback = "All tools disarmed.";
    }
    if (ImGui::Button("Close panel (F3)")) setOpen(false);

    ImGui::SeparatorText("Preview");
    if (owner.tool != GameplayState::EditTool::Place) {
        ImGui::TextUnformatted("Arm place to preview the selected piece.");
    } else if (!owner.placementPreview) {
        ImGui::TextUnformatted(
            "No placement target. Close the panel and point at a tile.");
    } else {
        const auto& preview = *owner.placementPreview;
        ImGui::Text("Target: [%d, %d, %d]", preview.pos.x, preview.pos.y,
                    preview.pos.z);
        ImGui::Text(
            "Piece: %s, %s",
            blockLabel(owner.uiContext->assets, preview.piece.blockId).c_str(),
            shapeDescription(preview.piece.shape).c_str());
        ImGui::Text("Status: %s", pieceStatus(preview.status).c_str());
    }
}

void DevPanel::buildItems() {
    using Tool = GameplayState::EditTool;
    auto& items = *owner.worldItems;
    auto& selected = owner.buildItemKey;
    if (selected.empty()) {
        for (const auto& item : items.definitions.items()) {
            if (item.valid && items.definitions.model(item.key)) {
                selected = item.key;
                break;
            }
        }
    }

    impl->itemFilter.Draw("Filter items");
    if (ImGui::BeginChild("Item palette", {0, 220}, ImGuiChildFlags_Borders)) {
        for (const auto& item : items.definitions.items()) {
            const auto model = items.definitions.modelRef(item.key);
            if (!model || !impl->itemFilter.PassFilter(item.key.c_str()))
                continue;
            ImGui::PushID(item.key.c_str());
            constexpr float Size = 36.f;
            // Resolve only rows in view. Leaving the tab pauses new requests.
            if (ImGui::IsRectVisible({Size, Size})) {
                const auto texture = owner.uiContext->renderer->itemIcon(
                    item.key, item.icon, model);
                if (bgfx::isValid(texture)) {
                    ImGui::Image(ImTextureRef(ImTextureID(texture.idx)),
                                 {Size, Size});
                } else {
                    const auto p = ImGui::GetCursorScreenPos();
                    ImGui::GetWindowDrawList()->AddRect(
                        p, {p.x + Size, p.y + Size},
                        ImGui::GetColorU32(ImGuiCol_Border));
                    ImGui::Dummy({Size, Size});
                }
            } else {
                ImGui::Dummy({Size, Size});
            }
            ImGui::SameLine();
            if (ImGui::Selectable(item.key.c_str(), selected == item.key, 0,
                                  {0, Size}))
                selected = item.key;
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    const auto* definition = items.definitions.find(selected);
    ImGui::BeginDisabled(!definition);
    if (ImGui::Button("Arm placement")) owner.setTool(Tool::PlaceItem);
    ImGui::SameLine();
    if (ImGui::Button("Show in hand")) owner.debugHeldItem = selected;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Clear hand")) owner.debugHeldItem.clear();
    if (ImGui::Button("Arm removal")) owner.setTool(Tool::RemoveItem);
    ImGui::SameLine();
    if (ImGui::Button("Disarm")) owner.setTool(Tool::None);

    if (definition && definition->placeable) {
        if (definition->placeable->mode ==
            anym::items::PlacementMode::Snapped) {
            int turns = (owner.itemTurnDegrees + 45) / 90 % 4;
            if (ImGui::SliderInt("Quarter turns", &turns, 0, 3))
                owner.itemTurnDegrees = turns * 90;
        } else {
            ImGui::SliderInt("Rotation", &owner.itemTurnDegrees, 0, 359, "%d°");
        }
    }
    ImGui::Checkbox("Use blueprint for construction items",
                    &owner.placeBlueprint);
    if (owner.tool == Tool::PlaceItem) {
        ImGui::TextWrapped("%s", owner.itemPreview
                                     ? (owner.itemPreview->valid
                                            ? "Ready to place"
                                            : owner.itemPreview->reason.c_str())
                                     : "Aim at a loaded surface");
    } else if (owner.tool == Tool::RemoveItem) {
        ImGui::TextUnformatted("Click a placed or loose item to remove it.");
    }
    if (!owner.lastBuildAction.empty())
        ImGui::TextWrapped("%s", owner.lastBuildAction.c_str());

    const auto& stats = owner.itemPresentation->stats();
    ImGui::Text("Item draws %zu   Shadow draws %zu", stats.draws,
                stats.shadowDraws);
    ImGui::Text("GPU model meshes %zu   Mesh memory %.1f KiB", stats.models,
                double(stats.meshBytes) / 1024);
    ImGui::Text("Load and import %.2f ms   Item submission %.3f ms",
                items.importMs, stats.submissionMs);
}

void DevPanel::buildTime() {
    const auto local =
        world_time::at(owner.world->topology(), owner.clock.days(),
                       owner.camera.position.x, owner.camera.position.z);
    const auto localDate = world_calendar::fromDays(local.days);
    const auto globalDate = world_calendar::fromDays(owner.clock.days());
    const double localHours = local.timeOfDay * 24.0;
    const double globalHours = owner.clock.timeOfDay() * 24.0;
    ImGui::Text("Local: Day %lld, month %d, year %lld",
                static_cast<long long>(localDate.elapsedDay + 1),
                localDate.month, static_cast<long long>(localDate.year));
    ImGui::Text("Local time %02d:%02d  (UTC%+.1f h)", int(localHours),
                int((localHours - int(localHours)) * 60.0), local.offsetHours);
    ImGui::Text("Global: Day %lld, month %d, year %lld  %02d:%02d",
                static_cast<long long>(globalDate.elapsedDay + 1),
                globalDate.month, static_cast<long long>(globalDate.year),
                int(globalHours), int((globalHours - int(globalHours)) * 60.0));
    ImGui::TextDisabled("Global %.6f game days", owner.clock.days());
    ImGui::TextDisabled("Local = global + longitude offset; jumps set global");
    ImGui::Text("Speed: x%.3f%s", owner.clock.speed(),
                owner.clock.speed() == 0.0 ? " (paused)" : "");
    ImGui::TextDisabled("Gameplay cap: x%.0f", WorldClock::MaxGameplaySpeed);

    impl->speed = owner.clock.speed();
    ImGui::SetNextItemWidth(160);
    if (ImGui::InputDouble("Speed multiplier", &impl->speed, .1, 1.0, "%.3f")) {
        if (std::isfinite(impl->speed) && impl->speed >= 0.0)
            owner.clock.setSpeed(impl->speed);
    }
    ImGui::SameLine();
    if (ImGui::Button("Pause")) owner.clock.setSpeed(0.0);
    ImGui::SameLine();
    if (ImGui::Button("Normal")) owner.clock.setSpeed(1.0);
    ImGui::SameLine();
    if (ImGui::Button("Max"))
        owner.clock.setSpeed(WorldClock::MaxGameplaySpeed);

    ImGui::SeparatorText("Time jump");
    ImGui::RadioButton("Game hours", &impl->jumpUnit, 0);
    ImGui::SameLine();
    ImGui::RadioButton("Game days", &impl->jumpUnit, 1);
    ImGui::SetNextItemWidth(160);
    ImGui::InputDouble("Duration", &impl->jumpAmount, .25, 1.0, "%.6f");
    if (ImGui::Button("Apply once")) {
        const double days =
            impl->jumpUnit == 0 ? impl->jumpAmount / 24.0 : impl->jumpAmount;
        const double target = owner.clock.days() + days;
        if (!std::isfinite(impl->jumpAmount) || impl->jumpAmount < 0.0 ||
            !std::isfinite(days) || !std::isfinite(target) ||
            target < owner.clock.days() ||
            target > std::numeric_limits<double>::max() / 2.0) {
            impl->feedback =
                "Time jump must be a finite, forward amount that stays "
                "representable.";
        } else {
            owner.skipWeatherTime(days);
            impl->feedback = fmt::format(
                "Advanced {:.6f} game days. Snow and ice catch up over the "
                "following frames.",
                days);
        }
    }
    ImGui::TextDisabled(
        "Large jumps are budgeted across frames by the weather catch-up path.");

    ImGui::SeparatorText("Environment");
    const auto weather = owner.weatherAt(owner.camera.position.toVec3());
    ImGui::Text("Weather: %s, cloud %.0f%%, precipitation %.1f mm/h",
                world_weather::conditionName(weather.condition),
                weather.cloudCover * 100.f, weather.precipitationRate);
    ImGui::Text("Temperature: %.1f C (offset %+.1f), snow fraction %.2f",
                weather.temperatureC, weather.temperatureOffsetC,
                weather.snowFraction);
    if (owner.thermalQuery) {
        const auto local = owner.thermalQuery->at(
            {double(owner.camera.position.x), double(owner.camera.position.y),
             double(owner.camera.position.z)},
            owner.clock.days());
        ImGui::Text("Local temperature: %.1f C (ambient %.1f, sources %+.1f)",
                    local.temperatureC, local.ambientC, local.detailedC);
        if (local.indoors)
            ImGui::Text("Room air: %.1f C, wall %.1f C, %.1f m3", local.roomC,
                        local.wallC, local.roomVolume);
    }
    ImGui::Text("Snow: %.1f cm3 stored, %.1f cm3 pending, %.3f cm3 meltwater",
                double(owner.snowSettlement->storedVolume()),
                double(owner.snowSettlement->pendingVolume()),
                owner.snowSettlement->meltwaterCm3());
    ImGui::Text("Snow columns: %zu", owner.snowSettlement->columns().size());
    ImGui::Text("Surface ice: %zu lids, %zu projected cells",
                owner.iceCover->lids().size(), owner.iceCover->cellCount());
}

void DevPanel::buildWorldTools() {
    if (ImGui::CollapsingHeader("Plant and harvest",
                                ImGuiTreeNodeFlags_DefaultOpen)) {
        const auto& species = owner.chunkManager->treeSpecies().species();
        int selected =
            int(species.empty() ? 0 : owner.plantSpecies % species.size());
        std::vector<std::string> names;
        names.reserve(species.size());
        for (const auto& rule : species) {
            names.push_back(rule.species.name.starts_with("trees.")
                                ? rule.species.name.substr(6)
                                : rule.species.name);
        }
        if (!names.empty()) {
            std::vector<const char*> labels;
            labels.reserve(names.size());
            for (const auto& name : names) labels.push_back(name.c_str());
            if (ImGui::Combo("Tree species", &selected, labels.data(),
                             int(labels.size())))
                owner.plantSpecies = size_t(selected);
        }
        if (ImGui::Button("Arm tree planting")) {
            owner.setTool(GameplayState::EditTool::PlantTree);
            impl->feedback =
                "Planting armed. Press F3 to close, then click the world.";
        }
        ImGui::SameLine();
        if (ImGui::Button("Arm harvest")) {
            owner.setTool(GameplayState::EditTool::Harvest);
            impl->feedback =
                "Harvest armed. Press F3 to close, then click a plant.";
        }
        if (ImGui::Button("Cut grass"))
            owner.setTool(GameplayState::EditTool::CutGrass);
        ImGui::SameLine();
        if (ImGui::Button("Uproot grass"))
            owner.setTool(GameplayState::EditTool::UprootGrass);
        ImGui::SameLine();
        if (ImGui::Button("Sow grass"))
            owner.setTool(GameplayState::EditTool::SowGrass);
        ImGui::TextWrapped(
            "Click soil to use the armed tool. Uproot mature grass for seed.");
        auto& store = owner.worldItems->instances;
        if (owner.grassInventory) {
            std::map<std::string, unsigned> counts;
            for (auto id : store.inventoryEntries(owner.grassInventory)) {
                const auto* item = store.find(id);
                if (item) counts[item->definition] += item->count;
            }
            for (auto& [name, count] : counts)
                ImGui::Text("%s %u", name.c_str(), count);
        }
        if (!owner.lastTreeAction.empty())
            ImGui::TextWrapped("Tree: %s", owner.lastTreeAction.c_str());
        if (!owner.lastHarvest.empty())
            ImGui::TextWrapped("Harvest: %s", owner.lastHarvest.c_str());
    }

    if (ImGui::CollapsingHeader("Snow", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::Button("Clear all snow")) owner.clearSnow();
    }

    if (ImGui::CollapsingHeader("Walk probe", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::Button(owner.probe ? "Return to orbit camera"
                                      : "Drop walk probe")) {
            owner.toggleWalk();
            impl->feedback = owner.probe
                                 ? "Walk probe active."
                                 : "No walkable ground under the target.";
        }
        if (owner.probe)
            ImGui::Text("Probe: %s, eye %.2f m",
                        owner.probe->grounded() ? "grounded" : "falling",
                        owner.probe->feet().y + GroundedProbe::EyeHeight);
        ImGui::Text("Player health %u / 100", owner.playerHealth);
        if (owner.iceStrength && (owner.probe || owner.iceFixtureSite)) {
            float load = owner.iceProbeLoadKg;
            if (ImGui::InputFloat("Probe load (kg)", &load, 10.f, 100.f,
                                  "%.1f"))
                owner.iceProbeLoadKg = std::max(0.f, load);
        }
    }

    if (ImGui::CollapsingHeader("Fixture travel")) {
        if (owner.constructionSite) {
            if (ImGui::Button("Construction site")) {
                owner.advanceSnow();
                if (owner.probe) owner.toggleWalk();
                const auto [x, y, z] = *owner.constructionSite;
                owner.camera.position = {x + .5f, y + 1.f, z + .5f};
                owner.camera.yaw = 0;
                owner.camera.pitch = -.48f;
                owner.camera.distance = 12.f;
            }
        }
        if (owner.snowFixtureSite) {
            if (ImGui::Button("Snow fixture landing")) {
                owner.advanceSnow();
                if (owner.probe) owner.toggleWalk();
                const auto [x, y, z] = *owner.snowFixtureSite;
                owner.camera.position = {x + .5f, y + 3.f, z - 3.5f};
                owner.camera.yaw = 0;
                owner.camera.pitch = -.35f;
                owner.camera.distance = 10.f;
            }
        }
        if (owner.snowDropSite) {
            if (ImGui::Button("Snow drop ramp")) {
                owner.advanceSnow();
                if (owner.probe) owner.toggleWalk();
                const auto [x, y, z] = *owner.snowDropSite;
                owner.camera.position = {x + .5f, y + 3.f, z + 2.5f};
                owner.camera.yaw = bx::kPi;
                owner.camera.pitch = -.35f;
                owner.camera.distance = 9.f;
            }
        }
        if (owner.polarPackSite) {
            if (ImGui::Button("Polar pack border")) {
                if (owner.probe) owner.toggleWalk();
                const auto [x, y, z] = *owner.polarPackSite;
                owner.camera.position = {x + .5f, y + 6.f, z + 2.5f};
                owner.camera.yaw = 0;
                owner.camera.pitch = -.25f;
                owner.camera.distance = 15.f;
            }
        }
        if (owner.weatherTravelSites) {
            if (ImGui::Button("Travel fixture A"))
                owner.visitWeatherTravelSite(0);
            ImGui::SameLine();
            if (ImGui::Button("Travel fixture B"))
                owner.visitWeatherTravelSite(1);
            if (ImGui::Button(owner.weatherTravelHold
                                  ? "Resume fixture catch-up"
                                  : "Hold fixture catch-up")) {
                owner.weatherTravelHold = !owner.weatherTravelHold;
                owner.snowCatchingUp = !owner.weatherTravelHold;
            }
            ImGui::SameLine();
            if (ImGui::Button("Catch up 1 h") && owner.weatherTravelHold)
                owner.advanceSnow(true, 1.0 / 24.0);
        }
        if (owner.distantWeatherFixture) {
            if (ImGui::Button("Weather ridge"))
                owner.visitDistantWeatherSite(false, false);
            ImGui::SameLine();
            if (ImGui::Button("Weather boundary"))
                owner.visitDistantWeatherSite(false, true);
            ImGui::SameLine();
            if (ImGui::Button("Weather seam"))
                owner.visitDistantWeatherSite(true, false);
            ImGui::SameLine();
            if (ImGui::Button("Weather seam edge"))
                owner.visitDistantWeatherSite(true, true);
        }
        if (owner.thermalFixtureSite) {
            if (ImGui::Button("Heat fixture site")) {
                if (owner.probe) owner.toggleWalk();
                const auto [x, y, z] = *owner.thermalFixtureSite;
                owner.camera.position = {x + .5f, y + 3.f, z - 4.f};
                owner.camera.yaw = 0;
                owner.camera.pitch = -.28f;
                owner.camera.distance = 12.f;
            }
        }
        if (owner.iceFixtureSite) {
            if (ImGui::Button("Ice basin")) owner.visitIceSite();
            ImGui::SameLine();
            if (ImGui::Button("Fill ice basin")) {
                owner.visitIceSite();
                owner.iceFixtureFillPending = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear ice fixture")) owner.clearIceFixture();
            if (ImGui::Button(owner.iceFixtureCold ? "Hold ice temperature"
                                                   : "Start cold spell")) {
                owner.iceFixtureCold = !owner.iceFixtureCold;
                owner.lastBuildAction = owner.iceFixtureCold
                                            ? "Ice cold spell"
                                            : "Ice temperature held";
            }
            if (ImGui::Button("Thin shore")) owner.aimAtIcePatch(0, 1);
            ImGui::SameLine();
            if (ImGui::Button("Thin edge")) owner.aimAtIcePatch(1, 2);
            ImGui::SameLine();
            if (ImGui::Button("Thick ice")) owner.aimAtIcePatch(1, 4);
        }
    }

    const bool weatherFixture =
        owner.depositionFixture || owner.distantWeatherFixture ||
        owner.iceFixtureSite || envEnabled("ANYM_WEATHER_FIXTURE");
    if (weatherFixture &&
        ImGui::CollapsingHeader("Weather overrides",
                                ImGuiTreeNodeFlags_DefaultOpen)) {
        const char* forceNames[] = {"AUTO", "CLEAR", "CLOUDY", "RAIN", "SNOW"};
        int force = std::clamp(owner.weatherForce, 0, 4);
        if (ImGui::Combo("Weather force", &force, forceNames, 5)) {
            owner.weatherForce = force;
            if (owner.depositionFixture)
                owner.snowSettlement->setWeatherForce(owner.clock.days(),
                                                      owner.weatherForce);
            impl->feedback = owner.depositionFixture
                                 ? "Physical weather force changed."
                                 : "Presentation-only weather force changed.";
        }
        if (!owner.distantWeatherFixture && ImGui::Button("Cycle weather site"))
            owner.cycleWeatherSite();
        if (!owner.distantWeatherFixture)
            ImGui::Text(
                "Weather site: %s",
                SiteNames[owner.weatherSiteIndex % std::size(SiteNames)]);
        if (owner.depositionFixture) {
            if (ImGui::Button("Apply 30 minutes"))
                owner.skipWeatherTime(.5 / 24.0);
        }
    }

    if (envEnabled("ANYM_THERMAL_FIXTURE")) {
        if (ImGui::CollapsingHeader("Thermal controls",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
            if (owner.heaterItemId && ImGui::Button("Spawn heater item"))
                owner.spawnThermalItem(owner.heaterItemId);
            ImGui::SameLine();
            if (owner.coolerItemId && ImGui::Button("Spawn cooler item"))
                owner.spawnThermalItem(owner.coolerItemId);
            if (ImGui::Button("Drop carried item")) owner.dropThermalItem();
            ImGui::SameLine();
            if (ImGui::Button("Take item")) {
                if (owner.carriedThermalItem) owner.thermalItemCarried = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear heat items")) owner.clearThermalItems();

            if (owner.thermalDoorSite) {
                if (ImGui::Button(owner.thermalDoorOpen ? "Close door"
                                                        : "Open door")) {
                    if (owner.editor && owner.stoneId) {
                        owner.thermalDoorOpen = !owner.thermalDoorOpen;
                        const uint8_t block =
                            owner.thermalDoorOpen ? 0 : owner.stoneId;
                        owner.editor->setBlock(*owner.thermalDoorSite, block);
                        owner.editor->setBlock({owner.thermalDoorSite->x,
                                                owner.thermalDoorSite->y + 1,
                                                owner.thermalDoorSite->z},
                                               block);
                        owner.lastBuildAction = owner.thermalDoorOpen
                                                    ? "Door opened"
                                                    : "Door closed";
                    }
                }
            }
            if (owner.thermalRoofSite) {
                if (ImGui::Button(owner.thermalRoofOpen ? "Close roof"
                                                        : "Open roof")) {
                    if (owner.editor && owner.stoneId) {
                        owner.thermalRoofOpen = !owner.thermalRoofOpen;
                        owner.editor->setBlock(
                            *owner.thermalRoofSite,
                            owner.thermalRoofOpen ? 0 : owner.stoneId);
                        owner.lastBuildAction = owner.thermalRoofOpen
                                                    ? "Roof opened"
                                                    : "Roof closed";
                    }
                }
            }
            if (owner.thermalHeaterSite) {
                if (ImGui::Button(owner.thermalHeaterOn ? "Turn heater off"
                                                        : "Turn heater on")) {
                    if (owner.editor && owner.heaterBlockId) {
                        owner.thermalHeaterOn = !owner.thermalHeaterOn;
                        owner.editor->setBlock(
                            *owner.thermalHeaterSite,
                            owner.thermalHeaterOn ? owner.heaterBlockId : 0);
                        owner.lastBuildAction =
                            owner.thermalHeaterOn ? "Heater on" : "Heater off";
                    }
                }
            }
            if (owner.thermostatBlockId) {
                if (ImGui::Button(owner.thermalThermostatOn
                                      ? "Turn thermostat off"
                                      : "Turn thermostat on")) {
                    if (owner.editor && owner.stoneId &&
                        owner.thermalFixtureSite) {
                        owner.thermalThermostatOn = !owner.thermalThermostatOn;
                        const TilePos site{owner.thermalFixtureSite->x + 2,
                                           owner.thermalFixtureSite->y,
                                           owner.thermalFixtureSite->z};
                        owner.editor->setBlock(site,
                                               owner.thermalThermostatOn
                                                   ? owner.thermostatBlockId
                                                   : owner.stoneId);
                        owner.lastBuildAction =
                            owner.thermalThermostatOn
                                ? "Thermostat on (21 C target)"
                                : "Thermostat off";
                    }
                }
            }
            if (owner.thermalFixtureSite) {
                if (ImGui::Button(owner.thermalCoolerOn ? "Turn cooler off"
                                                        : "Turn cooler on")) {
                    if (owner.editor && owner.coolerBlockId) {
                        owner.thermalCoolerOn = !owner.thermalCoolerOn;
                        const TilePos site{owner.thermalFixtureSite->x,
                                           owner.thermalFixtureSite->y,
                                           owner.thermalFixtureSite->z + 2};
                        owner.editor->setBlock(site, owner.thermalCoolerOn
                                                         ? owner.coolerBlockId
                                                         : owner.stoneId);
                        owner.lastBuildAction =
                            owner.thermalCoolerOn ? "Cooler on" : "Cooler off";
                    }
                }
            }
        }
    }

    if (owner.iceStrength &&
        ImGui::CollapsingHeader("Ice loads", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::Button("Cycle probe load")) {
            owner.iceProbeLoadKg =
                owner.iceProbeLoadKg == 0.f ? owner.iceStrength->lightProbeKg
                : owner.iceProbeLoadKg == owner.iceStrength->lightProbeKg
                    ? owner.iceStrength->heavyProbeKg
                    : 0.f;
        }
        ImGui::SameLine();
        ImGui::Text("Load: %.1f kg", owner.iceProbeLoadKg);
    }
}
