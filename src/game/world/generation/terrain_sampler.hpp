#pragma once

#include <array>
#include <cmath>
#include <functional>
#include <memory>

#include "world/chunk/chunk.hpp"
#include "world/generation/caves/cave_sampler.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/generation/flat_cache.hpp"
#include "world/generation/ground_cover_generator.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/natural_shape.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/soil_quality.hpp"
#include "world/generation/vegetation_flags.hpp"
#include "world/hydrology/water_surface.hpp"
#include "world/save/world_meta.hpp"
#include "world/topology/surface_field.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"

namespace TerrainTuning {
inline constexpr int RegionX = CHUNKS_PER_REGION * Chunk::SIZE_X;
inline constexpr int RegionZ = CHUNKS_PER_REGION * Chunk::SIZE_Z;
inline constexpr double PlainRelief = 3;
inline constexpr double HillRelief = 12;
inline constexpr double MountainRelief = 32;
inline constexpr double WaterRelief = 4;
inline constexpr int BroadScale = 64;
inline constexpr int FineScale = 16;
inline constexpr double SoilSlopeStart = .25;
inline constexpr double SoilSlopeEnd = 1;
// Coastline: a domain-warped, signed distance to the land/water boundary
// between regions, so shores wander instead of following region edges.
// Total warp must stay well below one region (see coastDistance).
struct WarpOctave {
    double amplitude;
    int scale;  // avoid multiples of the region size: lattices would align
};
inline constexpr std::array<WarpOctave, 3> CoastWarp{
    {{52, 112}, {22, 44}, {8, 16}}};
inline constexpr double CoastWarpTotal = 52 + 22 + 8;
inline constexpr double CoastJitter = 3;
inline constexpr int CoastJitterScale = 8;
inline constexpr double CoastCap = 40;
inline constexpr double BeachWidth = 12;
inline constexpr int BeachRise = 3;
inline constexpr double ShelfWidth = 24;
inline constexpr double ShelfDrop = 8;
inline constexpr double BlendWidth = 4;
// Relief grows with elevation above the plains so mountains get ridges and
// valleys instead of smooth cones.
inline constexpr double ReliefPerMetre = .35;
// Ridged octaves; mutually non-aligned scales hide value-noise lattices.
inline constexpr std::array<WarpOctave, 4> RidgeOctaves{
    {{.45, 173}, {.3, 89}, {.17, 41}, {.08, 19}}};
inline constexpr double RidgeBlend = 64;
inline constexpr double SoilHalfWidth = 32;
// Border band width for rock column blending, matching soil's soft edge.
inline constexpr double RockHalfWidth = 32;
// The high side is pulled toward its regional ceiling over this many tiles;
// the attached rock roof projects past the canonical edge from generator 44.
inline constexpr double CliffWidth = 8;
// Legacy RAVINE edge lift for worlds saved before generator 48. New worlds
// use landforms::RavineField instead.
inline constexpr int RavineDrop = 16;
// Cliff overhang tuning. A site must drop at least MinDrop metres to read as
// a face; the roof itself stays below MaxOverhangDrop metres so a project
// over a very deep valley cannot turn into a floating slab kilometres up.
inline constexpr double CliffMinDrop = 24;
inline constexpr double CliffMaxOverhangDrop = 256;
// Metres of bare rock between the walkable roof and the open recess. The tip
// is thin, the attachment is thick.
inline constexpr double CliffRoofTipThickness = 2;
inline constexpr double CliffRoofRootThickness = 18;
// A recess must fit a walking body: floor, gap, roof, sky.
inline constexpr double CliffMinGap = 3;
// Bounded horizontal projection of the lip into the lower region.
inline constexpr double CliffProjection = 14;
inline constexpr double CliffMinProjection = 3;
// Generator 45 cliff landmark: one site per 3x3 region cell. The ridge rises
// gradually along a rotated axis, narrows toward the tip, and its cap
// overhangs a narrower solid support. Dimensions are initial tuning.
inline constexpr int CliffCellRegions = 3;
inline constexpr double CliffMaxRise = 256;
inline constexpr double CliffTipLipTiles = 12;  // cantilever at the high end
// coastDistance inspects only the 3x3 regions around the sample.
static_assert(CoastWarpTotal + CoastCap + CoastJitter <= RegionX);

// Upper bound of any generated surface column inside a region. A warped
// beach may rise above the ceiling of a water region it intrudes into.
inline int surfaceCeiling(int landHeight) {
    return std::clamp(
        landHeight >= SEA_LEVEL_Y ? landHeight : SEA_LEVEL_Y + 1 + BeachRise, 0,
        WORLD_HEIGHT_Y - 1);
}
}  // namespace TerrainTuning

