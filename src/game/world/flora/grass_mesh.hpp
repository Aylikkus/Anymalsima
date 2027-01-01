#pragma once
#include "world/flora/flora_mesh_builder.hpp"
#include "world/flora/grass.hpp"

namespace grass {
constexpr uint32_t MeshFlag = 1u << 31;

// position = root offset. Normal stores ribbon direction and blade length.
// Vertex height, width and bending are applied in the vertex program.
inline FloraMesh mesh(const IAssets& assets, uint32_t key) {
    const auto& species = assets.getStorage<Flora>().get(uint8_t(key >> 16));
    const auto& g = *species.grass;
    const auto& mat = assets.getStorage<FoliageMaterial>().get(g.material);
    const auto shape = *TileShape::fromCode(uint8_t(key));
    FloraSpeciesRule support;
    support.maxSlope = species.placement.max_slope;
    Tile soil{};
    soil.block_id = 1;
    FloraMesh out;
    // Bands 0-2 are the detailed near/intermediate field. Band 3 is the
    // far-field standing canopy: its mesh is scaled to the clump cell by
    // i_data0.w (grass.vert), and bits 27-29 pick the density/width variant
    // for that cell size.
    const int band = int((key >> 24) & 7);
    const bool farBand = band >= 3;
    const int farVariant = int((key >> 27) & 7);
    constexpr int FarCounts[8] = {10, 9, 8, 7, 6, 5, 4, 4};
    constexpr float FarWidths[8] = {.12f, .115f, .11f, .105f,
                                    .10f, .06f,  .05f, .045f};
    const int variant = std::min(farVariant, 7);
    const int count = farBand ? FarCounts[variant]
                              : std::max(1, int(g.blades) / (band == 0   ? 1
                                                             : band == 1 ? 4
                                                                         : 16));
    const int segments = farBand ? 1 : 3 - band;
    for (int i = 0; i < count; ++i) {
        auto roll = [&](int salt) {
            return float(SoilGenerator::unit(i, (key >> 8) & 255, salt));
        };
        float x = roll(13), z = roll(71), a = roll(77) * 6.283185f;
        const auto root = floraSupportHeight(support, {soil, shape}, x, z);
        if (!root) continue;
        float length = .78f + .22f * roll(93);
        for (int j = 0; j <= segments; ++j) {
            float t = float(j) / segments;
            const float width =
                farBand
                    ? FarWidths[variant] * (.8f + .4f * roll(32)) *
                          (1 - .3f * t)
                    : (band == 2 ? .42f : g.width * (band == 1 ? 2.2f : 1.f)) *
                          (.38f + .26f * roll(32)) *
                          (1 - (band == 2 ? .28f : g.taper) * t);
            float shade =
                std::lerp(g.rootShade, 1.f, t) * (.86f + .14f * roll(64));
            auto channel = [&](float base, float tip) {
                return shade * std::lerp(base, tip, t * .38f);
            };
            Color3 color{channel(mat.palette.base.r, g.tip.r),
                         channel(mat.palette.base.g, g.tip.g),
                         channel(mat.palette.base.b, g.tip.b)};
            uint16_t k = out.vertices.size();
            for (float side : {0.f, 1.f})
                out.vertices.push_back(
                    {x - .5f, *root, z - .5f, std::cos(a), length, std::sin(a),
                     side, 1 - t,
                     band == 2 || farBand ? float(mat.id - 1) : -1.f, t, width,
                     g.lean, g.bend, (i + .5f) / count, color.packed(),
                     Color3{mat.translucency, g.wind * .5f, g.contact}
                         .packed()});
            if (j)
                for (int offset : {-2, -1, 0, 0, -1, 1})
                    out.indices.push_back(uint16_t(k + offset));
        }
    }
    return out;
}
}  // namespace grass
