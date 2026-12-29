#pragma once

#include <span>

#include "world/generation/terrain_sampler.hpp"

namespace landforms {
// Inspect production results after construction. No generation rules are
// repeated here. References are only valid during the sampler's lifetime.
struct FeatureGeometryProbe {
    static std::span<const LandmarkOwner> landmarks(const TerrainSampler& s) {
        return s.landmarks.owners_;
    }
    static std::span<const VolcanoOwner> volcanoes(const TerrainSampler& s) {
        return std::span(s.volcanoes.owners_).first(s.volcanoes.count_);
    }
    static std::span<const RavineStrip> ravines(const TerrainSampler& s) {
        return s.ravines.strips_;
    }
    static std::span<const Glacier> glaciers(const TerrainSampler& s) {
        return s.glaciers;
    }
    static auto cliff(const TerrainSampler& s, const CliffCell& cell) {
        return s.cliffOwner(cell.startX, cell.startZ);
    }
    static std::span<const LandmarkOwner> water(const LandmarkField& field) {
        return field.owners_;
    }
};
}  // namespace landforms
