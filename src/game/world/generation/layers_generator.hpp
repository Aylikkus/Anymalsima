#pragma once

#include <random>

#include "generation/perlin_noise.hpp"
#include "items/block.hpp"
#include "world/generation/region.hpp"
#include "world/world.hpp"

class LayersGenerator {
   public:
    explicit LayersGenerator(const WorldGenSettings &settings,
                             const IAssets *assets)
        : settings(settings),
          assets(assets),
          rockNoise(settings.feature_seed + 1337) {}

    static float maxAquiferSaturation(const Region &region, int depth) {
        return waterInfluence(region) * pressureFactor(float(depth));
    }

    // A neighboring stack is optional when blending across a contact. The
    // stack that owns the column still requires valid bedrock definitions.
    std::vector<RegionLayer> get(const Region &region, int y_limit = 0,
                                 bool allowMissing = false) {
        // Coordinate-local state: independent of streaming and worker order.
        std::seed_seq seed{uint32_t(settings.feature_seed), region.coord.x,
                           region.coord.y, uint32_t{0x726f636b}};
        std::mt19937 rng(seed);
        /* ROCKS */

        const auto &rocks = assets->getStorage<Rock>();
        const auto &blocks = assets->getStorage<Block>();

        std::vector<RegionLayer> result;

        // 1. collect candidates
        std::vector<const Rock *> candidates;
        rocks.forEach([&](const Rock &rock) {
            if (isRockAllowed(rock, region)) candidates.push_back(&rock);
        });

        if (candidates.empty()) {
            if (allowMissing) return {};
            throw std::runtime_error(
                "Can't place rocks on region. Please add more rocks!");
        }

        // 2. pick base rock (bottom)
        std::vector<const Rock *> baseCandidates;

        for (auto rock : candidates) {
            if (region.crust == CrustType::CONTINENTAL &&
                (rock->category == RockType::IGNEOUS_INTRUSIVE ||
                 rock->category == RockType::SEDIMENTARY))
                baseCandidates.push_back(rock);

            else if (region.crust == CrustType::OCEANIC &&
                     rock->category == RockType::IGNEOUS_EXTRUSIVE)
                baseCandidates.push_back(rock);

            else if (region.crust == CrustType::TRANSITIONAL &&
                     rock->category == RockType::SEDIMENTARY)
                baseCandidates.push_back(rock);
        }

        // large-scale blobs
        float field = rockNoise.fbmTileable(
            region.coord.x * 0.01f, region.coord.y * 0.01f,
            settings.width * 0.01f, settings.height * 0.01f);

        const Rock *base = pickRock(baseCandidates, field, dist(rng));
        if (!base) {
            if (allowMissing) return {};
            throw std::runtime_error(
                "Can't choose base rock on region! Please add more rocks!");
        }

        int neededDepth;
        if (y_limit != 0) {
            neededDepth = std::min(region.land_height_m, y_limit);
        } else {
            neededDepth = region.land_height_m;
        }
        int depth = 0;

        // base layer
        {
            int thickness;
            if (base->body_size_m.has_value())
                thickness = base->body_size_m->first +
                            dist(rng) * (base->body_size_m->second -
                                         base->body_size_m->first);
            else {
                thickness = 10 + dist(rng) * 20;  // 10 - 30 m fallback
            }

            if (depth + thickness > neededDepth)
                thickness = neededDepth - depth;

            int depth_from_surface = neededDepth - (depth + thickness);

            result.push_back(RegionLayer(
                RegionLayerType::Rock, blocks.get(base->block_name).id,
                thickness, depth_from_surface, 0, base->id));

            depth += thickness;
        }

        // 3. add upper layers
        const Rock *prevRock = base;
        while (depth < neededDepth) {
            const Rock *rock = pickRock(candidates, field, dist(rng));

            if (!canFollow(prevRock, rock)) continue;

            int thickness;

            if (rock->body_size_m.has_value()) {
                thickness = rock->body_size_m->first +
                            dist(rng) * (rock->body_size_m->second -
                                         rock->body_size_m->first);
            } else {
                thickness = dist(rng) * 5;
            }

            if (thickness < 1) {
                continue;
            }

            if (depth + thickness > neededDepth)
                thickness = neededDepth - depth;

            if (thickness <= 0) break;

            int depth_from_surface = neededDepth - (depth + thickness);
            result.push_back(RegionLayer(
                RegionLayerType::Rock, blocks.get(rock->block_name).id,
                thickness, depth_from_surface, 0, rock->id));
            prevRock = rock;

            depth += thickness;
        }

        // 4. apply transforms (metamorphism)
        for (auto &layer : result) {
            int depth_m = layer.depth_from_surface_m;

            bool transform_end = false;

            while (!transform_end) {
                bool transformed = false;
                const Rock &r = rocks.get(layer.data_id);
                const auto &transforms = r.transforms;
                for (const auto &tr : transforms) {
                    if (tr.min_depth_m && depth_m < tr.min_depth_m) {
                        continue;
                    }

                    const Rock &newRock = rocks.get(tr.result);

                    if (!isRockAllowed(newRock, region, true)) {
                        continue;
                    }

                    layer.block_id = blocks.get(newRock.block_name).id;
                    layer.data_id = newRock.id;
                    transformed = true;
                }

                if (!transformed) transform_end = true;
            }
        }

        std::reverse(result.begin(), result.end());

        /* AQUIFERS */

        const float moisture = waterInfluence(region);

        for (auto &layer : result) {
            if (layer.type != RegionLayerType::Rock) continue;

            const Rock &r = rocks.get(layer.data_id);

            const auto &p = r.properties;

            if (p.porosity < 0.02f && p.permeability < 0.005f) continue;

            float depth = layer.depth_from_surface_m;

            float porosityFactor = std::clamp(p.porosity / 0.3f, 0.0f, 1.0f);
            float permeabilityFactor =
                std::clamp(p.permeability / 0.1f, 0.0f, 1.0f);

            float flowFactor = std::sqrt(permeabilityFactor);
            float storageFactor = porosityFactor;
            float saturation =
                moisture * flowFactor * storageFactor * pressureFactor(depth);

            if (saturation < 0.1f) continue;

            layer.aquifer_saturation = saturation;
        }

        return result;
    }

