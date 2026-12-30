#pragma once

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "items/block.hpp"
#include "world/consts.hpp"
#include "world/generation/region.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/world.hpp"

class LayersGenerator {
   public:
    explicit LayersGenerator(const WorldGenSettings &settings,
                             const IAssets *assets,
                             const features::Context *context = nullptr)
        : settings(settings), assets(assets), context(context) {}

    static float maxAquiferSaturation(const Region &region, int depth) {
        return waterInfluence(region) * pressureFactor(float(depth));
    }

    // A neighboring stack is optional when blending across a contact. The
    // stack that owns the column still requires valid bedrock definitions.
    std::vector<RegionLayer> get(const Region &region, int y_limit = 0,
                                 bool allowMissing = false) {
        const auto &rocks = assets->getStorage<Rock>();
        const auto &blocks = assets->getStorage<Block>();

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

        // 2. collect bedrock candidates for the bottom band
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

        if (baseCandidates.empty()) {
            if (allowMissing) return {};
            throw std::runtime_error(
                "Can't choose base rock on region! Please add more rocks!");
        }

        const int ceiling = region.land_height_m;
        const int neededDepth =
            y_limit != 0 ? std::min(ceiling, y_limit) : ceiling;
        if (neededDepth <= 0) {
            const Rock *rock = baseCandidates.front();
            return {RegionLayer(RegionLayerType::Rock,
                                blocks.get(rock->block_name).id, 0, 0, 0,
                                rock->id)};
        }
        const int floorY = std::max(0, ceiling - neededDepth);

        const int periodX =
            settings.width > 0 ? settings.width * WorldWrap::RegionSize : 0;
        const int periodZ =
            settings.height > 0 ? settings.height * WorldWrap::RegionSize : 0;
        const bool sphere = settings.isSphere();
        // Strata are evaluated from the region centre in world tile space.
        // Every band uses the same absolute elevation in every region, so
        // neighboring columns agree on rock material at the same Y.
        const double wx =
            (double(region.coord.x) + 0.5) * WorldWrap::RegionSize;
        const double wz =
            (double(region.coord.y) + 0.5) * WorldWrap::RegionSize;

        std::vector<RegionLayer> bottomUp;
        const Rock *prevRock = nullptr;
        int y = 0;
        int band = 0;
        std::vector<const Rock *> usable;
        while (y < ceiling) {
            const int thickness = bandThickness(band);
            const int yEnd = y + thickness;
            const auto &allowed = band == 0 ? baseCandidates : candidates;

            const std::vector<const Rock *> *pool = &allowed;
            if (band != 0 && prevRock) {
                usable.clear();
                for (auto rock : allowed)
                    if (canFollow(prevRock, rock)) usable.push_back(rock);
                if (!usable.empty()) pool = &usable;
            }

            const double field =
                rockField(wx, wz, band, periodX, periodZ, sphere);
            const double choice = SoilGenerator::columnField(
                wx, wz, 6 * WorldWrap::RegionSize,
                uint32_t(settings.feature_seed) ^ 0x63686f69u ^
                    (uint32_t(band + 1) * 0x85ebca6bu),
                periodX, periodZ, sphere);
            const Rock *rock = pickRock(*pool, field, choice);
            if (!rock) {
                if (allowMissing) return {};
                throw std::runtime_error(
                    "Can't choose rock band on region! Please add more "
                    "rocks!");
            }
            prevRock = rock;

            const int lo = std::max(y, floorY);
            const int hi = std::min(yEnd, ceiling);
            if (lo < hi) {
                RegionLayer layer(RegionLayerType::Rock,
                                  blocks.get(rock->block_name).id, hi - lo,
                                  ceiling - hi, 0, rock->id);
                applyTransforms(layer, rocks, blocks, region);
                applyAquifer(layer, rocks, region);
                bottomUp.push_back(layer);
            }

            y = yEnd;
            ++band;
        }

        std::reverse(bottomUp.begin(), bottomUp.end());
        std::vector<RegionLayer> result;
        result.reserve(bottomUp.size());
        for (auto &layer : bottomUp) {
            if (!result.empty()) {
                auto &back = result.back();
                const bool contiguous =
                    back.depth_from_surface_m + back.thickness_m ==
                    layer.depth_from_surface_m;
                if (contiguous && back.type == layer.type &&
                    back.block_id == layer.block_id &&
                    back.data_id == layer.data_id &&
                    back.aquifer_saturation == layer.aquifer_saturation &&
                    back.topsoil == layer.topsoil) {
                    back.thickness_m += layer.thickness_m;
                    continue;
                }
            }
            result.push_back(layer);
        }
        return result;
    }

   private:
    const WorldGenSettings &settings;
    const IAssets *assets;
    const features::Context *context;

