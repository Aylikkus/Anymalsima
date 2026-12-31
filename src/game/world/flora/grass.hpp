#pragma once
#include "world/editing/terrain_edits.hpp"
#include "world/flora/flora_generator.hpp"
#include "world/world.hpp"

namespace grass {
// Fallback maturity for natural cover regrowth when no grass recipe matches.
inline constexpr double DefaultMaturityDays = 12.0;

struct Patch {
    const GrassRule* rule = nullptr;
    uint32_t seed = 0;
    float coverage = 0, mature = 0, growth = 0, height = 0, biomass = 0;
};

inline float multiplier(const GrassRecipe& g, float quality) {
    auto prev = g.quality.front();
    if (quality <= prev.first) return prev.second;
    for (const auto& [q, h] : g.quality) {
        if (q >= quality)
            return std::lerp(prev.second, h,
                             (quality - prev.first) / (q - prev.first));
        prev = {q, h};
    }
    return prev.second;
}

// Callers supply the final cover density, after terrain and vegetation.
// Snow hides the result at draw time. It never destroys the roots.
inline Patch sample(const FloraSpeciesTable& table, const World& world,
                    int64_t x, int64_t z, FloraSite site, int quality,
                    uint8_t selected = 0) {
    if (!site.coverDensity || !site.soil || site.submerged || !site.region)
        return {};
    const float coverage = site.coverDensity / 15.f;
    // Ordinary seedlings require density 3. Established grass needs only 1.
    site.coverDensity = std::max<uint8_t>(3, site.coverDensity);
    const GrassRule* best = nullptr;
    for (const auto& r : table.grass())
        if ((!selected || selected == r.site.id) &&
            (!best || best->site.priority < r.site.priority) &&
            floraSuits(table, r.site, site))
            best = &r;
    if (!best) return {};
    const auto cell = world.topology().canonicalTile(x, z).canonical;
    x = cell.x;
    z = cell.z;
    const auto w = world.wrap();
    const auto& g = best->recipe;
    const auto seed = world.genSettings.seed;
    const uint32_t key =
        uint32_t(seed) ^ uint32_t(seed >> 32) ^ best->site.seed;
    const auto noise = [&](int scale, uint32_t salt) {
        return float(SoilGenerator::columnField(
            x, z, scale, key ^ salt, w.tiles, w.depth, world.isSphere()));
    };
    const auto visual =
        uint32_t(SoilGenerator::unit(
                     x, z, key ^ (uint32_t(site.surfaceY) * 0x9e3779b9u)) *
                 4294967295.);
    const auto& soil = table.soils()[site.soil - 1];
    float fertility = (site.topsoil ? soil.topsoil : soil.base).fertility;
    float bias =
        .25f * (site.region->humidity - .5f) + .15f * (fertility - .5f);
    float field = .63f * noise(g.regionScale, 13) +
                  .30f * noise(g.patchScale, 71) + .07f * noise(2, 97);
    const auto& form =
        field + bias > 1 - g.tallWeight ? g.tallForm : g.shortForm;
    float length =
        form.sample(std::lerp(noise(3, 217), float(visual & 65535) / 65535,
                              g.variation)) *
        multiplier(g, quality);
    return {best, visual, coverage, length, 1, length, coverage * length};
}
inline Patch at(const FloraSpeciesTable& table, const World& world, int x,
                int y, int z, const Tile& tile, const Event* event = nullptr,
                double day = 0) {
    auto [soil, top] = table.soilOfBlock(tile.block_id);
    if (!soil || !tile.coverDensity() || world.regions.empty()) return {};
    FloraSite s;
    s.region = &world.regions[size_t(z / WorldWrap::RegionSize) * world.width +
                              x / WorldWrap::RegionSize];
    s.cover = tile.cover;
    s.coverDensity = tile.coverDensity();
    s.soil = soil;
    s.topsoil = top;
    s.surfaceY = y;
    s.generatorVersion = world.generatorVersion;
    s.context = world.featureContext.get();
    if (event && event->block != tile.block_id) event = nullptr;
    if (event && event->state == State::Cleared) return {};
    int q = world.soilQualityAt(x, z);
    auto patch = sample(table, world, x, z, s, q, event ? event->species : 0);
    if (!event || !patch.rule) return patch;
    const auto& g = patch.rule->recipe;
    const bool seeded =
        event->state == State::Planted || event->state == State::Regrowing;
    patch.growth =
        float(std::clamp((day - event->day) * soil_quality::growthRate(q) /
                             (seeded ? g.maturity : g.recovery),
                         0., 1.));
    float initial = seeded ? .005f : std::min(g.stubble, patch.mature * .5f);
    patch.height = std::lerp(initial, patch.mature, patch.growth);
    patch.biomass *= patch.growth;
    return patch;
}
}  // namespace grass
