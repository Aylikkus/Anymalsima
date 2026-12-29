#include "soil_effects.hpp"

#include "world/generation/soil_generator.hpp"

namespace features {
void applySoilEffects(std::span<const SoilEffect> effects, WorldShape topology,
                      double weight, bool submerged, SoilColumn& column) {
    if (column.count == 0) return;
    auto& surface = column.layers[0];
    for (const auto& effect : effects) {
        if (effect.topology && *effect.topology != topology) continue;
        if (!(weight > effect.weightAbove)) continue;
        switch (effect.operation) {
            case SoilOperation::ReplaceDrySurface:
                if (!submerged) {
                    surface.block_id = effect.blockId;
                    surface.topsoil = false;
                }
                break;
            case SoilOperation::ReplaceSurface:
                surface.block_id = effect.blockId;
                surface.topsoil = false;
                break;
            case SoilOperation::ReplaceSubstrate:
                // Keep existing horizons intact. Only split a deep,
                // undivided layer to preserve its first metre.
                if (column.count == 1 && surface.thickness_m > 1) {
                    auto& lower = column.layers[1];
                    lower = surface;
                    lower.depth_from_surface_m = 1;
                    --lower.thickness_m;
                    surface.thickness_m = 1;
                    column.count = 2;
                }
                for (int i = 1; i < column.count; ++i)
                    column.layers[i].block_id = effect.blockId;
                break;
        }
    }
}
}  // namespace features