enum class GlacierSurface : uint8_t { None, Shoulder, Pointed };

struct TerrainSample {
    int surface_y = 0;
    double slope = 0;
    double originalSlope = 0;
    GlacierSurface glacier = GlacierSurface::None;
};

// Attached rock overhang at a cliff edge (generator 44). `floorY` is the
// ordinary ground/seabed; `roofTopY` is the walkable top of the projecting
// slab and `roofUnderY` its inclusive underside. `present` is false when the
// column has no roof, in which case all three equal the ordinary ground.
struct CliffSample {
    bool present = false;
    // Inside a generator-45 cliff footprint (including its solid support).
    bool shaped = false;
    int floorY = 0;
    int roofTopY = 0;
    int roofUnderY = -1;
    int ownerRegionX = 0;
    int ownerRegionZ = 0;
    double weight = 0;
};

struct RockColumn {
    std::shared_ptr<const std::vector<RegionLayer>> layers;
    int ceiling = 0;
};

struct TerrainRegion {
    Region region{};
    // Frame of this captured image in the caller's signed chart. A rotated
    // image has its vector data (river flow) expressed in that chart below.
    SurfaceTurn turn = SurfaceTurn::Identity;
    RockColumn rock{};
    SoilProfile soil;
    std::vector<SoilPlacement> soil_rules;
    // Cover of the region's own soil and climate; columns that take their
    // soil from this region use the profile matching their water state.
    // `cover` is for exposed columns; `submerged_cover` is empty in older
    // worlds whose generator predates column-state placement.
    GroundCoverProfile cover;
    GroundCoverProfile submerged_cover;
    // Landmark substrates resolved once per region. Zero when the installed
    // asset set does not provide the optional definition.
    uint8_t ice_block_id = 0;
    uint8_t basalt_block_id = 0;
    uint8_t volcanic_vent_block_id = 0;
    uint8_t salt_crust_block_id = 0;
    uint8_t permafrost_block_id = 0;
    uint8_t caveSoil = 0;
    uint8_t ash_block_id = 0;
};

// A two-region halo is sufficient for sampling the adjacent column's surface,
// its controls and water distances. It owns no references into the live world.
struct TerrainNeighborhood {
    std::array<TerrainRegion, 25> regions;
    Vec2u center{};
    int width = 0;
    int height = 0;
    int generatorVersion = 0;
    uint64_t worldSeed = 0;
    uint32_t height_seed = 0;
    uint32_t feature_seed = 0;
    std::shared_ptr<const features::Context> featureContext;
    mutable int8_t featureWeightCache = -1;
    std::shared_ptr<const GeneratedHydrology> hydrology;
    std::shared_ptr<const caves::Fields> caverns;
    // Shape-aware seam kernel and the one continuous field entry point. A
    // Torus delegates to the original periodic fields; a sphere evaluates
    // continuous values from the shared unit direction.
    SurfaceTopology topology{};
    SurfaceField field{};

    bool isSphere() const { return topology.isSphere(); }

