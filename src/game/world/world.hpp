#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/assets_api.hpp"
#include "core/geometry.hpp"
#include "render/vertex.hpp"
#include "world/enums.hpp"
#include "world/generation/features/effects.hpp"
#include "world/generation/region.hpp"
#include "world/generation/soil_quality.hpp"
#include "world/generation/vegetation_flags.hpp"
#include "world/save/world_meta.hpp"
#include "world/world_entity.hpp"
#include "world/world_wrap.hpp"

namespace features {
struct Catalog;
struct Context;
}  // namespace features

class GeneratedHydrology;
class Reservoirs;
class SurfaceTopology;

struct RiverPolyline {
    std::vector<std::pair<Vec2, float>> path;
    // Frame (0 = identity, 1 = rotate 180) of each path point when the path is
    // stored in a signed unwrapped sphere chart. Empty for a torus or for a
    // legacy payload; consumers then treat every point as identity.
    std::vector<uint8_t> frames;
    std::vector<RiverVertex> mesh;  // replaces std::vector<Vec2>
    Rect bounds;
};

struct WorldGenSettings {
    // Master seed identifying the world; the sub-seeds below derive from it.
    uint64_t seed = 0;
    // Regions per side. The creation menu offers one square size: every
    // multiple of RegionStep between MinRegions and MaxRegions, applied to
    // both axes 1:1 for Torus and Sphere. Keep the side aligned to the
    // 16-region terrain LOD roots for seam wrapping. Rectangular dimensions
    // remain representable for existing saves and small generator fixtures.
    static constexpr int MinRegions = 128;
    static constexpr int MaxRegions = 6128;
    static constexpr int RegionStep = 16;
    static constexpr int DefaultWidth = 512;
    static constexpr int DefaultHeight = 512;
    int width = DefaultWidth;
    int height = DefaultHeight;

    // Horizontal topology and the exact projection convention recorded with
    // it. Torus stays the default; SphereOctahedral is the square atlas.
    WorldShape shape = WorldShape::Torus;
    int projectionVersion = TorusProjectionVersion;

    bool isSphere() const { return shape == WorldShape::SphereOctahedral; }

    // Applies shape-owned invariants before generation or save:
    // - the projection version is the default for the chosen shape;
    // - a sphere atlas is square, so height follows width.
    // Torus dimensions stay independent.
    void applyShape() {
        projectionVersion = defaultProjectionVersion(shape);
        if (isSphere()) height = width;
    }

    // Selects a shape and immediately keeps the companion fields in step.
    void setShape(WorldShape newShape) {
        shape = newShape;
        applyShape();
    }

    // Snaps a region count to the supported slider lattice.
    static int snapRegions(int value) {
        value = std::clamp(value, MinRegions, MaxRegions);
        const int steps = (value - MinRegions + RegionStep / 2) / RegionStep;
        return std::min(MaxRegions, MinRegions + steps * RegionStep);
    }

    int height_seed;
    int humidity_seed;
    int temperature_seed;
    int feature_seed;

    float resourceRichness;  // don't touch it yet
    float energyLevel;       // don't touch it yet
    float min_temp_c = -40.0f;
    float max_temp_c = 50.0f;

    // Deterministically derives every sub-seed from one master seed.
    static WorldGenSettings fromSeed(uint64_t seed) {
        auto next = [state = seed]() mutable {
            uint64_t z = (state += 0x9E3779B97F4A7C15ull);
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            return static_cast<int>(static_cast<uint32_t>(z ^ (z >> 31)));
        };
        WorldGenSettings settings;
        settings.seed = seed;
        settings.height_seed = next();
        settings.humidity_seed = next();
        settings.temperature_seed = next();
        settings.feature_seed = next();
        settings.resourceRichness = 0;
        settings.energyLevel = 0;
        return settings;
    }
};

