#pragma once

#include <cstring>

#include "render/model_asset.hpp"

namespace anym::render {

inline std::vector<std::uint8_t> modelImageRgba(const ModelImage& image) {
    const std::size_t count = std::size_t(image.width) * image.height;
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < count * std::size_t(image.components))
        return {};
    std::vector<std::uint8_t> result(count * 4, 255);
    for (std::size_t i = 0; i < count; ++i) {
        const auto* source = &image.pixels[i * image.components];
        auto* target = &result[i * 4];
        if (image.components == 4) {
            std::memcpy(target, source, 4);
        } else if (image.components == 3) {
            target[0] = source[0];
            target[1] = source[1];
            target[2] = source[2];
        } else if (image.components == 2) {
            target[0] = source[0];
            target[1] = source[0];
            target[2] = source[0];
            target[3] = source[1];
        } else if (image.components == 1) {
            target[0] = target[1] = target[2] = source[0];
        } else {
            return {};
        }
    }
    return result;
}

}  // namespace anym::render