    static TerrainNeighborhood capture(const World& world, Vec2u center,
                                       const IAssets& assets);
    // One region's generation inputs, independent of its neighbours. Pure;
    // callers cache it because capturing a 5x5 halo repeats it 25 times.
    static TerrainRegion captureRegion(const World& world, int x, int z,
                                       const IAssets& assets);
    // A halo assembled from already captured regions.
    using RegionSource = std::function<TerrainRegion(int, int)>;
    static TerrainNeighborhood assemble(const World& world, Vec2u center,
                                        const RegionSource& source);
    // Region data only, without soil or landmark substrates. Landmark layout
    // needs the base height field before its own pockets exist, so this
    // capture lets the global hydrology owner sample exactly the same terrain
    // as a chunk halo. `includeFeatures` can be false for a pure height probe
    // while feature selection is still writing flags.
    static TerrainNeighborhood baseCapture(const World& world, Vec2u center,
                                           bool includeFeatures = true);
    // Each topology has its own first generator with natural ramps.
    bool naturalShapes() const;
    // Resolve a canonical sphere region to a signed slot in the captured halo.
    const TerrainRegion& sphereRegionAt(int x, int z) const;
    // Generator 26 matches shared ramp edges; 25 kept cube landings.
    bool ridgeShapes() const;
    // Generator 27 uses the diagonal corner ramp for two-axis steps.
    bool diagonalShapes() const;
    // World width in tiles: the X period of every sampled field.
    int periodX() const {
        return width > 0 ? width * TerrainTuning::RegionX : 0;
    }
    // World depth in tiles: the Z period of every sampled field.
    int periodZ() const {
        return height > 0 ? height * TerrainTuning::RegionZ : 0;
    }
    bool wrapsZ() const {
        return isSphere() ||
               generatorVersion >= WorldWrap::ZWrapGeneratorVersion;
    }
    // A warped marine contact can select an adjoining rock stack. An empty
    // result keeps the stack from the region that owns the column.
    RockColumn rockAt(int64_t x, int64_t z) const;
    bool depressionAt(int64_t x, int64_t z) const;
    // Soil quality reached this generator with the cover/growth baseline.
    bool usesSoilQuality() const {
        return generatorVersion >= WorldMeta::SoilQualityVersion;
    }
    // Attached rock overhangs ship with generator 44.
    bool cliffOverhangs() const {
        return generatorVersion >= WorldMeta::CliffVersion;
    }
    // Generator 45 cliff landmarks replace the per-edge roof. A sphere only
    // selects them from the landmark version; older sphere saves keep the
    // legacy per-edge rule and their stored maps.
    bool cliffLandmarks() const {
        if (isSphere())
            return generatorVersion >= WorldMeta::SphereLandmarksVersion;
        return generatorVersion >= WorldMeta::CliffLandmarkVersion;
    }
    // True when any captured region carries a feature that feeds a compiled
    // weight channel. Most chunks have none of the sparse density features;
    // callers can skip the 3x3 weight sample entirely in that case.
    bool hasFeatureWeights() const {
        if (featureWeightCache >= 0) return featureWeightCache != 0;
        bool present = false;
        if (featureContext) {
            const auto& catalog = *featureContext->catalog;
            for (const auto& weight : catalog.weights) {
                const auto& ref = catalog.references[weight.feature];
                for (const auto& region : regions)
                    if (region.region.hasFeature(ref, featureContext.get())) {
                        present = true;
                        break;
                    }
                if (present) break;
            }
        }
        featureWeightCache = present ? 1 : 0;
        return present;
    }
    // Local density-flag strengths at a canonical column.
    vegetation::Weights vegetationAt(int64_t x, int64_t z) const {
        if (generatorVersion < WorldMeta::VegetationFlagsVersion ||
            !hasFeatureWeights())
            return {};
        if (isSphere()) {
            const auto cell = topology.canonicalTile(x, z).canonical;
            x = cell.x;
            z = cell.z;
        }
        const int px = periodX();
        const int pz = wrapsZ() ? periodZ() : 0;
        const int64_t wx = px > 0 ? WorldWrap::mod(x, px) : x;
        int64_t wz = z;
        if (pz > 0) {
            wz = WorldWrap::mod(z, pz);
        } else if (height > 0) {
            wz = std::clamp<int64_t>(
                z, 0, int64_t(height) * WorldWrap::RegionSize - 1);
        }
        const auto regionAt = [this](int rx, int rz) -> const Region& {
            if (isSphere()) return at(rx, rz).region;
            // Keep the lookup inside the captured 5x5 halo even when a
            // caller samples a region at its outer edge.
            int64_t dx = width > 0 ? WorldWrap::delta(rx, center.x, width)
                                   : int64_t(rx) - center.x;
            int64_t dz =
                wrapsZ() ? WorldWrap::delta(rz, center.y, height)
                         : std::clamp<int64_t>(rz, 0, height - 1) - center.y;
            dx = std::clamp<int64_t>(dx, -2, 2);
            dz = std::clamp<int64_t>(dz, -2, 2);
            return at(int64_t(center.x) + dx, int64_t(center.y) + dz).region;
        };
        if (!featureContext) return {};
        return features::sampleWeights(
            *featureContext->catalog, featureContext.get(), regionAt,
            double(wx), double(wz), px, pz, worldSeed, isSphere());
    }
    double treeFactor(const vegetation::Weights& weights) const {
        if (!featureContext) return 1;
        return features::treeFactor(*featureContext->catalog, weights);
    }
    double floraFactor(const vegetation::Weights& weights, bool woody) const {
        if (!featureContext) return 1;
        return features::floraFactor(*featureContext->catalog, weights, woody);
    }
    double coverFactor(const vegetation::Weights& weights) const {
        if (!featureContext) return 1;
        return features::coverFactor(*featureContext->catalog, weights);
    }
    // Surface potential including regional vegetation rules.
    int soilQuality(int64_t x, int64_t z) const {
        if (isSphere()) {
            const auto cell = topology.canonicalTile(x, z).canonical;
            x = cell.x;
            z = cell.z;
        }
        const int px = periodX();
        const int pz = wrapsZ() ? periodZ() : 0;
        const int64_t wx = px > 0 ? WorldWrap::mod(x, px) : x;
        int64_t wz = z;
        if (pz > 0) {
            wz = WorldWrap::mod(z, pz);
        } else if (height > 0) {
            wz = std::clamp<int64_t>(
                z, 0, int64_t(height) * WorldWrap::RegionSize - 1);
        }
        const int base = soil_quality::baseline(worldSeed, generatorVersion, wx,
                                                wz, px, pz, isSphere());
        if (generatorVersion < WorldMeta::VegetationFlagsVersion) return base;
        if (!featureContext) return base;
        return features::applyQuality(*featureContext->catalog, base,
                                      vegetationAt(x, z), double(wx),
                                      double(wz), worldSeed);
    }
    int naturalSoilQuality(int64_t x, int y, int64_t z, int surfaceY,
                           uint32_t horizon = 0) const {
        if (y == surfaceY && !horizon) return soilQuality(x, z);
        const auto p = topology.canonicalTile(x, z).canonical;
        return soil_quality::natural(
            soilQuality(x, z), worldSeed, p.x, y, p.z, surfaceY, periodX(),
            wrapsZ() ? periodZ() : 0, isSphere(), horizon);
    }
    // Uses the immutable catalog and signed regions captured for this job.
    float polarWeight(double x, double z) const;
    float vegetationSuppression(double x, double z) const {
        return features::iceProfile(featureContext.get())
                       .polar.suppress_vegetation
                   ? polarWeight(x, z)
                   : 0.f;
    }
    // X wraps around the world; Z wraps for new worlds and clamps to its edge
    // rows for older saved worlds. A sphere resolves the signed offset through
    // its joint parity rule so an oriented neighbour image is selected.
    const TerrainRegion& at(int x, int z) const {
        if (isSphere()) {
            const int64_t dx = int64_t(x) - center.x;
            const int64_t dz = int64_t(z) - center.y;
            if (std::abs(dx) <= 2 && std::abs(dz) <= 2)
                return regions[(dz + 2) * 5 + dx + 2];
            // A canonical query from the other side of a fold can be
            // distant in atlas coordinates but adjacent in the halo.
            const auto image = topology.canonicalRegion(x, z);
            return sphereRegionAt(image.canonicalX, image.canonicalZ);
        }
        int64_t dz = world_dz(x, z);
        int64_t dx = int64_t(x) - center.x;
        if (width > 0 && (dx < -width / 2 || dx >= width - width / 2))
            dx = WorldWrap::delta(x, center.x, width);
        const auto lx = dx + 2;
        const int lz = int(dz) + 2;
        if (lx < 0 || lx >= 5 || lz < 0 || lz >= 5)
            throw std::out_of_range("Terrain sample outside neighborhood halo");
        return regions[lz * 5 + lx];
    }

