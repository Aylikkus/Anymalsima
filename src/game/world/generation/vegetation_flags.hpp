#pragma once

#include <array>
#include <cstdint>

#include "world/generation/features/definition.hpp"

// Local vegetation modifiers are compiled from the feature catalog. A feature
// label is a region membership, but its effect must not stop on a region
// border: the status is a continuous, noise-warped field around the flagged
// regions. These weights feed generated cover, tree/flora candidate density,
// germination, growth and the effective soil-quality lookup.
namespace vegetation {
inline constexpr const char* AshBlockName = "blocks.ash";

struct Weights {
    // Compiled data-driven channels, indexed from the catalog.
    std::array<float, features::MaxWeightChannels> channels{};

    bool any() const {
        for (float value : channels)
            if (value > 0) return true;
        return false;
    }
};
}  // namespace vegetation
