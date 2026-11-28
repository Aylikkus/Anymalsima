#include "imgui_bgfx.hpp"

#include <bgfx/bgfx.h>
#include <bx/math.h>
#include <imgui.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "imgui_shaders.hpp"

namespace devui {
namespace {

bgfx::VertexLayout vertexLayout;
bgfx::ProgramHandle program = BGFX_INVALID_HANDLE;
bgfx::UniformHandle sampler = BGFX_INVALID_HANDLE;
bgfx::UniformHandle projection = BGFX_INVALID_HANDLE;
bool initialized = false;

bgfx::ShaderHandle createShader(const unsigned char* data, unsigned int size) {
    const bgfx::Memory* memory = bgfx::copy(data, size);
    return bgfx::createShader(memory);
}

void destroyTexture(ImTextureData* texture) {
    const auto handle =
        bgfx::TextureHandle{static_cast<uint16_t>(texture->GetTexID())};
    if (bgfx::isValid(handle)) bgfx::destroy(handle);
    texture->SetTexID(ImTextureID_Invalid);
    texture->BackendUserData = nullptr;
}

void createTexture(ImTextureData* texture) {
    if (texture->Format != ImTextureFormat_RGBA32) {
        texture->SetStatus(ImTextureStatus_Destroyed);
        return;
    }
    // Mutable: Dear ImGui adds glyphs after the first atlas build and asks
    // for partial updates. An immutable texture with initial memory would
    // silently ignore those updates, leaving later glyphs blank.
    const auto handle = bgfx::createTexture2D(
        static_cast<uint16_t>(texture->Width),
        static_cast<uint16_t>(texture->Height), false, 1,
        bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_NONE | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP,
        nullptr);
    if (!bgfx::isValid(handle)) {
        texture->SetStatus(ImTextureStatus_Destroyed);
        return;
    }
    const bgfx::Memory* memory = bgfx::copy(
        texture->GetPixels(), static_cast<uint32_t>(texture->GetSizeInBytes()));
    bgfx::updateTexture2D(handle, 0, 0, 0, 0,
                          static_cast<uint16_t>(texture->Width),
                          static_cast<uint16_t>(texture->Height), memory);
    texture->SetTexID(static_cast<ImTextureID>(handle.idx));
    texture->BackendUserData =
        reinterpret_cast<void*>(static_cast<uintptr_t>(handle.idx));
    texture->SetStatus(ImTextureStatus_OK);
}

void updateTexture(ImTextureData* texture) {
    const auto handle =
        bgfx::TextureHandle{static_cast<uint16_t>(texture->GetTexID())};
    if (!bgfx::isValid(handle)) {
        createTexture(texture);
        return;
    }
    const ImTextureRect update = texture->UpdateRect;
    if (update.w <= 0 || update.h <= 0) {
        texture->SetStatus(ImTextureStatus_OK);
        return;
    }
    const int rowBytes = update.w * 4;
    std::vector<uint8_t> pixels(static_cast<size_t>(rowBytes) * update.h);
    for (int y = 0; y < update.h; ++y) {
        std::memcpy(pixels.data() + size_t(y) * rowBytes,
                    texture->GetPixelsAt(update.x, update.y + y), rowBytes);
    }
    const bgfx::Memory* memory =
        bgfx::copy(pixels.data(), static_cast<uint32_t>(pixels.size()));
    bgfx::updateTexture2D(handle, 0, 0, static_cast<uint16_t>(update.x),
                          static_cast<uint16_t>(update.y),
                          static_cast<uint16_t>(update.w),
                          static_cast<uint16_t>(update.h), memory);
    texture->SetStatus(ImTextureStatus_OK);
}

void updateTextures(const ImDrawData* drawData) {
    if (!drawData->Textures) return;
    for (ImTextureData* texture : *drawData->Textures) {
        switch (texture->Status) {
            case ImTextureStatus_WantCreate:
                createTexture(texture);
                break;
            case ImTextureStatus_WantUpdates:
                updateTexture(texture);
                break;
            case ImTextureStatus_WantDestroy:
                if (texture->UnusedFrames > 1) {
                    destroyTexture(texture);
                    texture->SetStatus(ImTextureStatus_Destroyed);
                }
                break;
            case ImTextureStatus_Destroyed:
            case ImTextureStatus_OK:
                break;
        }
    }
}

}  // namespace

bool init() {
    if (initialized) return true;
    vertexLayout.begin()
        .add(bgfx::Attrib::Position, 2, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true)
        .end();
    const bgfx::ShaderHandle vertex =
        createShader(ImguiVertexShader, ImguiVertexShader_size);
    const bgfx::ShaderHandle fragment =
        createShader(ImguiFragmentShader, ImguiFragmentShader_size);
    if (!bgfx::isValid(vertex) || !bgfx::isValid(fragment)) return false;
    program = bgfx::createProgram(vertex, fragment, true);
    if (!bgfx::isValid(program)) return false;
    sampler = bgfx::createUniform("u_imgui_tex", bgfx::UniformType::Sampler);
    projection = bgfx::createUniform("u_imgui_proj", bgfx::UniformType::Mat4);
    initialized = true;
    return true;
}

void shutdown() {
    if (!initialized) return;
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    for (ImTextureData* texture : platform.Textures) {
        if (texture->Status != ImTextureStatus_Destroyed)
            destroyTexture(texture);
    }
    if (bgfx::isValid(projection)) bgfx::destroy(projection);
    if (bgfx::isValid(sampler)) bgfx::destroy(sampler);
    if (bgfx::isValid(program)) bgfx::destroy(program);
    projection = BGFX_INVALID_HANDLE;
    sampler = BGFX_INVALID_HANDLE;
    program = BGFX_INVALID_HANDLE;
    initialized = false;
}

void render(const ImDrawData* drawData, uint16_t view) {
    if (!initialized || !drawData || !drawData->Valid) return;
    updateTextures(drawData);

    const int width =
        int(drawData->DisplaySize.x * drawData->FramebufferScale.x);
    const int height =
        int(drawData->DisplaySize.y * drawData->FramebufferScale.y);
    if (width <= 0 || height <= 0) return;

    bgfx::setViewMode(view, bgfx::ViewMode::Sequential);
    bgfx::setViewRect(view, 0, 0, uint16_t(width), uint16_t(height));
    const ImVec2 display = drawData->DisplayPos;
    const ImVec2 scale = drawData->FramebufferScale;
    float projectionMatrix[16];
    bx::mtxOrtho(projectionMatrix, display.x,
                 display.x + drawData->DisplaySize.x,
                 display.y + drawData->DisplaySize.y, display.y, 0.0f, 1.0f,
                 0.0f, bgfx::getCaps()->homogeneousDepth);
    bgfx::setViewTransform(view, nullptr, projectionMatrix);

    for (const ImDrawList* list : drawData->CmdLists) {
        bgfx::TransientVertexBuffer vertices;
        bgfx::TransientIndexBuffer indices;
        if (list->VtxBuffer.Size <= 0 || list->IdxBuffer.Size <= 0) continue;
        constexpr bool index32 = sizeof(ImDrawIdx) == 4;
        if (!bgfx::getAvailTransientVertexBuffer(list->VtxBuffer.Size,
                                                 vertexLayout) ||
            !bgfx::getAvailTransientIndexBuffer(list->IdxBuffer.Size, index32))
            continue;
        bgfx::allocTransientVertexBuffer(&vertices, list->VtxBuffer.Size,
                                         vertexLayout);
        bgfx::allocTransientIndexBuffer(&indices, list->IdxBuffer.Size,
                                        index32);
        std::memcpy(vertices.data, list->VtxBuffer.Data,
                    size_t(list->VtxBuffer.Size) * vertexLayout.getStride());
        std::memcpy(indices.data, list->IdxBuffer.Data,
                    size_t(list->IdxBuffer.Size) * sizeof(ImDrawIdx));

        for (const ImDrawCmd& command : list->CmdBuffer) {
            if (command.UserCallback) {
                if (command.UserCallback !=
                    ImGui::GetPlatformIO().DrawCallback_ResetRenderState)
                    command.UserCallback(list, &command);
                continue;
            }
            if (command.ElemCount == 0) continue;
            const float left = (command.ClipRect.x - display.x) * scale.x;
            const float top = (command.ClipRect.y - display.y) * scale.y;
            const float right = (command.ClipRect.z - display.x) * scale.x;
            const float bottom = (command.ClipRect.w - display.y) * scale.y;
            const int clipX = std::clamp(int(left), 0, width);
            const int clipY = std::clamp(int(top), 0, height);
            const int clipW = std::clamp(int(right), 0, width) - clipX;
            const int clipH = std::clamp(int(bottom), 0, height) - clipY;
            if (clipW <= 0 || clipH <= 0) continue;

            bgfx::setScissor(uint16_t(clipX), uint16_t(clipY), uint16_t(clipW),
                             uint16_t(clipH));
            bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
                           BGFX_STATE_DEPTH_TEST_ALWAYS |
                           BGFX_STATE_BLEND_ALPHA);
            const bgfx::TextureHandle texture = {
                static_cast<uint16_t>(command.GetTexID())};
            if (bgfx::isValid(texture)) bgfx::setTexture(0, sampler, texture);
            bgfx::setVertexBuffer(
                0, &vertices, command.VtxOffset,
                uint32_t(list->VtxBuffer.Size) - command.VtxOffset);
            bgfx::setIndexBuffer(&indices, command.IdxOffset,
                                 command.ElemCount);
            bgfx::setUniform(projection, projectionMatrix);
            bgfx::submit(view, program);
        }
    }
}

}  // namespace devui