   private:
    int64_t world_dz(int, int z) const {
        int64_t dz = int64_t(z) - center.y;
        if (wrapsZ()) {
            if (dz < -height / 2 || dz >= height - height / 2)
                dz = WorldWrap::delta(z, center.y, height);
        } else {
            const int clamped = std::clamp(z, 0, height - 1);
            dz = int64_t(clamped) - center.y;
        }
        return dz;
    }

   public:
};

inline int permanentIceDepth(const Region& region) {
    if (region.hasOperation(TerrainOp::Sheet)) return 16;
    return region.hasOperation(TerrainOp::ThinIce) ? 1 : 0;
}

// Coarse region flags cannot classify every bay or inland water column.
// Where the continuous annual mean reaches sheet-forming temperatures, any
// generated water can carry a sheet, including across the south-pole fold.
inline bool sphereColdWaterIce(const SurfaceField& field, int generatorVersion,
                               int x, int z,
                               const features::Context* context = nullptr) {
    const auto& sheet = features::iceProfile(context).sheet;
    return generatorVersion >= WorldMeta::SphereSurfaceCoverVersion &&
           sheet.depth_m > 0 &&
           field.temperatureC(field.directionAt(x + .5, z + .5)) <
               sheet.sphere_temperature_lt_c;
}

template <typename RegionAt>
int coastalIceDepth(int x, int z, RegionAt regionAt) {
    const auto& region = regionAt(x, z);
    if (const int depth = permanentIceDepth(region)) return depth;
    if (region.land_height_m < SEA_LEVEL_Y) return 0;
    // A sheet reaches the wet shoreline even if the containing region was
    // classified as land before the detailed coastline was generated.
    for (int dz : {-1, 0, 1})
        for (int dx : {-1, 0, 1})
            if (permanentIceDepth(regionAt(x + dx, z + dz)) == 16) return 1;
    return 0;
}

