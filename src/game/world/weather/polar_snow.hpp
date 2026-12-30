#pragma once

#include <vector>

#include "world/chunk/chunk.hpp"
#include "world/climate/world_climate.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/save/world_meta.hpp"
#include "world/weather/snow_settlement.hpp"

namespace snow::polar {

// Generator 28 starts at 08:00 on the first day. Keep that date in the
// baseline even when visiting a footprint much later.
inline constexpr double StartingDay = 8.0 / 24.0;
inline constexpr int SeasonStepDays = 5;
inline constexpr int PermanentOnly = -1;
inline constexpr double FullSeasonalCoverC = -12.;
inline constexpr double BareSeasonalGroundC = 1.;
inline constexpr double SnowlineVariationC = 2.;

inline int seasonDay(double days) {
    return world_calendar::fromDays(days).dayOfYear / SeasonStepDays *
           SeasonStepDays;
}

inline bool supported(const World& world) {
    return world.generatorVersion >= WorldMeta::PolarPackVersion &&
           world.width > 0 && world.height > 1 && !world.regions.empty();
}

// Test the same region centres used by the continuous snow field. A patch
// saturated at either end of both seasons has identical seasonal stock.
inline bool seasonChanges(const World& world, int x0, int z0, int x1, int z1,
                          int before, int after) {
    if (before == after || !supported(world)) return false;
    constexpr int size = WorldWrap::RegionSize;
    const auto first = [](int tile) {
        return int(std::floor(double(tile) / size - .5));
    };
    const auto wrap = world.wrap();
    const auto regionAt = [](int tile) {
        return int(std::floor(double(tile) / size));
    };
    bool fixed = true;
    for (int rz = regionAt(z0); fixed && rz <= regionAt(z1); ++rz) {
        const int z = wrap.wrapsZ() ? int(wrap.wrapRegionZ(rz))
                                    : std::clamp(rz, 0, world.height - 1);
        for (int rx = regionAt(x0); rx <= regionAt(x1); ++rx) {
            const auto i = size_t(z) * world.width + wrap.wrapRegion(rx);
            if (!world.regions[i].hasOperation(TerrainOp::PolarCap)) {
                fixed = false;
                break;
            }
        }
    }
    if (fixed) return false;
    if (before == PermanentOnly || after == PermanentOnly) return true;
    const int startZ = wrap.wrapsZ() ? first(z0) : std::max(0, first(z0));
    const int endZ = wrap.wrapsZ()
                         ? first(z1) + 1
                         : std::clamp(first(z1) + 1, 0, world.height - 1);
    bool cold = true, warm = true;
    for (int row = startZ; row <= endZ; ++row) {
        const int z = wrap.wrapsZ() ? int(wrap.wrapRegionZ(row))
                                    : std::clamp(row, 0, world.height - 1);
        const float oldOffset =
            world_climate::seasonalOffsetC(z, world.height, before);
        const float newOffset =
            world_climate::seasonalOffsetC(z, world.height, after);
        for (int x = first(x0); x <= first(x1) + 1; ++x) {
            const auto rx = world.wrap().wrapRegion(x);
            const float mean =
                world.regions[size_t(z) * world.width + rx].temperature_c;
            cold &= mean + std::max(oldOffset, newOffset) <=
                    FullSeasonalCoverC - SnowlineVariationC;
            warm &= mean + std::min(oldOffset, newOffset) >=
                    BareSeasonalGroundC + SnowlineVariationC;
            if (!cold && !warm) return true;
        }
    }
    return false;
}

inline double latitude(int height, int z) {
    return std::abs(2 * (z + .5) / (double(height) * WorldWrap::RegionSize) -
                    1);
}

inline bool eligibleLatitude(int generatorVersion, int height, int z) {
    return generatorVersion >= WorldMeta::PolarPackVersion && height > 1 &&
           z >= 0 && z < height * WorldWrap::RegionSize &&
           latitude(height, z) > .72;
}

inline bool eligibleLatitude(const World& world, int z) {
    return world.width > 0 && !world.regions.empty() &&
           eligibleLatitude(world.generatorVersion, world.height, z);
}

// Owner-thread sampler of the immutable starting climate. Only the visited
// region centres are evaluated and neighbouring footprints share the result.
inline std::optional<PackRun> fixturePack(const World& world,
                                          const TilePos& fixture, int x,
                                          int z) {
    const auto dx = world.wrap().deltaTile(x, fixture.x);
    if (dx < -3 || dx >= 3 || z < fixture.z || z >= fixture.z + 6)
        return std::nullopt;
    const auto base = fixture.y * UnitsPerCubicMetre;
    return PackRun{int32_t(base), int32_t(base + MaximumVolume)};
}

struct SurfaceSnapshot {
    uint8_t block = 0;
    bool initialPacks = true;
    int day = 0;
    std::optional<TilePos> fixture;
    std::map<ChunkColumn, std::shared_ptr<const PackTops>> edits;
    // Ground-resting loose snow tops. They ride on the current seasonal
    // pack, so the LOD keeps weather snow after its chunk unloads without
    // freezing the seasonal baseline beneath it.
    std::map<ChunkColumn, std::shared_ptr<const PackTops>> loose;
    // Surface ice tops in the same millionths-of-a-metre units. The distant
    // height field reads them so a frozen lake keeps its lid after unload.
    uint8_t iceBlock = 0;
    std::map<ChunkColumn, std::shared_ptr<const PackTops>> ice;
    // Generated feature thickness, one value per region.
    std::shared_ptr<const std::vector<uint8_t>> iceFeature;

