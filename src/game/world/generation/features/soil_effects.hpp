#pragma once

#include <span>

#include "catalog.hpp"

struct SoilColumn;

namespace features {
// Apply the selected owner's effects after soil clipping, before ground cover.
// The caller supplies the already sampled landmark weight.
void applySoilEffects(std::span<const SoilEffect> effects, WorldShape topology,
                      double weight, bool submerged, SoilColumn& column);
}  // namespace features