inline constexpr int SeaIceShelf = 0x20;

template <typename RegionAt>
int iceFeatureDepth(int x, int z, RegionAt regionAt) {
    if (const int depth = coastalIceDepth(x, z, regionAt)) return depth;
    if (regionAt(x, z).land_height_m < SEA_LEVEL_Y) return 0;
    // The detailed coast can carry ocean water into a macro land region.
    // Extend thin sea ice over that water, including bays and river mouths.
    for (int dz : {-1, 0, 1})
        for (int dx : {-1, 0, 1}) {
            const auto& neighbor = regionAt(x + dx, z + dz);
            if (neighbor.land_height_m < SEA_LEVEL_Y &&
                permanentIceDepth(neighbor))
                return SeaIceShelf;
        }
    return 0;
}

inline int iceFeatureForWater(int depth, bool sea) {
    return depth == SeaIceShelf ? int(sea) : depth;
}

template <typename DepthAt>
int featureIceCoverAt(int x, int z, int periodX, int periodZ, uint32_t seed,
                      DepthAt depthAt) {
    constexpr double size = WorldWrap::RegionSize;
    const double fx = (x + .5) / size - .5;
    const double fz = (z + .5) / size - .5;
    const int rx = int(std::floor(fx)), rz = int(std::floor(fz));
    const std::array depth{depthAt(rx, rz), depthAt(rx + 1, rz),
                           depthAt(rx, rz + 1), depthAt(rx + 1, rz + 1)};
    if (depth[0] == depth[1] && depth[0] == depth[2] && depth[0] == depth[3])
        return depth[0];
    const auto blend = [&](int minimum) {
        return std::lerp(std::lerp(double(depth[0] >= minimum),
                                   double(depth[1] >= minimum), fx - rx),
                         std::lerp(double(depth[2] >= minimum),
                                   double(depth[3] >= minimum), fx - rx),
                         fz - rz);
    };
    // Vary the ice margin independently of the coast without altering the
    // interior of a sheet or introducing a seam at wrapped X or Z.
    const double edge =
        .5 +
        .32 *
            (SoilGenerator::field(x, z, 64, seed ^ 0x5a353u, periodX, periodZ) -
             .5) +
        .12 *
            (SoilGenerator::field(x, z, 21, seed ^ 0x7861bu, periodX, periodZ) -
             .5);
    if (blend(1) < edge) return 0;
    return blend(16) >= edge ? 16 : 1;
}