   private:
    const WorldGenSettings &settings;
    const IAssets *assets;
    std::uniform_real_distribution<float> dist{0.0f, 1.0f};
    PerlinNoise rockNoise;

    static float waterInfluence(const Region &region) {
        return std::exp(-region.water_distance / 50.f);
    }

    static float pressureFactor(float depth) {
        return .3f + .7f * std::clamp(depth / 500.f, 0.f, 1.f);
    }

    bool isRockAllowed(const Rock &rock, const Region &r,
                       bool metamorphic = false) {
        if (!metamorphic && rock.category == RockType::METAMORPHIC)
            return false;

        if (!rock.placement.allow_underwater && r.height < 0.5f) return false;

        if (!rock.placement.allowed_land.empty()) {
            const auto &allowed = rock.placement.allowed_land;
            const auto includes = [&](LandType land) {
                return std::find(allowed.begin(), allowed.end(), land) !=
                       allowed.end();
            };
            // Draining a lowland leaves its original bedrock underneath.
            if (!includes(r.land) && !(r.land == LandType::DEPRESSION &&
                                       includes(elevationLandType(r.height))))
                return false;
        }

        if (!rock.placement.allowed_crust.empty()) {
            if (std::find(rock.placement.allowed_crust.begin(),
                          rock.placement.allowed_crust.end(),
                          r.crust) == rock.placement.allowed_crust.end())
                return false;
        }

        for (auto f : rock.placement.required_features)
            if (!r.hasFeature(f)) return false;

        for (auto f : rock.placement.forbidden_features)
            if (r.hasFeature(f)) return false;

        return true;
    }

    const Rock *pickRock(const std::vector<const Rock *> &candidates,
                         float field, float rnd) {
        auto computeWeight = [](const Rock *rock, float field) {
            float base = rock->placement.weight;

            float rockBias =
                std::hash<std::string>{}(rock->name) % 1000 / 1000.0f;

            float d = std::abs(field - rockBias);

            // gaussian-like falloff
            float spatial = std::exp(-d * 8.0f);

            return base * spatial;
        };
        float total = 0.0f;

        for (auto r : candidates) total += computeWeight(r, field);

        float acc = 0.0f;

        for (auto r : candidates) {
            acc += computeWeight(r, field);
            if (rnd <= acc / total) return r;
        }

        return candidates.empty() ? nullptr : candidates.back();
    }

    bool canFollow(const Rock *prev, const Rock *next) {
        if (!prev) return true;

        // intrusive should not appear above sedimentary
        if (prev->category == RockType::SEDIMENTARY &&
            next->category == RockType::IGNEOUS_INTRUSIVE)
            return false;

        return true;
    }
};