class World {
   public:
    // Recompiled from the world snapshot before hydrology replay.
    std::shared_ptr<const features::Context> featureContext;
    std::vector<Region> regions;
    // Entities are rare, so they live outside the dense per-region array.
    // The key is the canonical row-major region slot; absent means none.
    std::unordered_map<size_t, std::vector<WorldEntity>> regionEntities;
    // One byte of majority land/water classification per region. The map
    // raster keeps this compact mask after generation so a coast or lake can
    // trigger exact shoreline probes without surveying every tile again.
    std::vector<uint8_t> previewWater;
    std::vector<RiverPolyline> rivers;
    WorldGenSettings genSettings;
    // Saved generator that produced this map. Zero is an unversioned
    // fixture and keeps the legacy cube-only surface rule.
    int generatorVersion = 0;
    // Horizontal topology. Installed from the world settings before any
    // generation pass and restored from world.json before map queries. The
    // generator version never substitutes for this shape.
    WorldShape shape = WorldShape::Torus;
    int projectionVersion = TorusProjectionVersion;
    std::shared_ptr<const GeneratedHydrology> hydrology;
    std::shared_ptr<Reservoirs> reservoirs;
    void update();
    bool isSphere() const { return shape == WorldShape::SphereOctahedral; }
    // Selects a shape and keeps the settings metadata in step.
    void setShape(WorldShape newShape) {
        shape = newShape;
        projectionVersion = defaultProjectionVersion(newShape);
        genSettings.shape = shape;
        genSettings.projectionVersion = projectionVersion;
        if (isSphere()) {
            height = width;
            genSettings.width = width;
            genSettings.height = height;
        }
    }
    // The shape-aware seam kernel. Torus delegates to the existing WorldWrap
    // behavior, including legacy bounded Z.
    SurfaceTopology topology() const;
    // Sparse entity access. The mutable overload creates an entry only when
    // the caller actually stores an entity.
    const std::vector<WorldEntity>* entitiesFor(size_t region) const {
        const auto it = regionEntities.find(region);
        return it == regionEntities.end() ? nullptr : &it->second;
    }
    std::vector<WorldEntity>& entitiesFor(size_t region) {
        return regionEntities[region];
    }
    // New worlds wrap on both horizontal axes; saves recorded before the
    // Z-wrap generator keep their bounded Z. Map-less fixtures disable both.
    WorldWrap wrap() const {
        if (width <= 0 || height <= 0) return WorldWrap{};
        // A sphere always closes both axes; legacy torus saves keep their
        // bounded Z until the Z-wrap generator version.
        const bool wrapZ =
            isSphere() || generatorVersion >= WorldWrap::ZWrapGeneratorVersion;
        return WorldWrap::fromRegions(width, wrapZ ? height : 0);
    }
    // Local density-flag strengths at a canonical column.
    vegetation::Weights vegetationAt(int64_t x, int64_t z) const {
        if (generatorVersion < WorldMeta::VegetationFlagsVersion ||
            width <= 0 || height <= 0 || regions.empty())
            return {};
        if (isSphere()) {
            const auto cell = topology().canonicalTile(x, z).canonical;
            x = cell.x;
            z = cell.z;
        }
        const auto w = wrap();
        const int64_t wx = w.enabled() ? w.wrapTile(x) : x;
        int64_t wz = z;
        if (w.wrapsZ()) {
            wz = w.wrapTileZ(z);
        } else {
            wz = std::clamp<int64_t>(
                z, 0, int64_t(height) * WorldWrap::RegionSize - 1);
        }
        const auto regionAt = [&](int rx, int rz) -> const Region& {
            if (isSphere()) {
                const auto image = topology().canonicalRegion(rx, rz);
                return regions[size_t(image.canonicalZ) * width +
                               image.canonicalX];
            }
            if (w.enabled())
                rx = int(w.wrapRegion(rx));
            else
                rx = std::clamp(rx, 0, width - 1);
            if (w.wrapsZ())
                rz = int(w.wrapRegionZ(rz));
            else
                rz = std::clamp(rz, 0, height - 1);
            return regions[size_t(rz) * size_t(width) + size_t(rx)];
        };
        if (featureContext)
            return features::sampleWeights(
                *featureContext->catalog, featureContext.get(), regionAt,
                double(wx), double(wz), w.tiles, w.depth, genSettings.seed,
                isSphere());
        return vegetation::weightsAt(regionAt, double(wx), double(wz), w.tiles,
                                     w.depth, genSettings.seed,
                                     generatorVersion, isSphere());
    }
    double treeFactor(const vegetation::Weights& weights) const {
        if (featureContext)
            return features::treeFactor(*featureContext->catalog, weights);
        return vegetation::treeFactor(weights);
    }
    double floraFactor(const vegetation::Weights& weights, bool woody) const {
        if (featureContext)
            return features::floraFactor(*featureContext->catalog, weights,
                                         woody);
        return vegetation::floraFactor(weights, woody);
    }
    double coverFactor(const vegetation::Weights& weights) const {
        if (featureContext)
            return features::coverFactor(*featureContext->catalog, weights);
        return vegetation::coverFactor(weights);
    }
    // The one effective soil-quality lookup. Baseline-only columns need no
    // save bytes; a future sparse override can be consulted here before the
    // baseline is returned. (0-100)
    int soilQualityAt(int64_t x, int64_t z) const {
        if (isSphere()) {
            const auto cell = topology().canonicalTile(x, z).canonical;
            x = cell.x;
            z = cell.z;
        }
        const auto w = wrap();
        const int64_t wx = w.enabled() ? w.wrapTile(x) : x;
        int64_t wz = z;
        if (w.wrapsZ()) {
            wz = w.wrapTileZ(z);
        } else if (height > 0) {
            wz = std::clamp<int64_t>(
                z, 0, int64_t(height) * WorldWrap::RegionSize - 1);
        }
        const int base =
            soil_quality::baseline(genSettings.seed, generatorVersion, wx, wz,
                                   w.tiles, w.depth, isSphere());
        if (generatorVersion < WorldMeta::VegetationFlagsVersion) return base;
        const auto weights = vegetationAt(x, z);
        if (featureContext)
            return features::applyQuality(*featureContext->catalog, base,
                                          weights, double(wx), double(wz),
                                          genSettings.seed);
        return vegetation::applyQuality(base, weights, double(wx), double(wz),
                                        genSettings.seed, w.tiles, w.depth);
    }
    // Growth multiplier of the soil-rooted plant or tree at a column.
    double growthRateAt(int64_t x, int64_t z) const {
        return soil_quality::growthRate(soilQualityAt(x, z));
    }

    // Location& loadLocation(const RegionCoord& coord);
    // void unloadLocation(const RegionCoord& coord);

    int width = 0;
    int height = 0;
    float min_temp_c = -40.0f;
    float max_temp_c = 50.0f;

    // Approximate resident bytes of the long-lived arrays owned directly by
    // this world. Hydrology is a separate owner (`memoryUsage()` there).
    struct MemoryUsage {
        uint64_t regions = 0;
        uint64_t regionEntities = 0;
        uint64_t previewWater = 0;
        uint64_t rivers = 0;
        uint64_t total() const {
            return regions + regionEntities + previewWater + rivers;
        }
    };
    MemoryUsage memoryUsage() const;

   private:
    int64_t makeKey(int x, int y);
};