template <typename DepthAt>
int featureIceDepthAt(int x, int z, int periodX, int periodZ, uint32_t seed,
                      DepthAt depthAt,
                      const features::Context* context = nullptr) {
    return features::iceProfile(context).depth(
        featureIceCoverAt(x, z, periodX, periodZ, seed, std::move(depthAt)));
}

struct ColumnGenerationInput {
    int surface_y = 0;
    SoilColumn soil;
    // Same value as TerrainSampler::sample(x, z).slope.
    double slope = 0;
    WaterSurface water;
    // Generated surface profile for the tile at surface_y. Cube for legacy
    // worlds and for columns the ramp rule leaves uncut.
    TileShape groundShape{};
    // Preserve the original hydrology when a reservoir snapshot updates water.
    bool generatedWet = false;
    // Metres of generated ice. Flat fixtures can use the region's feature.
    // A full-depth Ice Grave column can freeze the whole 320-tile ocean.
    int16_t iceDepth = -1;
    // Metres of generated snow the column supports (Ice Grave packing). It is
    // reported for air-chunk bounds; the snow ledger projects the geometry.
    int8_t snowDepth = 0;
    // Largest local grade in the one-tile neighbourhood of a polar footprint.
    double snowSlope = 0;
    // Previous region-aligned baseline for decoding persisted ice and caps.
    int8_t legacyIceDepth = 0;
    // Highest generated lava tile of this column (inclusive), or -1. Lava is
    // an independent liquid, absent from hydrology's water accounting.
    int lavaTopY = -1;
    // The single thermal vent block at a volcano's pool bed.
    uint8_t ventBlockId = 0;
    int ventY = -1;
    // Ordinary ground/seabed. Equal to surface_y unless an attached cliff
    // overhang puts a walkable roof above this column.
    int floor_y = -1;
    // Inclusive underside of the attached roof slab, or -1 when the column
    // has no overhang. The roof top is surface_y.
    int roofUnderY = -1;
    // Substrate of the ordinary floor below a roof. Equal to soil elsewhere.
    SoilColumn floorSoil;
    RockColumn rock{};
    uint64_t lavaOwner = 0;
    GlacierSurface glacier = GlacierSurface::None;

    std::shared_ptr<const caves::CaveColumnAir> air;
    uint8_t caveSoil = 0;
    std::array<TileShape, caves::MaxCaveColumnIntervals> caveShapes{};
    TileShape terrainShape(int y) const {
        if (y == surface_y) return groundShape;
        if (air)
            for (int i = 0; i < air->count; ++i)
                if (air->intervals[i].minY == y + 1) return caveShapes[i];
        return {};
    }
    bool carved(int y) const { return air && air->containsAir(y); }

    // Water occupies the space above the floor, not above a projecting roof.
    int waterBedY() const { return floor_y >= 0 ? floor_y : surface_y; }
    bool bedFast() const {
        return water.wet() && iceDepth > 0 &&
               iceDepth >= water.topTile() - waterBedY();
    }
    WaterSurface mobileWater() const {
        return bedFast() ? WaterSurface{} : water;
    }
    bool overhang() const { return roofUnderY >= 0; }
    bool solidAt(int y) const {
        return y <= waterBedY() ||
               (overhang() && y >= roofUnderY && y <= surface_y);
    }
};

