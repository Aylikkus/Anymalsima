#pragma once
#include "world/generation/features/context.hpp"
#include "world/world.hpp"
namespace test {
// Frozen wire order for the pre-catalog regression corpus only.
inline constexpr std::string_view baselineNames[] = {
    "lake",         "delta",      "oasis",     "ice_sheet",
    "glacier",      "permafrost", "sea_ice",   "ravine",
    "cliff",        "plateau",    "volcano",   "crater",
    "swamp",        "marsh",      "",          "",
    "dense_forest", "clearing",   "dead_zone", "burned_area",
    "desert_dunes", "salt_flats", "badlands",  "beach",
    "coral_reef",   "ice_grave"};
inline uint32_t baselineBits(const World& world, const Region& region) {
    uint32_t result = 0;
    if (!world.featureContext) return result;
    const auto& catalog = *world.featureContext->catalog;
    for (size_t i = 0; i < std::size(baselineNames); ++i) {
        if (baselineNames[i].empty()) continue;
        auto id = catalog.findFeature("base:" + std::string(baselineNames[i]));
        if (id && world.featureContext->pool.contains(region.features,
                                                      catalog.references[*id]))
            result |= 1u << i;
    }
    return result;
}
}  // namespace test
