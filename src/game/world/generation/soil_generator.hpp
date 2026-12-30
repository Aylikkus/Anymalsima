#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

#include "core/assets_api.hpp"
#include "generation/noise_3d.hpp"
#include "items/block.hpp"
#include "items/soil.hpp"
#include "world/consts.hpp"
#include "world/generation/region.hpp"
#include "world/topology/surface_topology.hpp"

// An immutable, resolved profile. Safe to copy into generation jobs; no asset
// pointers or mutable random engines are accessed by column workers.
struct SoilProfile {
    uint8_t soil_id = 0;
    uint8_t block_id = 0;
    uint8_t topsoil_block_id = 0;
    std::array<int, 2> depth_m{0, 0};
    std::array<int, 2> topsoil_depth_m{0, 0};
    uint32_t seed = 0;
};

struct SoilColumn {
    std::array<RegionLayer, 2> layers{};
    int count = 0;
    int depth_m = 0;
    // Ground cover of the column's top topsoil tile (GroundCover id, 0 =
    // none) and its density 0-15. Set by TerrainSampler::soil.
    uint8_t cover = 0;
    uint8_t coverDensity = 0;
    bool riverSediment = false;
    // A landmark edifice exposes its own rock instead of the region's strata.
    // The distant material map uses this to match the detailed basalt faces.
    bool rockExposed = false;
};

class SoilGenerator {
   public:
    static bool allowed(const SoilPlacement& p, const Region& r,
                        const features::Context* context = nullptr) {
        return allowed(p, r, r.land_height_m < SEA_LEVEL_Y, context);
    }

    static bool allowed(const SoilPlacement& p, const Region& r, bool submerged,
                        const features::Context* context = nullptr) {
        const auto contains = [](const auto& values, auto value) {
            return values.empty() || std::find(values.begin(), values.end(),
                                               value) != values.end();
        };
        if (!p.allow_underwater && submerged) return false;
        if (!contains(p.allowed_land, r.land) ||
            !contains(p.allowed_biomes, r.biome))
            return false;
        if (r.humidity < p.humidity_range[0] ||
            r.humidity > p.humidity_range[1] ||
            r.temperature_c < p.temperature_range_c[0] ||
            r.temperature_c > p.temperature_range_c[1])
            return false;
        for (auto f : p.required_features)
            if (!r.hasFeature(f, context)) return false;
        for (auto f : p.forbidden_features)
            if (r.hasFeature(f, context)) return false;
        return true;
    }

    static SoilProfile select(const Region& r, const IAssets& assets,
                              uint32_t seed,
                              const features::Context* context = nullptr) {
        SoilProfile result;
        result.seed = seed;
        if (!assets.hasStorage<Soil>()) return result;
        const auto& soils = assets.getStorage<Soil>();
        // Name order makes selection independent of manifest/file ordering.
        std::vector<const Soil*> ordered;
        for (const auto& s : soils.items) ordered.push_back(&s);
        std::sort(ordered.begin(), ordered.end(),
                  [](auto a, auto b) { return a->name < b->name; });
        int priority = std::numeric_limits<int>::lowest();
        double total = 0;
        for (const auto* s : ordered)
            for (const auto& p : s->placement)
                if (allowed(p, r, context)) {
                    if (p.priority > priority) {
                        priority = p.priority;
                        total = 0;
                    }
                    if (p.priority == priority) total += p.weight;
                }
        if (total <= 0) return result;
        double choice = unit(r.coord.x, r.coord.y, seed) * total;
        const Soil* selected = nullptr;
        for (const auto* s : ordered) {
            for (const auto& p : s->placement) {
                if (p.priority != priority || !allowed(p, r, context)) continue;
                selected = s;
                choice -= p.weight;
                if (choice < 0) break;
            }
            if (choice < 0) break;
        }
        if (!selected) return result;
        const auto& blocks = assets.getStorage<Block>();
        result.soil_id = selected->id;
        result.block_id = blocks.get(selected->block_name).id;
        result.depth_m = selected->depth_m;
        result.topsoil_depth_m = selected->topsoil_depth_m;
        if (selected->topsoil_block_name && r.land_height_m >= SEA_LEVEL_Y &&
            r.vegetation != VegetationType::NONE)
            result.topsoil_block_id =
                blocks.get(*selected->topsoil_block_name).id;
        return result;
    }

    // periodX/periodZ: world periods in tiles when an axis wraps (0: none).
    // Single-octave fields for canonical soil columns. Sample the centre
    // so a reflected cell and its signed image have exactly the same phase.
    static double columnField(double x, double z, int scale, uint32_t seed,
                              int periodX, int periodZ, bool sphere) {
        if (!sphere || periodX <= 0)
            return field(x, z, scale, seed, periodX, periodZ);
        const auto d =
            sphere_octahedral::directionFromAtlas(x + .5, z + .5, periodX);
        const double f = periodX / (2 * std::numbers::pi * scale);
        return generation::Noise3D(seed).value(d.x * f, d.y * f, d.z * f);
    }