struct ChunkColumnInputs {
    std::array<ColumnGenerationInput, Chunk::SIZE_X * Chunk::SIZE_Z> columns;
};

class TerrainSampler {
   public:
    // `baseOnly` skips landmark construction: it is used to sample the base
    // height field while landmark owners are being refined.
    explicit TerrainSampler(const TerrainNeighborhood& data,
                            bool repeatedCenterSamples = false,
                            bool baseOnly = false);
    // The pure-shape cache is owned per sampler; the field's callbacks point
    // back at it, so a sampler must stay in place.
    TerrainSampler(const TerrainSampler&) = delete;
    TerrainSampler& operator=(const TerrainSampler&) = delete;
    TerrainSampler(TerrainSampler&&) = delete;
    TerrainSampler& operator=(TerrainSampler&&) = delete;
    double surface(double x, double z) const;
    // The same surface before bounded landforms and hydrology carving. Used
    // by the landform owner to choose a water datum that follows local relief.
    double baseHeight(double x, double z) const;
    // Ordinary ground under a cliff roof, or the surface itself elsewhere.
    int floorSurface(int64_t x, int64_t z) const;
    int uncarvedSurface(int64_t x, int64_t z) const {
        return int(std::floor(shapeHeights(x, z).original));
    }
    // Attached cliff overhang at a column, using memoized shape heights.
    CliffSample cliff(int64_t x, int64_t z) const;
    // Conservative footprint test for a square within one landmark cell.
    bool cliffIntersects(int x, int z, int size) const;
    bool fineSurfaceIntersects(int x, int z, int size) const;
    // Floor of the generated surface at a whole tile, memoized with the
    // natural-shape rule's column heights.
    int tileSurface(int64_t x, int64_t z) const;
    bool belowSea(int x, int z) const;
    double continuousGround(int64_t x, int64_t z) const {
        return shapeHeights(x, z).ground;
    }
    bool glacierAt(int64_t x, int64_t z) const {
        return !glaciers.empty() && shapeHeights(x, z).glacierDepth > 0;
    }
    TerrainSample sample(int64_t x, int64_t z) const;
    double snowSlope(int64_t x, int64_t z) const;
    // Generated surface profile of one tile, using the same deterministic
    // rule as columns(). Empty when the world's generator predates natural
    // shapes or the column is not eligible.
    TileShape surfaceShape(int64_t x, int64_t z) const;
    WaterSurface water(int64_t x, int64_t z, int groundY) const;
    // Generated water is suppressed inside a volcano's summit block.
    bool volcanoDry(int64_t x, int64_t z) const {
        return volcanoes.any() && volcanoes.dryAt(double(x), double(z));
    }
    landforms::VolcanoSample volcanoAt(int64_t x, int64_t z) const {
        return volcanoes.any() ? volcanoes.at(double(x), double(z))
                               : landforms::VolcanoSample{};
    }
    landforms::LandmarkSample landmarkAt(int64_t x, int64_t z) const;
    struct FeatureIce {
        int depth = 0;
        bool sheet = false;
    };
    // Physical depth and sheet class from the same interpolated cover.
    FeatureIce featureIce(int x, int z, bool sea = true) const;
    int featureIceDepth(int x, int z, bool sea = true) const;
    SoilColumn soil(int64_t x, int64_t z, const TerrainSample& terrain) const;
    SoilColumn soil(int64_t x, int64_t z, const TerrainSample& terrain,
                    WaterSurface water) const;
    SoilColumn floorSoil(int64_t x, int64_t z, WaterSurface water) const;
    bool entrance(int x, int z, int surface) const {
        return data.caverns && data.caverns->entrance(x, z, surface);
    }
    ChunkColumnInputs columns(unsigned chunkX, unsigned chunkZ) const;