    std::optional<int32_t> editedTop(int x, int z) const {
        return lookup(edits, x, z);
    }
    std::optional<int32_t> looseTop(int x, int z) const {
        return lookup(loose, x, z);
    }
    std::optional<int32_t> iceTop(int x, int z) const {
        return lookup(ice, x, z);
    }

   private:
    static std::optional<int32_t> lookup(
        const std::map<ChunkColumn, std::shared_ptr<const PackTops>>& map,
        int x, int z) {
        const auto column = map.find(
            {unsigned(x / Chunk::SIZE_X), unsigned(z / Chunk::SIZE_Z)});
        if (column == map.end()) return std::nullopt;
        const auto found = column->second->find({x, z});
        if (found == column->second->end()) return std::nullopt;
        return found->second;
    }

   public:
};

// Wide, nearly level ground can keep a deep pack. Relief in the
// surrounding metre limits both the starting stock and later accumulation.
inline double retention(const ColumnGenerationInput& ground) {
    const double slope = std::max(ground.slope, ground.snowSlope);
    const double shelter = std::max(0., 1 - slope);
    const double grade = slope / .10;
    return shelter * shelter / (1 + grade * grade);
}

inline Volume capacity(const ColumnGenerationInput& ground) {
    if (ground.glacier == GlacierSurface::Pointed) return 0;
    if (ground.glacier == GlacierSurface::Shoulder) return UnitsPerCubicMetre;
    // The Ice Grave keeps its full stock even on sloping or shaped ground.
    if (ground.snowDepth > 0)
        return std::min<Volume>(MaximumVolume,
                                Volume(ground.snowDepth) * UnitsPerCubicMetre);
    // A ramp holds at most one cell of draped snow.
    if (ground.groundShape.code()) return UnitsPerCubicMetre;
    return std::llround(MaximumVolume * retention(ground));
}

class Baselines {
   public:
    explicit Baselines(const World& world) : world(world) {}