    static int bandThickness(int band, uint32_t seed) {
        const double unit = SoilGenerator::unit(band, 0, seed ^ 0x62616e64u);
        return 4 + int(unit * 11.0);  // 4..14 m bands
    }

    int bandThickness(int band) const {
        return bandThickness(band, uint32_t(settings.feature_seed));
    }

    double rockField(double x, double z, int band, int periodX, int periodZ,
                     bool sphere) const {
        constexpr int PrimaryScale = 8 * WorldWrap::RegionSize;
        constexpr int SecondaryScale = 3 * WorldWrap::RegionSize;
        const uint32_t salt = uint32_t(band + 1) * 0x9e3779b1u;
        const uint32_t seed = uint32_t(settings.feature_seed);
        const double primary = SoilGenerator::columnField(
            x, z, PrimaryScale, seed ^ 0x726f636bu ^ salt, periodX, periodZ,
            sphere);
        const double secondary = SoilGenerator::columnField(
            x, z, SecondaryScale, seed ^ 0x636c7573u ^ salt, periodX, periodZ,
            sphere);
        return 0.72 * primary + 0.28 * secondary;
    }

    void applyTransforms(RegionLayer &layer, const DataStorage<Rock> &rocks,
                         const DataStorage<Block> &blocks,
                         const Region &region) const {
        const int absoluteTopY =
            region.land_height_m - layer.depth_from_surface_m;
        // Metamorphism follows the shared absolute strata instead of each
        // region's surface, so adjacent regions transform the same bed.
        int depth_m = std::max(0, SEA_LEVEL_Y - absoluteTopY);
        bool transform_end = false;
        while (!transform_end) {
            bool transformed = false;
            const Rock &r = rocks.get(layer.data_id);
            const auto &transforms = r.transforms;
            for (const auto &tr : transforms) {
                if (tr.min_depth_m && depth_m < tr.min_depth_m) continue;

                const Rock &newRock = rocks.get(tr.result);
                if (!isRockAllowed(newRock, region, true)) continue;

                layer.block_id = blocks.get(newRock.block_name).id;
                layer.data_id = newRock.id;
                transformed = true;
            }
            if (!transformed) transform_end = true;
        }
    }

    void applyAquifer(RegionLayer &layer, const DataStorage<Rock> &rocks,
                      const Region &region) const {
        if (layer.type != RegionLayerType::Rock) return;
        const Rock &r = rocks.get(layer.data_id);
        const auto &p = r.properties;
        if (p.porosity < 0.02f && p.permeability < 0.005f) return;

        const int depth = layer.depth_from_surface_m;
        const float porosityFactor = std::clamp(p.porosity / 0.3f, 0.0f, 1.0f);
        const float permeabilityFactor =
            std::clamp(p.permeability / 0.1f, 0.0f, 1.0f);
        const float saturation = waterInfluence(region) *
                                 std::sqrt(permeabilityFactor) *
                                 porosityFactor * pressureFactor(depth);
        if (saturation >= 0.1f) layer.aquifer_saturation = saturation;
    }

    static float waterInfluence(const Region &region) {
        return std::exp(-region.water_distance / 50.f);
    }

    static float pressureFactor(float depth) {
        return .3f + .7f * std::clamp(depth / 500.f, 0.f, 1.f);
    }

    bool isRockAllowed(const Rock &rock, const Region &r,
                       bool metamorphic = false) const {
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
            if (!r.hasFeature(f, context)) return false;

        for (auto f : rock.placement.forbidden_features)
            if (r.hasFeature(f, context)) return false;

        return true;
    }

    static float rockBias(const Rock *rock) {
        return std::hash<std::string>{}(rock->name) % 1000 / 1000.0f;
    }

    const Rock *pickRock(const std::vector<const Rock *> &candidates,
                         double field, double choice) const {
        double total = 0.0;
        for (auto rock : candidates) {
            const double d = std::abs(field - rockBias(rock));
            total += double(rock->placement.weight) * std::exp(-d * 8.0);
        }
        if (total <= 0.0)
            return candidates.empty() ? nullptr : candidates.back();
        const double target = choice * total;
        double acc = 0.0;
        for (auto rock : candidates) {
            const double d = std::abs(field - rockBias(rock));
            acc += double(rock->placement.weight) * std::exp(-d * 8.0);
            if (target <= acc) return rock;
        }
        return candidates.back();
    }

    bool canFollow(const Rock *prev, const Rock *next) const {
        if (!prev) return true;

        // intrusive should not appear above sedimentary
        if (prev->category == RockType::SEDIMENTARY &&
            next->category == RockType::IGNEOUS_INTRUSIVE)
            return false;

        return true;
    }
};