   private:
    SoilColumn soilColumn(int64_t x, int64_t z, const TerrainSample& terrain,
                          WaterSurface water, bool floor) const;
    struct Heights {
        double ground;
        double original;
        double floor;
        double roofUnder = -1;
        bool cliffShaped = false;
        int ownerRegionX = -1;
        int ownerRegionZ = -1;
        int glacierDepth = 0;
        GlacierSurface glacier = GlacierSurface::None;
        // Neighbouring soil and snow follow the bed beneath an ice wall.
        double substrate() const { return glacierDepth ? original : ground; }
        double slopeTo(const Heights& neighbor) const {
            return std::abs(ground - (glacierDepth ? neighbor.ground
                                                   : neighbor.substrate()));
        }
    };
    Heights heightsAt(double x, double z, std::optional<double> coast = {},
                      bool withoutLandforms = false) const;
    // Terrain shape without the projecting cliff roof. The cliff field samples
    // this for the attachment height, so it must never call back into
    // heightsAt.
    Heights normalHeightsAt(double x, double z, std::optional<double> coast,
                            bool withoutLandforms) const;
    // Roof candidate for a point, projecting from a higher flagged neighbour.
    Heights cliffRoofAt(double x, double z, const Heights& normal) const;
    // Cliff landmark (one rotated ridge per 3x3 region cell).
    Heights cliffLandmarkAt(double x, double z, const Heights& normal) const;
    bool shapeEligible(int64_t x, int64_t z) const;
    // Memoized column heights for the pure shape rule. A region-wide sampler
    // reuses them across every query, including the terrain halo primed by
    // columns(); a bounded cache keeps a long-lived sampler cheap.
    Heights shapeHeights(int64_t x, int64_t z) const;

    const TerrainNeighborhood& data;
    mutable std::optional<std::array<int, 9>> iceFeatures;
    struct CenterControls {
        std::array<double, 9> height, relief;
        SoilGenerator::PeriodicAxis broad, fine, jitter;
        SoilGenerator::PeriodicAxis broadZ, fineZ, jitterZ;
        std::array<SoilGenerator::PeriodicAxis, TerrainTuning::CoastWarp.size()>
            coast;
        std::array<SoilGenerator::PeriodicAxis, TerrainTuning::CoastWarp.size()>
            coastZ;
        std::array<SoilGenerator::PeriodicAxis,
                   TerrainTuning::RidgeOctaves.size()>
            ridge;
        std::array<SoilGenerator::PeriodicAxis,
                   TerrainTuning::RidgeOctaves.size()>
            ridgeZ;
        unsigned landMask = 0;
        bool cliffs = false;
    };
    struct GradientCell {
        int64_t x = -1, z = -1;
        std::array<std::pair<double, double>, 4> directions;
    };
    // Generator-45 cliff owner derived from one 3x3 region cell.
    struct CliffOwner {
        bool active = false;
        double centerX = 0, centerZ = 0;
        double dirX = 1, dirZ = 0;
        double halfLength = 0, halfWidth = 0;
        double rise = 0;
        int centerRegionX = 0, centerRegionZ = 0;
    };
    const CliffOwner& cliffOwner(int cellStartX, int cellStartZ) const;
    std::optional<CenterControls> centerControls;
    mutable std::array<GradientCell, TerrainTuning::RidgeOctaves.size()>
        gradients;
    void ensureShapeField() const;
    double gradientField(double x, double z, size_t octave,
                         uint32_t seed) const;
    double control(int gx, int gz, bool amplitude) const;
    double cliffLift(int rx, int rz, double x, double z) const;
    double coastDistance(int rx, int rz, double x, double z) const;

    mutable FlatCache<Heights> shapeHeightCache{16};
    mutable FlatCache<bool> shapeEligibleCache{16};
    mutable FlatCache<CliffOwner> cliffOwnerCache{16};
    mutable std::unique_ptr<natural_shape::Field> shapeField;
    landforms::VolcanoField volcanoes;
    landforms::LandmarkField landmarks;
    landforms::RavineField ravines;
    std::vector<landforms::Glacier> glaciers;
};