    double depth(int x, int z, int day) const {
        if (!supported(world)) return 0;
        if (world.isSphere()) {
            // The atlas row is not a latitude on a sphere. Evaluate the shared
            // continuous direction and dated climate so polar packs sit at
            // both poles, not along atlas edges, and the equator stays bare.
            const auto canopy =
                world.topology().canonicalPoint(double(x), double(z));
            const auto direction = world.topology().directionAt(canopy);
            const SurfaceField field = SurfaceField::fromWorld(world);
            // Keep the ordinary baseline; features::polarWeight blends the
            // starting pack to the full frozen stock below.
            const auto sample = world_climate::at(
                world, canopy.x, canopy.z, double(day), std::nullopt, false);
            const double polar = smooth((std::abs(direction.y) - .55) / .36);
            const double supply = .35 + .65 * field.humidity(direction);
            const double amplitude =
                double(world_climate::seasonalAmplitudeSphere(direction.y));
            const double permanent =
                std::max(0., -(double(sample.meanC) + amplitude + 2.)) *
                supply * polar;
            if (day == PermanentOnly)
                return std::min(permanent, double(MaximumDepth));
            const double temp = double(sample.meanC + sample.seasonalC);
            double seasonalDepth = 0.;
            if (temp <= FullSeasonalCoverC - SnowlineVariationC) {
                seasonalDepth = .5 * supply;
            } else if (temp < BareSeasonalGroundC + SnowlineVariationC) {
                const double variation =
                    (2 * field.value(canopy.x, canopy.z, 48,
                                     world.genSettings.feature_seed) -
                     1) *
                    SnowlineVariationC;
                seasonalDepth =
                    .5 * supply *
                    smooth((BareSeasonalGroundC - temp - variation) /
                           (BareSeasonalGroundC - FullSeasonalCoverC));
            }
            return std::min(permanent + seasonalDepth, double(MaximumDepth));
        }
        if (world.wrap().wrapsZ())
            z = int(WorldWrap::mod(z, world.height * WorldWrap::RegionSize));
        else if (z < 0 || z >= world.height * WorldWrap::RegionSize)
            return 0;

        constexpr double size = WorldWrap::RegionSize;
        const double fx = (world.wrap().wrapTile(x) + .5) / size - .5;
        const double fz = (z + .5) / size - .5;
        const int gx = int(std::floor(fx)), gz = int(std::floor(fz));
        const double tx = fx - gx, tz = fz - gz;
        double mean = 0, humidity = 0, amplitude = 0, offset = 0;
        if (annual.empty()) annual.resize(world.height, Missing);
        if (date != day) {
            date = day;
            seasonal.assign(world.height, Missing);
        }
        for (int dz = 0; dz < 2; ++dz) {
            const int rz = world.wrap().wrapsZ()
                               ? int(world.wrap().wrapRegionZ(gz + dz))
                               : std::clamp(gz + dz, 0, world.height - 1);
            if (annual[rz] == Missing)
                annual[rz] =
                    world_climate::seasonalAmplitudeC(rz, world.height);
            if (seasonal[rz] == Missing)
                seasonal[rz] =
                    day == PermanentOnly
                        ? 0.f
                        : world_climate::seasonalOffsetC(rz, world.height, day);
            for (int dx = 0; dx < 2; ++dx) {
                const auto rx = world.wrap().wrapRegion(gx + dx);
                const auto& region =
                    world.regions[size_t(rz) * world.width + rx];
                const double weight = (dx ? tx : 1 - tx) * (dz ? tz : 1 - tz);
                mean += weight * region.temperature_c;
                humidity += weight * region.humidity;
                amplitude += weight * annual[rz];
                offset += weight * seasonal[rz];
            }
        }

        const double supply = .35 + .65 * humidity;
        const double polar = smooth((latitude(world.height, z) - .55) / .36);
        const double permanent =
            std::max(0., -(mean + amplitude + 2.)) * supply * polar;
        if (day == PermanentOnly)
            return std::min(permanent, double(MaximumDepth));
        const double temp = mean + offset;
        double seasonalDepth = 0.;
        if (temp <= FullSeasonalCoverC - SnowlineVariationC) {
            seasonalDepth = .5 * supply;
        } else if (temp < BareSeasonalGroundC + SnowlineVariationC) {
            const double variation =
                (2 * SoilGenerator::field(x, z, 48,
                                          world.genSettings.feature_seed,
                                          world.wrap().tiles) -
                 1) *
                SnowlineVariationC;
            seasonalDepth = .5 * supply *
                            smooth((BareSeasonalGroundC - temp - variation) /
                                   (BareSeasonalGroundC - FullSeasonalCoverC));
        }
        return std::min(permanent + seasonalDepth, double(MaximumDepth));
    }

    // Snow stock including the Ice Grave contribution, for callers that need
    // the blended depth rather than a pack run.
    double stock(int x, int z, int day) const {
        const float polarWeight = features::polarWeight(world, x, z);
        if (polarWeight == 1.f) return features::polarCap(world).snow_m;
        const double ordinary = depth(x, z, day);
        return ordinary +
               (double(features::polarCap(world).snow_m) - ordinary) *
                   polarWeight;
    }

