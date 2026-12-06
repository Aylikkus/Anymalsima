// DEVICE TEST: needs a GPU with bgfx readback and a display session. Not part
// of CTest. Run from the repository root after building:
//
//   build/tests/item_icon_smoke
//
// It resolves the shipped item definitions, requests one icon per item, and
// checks that model-only items produced a valid cached RGBA PNG while
// explicit berry icons bypassed the generated cache. The second pass must be
// answered entirely from memory/cache without rendering again.
#include <chrono>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#include "game.hpp"
#include "gettext_wrapper.hpp"
#include "items/item_registry.hpp"
#include "platform.hpp"
#include "render/item_icon.hpp"
#include "render/model_cache.hpp"
#include "render/render_target.hpp"
#include "renderer.hpp"
#include "serialization/file_io.hpp"

namespace {

struct Work {
    std::string key;
    std::string icon;
    bool generated = false;
    std::shared_ptr<const anym::render::ModelAsset> model;
};

}  // namespace

int main() {
    using namespace anym::render;
    i18n::init("assets/i18n");
    Platform platform(1280, 720);
    Renderer renderer(platform);
    renderer.getResources().loadFromJson(
        FileIO::readJson("assets/definitions.json"));
    renderer.getResources().buildMaterialTextureArrays();

    InputSystem input;
    RenderTarget target;
    const std::filesystem::path root = std::filesystem::current_path();

    anym::items::ItemRegistry registry;
    registry.loadFromManifest("assets/definitions.json", root);
    ModelCache models;
    registry.resolveModels(models, root);

    std::vector<Work> work;
    for (const anym::items::ItemDefinition& item : registry.items()) {
        if (!item.valid || !item.model) continue;
        std::shared_ptr<const ModelAsset> model =
            models.load(root, item.model->path);
        if (!model) {
            std::cerr << item.key << ": cannot import model\n";
            continue;
        }
        Work entry{.key = item.key,
                   .icon = item.icon,
                   .generated = item.icon.empty(),
                   .model = std::move(model)};
        work.push_back(std::move(entry));
        if (!renderer.itemIcons().request(work.back().key, work.back().icon,
                                          work.back().model)) {
            std::cerr << work.back().key << ": request failed: "
                      << renderer.itemIcons().diagnostic(work.back().key)
                      << '\n';
        }
    }

    ItemIconCache cache("cache/item_icons");
    ItemIconSettings settings;
    int failures = 0;
    bool complete = false;
    for (int frame = 0; frame < 600 && !complete; ++frame) {
        platform.pollEvents(input);
        renderer.beginFrame();
        renderer.draw(target);
        renderer.endFrame();
        target.clear();
        complete = true;
        for (const Work& entry : work) {
            ItemIconRenderer::Texture texture;
            if (!renderer.itemIcons().find(entry.key, texture)) {
                complete = false;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    for (const Work& entry : work) {
        ItemIconRenderer::Texture texture;
        if (!renderer.itemIcons().find(entry.key, texture)) {
            std::cerr << entry.key << ": no runtime icon"
                      << " (" << renderer.itemIcons().diagnostic(entry.key)
                      << ")\n";
            ++failures;
            continue;
        }
        std::cout << entry.key << ": " << texture.width << 'x' << texture.height
                  << (texture.generated ? " generated" : " explicit") << '\n';
        if (entry.generated) {
            ItemIconImage image;
            std::string error;
            if (!cache.fetch(*entry.model, settings, image, &error)) {
                std::cerr << entry.key
                          << ": cache miss after capture: " << error << '\n';
                ++failures;
                continue;
            }
            bool visible = false;
            for (std::size_t i = 3; i < image.rgba.size(); i += 4)
                visible = visible || image.rgba[i] != 0;
            if (!visible) {
                std::cerr << entry.key << ": generated icon is transparent\n";
                ++failures;
            }
        } else if (std::filesystem::exists("cache/item_icons")) {
            ItemIconImage image;
            if (cache.fetch(*entry.model, settings, image)) {
                std::cerr << entry.key
                          << ": explicit icon created a generated entry\n";
                ++failures;
            }
        }
    }

    const std::size_t resolved = renderer.itemIcons().resolved();
    for (const Work& entry : work)
        renderer.itemIcons().request(entry.key, entry.icon, entry.model);
    if (renderer.itemIcons().resolved() != resolved ||
        renderer.itemIcons().queued() != 0) {
        std::cerr << "second request re-queued or re-rendered icons\n";
        ++failures;
    }

    renderer.clear();
    platform.close();
    if (failures) {
        std::cerr << failures << " item icon failure(s)\n";
        return 1;
    }
    std::cout << "item_icon_smoke passed\n";
    return 0;
}