    static SoilColumn sample(const SoilProfile& p, const Region& r, int64_t x,
                             int64_t z, int periodX = 0, int periodZ = 0,
                             bool force = false, int minimumDepth = 0,
                             bool sphere = false) {
        SoilColumn out;
        if (!p.block_id) return out;
        const double exposure =
            columnField(x, z, 16, p.seed ^ 0x93a70u, periodX, periodZ, sphere);
        double threshold = 0.04;
        if (r.land == LandType::MOUNTAINS) threshold = 0.55;
        if (r.land == LandType::PEAK) threshold = 0.75;
        if (r.hasFeature(FeatureMask::CLIFF)) threshold = 0.82;
        if (r.hasFeature(FeatureMask::DESERT_DUNES)) threshold = 0;
        // A carved wetland bed or rim keeps its local soil even where the
        // regional exposure field would normally leave a rocky patch.
        if (!force && exposure < threshold) return out;
        const double variation =
            columnField(x, z, 48, p.seed ^ 0x471b9u, periodX, periodZ, sphere);
        const auto interpolate = [](const std::array<int, 2>& range, double t) {
            return static_cast<int>(std::min<double>(
                range[1],
                range[0] + std::floor(t * (double(range[1]) - range[0] + 1))));
        };
        int depth = std::max(minimumDepth, interpolate(p.depth_m, variation));
        if (r.land == LandType::MOUNTAINS || r.land == LandType::PEAK)
            depth = std::min(depth, std::max(2, minimumDepth));
        // Never replace beyond the finite geology represented by this world.
        depth = std::min(depth, std::max(0, r.land_height_m));
        if (depth <= 0) {
            if (!force || r.land_height_m <= 0) return out;
            depth = 1;
        }
        const int top =
            p.topsoil_block_id
                ? std::min(depth, interpolate(p.topsoil_depth_m, variation))
                : 0;
        if (top > 0)
            out.layers[out.count++] = {RegionLayerType::Soil,
                                       p.topsoil_block_id,
                                       top,
                                       0,
                                       0,
                                       p.soil_id,
                                       true};
        if (depth > top)
            out.layers[out.count++] = {RegionLayerType::Soil,
                                       p.block_id,
                                       depth - top,
                                       top,
                                       0,
                                       p.soil_id,
                                       false};
        out.depth_m = depth;
        return out;
    }

   public:
    // Stable world-coordinate fields shared with terrain/profile blending.
    static double unit(int64_t x, int64_t z, uint32_t seed) {
        uint64_t h = static_cast<uint64_t>(x) * 0x9e3779b97f4a7c15ULL;
        h ^= static_cast<uint64_t>(z) * 0xbf58476d1ce4e5b9ULL;
        h ^= seed;
        h ^= h >> 30;
        h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27;
        h *= 0x94d049bb133111ebULL;
        h ^= h >> 31;
        return (h >> 11) * 0x1.0p-53;
    }
    // Lattice along X that repeats every periodX tiles: periodX / scale
    // rounded to whole cells, each slightly resized to fit. periodX <= 0
    // keeps the plain lattice of the given scale.
    struct PeriodicAxis {
        double cell;
        int64_t cells;  // 0: not periodic
        static PeriodicAxis of(int scale, int period) {
            if (period <= 0) return {double(scale), 0};
            const int64_t cells =
                std::max<int64_t>(1, std::llround(double(period) / scale));
            return {double(period) / double(cells), cells};
        }
        int64_t wrap(int64_t index) const {
            if (!cells || (index >= 0 && index < cells)) return index;
            const int64_t r = index % cells;
            return r < 0 ? r + cells : r;
        }
    };
    // Smooth value noise in [0, 1]; periodic in X and Z when the periods are
    // positive.
    static double field(double x, double z, int scale, uint32_t seed,
                        int periodX = 0, int periodZ = 0) {
        return field(x, z, scale, seed, PeriodicAxis::of(scale, periodX),
                     PeriodicAxis::of(scale, periodZ));
    }
    static double field(double x, double z, int scale, uint32_t seed,
                        PeriodicAxis axisX, PeriodicAxis axisZ = {0, 0}) {
        const double ux = double(x) / axisX.cell;
        const auto gx = static_cast<int64_t>(std::floor(ux));
        const double zCell = axisZ.cell > 0 ? axisZ.cell : double(scale);
        const double uz = double(z) / zCell;
        const auto gz = static_cast<int64_t>(std::floor(uz));
        double tx = ux - gx;
        double tz = uz - gz;
        tx = tx * tx * (3 - 2 * tx);
        tz = tz * tz * (3 - 2 * tz);
        const int64_t x0 = axisX.wrap(gx), x1 = axisX.wrap(gx + 1);
        const int64_t z0 = axisZ.wrap(gz), z1 = axisZ.wrap(gz + 1);
        return std::lerp(std::lerp(unit(x0, z0, seed), unit(x1, z0, seed), tx),
                         std::lerp(unit(x0, z1, seed), unit(x1, z1, seed), tx),
                         tz);
    }
};