    std::optional<PackRun> at(int x, int z, const ColumnGenerationInput& ground,
                              int day = 0) const {
        const float polarWeight = features::polarWeight(world, x, z);
        if (ground.generatedWet && !features::polarCap(world).freeze_to_bed)
            return std::nullopt;
        if (polarWeight == 1.f)
            return runAbove(ground.generatedWet ? ground.water.topTile() + 1
                                                : ground.surface_y + 1,
                            features::polarCap(world).snow_m);
        if (ground.generatedWet) {
            if (polarWeight <= 0.f || !ground.water.wet()) return std::nullopt;
            return runAbove(
                ground.water.topTile() + 1,
                double(features::polarCap(world).snow_m) * polarWeight);
        }
        if (ground.glacier == GlacierSurface::None &&
            !ground.groundShape.code() && ground.slope >= 1 &&
            polarWeight <= 0.f)
            return std::nullopt;
        const double ordinary = depth(x, z, day);
        return run(ground,
                   ordinary + (features::polarCap(world).snow_m - ordinary) *
                                  polarWeight,
                   polarWeight);
    }

    // Deep snow fills the space above a ramp up to the ramp's own cell top.
    // It never builds a tower above the adjacent ground. A shallow stock
    // leaves only a toe wedge. fullWeight fades retention out in an Ice
    // Grave core, where every column carries the full stock.
    static std::optional<PackRun> run(const ColumnGenerationInput& ground,
                                      double stock, float fullWeight = 0.f) {
        if (stock <= 0) return std::nullopt;
        const int base = ground.surface_y;
        // Each terrace has a horizontal top even where its neighbours are
        // lower. Keep a shallow continuous cap instead of deep isolated drifts.
        if (ground.glacier == GlacierSurface::Pointed) return std::nullopt;
        if (ground.glacier == GlacierSurface::Shoulder)
            return runAbove(base + 1, std::min(stock, 1.));
        if (ground.groundShape.code() && fullWeight <= 0.f) {
            if (stock >= .05)
                return PackRun{int32_t(base * UnitsPerCubicMetre),
                               int32_t((base * UnitsPerCubicMetre) +
                                       std::llround(std::min(stock, 1.) *
                                                    UnitsPerCubicMetre))};
            const Volume wedge =
                std::llround(std::min(stock, .5) * .1 * UnitsPerCubicMetre);
            if (!wedge) return std::nullopt;
            return PackRun{int32_t(base * UnitsPerCubicMetre),
                           int32_t(base * UnitsPerCubicMetre + wedge)};
        }
        const int groundBase = base + 1;
        const double kept = stock * retention(ground);
        const Volume volume =
            std::llround(std::clamp(std::lerp(kept, stock, double(fullWeight)),
                                    0., double(WORLD_HEIGHT_Y - groundBase)) *
                         UnitsPerCubicMetre);
        if (!volume) return std::nullopt;
        return PackRun{int32_t(groundBase * UnitsPerCubicMetre),
                       int32_t(groundBase * UnitsPerCubicMetre + volume)};
    }

    // A pack resting on an explicit surface (ice top or ground top).
    static std::optional<PackRun> runAbove(int base, double stockMetres) {
        if (stockMetres <= 0 || base < 0 || base >= WORLD_HEIGHT_Y)
            return std::nullopt;
        const Volume volume = std::llround(
            std::clamp(stockMetres, 0.0, double(WORLD_HEIGHT_Y - base)) *
            UnitsPerCubicMetre);
        if (!volume) return std::nullopt;
        return PackRun{int32_t(base * UnitsPerCubicMetre),
                       int32_t(base * UnitsPerCubicMetre + volume)};
    }

   private:
    static double smooth(double value) {
        const double t = std::clamp(value, 0., 1.);
        return t * t * (3. - 2. * t);
    }

    const World& world;
    static constexpr float Missing = 1000.f;
    mutable std::vector<float> annual;
    mutable std::vector<float> seasonal;
    mutable int date = -2;
};

}  // namespace snow::polar
