#include "world/generation/landforms.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>
#include <numbers>

#include "features/landform_program.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/landmark_topology.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/world_meta.hpp"
#include "world/world.hpp"

namespace landforms {
namespace {

constexpr double RegionSize = WorldWrap::RegionSize;

int64_t floorDiv(int64_t value, int divisor) {
    const int64_t q = value / divisor;
    return (value % divisor != 0 && (value < 0) != (divisor < 0)) ? q - 1 : q;
}

double smooth(double value) {
    value = std::clamp(value, 0.0, 1.0);
    return value * value * (3.0 - 2.0 * value);
}

double unit(int64_t x, int64_t z, uint32_t seed) {
    uint64_t h = uint64_t(x) * 0x9e3779b97f4a7c15ULL;
    h ^= uint64_t(z) * 0xbf58476d1ce4e5b9ULL;
    h ^= seed;
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    h *= 0x94d049bb133111ebULL;
    h ^= h >> 31;
    return (h >> 11) * 0x1.0p-53;
}

// A clustered salt pan is a low, solid disc, not a bench at the region's
// macro height. Estimate the local floor from the reference region's land
// relief and cut a few metres below it so surrounding high ground steps down
// into the pan instead of the pan sitting on top of it.

int saltPanLevel(const Region& reference, int drop) {
    const int relief = reference.land == LandType::PLAINS
                           ? int(TerrainTuning::PlainRelief)
                       : reference.land == LandType::HILLS
                           ? int(TerrainTuning::HillRelief)
                           : int(TerrainTuning::MountainRelief);
    return std::max(1, reference.land_height_m - relief - drop);
}

bool dryLand(const Region& region) {
    if (region.land == LandType::DEEP_WATER || region.land == LandType::WATER ||
        region.land == LandType::SHORE)
        return false;
    if (region.hasFeature(FeatureMask::SEA_ICE) ||
        region.hasFeature(FeatureMask::ICE_SHEET) ||
        region.hasFeature(FeatureMask::GLACIER))
        return false;
    return region.land_height_m > SEA_LEVEL_Y + 8;
}

bool wetlandKind(LandmarkKind kind) {
    return kind == LandmarkKind::Swamp || kind == LandmarkKind::Marsh;
}

bool sphereLandmarkFamilyEnabled(LandmarkKind kind, int version) {
    if (kind == LandmarkKind::Oasis || wetlandKind(kind))
        return version >= WorldMeta::SphereWetlandVersion;
    switch (kind) {
        case LandmarkKind::Plateau:
        case LandmarkKind::Crater:
        case LandmarkKind::Badlands:
        case LandmarkKind::SaltFlats:
            return true;
        default:
            return false;
    }
}

bool wetlandRegion(const Region& region) {
    return region.hasFeature(FeatureMask::SWAMP) ||
           region.hasFeature(FeatureMask::MARSH);
}

bool insideRegionSquare(const LandmarkOwner& owner, double x, double z,
                        int periodX, int periodZ) {
    const double dx = WorldWrap::deltaf(x, owner.centerX, periodX);
    const double dz = WorldWrap::deltaf(z, owner.centerZ, periodZ);
    return std::abs(dx) <= RegionSize * .5 && std::abs(dz) <= RegionSize * .5;
}

bool volcanoOwnerGeometry(int regionX, int regionZ, int baseY,
                          uint32_t featureSeed, VolcanoOwner& out,
                          const features::Context* context) {
    const int64_t rx = regionX, rz = regionZ;
    const auto& cone = features::profiles(context).cone;
    const uint32_t salt = featureSeed ^ cone.salt;
    // A wide stratovolcano spans its centre region and the surrounding ring.
    const double radius =
        std::lerp(cone.min_radius, cone.max_radius, unit(rx, rz, salt));
    // Keep the summit near the region centre so the surrounding ring shares
    // the same broad edifice.
    const double jitterX = (unit(rx, rz, salt ^ 0x1d2eu) * 2 - 1) * 2.0;
    const double jitterZ = (unit(rx, rz, salt ^ 0x7a11u) * 2 - 1) * 2.0;
    const double centerX = (rx + .5) * RegionSize + jitterX;
    const double centerZ = (rz + .5) * RegionSize + jitterZ;
    const double ventRadius =
        std::lerp(cone.min_vent, cone.max_vent, unit(rx, rz, salt ^ 0x33c1u));

    const VolcanoSize size =
        volcanoSizeAt(int(rx), int(rz), featureSeed, context);
    const double variation = unit(rx, rz, salt ^ 0x3f2du);
    const double desired =
        size == VolcanoSize::Low
            ? std::lerp(double(cone.low_m), double(cone.low_max_m), variation)
        : size == VolcanoSize::Medium
            ? std::lerp(double(cone.medium_m), double(cone.medium_max_m),
                        variation)
            : std::lerp(double(cone.high_m), double(cone.high_max_m),
                        variation);
    const int ceiling = HeightProfile::PeakY - 4;
    int peakY = std::min(ceiling, baseY + int(std::lround(desired)));
    const int minimum = size == VolcanoSize::Low      ? cone.low_m
                        : size == VolcanoSize::Medium ? cone.medium_m
                                                      : cone.high_m;
    if (peakY < baseY + minimum) peakY = std::min(ceiling, baseY + minimum);
    if (peakY <= baseY) peakY = std::min(ceiling, baseY + 32);

    const int bowlDepth = int(std::lround(
        std::clamp(double(peakY - baseY) * cone.bowl_fraction, 8.0, 26.0)));
    const int bedY = peakY - bowlDepth;
    // A shallow crater pool, below the lowest rim and only a few metres deep.
    const int lavaY = bedY + cone.lava_m;

    out.key = (uint64_t(rx) << 32) | uint32_t(rz);
    out.region = {unsigned(rx), unsigned(rz)};
    out.centerX = centerX;
    out.centerZ = centerZ;
    out.outerRadius = radius;
    out.ventRadius = ventRadius;
    out.rimInner = ventRadius + 2.0;
    out.rimOuter = ventRadius + 4.0;
    out.baseY = baseY;
    out.peakY = peakY;
    out.bedY = bedY;
    out.lavaY = lavaY;
    return true;
}

bool ownerAt(const Region& region, uint32_t featureSeed, VolcanoOwner& out,
             const features::Context* context) {
    if (!siteEligible(region)) return false;
    return volcanoOwnerGeometry(int(region.coord.x), int(region.coord.y),
                                region.land_height_m, featureSeed, out,
                                context);
}

VolcanoOwner makeOwner(const TerrainRegion& region, uint32_t featureSeed,
                       const features::Context* context) {
    VolcanoOwner owner;
    if (!ownerAt(region.region, featureSeed, owner, context)) return {};
    owner.basaltBlock = region.basalt_block_id;
    if (features::profiles(context).cone.vent_heat)
        owner.ventBlock = region.volcanic_vent_block_id;
    return owner;
}

// Signed chart delta from a sample to a volcano owner's required image. A
// sphere uses the joint-parity topology so a cone that crosses an atlas seam
// shapes both sides; a Torus keeps its existing independent X/Z wrap.
struct VolcanoChartDelta {
    double dx = 0;
    double dz = 0;
    double distance = 0;
};

VolcanoChartDelta volcanoChartDelta(const SurfaceTopology& topology,
                                    const VolcanoOwner& owner, double x,
                                    double z, int periodX, int periodZ) {
    if (topology.isSphere()) {
        const auto image = seam::nearestOwnerImage(topology, owner.centerX,
                                                   owner.centerZ, x, z);
        return {image.dx, image.dz, image.distance};
    }
    const double dx = WorldWrap::deltaf(x, owner.centerX, periodX);
    const double dz = WorldWrap::deltaf(z, owner.centerZ, periodZ);
    return {dx, dz, std::hypot(dx, dz)};
}

bool landmarkKind(const Region& region, int generatorVersion,
                  LandmarkKind& kind) {
    // Relief families cut or raise a whole region and would fight the reach
    // bed. New worlds never flag them on a river region; this guard also
    // covers fixtures and saved worlds that already carry both bits.
    const bool riverRegion = region.river.flow != RiverFlowDirection::NO;
    const bool skipRelief =
        riverRegion &&
        generatorVersion >= WorldMeta::RiverReliefExclusionVersion;
    if (region.hasFeature(FeatureMask::OASIS))
        kind = LandmarkKind::Oasis;
    else if (region.hasFeature(FeatureMask::SWAMP))
        kind = LandmarkKind::Swamp;
    else if (region.hasFeature(FeatureMask::MARSH))
        kind = LandmarkKind::Marsh;
    else if (region.hasFeature(FeatureMask::CRATER) && !skipRelief)
        kind = LandmarkKind::Crater;
    else if (region.hasFeature(FeatureMask::PLATEAU) && !skipRelief)
        kind = LandmarkKind::Plateau;
    else if (region.hasFeature(FeatureMask::BADLANDS) && !skipRelief)
        kind = LandmarkKind::Badlands;
    else if (region.hasFeature(FeatureMask::SALT_FLATS) && !skipRelief)
        kind = LandmarkKind::SaltFlats;
    else if (region.hasFeature(FeatureMask::PERMAFROST))
        kind = LandmarkKind::Permafrost;
    else
        return false;
    return true;
}

uint32_t landmarkSalt(LandmarkKind kind, const features::LandformProgram& p) {
    switch (kind) {
        case LandmarkKind::Oasis:
            return p.pocket.salt;
        case LandmarkKind::Swamp:
            return p.core.salt;
        case LandmarkKind::Marsh:
            return p.fringe.salt;
        case LandmarkKind::Plateau:
            return p.bench.salt;  // PLAT
        case LandmarkKind::Crater:
            return p.bowl.salt;  // CRAT
        case LandmarkKind::Badlands:
            return p.dome.salt;  // BADL
        case LandmarkKind::SaltFlats:
            return p.pan.salt;  // SALT
        case LandmarkKind::Permafrost:
            return 0x5045524du;  // PERM
    }
    return 0;
}

double landmarkRadius(LandmarkKind kind, double roll, int generatorVersion,
                      const features::LandformProgram& p) {
    switch (kind) {
        case LandmarkKind::Oasis:
            return std::lerp(30.0, 36.0, roll);
        case LandmarkKind::Swamp:
        case LandmarkKind::Marsh:
            return std::lerp(44.0, 50.0, roll);
        case LandmarkKind::Plateau:
            if (generatorVersion >= WorldMeta::PlateauCraterRevisionVersion) {
                // One region across at the smallest, three regions at the
                // largest: the same 3x3 square a volcano may occupy. The
                // small noisy rim inset keeps even the smallest plateau at a
                // one-region footprint.
                return std::lerp(RegionSize * p.bench.min_radius,
                                 RegionSize * p.bench.max_radius, roll);
            }
            return std::lerp(46.0, 52.0, roll);
        case LandmarkKind::Crater:
            if (generatorVersion >= WorldMeta::PlateauCraterRevisionVersion) {
                // Craters use the full range from a small bowl to a 3x3
                // region footprint.
                return std::lerp(RegionSize * p.bowl.min_radius,
                                 RegionSize * p.bowl.max_radius, roll);
            }
            return std::lerp(46.0, 52.0, roll);
        default:
            return std::lerp(46.0, 52.0, roll);
    }
}

bool landmarkOwnerAt(const Region& region, uint32_t featureSeed, int width,
                     int height, int generatorVersion, LandmarkOwner& out,
                     const SurfaceTopology* topology = nullptr,
                     const features::Context* context = nullptr) {
    LandmarkKind kind;
    if (!landmarkKind(region, generatorVersion, kind)) return false;
    const bool sphere = topology && topology->isSphere();
    const bool depressionSalt =
        generatorVersion >= WorldMeta::DepressionTerrainVersion &&
        region.land == LandType::DEPRESSION &&
        kind == LandmarkKind::SaltFlats && region.landform_level_m > 0;
    const bool clusteredDepression =
        sphere && generatorVersion >= WorldMeta::TerrainParityVersion &&
        depressionSalt;
    if (!width || region.land == LandType::DEEP_WATER ||
        region.land == LandType::WATER || region.land == LandType::SHORE ||
        (region.land == LandType::DEPRESSION && !depressionSalt) ||
        region.hasFeature(FeatureMask::VOLCANO))
        return false;
    // Older worlds keep their pre-revision crater guard. New worlds skip every
    // relief family on a river region in landmarkKind above.
    if (generatorVersion < WorldMeta::RiverReliefExclusionVersion &&
        kind == LandmarkKind::Crater &&
        region.river.flow != RiverFlowDirection::NO)
        return false;

    const int64_t rx = region.coord.x, rz = region.coord.y;
    const auto clusterFor = [&](ClusterFamily family) {
        return sphere ? clusterAtSphere(family, rx, rz, featureSeed, *topology,
                                        context)
                      : clusterAt(family, rx, rz, featureSeed, context);
    };
    const auto fitsCluster = [&](const LandformCluster& cluster) {
        if (!cluster.active) return false;
        if (height < 0) return true;
        return sphere ? cluster.fitsSphere(width, height)
                      : cluster.fitsWorld(width, height);
    };
    // A clustered dry province owns its whole footprint. Older generator-40
    // worlds may still carry a competing oasis, marsh or plateau flag inside
    // it; the province must win or the cluster develops a region-sized hole.
    if ((!depressionSalt || clusteredDepression) &&
        generatorVersion >= WorldMeta::ClusteredLandformVersion) {
        const auto clustered = [&](ClusterFamily family, FeatureMask flag) {
            if (!region.hasFeature(flag)) return false;
            const auto candidate = clusterFor(family);
            return candidate.active && candidate.coversRegionCenter(rx, rz) &&
                   fitsCluster(candidate);
        };
        if (clustered(ClusterFamily::Badlands, FeatureMask::BADLANDS))
            kind = LandmarkKind::Badlands;
        else if (clustered(ClusterFamily::SaltFlats, FeatureMask::SALT_FLATS))
            kind = LandmarkKind::SaltFlats;
    }

    const uint32_t salt =
        featureSeed ^ landmarkSalt(kind, features::profiles(context));
    const auto footprint =
        landmarkFootprint(kind, rx, rz, featureSeed, generatorVersion, context);
    out.key = (uint64_t(rx) << 32) | uint32_t(rz);
    out.region = region.coord;
    out.kind = kind;
    out.centerX = footprint.centerX;
    out.centerZ = footprint.centerZ;
    out.radius = footprint.radius;
    out.baseY = region.land_height_m;
    out.rimY = out.baseY + 1;
    out.floorY = out.baseY;
    out.seed = salt;
    if (depressionSalt && !clusteredDepression) {
        // The warped rim stays inside the dry region, even at maximum jitter.
        out.radius = std::min(out.radius, 44.0);
        out.floorY = region.landform_level_m;
        out.depressionSalt = true;
        return true;
    }

    // New worlds select dry landmarks as regional clusters. The cluster owns
    // every member region, so its footprint may be much wider than one
    // region; shape queries use the shared world-space profile instead of
    // the per-region radius. Explicit flags outside a generated cluster (old
    // saves and fixtures) fall back to the former single-region landform.
    if (generatorVersion >= WorldMeta::ClusteredLandformVersion &&
        (kind == LandmarkKind::Badlands || kind == LandmarkKind::SaltFlats)) {
        const auto family = kind == LandmarkKind::Badlands
                                ? ClusterFamily::Badlands
                                : ClusterFamily::SaltFlats;
        auto cluster = clusterFor(family);
        if (cluster.active && cluster.coversRegionCenter(rx, rz) &&
            fitsCluster(cluster)) {
            out.clusterShape = cluster;
            out.centerX = cluster.centerX;
            out.centerZ = cluster.centerZ;
            out.radius = std::max(cluster.radiusX, cluster.radiusZ);
            if (kind == LandmarkKind::Badlands) {
                // The summit can stand above the region's macro ceiling;
                // reserve the full possible lift for culling and ceiling
                // queries.
                out.rimY = out.baseY + int(std::ceil(cluster.maxLift)) + 12;
            } else {
                // Every sphere member region stores the shared pan level in
                // `landform_level_m`, so a halo whose reference region is
                // farther than its captured five-region window still reads
                // the same flat datum. Torus keeps its reference lookup in
                // LandmarkField::build.
                out.floorY = sphere && region.landform_level_m > 0
                                 ? region.landform_level_m
                                 : out.baseY;
                out.rimY = out.baseY + 40;
            }
        }
    }

    const int regionIndex = int(rz) * width + int(rx);
    const auto body = [&](int index) {
        return LandmarkBodyBase + uint32_t(regionIndex) * 4u + uint32_t(index);
    };
    const auto addPocket = [&](int index, double angle, double distance,
                               double radius, int levelY, int bedY) {
        LandmarkPocket& pocket = out.pockets[out.pocketCount++];
        pocket.x = out.centerX + std::cos(angle) * distance;
        pocket.z = out.centerZ + std::sin(angle) * distance;
        pocket.radius = radius;
        pocket.levelY = levelY;
        pocket.bedY = bedY;
        pocket.body = body(index);
    };
    const auto aboveSea = [](int level) {
        return std::max(level, SEA_LEVEL_Y + 1);
    };
    if (kind == LandmarkKind::Oasis) {
        // A real lake in the dunes is already the oasis water. Keep the
        // owner for its palm bank but do not cut a second round pond.
        if (!region.hasFeature(FeatureMask::LAKE)) {
            const auto& p = features::profiles(context).pocket;
            const double r = std::lerp(p.min_radius, p.max_radius,
                                       unit(rx, rz, salt ^ 0x51u));
            const int level = aboveSea(out.baseY - 1);
            const int bed = std::max(
                aboveSea(level - 8),
                level - int(std::lround(std::lerp(
                            double(p.min_depth_m), double(p.max_depth_m),
                            unit(rx, rz, salt ^ 0x62u)))));
            addPocket(0, 0, 0, r, level, bed);
            out.rimY = level + 2;
            out.floorY = bed;
            out.radius = std::max(out.radius, r + 14.0);
        } else {
            out.radius = 24.0;
            out.rimY = out.baseY;
            out.floorY = out.baseY;
        }
    } else if (kind == LandmarkKind::Swamp) {
        // One broad, irregular hollow with many hummocks reads as a wooded
        // wetland instead of a handful of round ponds.
        const int level = aboveSea(out.baseY - 1);
        const double radius =
            out.radius * std::lerp(.50, .56, unit(rx, rz, salt ^ 0x71u));
        const int bed =
            level -
            int(std::lround(std::lerp(4.0, 6.0, unit(rx, rz, salt ^ 0x72u))));
        addPocket(0, 0, 0, radius, level, std::max(1, bed));
        out.rimY = level + 1;
        out.floorY = bed;
    } else if (kind == LandmarkKind::Marsh) {
        // A flatter, more open flooded mosaic than a swamp.
        const int level = aboveSea(out.baseY - 1);
        const double radius =
            out.radius * std::lerp(.56, .63, unit(rx, rz, salt ^ 0xc1u));
        const int bed =
            level -
            int(std::lround(std::lerp(3.0, 5.0, unit(rx, rz, salt ^ 0xc2u))));
        addPocket(0, 0, 0, radius, level, std::max(1, bed));
        out.rimY = level + 1;
        out.floorY = bed;
    }
    return true;
}

}  // namespace

bool volcanoOwnerForCell(int regionX, int regionZ, int baseY,
                         uint32_t featureSeed, VolcanoOwner& out,
                         const features::Context* context) {
    return volcanoOwnerGeometry(regionX, regionZ, baseY, featureSeed, out,
                                context);
}

CliffCell cliffCellAt(int regionX, int regionZ, int width, int height) {
    CliffCell cell;
    if (width <= 0 || height <= 0) return cell;
    // Canonical cells are anchored at non-negative multiples of three and the
    // final cell on each axis is clipped, never wrapped. A torus sampler wraps
    // its signed coordinate before calling this, so the same rule keeps every
    // region in one cell on both shapes.
    cell.startX = (regionX / 3) * 3;
    cell.startZ = (regionZ / 3) * 3;
    cell.endX = std::min(cell.startX + 3, width);
    cell.endZ = std::min(cell.startZ + 3, height);
    cell.centerX = (cell.startX + cell.endX - 1) / 2;
    cell.centerZ = (cell.startZ + cell.endZ - 1) / 2;
    return cell;
}

bool cliffSiteSelected(int64_t cellStartX, int64_t cellStartZ,
                       uint32_t featureSeed, const features::Context* context) {
    // Same roll as the Torus feature pass. The canonical anchor is the hash
    // key, so an atlas image of a clipping edge cell cannot roll differently.
    return SoilGenerator::unit(
               int(cellStartX), int(cellStartZ),
               featureSeed ^ features::profiles(context).ridge.site_salt) <
           features::profiles(context).ridge.chance;
}

LandmarkFootprint landmarkFootprint(LandmarkKind kind, int64_t regionX,
                                    int64_t regionZ, uint32_t featureSeed,
                                    int generatorVersion,
                                    const features::Context* context) {
    const uint32_t salt =
        featureSeed ^ landmarkSalt(kind, features::profiles(context));
    const double jitterX =
        (unit(regionX, regionZ, salt ^ 0x1a31u) * 2 - 1) * 6.0;
    const double jitterZ =
        (unit(regionX, regionZ, salt ^ 0x2b47u) * 2 - 1) * 6.0;
    LandmarkFootprint out;
    out.centerX = (regionX + .5) * RegionSize + jitterX;
    out.centerZ = (regionZ + .5) * RegionSize + jitterZ;
    out.radius = landmarkRadius(kind, unit(regionX, regionZ, salt ^ 0x3c59u),
                                generatorVersion, features::profiles(context));
    // Most footprints stay inside their owner region so a five-region halo
    // always contains every owner that can reach a sampled column. Plateaus
    // and craters in new worlds may span the full 3x3 region square; a
    // 1.5-region radius still stays within the captured halo and the ceiling
    // scan.
    const bool wideRelief =
        generatorVersion >= WorldMeta::PlateauCraterRevisionVersion &&
        (kind == LandmarkKind::Plateau || kind == LandmarkKind::Crater);
    if (!wideRelief)
        out.radius = std::min(out.radius, double(RegionSize) * .5 - 8.0);
    return out;
}

LandformCluster clusterAt(ClusterFamily family, int64_t regionX,
                          int64_t regionZ, uint32_t featureSeed,
                          const features::Context* context) {
    LandformCluster cluster;
    cluster.family = family;
    const bool salt = family == ClusterFamily::SaltFlats;
    const int cellRegions = salt ? SaltFlatsCellRegions : BadlandsCellRegions;
    const auto& p = features::profiles(context);
    const uint32_t saltHash = salt ? p.pan.salt : p.dome.salt;  // SALT / BADL
    const uint32_t seed = featureSeed ^ saltHash;
    const int64_t cellX = floorDiv(regionX, cellRegions);
    const int64_t cellZ = floorDiv(regionZ, cellRegions);
    cluster.seed = seed;

    const double chance = salt ? p.pan.chance : p.dome.chance;
    if (unit(cellX, cellZ, seed ^ 0x7153u) >= chance) return cluster;

    double halfX = 0;
    double halfZ = 0;
    if (salt) {
        // A five-region pan: a radial disc that fills the cell side to side.
        halfX = halfZ = SaltFlatsCellRegions * .5;
    } else {
        halfX = std::lerp(p.dome.min_half, p.dome.max_half,
                          unit(cellX, cellZ, seed ^ 0x1a31u));
        halfZ = std::lerp(p.dome.min_half, p.dome.max_half,
                          unit(cellX, cellZ, seed ^ 0x2b47u));
    }
    // Keep the whole footprint in its cell. A smaller cluster may drift
    // around the cell; a full-size one stays centred.
    const double slackX = std::max(0.0, cellRegions * .5 - halfX) * RegionSize;
    const double slackZ = std::max(0.0, cellRegions * .5 - halfZ) * RegionSize;
    const double centreRegionX = (cellX + .5) * cellRegions * RegionSize;
    const double centreRegionZ = (cellZ + .5) * cellRegions * RegionSize;

    cluster.active = true;
    cluster.cellStartX = int(cellX * cellRegions);
    cluster.cellStartZ = int(cellZ * cellRegions);
    cluster.cellSize = cellRegions;
    cluster.cellSizeX = cellRegions;
    cluster.cellSizeZ = cellRegions;
    cluster.referenceRegionX = cellX * cellRegions + cellRegions / 2;
    cluster.referenceRegionZ = cellZ * cellRegions + cellRegions / 2;
    cluster.centerX =
        centreRegionX + (unit(cellX, cellZ, seed ^ 0x3c59u) * 2 - 1) * slackX;
    cluster.centerZ =
        centreRegionZ + (unit(cellX, cellZ, seed ^ 0x4d6bu) * 2 - 1) * slackZ;
    cluster.radiusX = halfX * RegionSize;
    cluster.radiusZ = halfZ * RegionSize;
    // Salt pans read as a radial flat disc: a true ellipse with an abrupt
    // edge where the surrounding high ground steps up. Badlands keep the
    // broader outer fade so their dome returns to the local terrain.
    cluster.exponent = 2.0;
    cluster.edgeFade = salt ? p.pan.edge_fade : p.dome.edge_fade;
    cluster.warpScale = salt ? p.pan.warp : p.dome.warp;
    cluster.maxLift =
        salt ? 0.0
             : std::lerp(double(p.dome.min_lift_m), double(p.dome.max_lift_m),
                         unit(cellX, cellZ, seed ^ 0x5e7du));
    return cluster;
}

LandformCluster clusterAtSphere(ClusterFamily family, int64_t regionX,
                                int64_t regionZ, uint32_t featureSeed,
                                const SurfaceTopology& topology,
                                const features::Context* context) {
    LandformCluster cluster;
    cluster.family = family;
    cluster.topology = topology;
    if (!topology.isSphere() || topology.regionsX() <= 0 ||
        topology.regionsZ() <= 0)
        return cluster;
    const int width = topology.regionsX();
    const int height = topology.regionsZ();
    if (regionX < 0 || regionZ < 0 || regionX >= width || regionZ >= height)
        return cluster;
    const bool salt = family == ClusterFamily::SaltFlats;
    const int cellRegions = salt ? SaltFlatsCellRegions : BadlandsCellRegions;
    const auto& p = features::profiles(context);
    const uint32_t saltHash = salt ? p.pan.salt : p.dome.salt;  // SALT / BADL
    const uint32_t seed = featureSeed ^ saltHash;
    // The canonical clipped cell owns the region; the final partial cell at
    // the atlas edge keeps its own anchor instead of wrapping.
    const seam::RegionCell cell = seam::canonicalCellAt(
        regionX, regionZ, cellRegions, cellRegions, width, height);
    if (!cell.valid()) return cluster;
    const int64_t cellX = cell.startX / cellRegions;
    const int64_t cellZ = cell.startZ / cellRegions;
    cluster.seed = seed;
    const double chance = salt ? p.pan.chance : p.dome.chance;
    if (unit(cellX, cellZ, seed ^ 0x7153u) >= chance) return cluster;

    double halfX = 0;
    double halfZ = 0;
    if (salt) {
        // A clipped pan fills the actual cell side to side rather than
        // drawing a five-region disc beyond the atlas.
        halfX = halfZ = std::min(cell.sizeX, cell.sizeZ) * .5;
    } else {
        halfX = std::lerp(p.dome.min_half, p.dome.max_half,
                          unit(cellX, cellZ, seed ^ 0x1a31u));
        halfZ = std::lerp(p.dome.min_half, p.dome.max_half,
                          unit(cellX, cellZ, seed ^ 0x2b47u));
        halfX = std::min(halfX, cell.sizeX * .5);
        halfZ = std::min(halfZ, cell.sizeZ * .5);
    }
    const double slackX = std::max(0.0, cell.sizeX * .5 - halfX) * RegionSize;
    const double slackZ = std::max(0.0, cell.sizeZ * .5 - halfZ) * RegionSize;
    const double centreRegionX = (cell.startX + cell.sizeX * .5) * RegionSize;
    const double centreRegionZ = (cell.startZ + cell.sizeZ * .5) * RegionSize;

    cluster.active = true;
    cluster.cellStartX = cell.startX;
    cluster.cellStartZ = cell.startZ;
    cluster.cellSize = std::min(cell.sizeX, cell.sizeZ);
    cluster.cellSizeX = cell.sizeX;
    cluster.cellSizeZ = cell.sizeZ;
    cluster.referenceRegionX = cell.startX + cell.sizeX / 2;
    cluster.referenceRegionZ = cell.startZ + cell.sizeZ / 2;
    // Keep the centre canonical so every query can resolve the nearest
    // required image through the joint parity rule. A footprint that reaches
    // a signed seam is still one owner.
    const auto centre = topology.canonicalPoint(
        centreRegionX + (unit(cellX, cellZ, seed ^ 0x3c59u) * 2 - 1) * slackX,
        centreRegionZ + (unit(cellX, cellZ, seed ^ 0x4d6bu) * 2 - 1) * slackZ);
    cluster.centerX = centre.x;
    cluster.centerZ = centre.z;
    cluster.radiusX = halfX * RegionSize;
    cluster.radiusZ = halfZ * RegionSize;
    cluster.exponent = 2.0;
    cluster.edgeFade = salt ? p.pan.edge_fade : p.dome.edge_fade;
    cluster.warpScale = salt ? p.pan.warp : p.dome.warp;
    cluster.maxLift =
        salt ? 0.0
             : std::lerp(double(p.dome.min_lift_m), double(p.dome.max_lift_m),
                         unit(cellX, cellZ, seed ^ 0x5e7du));
    return cluster;
}

double LandformCluster::distanceAt(double x, double z, int periodX,
                                   int periodZ) const {
    if (!active || radiusX <= 0 || radiusZ <= 0)
        return std::numeric_limits<double>::infinity();
    double dx = 0;
    double dz = 0;
    if (topology.isSphere()) {
        // One required owner image in the caller's signed chart. A seam
        // crossing does not split the pan or the dome into two profiles.
        const auto image =
            seam::nearestOwnerImage(topology, centerX, centerZ, x, z);
        dx = image.dx / radiusX;
        dz = image.dz / radiusZ;
    } else {
        dx = WorldWrap::deltaf(x, centerX, periodX) / radiusX;
        dz = WorldWrap::deltaf(z, centerZ, periodZ) / radiusZ;
    }
    const double q = std::pow(
        std::pow(std::abs(dx), exponent) + std::pow(std::abs(dz), exponent),
        1.0 / exponent);
    // One low-frequency warp breaks the superellipse into a ragged, lobe-like
    // edge; salt flats keep a near-round outline. The same field drives shape
    // and markers. A sphere samples the shared continuous field so both
    // atlas images of an edge point see the same outline.

    const double warpValue =
        topology.isSphere()
            ? seam::fieldAt(topology, x, z, 120, seed ^ 0x6f91u)
            : SoilGenerator::field(x, z, 120, seed ^ 0x6f91u, periodX, periodZ);
    const double warp = (warpValue - .5) * warpScale;
    return q + warp;
}

double LandformCluster::weightAt(double x, double z, int periodX,
                                 int periodZ) const {
    const double q = distanceAt(x, z, periodX, periodZ);
    return smooth((1.0 - q) / std::max(.05, edgeFade));
}

bool LandformCluster::containsCellRegion(int64_t regionX,
                                         int64_t regionZ) const {
    if (!active) return false;
    if (topology.isSphere()) {
        return regionX >= cellStartX &&
               regionX < int64_t(cellStartX) + cellSizeX &&
               regionZ >= cellStartZ &&
               regionZ < int64_t(cellStartZ) + cellSizeZ;
    }
    return regionX >= cellStartX && regionX < int64_t(cellStartX) + cellSize &&
           regionZ >= cellStartZ && regionZ < int64_t(cellStartZ) + cellSize;
}

bool LandformCluster::coversRegionCenter(int64_t regionX,
                                         int64_t regionZ) const {
    if (!active) return false;
    if (!containsCellRegion(regionX, regionZ)) return false;
    const double x = (regionX + .5) * RegionSize;
    const double z = (regionZ + .5) * RegionSize;
    // A region square can reach this cluster even when its centre sits just
    // outside the nominal footprint. Flagging that whole region keeps every
    // shaped column in a region that has an owner.
    const double margin = .9 * RegionSize / std::min(radiusX, radiusZ);
    return distanceAt(x, z, 0, 0) <= 1.0 + margin;
}

bool LandformCluster::fitsWorld(int widthRegions, int heightRegions) const {
    if (!active) return false;
    if (widthRegions > 0) {
        const double width = widthRegions * RegionSize;
        if (centerX - radiusX < 0 || centerX + radiusX >= width) return false;
    }
    if (heightRegions > 0) {
        const double depth = heightRegions * RegionSize;
        if (centerZ - radiusZ < 0 || centerZ + radiusZ >= depth) return false;
    }
    return true;
}

bool LandformCluster::fitsSphere(int widthRegions, int heightRegions) const {
    if (!active) return false;
    if (widthRegions > 0 && radiusX > widthRegions * RegionSize * .5)
        return false;
    if (heightRegions > 0 && radiusZ > heightRegions * RegionSize * .5)
        return false;
    return true;
}

double LandformCluster::cellEdgeDistance(double x, double z) const {
    if (!active) return 0;
    if (!topology.isSphere()) {
        const double minX = double(cellStartX) * RegionSize;
        const double maxX = double(cellStartX + cellSize) * RegionSize;
        const double minZ = double(cellStartZ) * RegionSize;
        const double maxZ = double(cellStartZ + cellSize) * RegionSize;
        return std::min({x - minX, maxX - x, z - minZ, maxZ - z});
    }
    // Canonicalize the sample once, then measure the shorter arc to either
    // side of the clipped cell. The 180-degree image reflection leaves the
    // distance to the cell edge unchanged, so a seam-crossing fade is
    // continuous from both sides.
    auto arcEdge = [](double value, double start, double length,
                      double period) {
        value = std::fmod(value - start, period);
        if (value < 0) value += period;
        return std::min(value, length - value);
    };
    const auto point = topology.canonicalPoint(x, z);
    const double periodX = double(topology.tilesX());
    const double periodZ = double(topology.tilesZ());
    const double edgeX = arcEdge(point.x, double(cellStartX) * RegionSize,
                                 double(cellSizeX) * RegionSize, periodX);
    const double edgeZ = arcEdge(point.z, double(cellStartZ) * RegionSize,
                                 double(cellSizeZ) * RegionSize, periodZ);
    return std::max(0.0, std::min(edgeX, edgeZ));
}

Glacier glacierAt(int rx, int rz, uint32_t featureSeed,
                  const features::Context* context) {
    const auto& ice = features::profiles(context).ice_mass;
    const uint32_t seed = featureSeed ^ ice.salt;
    const auto roll = [&](unsigned salt) { return unit(rx, rz, seed ^ salt); };
    const double extent = std::lerp(ice.min_extent, ice.max_extent, roll(1));
    const bool mound = roll(2) < ice.mound_chance;
    const double angle = std::numbers::pi * roll(7);
    const double width =
        mound ? std::lerp(.60, .92, roll(3)) : std::lerp(.15, .32, roll(3));
    const double bend = std::lerp(ice.min_bend, ice.max_bend, roll(8)) *
                        (roll(9) < .5 ? -1 : 1);
    const int rise =
        ice.min_rise_m + int((ice.max_rise_m - ice.min_rise_m + 1) * roll(4));
    return {mound ? Glacier::Shape::Mound : Glacier::Shape::Ridge,
            (rx + .5) * RegionSize,
            (rz + .5) * RegionSize,
            extent,
            width * extent,
            std::cos(angle),
            std::sin(angle),
            mound ? .18 * bend : bend,
            rise,
            rise >= 10 && roll(5) < ice.pointed_chance,
            uint32_t(roll(6) * 0xffffffffu)};
}

int Glacier::heightAt(double x, double z) const {
    const double dx = x - centerX, dz = z - centerZ;
    const double r2 = (dx * dx + dz * dz) / (extent * extent);
    if (r2 >= 1.) return 0;

    // Bend the whole cross-section around one curved spine. The broad end
    // feeds a tapering tongue, with a different bearing at every site.
    const double u = (dx * dirX + dz * dirZ) / extent;
    const double v = (-dx * dirZ + dz * dirX) / extent;
    const double spine = bend * u * u;
    const double width = halfWidth / extent * (1. - .27 * u);
    if (std::abs(v - spine) > width * 1.25) return 0;
    const auto noise = [&](int scale, uint32_t salt) {
        return SoilGenerator::field(x, z, scale, seed ^ salt) - .5;
    };
    const double lobes = noise(std::max(12, int(extent / 3)), 1);
    const double across = (v - spine) / width + .38 * lobes;
    const double edge = .90 + .28 * lobes + .14 * noise(11, 2);
    const double radius =
        std::max(r2, (u * u + across * across) / (edge * edge));
    if (radius >= 1.) return 0;

    // A filled summit grades into broken, steep blue faces. Sharper crests
    // have fluted spires, while broad shoulders can retain a snow pack.
    const double crown = std::sqrt(1. - radius);
    double profile = .28 + .72 * crown + .19 * noise(19, 3);
    if (pointed) {
        const double flutes = 1. - std::abs(2. * noise(9, 4));
        profile = .20 + .80 * crown * crown * (.46 + .54 * flutes);
    }
    return std::clamp(int(std::lround(rise * profile)), 5, rise);
}

void selectGlaciers(World& world, const std::function<bool()>& shouldCancel) {
    if (world.generatorVersion < WorldMeta::GlacierLandformVersion) return;
    const auto& ice = features::profiles(world.featureContext.get()).ice_mass;
    const double upper = std::max(
        {ice.coast_chance, ice.sea_chance, ice.land_chance + ice.relief_bonus});
    const auto conflicts =
        FeatureMask::VOLCANO | FeatureMask::PLATEAU | FeatureMask::CRATER |
        FeatureMask::RAVINE | FeatureMask::CLIFF | FeatureMask::BADLANDS |
        FeatureMask::SALT_FLATS | FeatureMask::LAKE | FeatureMask::OASIS |
        FeatureMask::SWAMP | FeatureMask::MARSH | FeatureMask::DELTA |
        FeatureMask::ICE_GRAVE;
    const uint32_t seed = world.genSettings.feature_seed;
    const auto at = [&](int x, int z) -> Region& {
        return world.regions[size_t(z) * world.width + x];
    };
    // Sample individual sites instead of repeating the same 3x3 grid. Keep
    // the whole footprint in the atlas and leave space between neighbours.
    for (int z = 1; z + 1 < world.height; ++z) {
        if (shouldCancel && shouldCancel()) return;
        for (int x = 1; x + 1 < world.width; ++x) {
            auto& owner = at(x, z);
            if (owner.temperature_c >= ice.temperature_lt_c) continue;
            const double roll = unit(x, z, seed ^ ice.site_salt);
            if (roll >= upper) continue;
            bool blocked = false;
            int low = owner.land_height_m, high = low;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    const auto& member = at(x + dx, z + dz);
                    blocked |= member.hasFeature(conflicts) ||
                               member.river.flow != RiverFlowDirection::NO;
                    low = std::min(low, member.land_height_m);
                    high = std::max(high, member.land_height_m);
                }
            if (blocked) continue;
            // Ice collects at cold shores and below high terrain. Large
            // expanses of level pack ice only rarely carry isolated masses.
            const bool coast = low < SEA_LEVEL_Y && high >= SEA_LEVEL_Y;
            const double relief = smooth((high - low) / double(ice.relief_m));
            const double chance =
                coast ? ice.coast_chance
                : high < SEA_LEVEL_Y
                    ? ice.sea_chance
                    : ice.land_chance + ice.relief_bonus * relief;
            if (roll >= chance) continue;
            for (int nz = std::max(1, z - 3); nz <= z && !blocked; ++nz)
                for (int nx = std::max(1, x - 3);
                     nx <= std::min(world.width - 2, x + 3); ++nx)
                    if (at(nx, nz).hasFeature(FeatureMask::GLACIER)) {
                        blocked = true;
                        break;
                    }
            if (!blocked) owner.addFeature(FeatureMask::GLACIER);
        }
    }
}

bool volcanoProvinceActive(int regionX, int regionZ, uint32_t featureSeed,
                           const features::Context* context) {
    const double province =
        unit(regionX / VolcanoProvinceSize, regionZ / VolcanoProvinceSize,
             featureSeed ^ features::profiles(context).cone.province_salt);
    return province < features::profiles(context).cone.province_chance;
}

VolcanoSize volcanoSizeAt(int regionX, int regionZ, uint32_t featureSeed,
                          const features::Context* context) {
    const double roll = unit(regionX, regionZ, featureSeed ^ 0x51abu);
    if (!volcanoProvinceActive(regionX, regionZ, featureSeed, context))
        return roll < 0.333   ? VolcanoSize::Low
               : roll < 0.667 ? VolcanoSize::Medium
                              : VolcanoSize::High;
    // The central 2x2 regions of a province are the high core, the next ring
    // is medium and the outer sites are low.
    const int cellX = regionX / VolcanoProvinceSize;
    const int cellZ = regionZ / VolcanoProvinceSize;
    const double centerX = (cellX + .5) * VolcanoProvinceSize;
    const double centerZ = (cellZ + .5) * VolcanoProvinceSize;
    const double norm = std::max(std::abs(regionX + .5 - centerX),
                                 std::abs(regionZ + .5 - centerZ)) /
                        (VolcanoProvinceSize * .5);
    if (norm <= .3) return VolcanoSize::High;
    if (norm <= .65) return VolcanoSize::Medium;
    return VolcanoSize::Low;
}

bool volcanoSiteSelected(int64_t regionX, int64_t regionZ, uint32_t featureSeed,
                         const features::Context* context) {
    // Same province chance and background sparsity as the Torus feature pass,
    // but the roll is a stable hash of the canonical region so every image of
    // a seam-crossing site makes the same decision.
    const bool clustered =
        volcanoProvinceActive(int(regionX), int(regionZ), featureSeed, context);
    const auto& cone = features::profiles(context).cone;
    const double chance = clustered ? cone.cluster_gt : cone.background_gt;
    return unit(regionX, regionZ, featureSeed ^ cone.site_salt) > chance;
}

bool siteEligible(const Region& region) {
    return region.crust == CrustType::CONTINENTAL && dryLand(region) &&
           region.land_height_m <= HeightProfile::PeakY - 120 &&
           region.water_distance > 0 &&
           region.river.flow == RiverFlowDirection::NO &&
           !region.hasFeature(FeatureMask::ICE_GRAVE);
}

namespace {
bool reliefLand(const Region& region) {
    return region.land == LandType::PLAINS || region.land == LandType::HILLS;
}

const Region* canonicalRegionAt(const World& world, int64_t regionX,
                                int64_t regionZ) {
    if (world.width <= 0 || world.height <= 0 ||
        world.regions.size() != size_t(world.width) * size_t(world.height))
        return nullptr;
    if (world.isSphere()) {
        const auto image = world.topology().canonicalRegion(regionX, regionZ);
        if (image.canonicalX < 0 || image.canonicalZ < 0 ||
            image.canonicalX >= world.width || image.canonicalZ >= world.height)
            return nullptr;
        return &world.regions[size_t(image.canonicalZ) * world.width +
                              size_t(image.canonicalX)];
    }
    if (regionX < 0 || regionZ < 0 || regionX >= world.width ||
        regionZ >= world.height)
        return nullptr;
    return &world.regions[size_t(regionZ) * world.width + size_t(regionX)];
}
}  // namespace

bool riverInLandmarkSquare(const World& world, int64_t regionX,
                           int64_t regionZ) {
    if (world.width <= 0 || world.height <= 0) return true;
    if (world.isSphere()) {
        const SurfaceTopology topology = world.topology();
        const auto center = topology.canonicalRegion(regionX, regionZ);
        const auto* own = canonicalRegionAt(world, regionX, regionZ);
        if (!own) return true;
        if (own->river.flow != RiverFlowDirection::NO) return true;
        for (const auto& image : seam::regionNeighbours(
                 topology, center.canonicalX, center.canonicalZ)) {
            const auto* neighbour =
                canonicalRegionAt(world, image.canonicalX, image.canonicalZ);
            if (neighbour && neighbour->river.flow != RiverFlowDirection::NO)
                return true;
        }
        return false;
    }
    const int w = world.width, h = world.height;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = int(WorldWrap::mod(regionX + dx, w));
            const int ny = int(WorldWrap::mod(regionZ + dz, h));
            if (world.regions[size_t(ny) * w + nx].river.flow !=
                RiverFlowDirection::NO)
                return true;
        }
    return false;
}

ReliefSite reliefSiteAt(const World& world, int64_t regionX, int64_t regionZ) {
    ReliefSite site;
    const Region* region = canonicalRegionAt(world, regionX, regionZ);
    if (!region || region->river.flow != RiverFlowDirection::NO) return site;
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    // Use the canonical region key for the roll. On a sphere both signed
    // images of a region therefore select the same candidate.
    int64_t keyX = regionX, keyZ = regionZ;
    if (world.isSphere()) {
        const auto image = world.topology().canonicalRegion(regionX, regionZ);
        keyX = image.canonicalX;
        keyZ = image.canonicalZ;
    }
    const auto& p = features::profiles(world.featureContext.get());
    const bool crater =
        reliefLand(*region) &&
        SoilGenerator::unit(keyX, keyZ, seed ^ p.bowl.salt) < p.bowl.chance;
    const bool plateau =
        region->land == LandType::HILLS && region->height > p.bench.height_gt &&
        region->height < p.bench.height_lt &&
        SoilGenerator::unit(keyX, keyZ, seed ^ p.bench.salt) < p.bench.chance;
    if (!crater && !plateau) return site;
    // At equal priority the original bowl wins simultaneous rolls.
    site.kind = crater && (!plateau || p.bowl.priority >= p.bench.priority)
                    ? LandmarkKind::Crater
                    : LandmarkKind::Plateau;
    if (riverInLandmarkSquare(world, keyX, keyZ)) return site;
    site.footprint = landmarkFootprint(site.kind, keyX, keyZ, seed,
                                       WorldMeta::GeneratorVersion,
                                       world.featureContext.get());
    site.candidate = true;
    return site;
}

bool reliefOverlapsSelected(const World& world, int64_t regionX,
                            int64_t regionZ, const LandmarkFootprint& self,
                            bool checkSelected) {
    if (world.width <= 0 || world.height <= 0 ||
        world.regions.size() != size_t(world.width) * size_t(world.height))
        return false;
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    // The fallback checks every finalized neighbour, regardless of priority.
    // For ordinary candidates compare only the immutable original rolls.
    const auto& p = features::profiles(world.featureContext.get());
    const bool ranked = !checkSelected && p.bench.priority != p.bowl.priority;
    const auto priority = [&](LandmarkKind kind) {
        return kind == LandmarkKind::Crater ? p.bowl.priority
                                            : p.bench.priority;
    };
    const int rank =
        ranked ? priority(reliefSiteAt(world, regionX, regionZ).kind) : 0;
    const auto beatsSelf = [&](const ReliefSite& other, uint64_t otherKey,
                               uint64_t key) {
        if (!other.candidate) return false;
        if (ranked && priority(other.kind) != rank)
            return priority(other.kind) > rank;
        return otherKey < key;
    };
    if (world.isSphere()) {
        const SurfaceTopology topology = world.topology();
        const auto center = topology.canonicalRegion(regionX, regionZ);
        const uint64_t key = (uint64_t(uint32_t(center.canonicalX)) << 32) |
                             uint32_t(center.canonicalZ);
        for (int dz = -3; dz <= 3; ++dz)
            for (int dx = -3; dx <= 3; ++dx) {
                const auto image = topology.canonicalRegion(
                    center.canonicalX + dx, center.canonicalZ + dz);
                const uint64_t otherKey =
                    (uint64_t(uint32_t(image.canonicalX)) << 32) |
                    uint32_t(image.canonicalZ);
                if (otherKey == key) continue;
                if (!checkSelected && !ranked && otherKey > key) continue;
                LandmarkKind otherKind = LandmarkKind::Plateau;
                LandmarkFootprint other;
                const Region* otherRegion = canonicalRegionAt(
                    world, image.canonicalX, image.canonicalZ);
                if (!otherRegion) continue;
                if (checkSelected) {
                    if (otherRegion->hasFeature(FeatureMask::CRATER))
                        otherKind = LandmarkKind::Crater;
                    else if (otherRegion->hasFeature(FeatureMask::PLATEAU))
                        otherKind = LandmarkKind::Plateau;
                    else
                        continue;
                    other = landmarkFootprint(
                        otherKind, image.canonicalX, image.canonicalZ, seed,
                        world.generatorVersion, world.featureContext.get());
                } else {
                    const auto candidate =
                        reliefSiteAt(world, image.canonicalX, image.canonicalZ);
                    if (!beatsSelf(candidate, otherKey, key)) continue;
                    other = candidate.footprint;
                }
                const double gap =
                    seam::ownerDistance(topology, self.centerX, self.centerZ,
                                        other.centerX, other.centerZ);
                if (gap < self.radius + other.radius) return true;
            }
        return false;
    }

    const int w = world.width, h = world.height;
    const uint64_t key =
        (uint64_t(uint32_t(regionX)) << 32) | uint32_t(regionZ);
    const double periodX = double(w) * RegionSize;
    const double periodZ = double(h) * RegionSize;
    for (int dz = -3; dz <= 3; ++dz)
        for (int dx = -3; dx <= 3; ++dx) {
            const int nx = int(WorldWrap::mod(regionX + dx, w));
            const int ny = int(WorldWrap::mod(regionZ + dz, h));
            const uint64_t otherKey =
                (uint64_t(uint32_t(nx)) << 32) | uint32_t(ny);
            if (otherKey == key) continue;
            if (!checkSelected && !ranked && otherKey > key) continue;
            LandmarkKind otherKind = LandmarkKind::Plateau;
            LandmarkFootprint other;
            if (checkSelected) {
                const auto& neighbor = world.regions[size_t(ny) * w + nx];
                if (neighbor.hasFeature(FeatureMask::CRATER))
                    otherKind = LandmarkKind::Crater;
                else if (neighbor.hasFeature(FeatureMask::PLATEAU))
                    otherKind = LandmarkKind::Plateau;
                else
                    continue;
                other = landmarkFootprint(otherKind, nx, ny, seed,
                                          world.generatorVersion,
                                          world.featureContext.get());
            } else {
                const auto candidate = reliefSiteAt(world, nx, ny);
                if (!beatsSelf(candidate, otherKey, key)) continue;
                other = candidate.footprint;
            }
            const double gapX = std::abs(
                WorldWrap::deltaf(self.centerX, other.centerX, periodX));
            const double gapZ = std::abs(
                WorldWrap::deltaf(self.centerZ, other.centerZ, periodZ));
            if (std::hypot(gapX, gapZ) < self.radius + other.radius)
                return true;
        }
    return false;
}

double reliefCraterRoll(int64_t regionX, int64_t regionZ, uint32_t featureSeed,
                        const features::Context* context) {
    return SoilGenerator::unit(
        regionX, regionZ, featureSeed ^ features::profiles(context).bowl.salt);
}

bool selectMissingCrater(World& world,
                         const std::function<bool()>& shouldCancel) {
    const int w = world.width, h = world.height;
    if (w <= 0 || h <= 0 || world.regions.size() != size_t(w) * size_t(h))
        return false;
    const auto& bowl = features::profiles(world.featureContext.get()).bowl;
    if (!bowl.fallback) return false;
    const FeatureMask conflicts =
        FeatureMask::BADLANDS | FeatureMask::SALT_FLATS | FeatureMask::VOLCANO |
        FeatureMask::OASIS | FeatureMask::SWAMP | FeatureMask::MARSH;
    const auto hasCrater = [&](const Region& region) {
        return region.hasFeature(FeatureMask::CRATER) &&
               !region.hasFeature(conflicts);
    };
    if (std::any_of(world.regions.begin(), world.regions.end(), hasCrater))
        return false;
    const auto craterLand = [](const Region& region) {
        return region.land == LandType::PLAINS ||
               region.land == LandType::HILLS;
    };
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    Region* best = nullptr;
    double bestRoll = 1.0;
    // Canonical coordinates are the iteration space for both shapes. On a
    // sphere the shared helpers resolve each candidate's footprint and river
    // square through the joint parity rule, so a site near a seam is evaluated
    // once and its reflected images cannot select a second crater.
    for (int z = 0; z < h; ++z) {
        if (shouldCancel && shouldCancel()) return false;
        for (int x = 0; x < w; ++x) {
            Region& region = world.regions[size_t(z) * size_t(w) + size_t(x)];
            if (!craterLand(region) ||
                region.hasFeature(conflicts | FeatureMask::PLATEAU))
                continue;
            const double roll = SoilGenerator::unit(x, z, seed ^ bowl.salt);
            if (roll >= bestRoll || riverInLandmarkSquare(world, x, z))
                continue;
            const auto footprint = landmarkFootprint(
                LandmarkKind::Crater, x, z, seed, world.generatorVersion,
                world.featureContext.get());
            if (reliefOverlapsSelected(world, x, z, footprint, true)) continue;
            best = &region;
            bestRoll = roll;
        }
    }
    if (!best) return false;
    best->addFeature(FeatureMask::CRATER);
    return true;
}

void excludeVolcanoesOnRelief(World& world) {
    // Relief reshapes terrain after the cone, but lava uses the original
    // vent elevation. Keep the entire cone clear of both wide families.
    const auto topology = world.topology();
    const auto seed = uint32_t(world.genSettings.feature_seed);
    const auto overlaps = [&](const VolcanoOwner& cone) {
        // Each radius reaches up to 1.5 regions, with jittered centres.
        for (int dz = -3; dz <= 3; ++dz) {
            for (int dx = -3; dx <= 3; ++dx) {
                const auto image = topology.canonicalRegion(
                    int(cone.region.x) + dx, int(cone.region.y) + dz);
                const auto& other =
                    world.regions[size_t(image.canonicalZ) * world.width +
                                  image.canonicalX];
                if (!other.hasFeature(FeatureMask::CRATER |
                                      FeatureMask::PLATEAU))
                    continue;
                const auto kind = other.hasFeature(FeatureMask::CRATER)
                                      ? LandmarkKind::Crater
                                      : LandmarkKind::Plateau;
                const auto relief = landmarkFootprint(
                    kind, image.canonicalX, image.canonicalZ, seed,
                    world.generatorVersion, world.featureContext.get());
                if (seam::ownerDistance(
                        topology, relief.centerX, relief.centerZ, cone.centerX,
                        cone.centerZ) < cone.outerRadius + relief.radius)
                    return true;
            }
        }
        return false;
    };
    for (auto& region : world.regions) {
        if (!region.hasFeature(FeatureMask::VOLCANO)) continue;
        VolcanoOwner cone;
        if (!ownerAt(region, seed, cone, world.featureContext.get()) ||
            overlaps(cone)) {
            region.removeFeature(FeatureMask::VOLCANO);
            continue;
        }
        // Only a surviving cone displaces other features at its summit.
        region.removeFeature(FeatureMask::DESERT_DUNES |
                             FeatureMask::SALT_FLATS | FeatureMask::BADLANDS |
                             FeatureMask::RAVINE | FeatureMask::CLIFF);
    }
}

void VolcanoField::build(const TerrainNeighborhood& data) {
    const auto& cone = features::profiles(data.featureContext.get()).cone;
    flankPower_ = cone.flank_power;
    fillBowl =
        cone.fill_bowl && data.generatorVersion >= WorldMeta::CraterPoolVersion;
    count_ = 0;
    topology_ = data.topology;
    periodX_ = data.periodX();
    periodZ_ = data.wrapsZ() ? data.periodZ() : 0;
    if (data.width <= 0 || data.height <= 0 ||
        data.generatorVersion < WorldMeta::VolcanoVersion)
        return;
    // A sphere selects volcanoes only from the sphere landmark version. Older
    // sphere saves keep their stored maps even if a fixture or hand-edited
    // region happens to carry the flag.
    if (data.topology.isSphere() &&
        data.generatorVersion < WorldMeta::SphereLandmarksVersion)
        return;
    for (int dz = -2; dz <= 2 && count_ < MaxOwners; ++dz)
        for (int dx = -2; dx <= 2 && count_ < MaxOwners; ++dx) {
            // Read the signed halo slot directly. On a sphere each slot is the
            // required image of one signed region offset, so a cone whose
            // owner lies across an atlas seam is still found. Duplicate
            // canonical owners are filtered by key below.
            const auto& captured = data.regions[(dz + 2) * 5 + dx + 2];
            if (!captured.region.hasFeature(FeatureMask::VOLCANO)) continue;
            VolcanoOwner owner = makeOwner(captured, data.feature_seed,
                                           data.featureContext.get());
            if (!owner.key) continue;
            // The footprint is contained in its owner region, so a duplicate
            // can only come from repeated edge rows/columns in old saves.
            bool duplicate = false;
            for (int i = 0; i < count_; ++i)
                duplicate |= owners_[i].key == owner.key;
            if (!duplicate) owners_[count_++] = owner;
        }
    std::sort(owners_.begin(), owners_.begin() + count_,
              [](const VolcanoOwner& a, const VolcanoOwner& b) {
                  return a.key < b.key;
              });
}

bool VolcanoField::summitIntersects(double x, double z, double radius) const {
    for (int i = 0; i < count_; ++i) {
        const auto& owner = owners_[i];
        const double d =
            volcanoChartDelta(topology_, owner, x, z, periodX_, periodZ_)
                .distance;
        if (d <= owner.rimOuter + radius) return true;
    }
    return false;
}

const VolcanoOwner* VolcanoField::nearest(double x, double z,
                                          double* distance) const {
    const VolcanoOwner* best = nullptr;
    double bestDistance = std::numeric_limits<double>::max();
    for (int i = 0; i < count_; ++i) {
        const auto& owner = owners_[i];
        const double d =
            volcanoChartDelta(topology_, owner, x, z, periodX_, periodZ_)
                .distance;
        if (d >= bestDistance) continue;
        bestDistance = d;
        best = &owner;
    }
    if (distance) *distance = bestDistance;
    return best;
}

namespace {
double coneRise(const VolcanoOwner& owner, double d, double power) {
    double rise = 0;
    if (d <= owner.ventRadius) {
        rise = owner.bedY - owner.baseY;
    } else if (d <= owner.rimInner) {
        const double t = smooth((d - owner.ventRadius) /
                                (owner.rimInner - owner.ventRadius));
        rise = (owner.bedY - owner.baseY) + (owner.peakY - owner.bedY) * t;
    } else if (d <= owner.rimOuter) {
        rise = owner.peakY - owner.baseY;
    } else {
        // Concave flank: a broad, nearly level apron below a steeper
        // upper cone, like a stratovolcano rising out of the land.
        const double t =
            (owner.outerRadius - d) / (owner.outerRadius - owner.rimOuter);
        rise = (owner.peakY - owner.baseY) * std::pow(t, power);
    }
    return rise;
}
}  // namespace
VolcanoSample VolcanoField::at(double x, double z) const {
    VolcanoSample result;
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    if (!owner || d >= owner->outerRadius) return result;
    const VolcanoChartDelta delta =
        volcanoChartDelta(topology_, *owner, x, z, periodX_, periodZ_);
    result.present = true;
    result.owner = owner->key;
    result.crater = d < owner->rimInner;
    result.vent = d <= owner->ventRadius;
    result.baseY = owner->baseY;
    result.rimY = owner->peakY;
    result.basaltBlock = owner->basaltBlock;
    result.ventBlock = owner->ventBlock;

    const double rise = coneRise(*owner, d, flankPower_);
    result.floorY = int(std::lround(owner->baseY + rise));
    // Tile surfaces floor the continuous height. Rounded preview heights
    // would leave a dry stair where the rim is just below the molten top.
    if ((result.vent || (fillBowl && result.crater)) &&
        owner->lavaY > owner->baseY + rise) {
        result.lavaTopY = owner->lavaY;
        // Half a tile around the rounded centre selects exactly one column.
        // The topology image may be the rotated copy across a seam, so use
        // the signed chart delta rather than an independent axis wrap.
        result.ventCenter = std::abs(delta.dx) < .5 && std::abs(delta.dz) < .5;
    }
    return result;
}

double VolcanoField::shape(double x, double z, double terrain) const {
    // Overlapping cones combine by a continuous maximum. Picking the nearest
    // owner made the boundary between two differently sized volcanoes a
    // vertical seam: the lower cone abruptly replaced the higher one. Each
    // cone already fades to the local terrain at its own foot, so the
    // maximum is smooth outside the summit and preserves the higher peak.
    double result = terrain;
    for (int i = 0; i < count_; ++i) {
        const auto& owner = owners_[i];
        const double d =
            volcanoChartDelta(topology_, owner, x, z, periodX_, periodZ_)
                .distance;
        if (d >= owner.outerRadius) continue;
        const double rise = coneRise(owner, d, flankPower_);
        const double absolute = owner.baseY + rise;
        const double local = terrain + rise;
        const double anchor =
            smooth((d - owner.rimOuter) /
                   std::max(1.0, owner.outerRadius - owner.rimOuter));
        const double shaped = std::lerp(absolute, local, anchor);
        const double fade = std::max(8.0, owner.outerRadius * .15);
        const double weight = smooth((owner.outerRadius - d) / fade);
        result = std::max(result, std::lerp(terrain, shaped, weight));
    }
    return result;
}

int VolcanoField::ceilingAt(double x, double z) const {
    int ceiling = -1;
    for (int i = 0; i < count_; ++i) {
        const auto& owner = owners_[i];
        const double d =
            volcanoChartDelta(topology_, owner, x, z, periodX_, periodZ_)
                .distance;
        if (d < owner.outerRadius) ceiling = std::max(ceiling, owner.peakY);
    }
    return ceiling;
}

bool VolcanoField::dryAt(double x, double z) const {
    for (int i = 0; i < count_; ++i) {
        const auto& owner = owners_[i];
        const double d =
            volcanoChartDelta(topology_, owner, x, z, periodX_, periodZ_)
                .distance;
        if (d <= owner.rimOuter + 2.0) return true;
    }
    return false;
}

namespace {

// Curved centreline offset from the straight strip axis. The sine window keeps
// both ends exactly on the axis, so the head and mouth never lean into a
// neighbouring region row.
double ravineOffset(const RavineStrip& strip, double along) {
    if (strip.length <= 0 || along <= 0 || along >= strip.length) return 0;
    const double t = along / strip.length;
    return strip.curveAmplitude * std::sin(3.14159265358979323846 * t) *
           (.35 + .65 * std::sin(2 * 3.14159265358979323846 * 1.35 * t +
                                 strip.curvePhase));
}
}  // namespace

bool RavineStrip::containsRegion(int64_t regionX, int64_t regionZ) const {
    if (!active) return false;
    if (axis == 0) {
        if (regionZ != startRegionZ) return false;
        const int64_t low = std::min(startRegionX, endRegionX);
        const int64_t high = std::max(startRegionX, endRegionX);
        return regionX >= low && regionX <= high;
    }
    if (regionX != startRegionX) return false;
    const int64_t low = std::min(startRegionZ, endRegionZ);
    const int64_t high = std::max(startRegionZ, endRegionZ);
    return regionZ >= low && regionZ <= high;
}

namespace {
// One candidate from a cell. `cellSizeX`/`cellSizeZ` describe the canonical
// (possibly clipped) cell, so a sphere region near an atlas edge can still own
// a shorter strip. The roll, key and geometry seed stay anchored on the
// canonical cell start: both aliases of a clipped edge cell agree.
RavineStrip makeRavineStrip(int cellStartX, int cellStartZ,
                            uint32_t featureSeed, int cellSizeX, int cellSizeZ,
                            uint16_t selector,
                            const features::Context* context) {
    RavineStrip out;
    if (selector == 0 || selector > RavineSelectorMax) return out;
    if (cellStartX < 0 || cellStartZ < 0 || cellSizeX <= 0 || cellSizeZ <= 0)
        return out;
    const int cellX = cellStartX / RavineCellRegions;
    const int cellZ = cellStartZ / RavineCellRegions;
    out.cellX = cellX;
    out.cellZ = cellZ;
    out.key = (uint64_t(uint32_t(cellX)) << 32) | uint32_t(cellZ);
    const auto& profile = features::profiles(context).strip;
    out.seed = featureSeed ^ profile.salt;
    const auto roll = [&](uint32_t salt) {
        return unit(cellX, cellZ, out.seed ^ salt);
    };
    if (roll(0x11u) >= profile.chance) return out;
    uint16_t code = uint16_t(selector - 1);
    out.axis = code & 1;
    const bool positive = (code >> 1) & 1;
    const int count = 2 + ((code >> 2) & 3);
    if (count < profile.min_members || count > profile.max_members) return out;
    const int offset = (code >> 4) & 7;
    const int row = (code >> 7) & 7;
    const int span = out.axis == 0 ? cellSizeX : cellSizeZ;
    const int across = out.axis == 0 ? cellSizeZ : cellSizeX;
    if (offset > span - count || row >= across) return out;
    out.selector = selector;
    out.regionCount = count;
    out.curveAmplitude = profile.bend + profile.bend_span * roll(0x7du);
    out.curvePhase = roll(0x8fu) * 6.28318530717958647692;
    out.floorHalfWidth = profile.floor_half + profile.floor_span * roll(0xa1u);
    out.wallWidth = profile.wall + profile.wall_span * roll(0xb3u);
    out.rimHalfWidth = out.floorHalfWidth + out.wallWidth;
    if (out.axis == 0) {
        const int lowX = cellStartX + offset;
        const int highX = lowX + count - 1;
        const int regionZ = cellStartZ + row;
        out.startRegionX = positive ? lowX : highX;
        out.endRegionX = positive ? highX : lowX;
        out.startRegionZ = regionZ;
        out.endRegionZ = regionZ;
        out.dirX = positive ? 1.0 : -1.0;
        out.dirZ = 0.0;
        out.startX =
            (out.startRegionX + .5) * RegionSize - out.dirX * .25 * RegionSize;
        out.startZ = (regionZ + .5) * RegionSize;
    } else {
        const int lowZ = cellStartZ + offset;
        const int highZ = lowZ + count - 1;
        const int regionX = cellStartX + row;
        out.startRegionZ = positive ? lowZ : highZ;
        out.endRegionZ = positive ? highZ : lowZ;
        out.startRegionX = regionX;
        out.endRegionX = regionX;
        out.dirX = 0.0;
        out.dirZ = positive ? 1.0 : -1.0;
        out.startZ =
            (out.startRegionZ + .5) * RegionSize - out.dirZ * .25 * RegionSize;
        out.startX = (regionX + .5) * RegionSize;
    }
    out.length = (count - .5) * RegionSize;
    // Head and mouth ramp lengths scale with the strip, but stay short enough
    // that a two-region ravine still has a full-depth middle.
    out.headFade = std::min(out.length * .25, 28.0 + 16.0 * roll(0xc5u));
    out.mouthFade = std::min(out.length * .38, 48.0 + 24.0 * roll(0xd7u));
    out.active = true;
    return out;
}
}  // namespace

RavineStrip ravineStripAtCellStart(int cellStartX, int cellStartZ,
                                   uint32_t featureSeed, int widthRegions,
                                   int heightRegions, uint16_t selector,
                                   const features::Context* context) {
    if (widthRegions > 0 && (cellStartX < 0 || cellStartZ < 0 ||
                             cellStartX + RavineCellRegions > widthRegions ||
                             cellStartZ + RavineCellRegions > heightRegions))
        return {};
    return makeRavineStrip(cellStartX, cellStartZ, featureSeed,
                           RavineCellRegions, RavineCellRegions, selector,
                           context);
}

RavineStrip ravineStripAtCanonicalCell(int64_t cellStartX, int64_t cellStartZ,
                                       uint32_t featureSeed, int cellSizeX,
                                       int cellSizeZ, uint16_t selector,
                                       const features::Context* context) {
    if (cellStartX < 0 || cellStartZ < 0 || cellStartX > int64_t(INT_MAX) ||
        cellStartZ > int64_t(INT_MAX))
        return {};
    return makeRavineStrip(int(cellStartX), int(cellStartZ), featureSeed,
                           cellSizeX, cellSizeZ, selector, context);
}

RavineStrip ravineStripForRegion(int64_t regionX, int64_t regionZ,
                                 uint32_t featureSeed, int widthRegions,
                                 int heightRegions, uint16_t selector,
                                 const features::Context* context) {
    const int cellStartX =
        int(floorDiv(regionX, RavineCellRegions) * RavineCellRegions);
    const int cellStartZ =
        int(floorDiv(regionZ, RavineCellRegions) * RavineCellRegions);
    auto strip =
        ravineStripAtCellStart(cellStartX, cellStartZ, featureSeed,
                               widthRegions, heightRegions, selector, context);
    if (!strip.active || !strip.containsRegion(regionX, regionZ)) return {};
    return strip;
}

RavineStrip sphereRavineStripForRegion(int64_t regionX, int64_t regionZ,
                                       uint32_t featureSeed, int widthRegions,
                                       int heightRegions, uint16_t selector,
                                       const features::Context* context) {
    if (widthRegions <= 0 || heightRegions <= 0 || regionX < 0 || regionZ < 0 ||
        regionX >= widthRegions || regionZ >= heightRegions)
        return {};
    const int64_t cellStartX =
        floorDiv(regionX, RavineCellRegions) * RavineCellRegions;
    const int64_t cellStartZ =
        floorDiv(regionZ, RavineCellRegions) * RavineCellRegions;
    const int cellSizeX =
        int(std::min<int64_t>(RavineCellRegions, widthRegions - cellStartX));
    const int cellSizeZ =
        int(std::min<int64_t>(RavineCellRegions, heightRegions - cellStartZ));
    auto strip =
        ravineStripAtCanonicalCell(cellStartX, cellStartZ, featureSeed,
                                   cellSizeX, cellSizeZ, selector, context);
    if (!strip.active || !strip.containsRegion(regionX, regionZ)) return {};
    return strip;
}

namespace {
// A strip direction expressed in the caller's signed chart. A Rotate180 image
// turns the canonical direction by 180 degrees as well.
struct RavineFrame {
    double dx = 0;
    double dz = 0;
    double dirX = 1;
    double dirZ = 0;
};

RavineFrame ravineFrame(const RavineStrip& strip, const PointImage& image,
                        double x, double z) {
    RavineFrame frame;
    // The frame stores the sample's offset from the strip start; OwnerImage
    // reports the opposite direction.
    frame.dx = x - image.x;
    frame.dz = z - image.z;
    frame.dirX = strip.dirX;
    frame.dirZ = strip.dirZ;
    if (image.turn == SurfaceTurn::Rotate180) {
        frame.dirX = -frame.dirX;
        frame.dirZ = -frame.dirZ;
    }
    return frame;
}

double ravineNoise(const SurfaceTopology& topology, double x, double z,
                   int scale, uint32_t seed, int periodX, int periodZ) {
    if (topology.isSphere()) return seam::fieldAt(topology, x, z, scale, seed);
    return SoilGenerator::field(x, z, scale, seed, periodX, periodZ);
}
}  // namespace

bool ravineRegionEligible(const Region& region) {
    return siteEligible(region) && region.land_height_m > SEA_LEVEL_Y + 28 &&
           region.water_distance > 1 &&
           !region.hasFeature(
               FeatureMask::LAKE | FeatureMask::DELTA | FeatureMask::OASIS |
               FeatureMask::SWAMP | FeatureMask::MARSH | FeatureMask::PLATEAU |
               FeatureMask::CRATER | FeatureMask::BADLANDS |
               FeatureMask::SALT_FLATS | FeatureMask::VOLCANO |
               FeatureMask::PERMAFROST | FeatureMask::DESERT_DUNES);
}

bool ravineStripEligible(const World& world, const RavineStrip& strip) {
    if (!strip.active || world.width <= 0 || world.height <= 0 ||
        world.regions.size() != size_t(world.width) * size_t(world.height))
        return false;
    // Ravine strips store canonical member regions on both shapes. The cell
    // builder keeps them inside the atlas, so this is a direct lookup rather
    // than a per-axis or signed-image resolution.
    const auto memberAt = [&](int64_t x, int64_t z) -> const Region* {
        if (x < 0 || z < 0 || x >= world.width || z >= world.height)
            return nullptr;
        return &world.regions[size_t(z) * size_t(world.width) + size_t(x)];
    };
    const Region* start = memberAt(strip.startRegionX, strip.startRegionZ);
    const Region* end = memberAt(strip.endRegionX, strip.endRegionZ);
    if (!start || !end) return false;
    if (start->land != LandType::HILLS && start->land != LandType::MOUNTAINS &&
        start->land != LandType::PEAK)
        return false;
    if (end->land != LandType::PLAINS && end->land != LandType::HILLS)
        return false;
    if (start->land_height_m - end->land_height_m <
        features::profiles(world.featureContext.get()).strip.min_drop_m)
        return false;
    const int x0 = std::min(strip.startRegionX, strip.endRegionX);
    const int x1 = std::max(strip.startRegionX, strip.endRegionX);
    const int z0 = std::min(strip.startRegionZ, strip.endRegionZ);
    const int z1 = std::max(strip.startRegionZ, strip.endRegionZ);
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) {
            const Region* member = memberAt(x, z);
            if (!member || !ravineRegionEligible(*member)) return false;
        }
    return true;
}

void selectRavines(World& world, const std::function<bool()>& shouldCancel) {
    const int w = world.width, h = world.height;
    if (w <= 0 || h <= 0 || world.regions.size() != size_t(w) * size_t(h))
        return;
    const uint32_t featureSeed = uint32_t(world.genSettings.feature_seed);
    const bool sphere = world.isSphere();
    const auto& profile = features::profiles(world.featureContext.get()).strip;
    for (int cz = 0; cz < h; cz += RavineCellRegions) {
        if (shouldCancel && shouldCancel()) return;
        for (int cx = 0; cx < w; cx += RavineCellRegions) {
            // A Torus keeps the original full six-region cells. A sphere clips
            // the final cell on each axis so every canonical region still has
            // a chance; both aliases of a clipped edge cell use the same
            // canonical anchor and roll.
            if (!sphere &&
                (cx + RavineCellRegions > w || cz + RavineCellRegions > h))
                continue;
            const int cellSizeX = sphere ? std::min(RavineCellRegions, w - cx)
                                         : RavineCellRegions;
            const int cellSizeZ = sphere ? std::min(RavineCellRegions, h - cz)
                                         : RavineCellRegions;
            if (cellSizeX < 1 || cellSizeZ < 1) continue;
            std::vector<RavineStrip> plains, lower;
            for (uint16_t selector = 1; selector <= RavineSelectorMax;
                 ++selector) {
                const auto strip =
                    sphere ? ravineStripAtCanonicalCell(
                                 cx, cz, featureSeed, cellSizeX, cellSizeZ,
                                 selector, world.featureContext.get())
                           : ravineStripAtCellStart(cx, cz, featureSeed, w, h,
                                                    selector,
                                                    world.featureContext.get());
                if (!strip.active || !ravineStripEligible(world, strip))
                    continue;
                const Region& end =
                    world.regions[size_t(strip.endRegionZ) * size_t(w) +
                                  size_t(strip.endRegionX)];
                (profile.prefer_plains && end.land == LandType::PLAINS ? plains
                                                                       : lower)
                    .push_back(strip);
            }
            const auto& choices = !plains.empty() ? plains : lower;
            if (choices.empty()) continue;
            const double roll =
                SoilGenerator::unit(cx, cz, featureSeed ^ profile.choice_salt);
            const size_t chosen = std::min(
                choices.size() - 1, size_t(roll * double(choices.size())));
            const auto& strip = choices[chosen];
            const int x0 = std::min(strip.startRegionX, strip.endRegionX);
            const int x1 = std::max(strip.startRegionX, strip.endRegionX);
            const int z0 = std::min(strip.startRegionZ, strip.endRegionZ);
            const int z1 = std::max(strip.startRegionZ, strip.endRegionZ);
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x) {
                    auto& member =
                        world.regions[size_t(z) * size_t(w) + size_t(x)];
                    member.ravine = strip.selector;
                    member.addFeature(FeatureMask::RAVINE);
                }
        }
    }
}

void RavineField::build(const TerrainNeighborhood& data) {
    depth_ = features::profiles(data.featureContext.get()).strip.depth_m;
    strips_.clear();
    topology_ = data.topology;
    periodX_ = data.periodX();
    periodZ_ = data.wrapsZ() ? data.periodZ() : 0;
    if (data.generatorVersion < WorldMeta::RavineLandmarkVersion ||
        data.width <= 0 || data.height <= 0)
        return;
    // A sphere enables bounded ravines only from the sphere landmark version.
    // Older sphere saves keep their stored maps and have no selectors.
    if (data.isSphere() &&
        data.generatorVersion < WorldMeta::SphereLandmarksVersion)
        return;
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx) {
            // Read the signed halo slot directly. On a sphere a member region
            // can appear as a rotated image; its stored coord is canonical, so
            // every image reconstructs the same owner.
            const auto& region = data.regions[(dz + 2) * 5 + dx + 2].region;
            if (!region.hasFeature(FeatureMask::RAVINE) || !region.ravine)
                continue;
            const auto strip =
                data.isSphere()
                    ? sphereRavineStripForRegion(region.coord.x, region.coord.y,
                                                 data.feature_seed, data.width,
                                                 data.height, region.ravine,
                                                 data.featureContext.get())
                    : ravineStripForRegion(region.coord.x, region.coord.y,
                                           data.feature_seed, data.width,
                                           data.height, region.ravine,
                                           data.featureContext.get());
            if (!strip.active) continue;
            const bool duplicate = std::any_of(
                strips_.begin(), strips_.end(),
                [&](const auto& other) { return other.key == strip.key; });
            if (!duplicate) strips_.push_back(strip);
        }
}

bool RavineField::hitFrame(const RavineStrip& strip, double dx, double dz,
                           double dirX, double dirZ, Hit& out) const {
    const double along = dx * dirX + dz * dirZ;
    if (along < 0 || along > strip.length) return false;
    const double across = -dx * dirZ + dz * dirX;
    const double distance = std::abs(across - ravineOffset(strip, along));
    if (distance >= strip.rimHalfWidth) return false;
    out.strip = &strip;
    out.along = along;
    out.distance = distance;
    return true;
}

bool RavineField::hit(const RavineStrip& strip, double x, double z,
                      Hit& out) const {
    if (!topology_.isSphere()) {
        return hitFrame(strip, x - strip.startX, z - strip.startZ, strip.dirX,
                        strip.dirZ, out);
    }
    // The nearest image of the strip start works for local samples. A strip
    // shorter than the atlas can still be visible through its mirrored image
    // when that nearest start points away from the sample, so fall back to the
    // bounded set of required images that can reach it.
    const auto nearest =
        seam::nearestOwnerImage(topology_, strip.startX, strip.startZ, x, z);
    const auto frame = ravineFrame(strip, nearest.image, x, z);
    if (hitFrame(strip, frame.dx, frame.dz, frame.dirX, frame.dirZ, out))
        return true;
    const double reach =
        strip.length + strip.rimHalfWidth + strip.curveAmplitude + 1.0;
    for (const auto& image :
         topology_.pointImages(strip.startX, strip.startZ, x - reach, z - reach,
                               x + reach, z + reach)) {
        const auto candidate = ravineFrame(strip, image, x, z);
        if (hitFrame(strip, candidate.dx, candidate.dz, candidate.dirX,
                     candidate.dirZ, out))
            return true;
    }
    return false;
}

bool RavineField::inside(double x, double z) const {
    if (!topology_.isSphere()) {
        if (periodX_ > 0) x = WorldWrap::modf(x, periodX_);
        if (periodZ_ > 0) z = WorldWrap::modf(z, periodZ_);
    }
    for (const auto& strip : strips_) {
        Hit hitAt;
        if (hit(strip, x, z, hitAt)) return true;
    }
    return false;
}

bool RavineField::intersects(double x, double z, double radius) const {
    for (const auto& strip : strips_) {
        const double reach =
            strip.length + strip.rimHalfWidth + 2. * radius + 1.0;
        if (topology_.isSphere()) {
            const auto nearest = seam::nearestOwnerImage(
                topology_, strip.startX, strip.startZ, x, z);
            const auto test = [&](const PointImage& image) {
                const auto frame = ravineFrame(strip, image, x, z);
                const double along =
                    frame.dx * frame.dirX + frame.dz * frame.dirZ;
                if (along < -radius || along > strip.length + radius)
                    return false;
                const double across =
                    -frame.dx * frame.dirZ + frame.dz * frame.dirX;
                const double bend =
                    ravineOffset(strip, std::clamp(along, 0., strip.length));
                return std::abs(across - bend) <=
                       strip.rimHalfWidth + 2. * radius;
            };
            if (test(nearest.image)) return true;
            for (const auto& image :
                 topology_.pointImages(strip.startX, strip.startZ, x - reach,
                                       z - reach, x + reach, z + reach))
                if (test(image)) return true;
            continue;
        }
        const double dx = WorldWrap::deltaf(x, strip.startX, periodX_);
        const double dz = WorldWrap::deltaf(z, strip.startZ, periodZ_);
        const double along = dx * strip.dirX + dz * strip.dirZ;
        if (along < -radius || along > strip.length + radius) continue;
        const double across = -dx * strip.dirZ + dz * strip.dirX;
        const double bend =
            ravineOffset(strip, std::clamp(along, 0., strip.length));
        if (std::abs(across - bend) <= strip.rimHalfWidth + 2. * radius)
            return true;
    }
    return false;
}

double RavineField::shape(double x, double z, double terrain) const {
    if (!topology_.isSphere()) {
        if (periodX_ > 0) x = WorldWrap::modf(x, periodX_);
        if (periodZ_ > 0) z = WorldWrap::modf(z, periodZ_);
    }
    double result = terrain;
    for (const auto& strip : strips_) {
        Hit hitAt;
        if (!hit(strip, x, z, hitAt)) continue;
        const double head = smooth(hitAt.along / std::max(1.0, strip.headFade));
        const double mouth = smooth((strip.length - hitAt.along) /
                                    std::max(1.0, strip.mouthFade));
        const double envelope = std::min(head, mouth);
        if (envelope <= 0) continue;
        // A little horizontal warp keeps the walls from reading as a swept
        // extrusion; the floor stays on the carved line.
        const double warp =
            (ravineNoise(topology_, x, z, 9, strip.seed ^ 0x2f17u, periodX_,
                         periodZ_) -
             .5) *
            2.0;
        const double across = std::max(0.0, hitAt.distance + warp);
        double crossDepth = 0;
        if (across <= strip.floorHalfWidth) {
            crossDepth = 1.0;
        } else if (across < strip.rimHalfWidth) {
            crossDepth = 1.0 - smooth((across - strip.floorHalfWidth) /
                                      std::max(1.0, strip.wallWidth));
        }
        if (crossDepth <= 0) continue;
        const double roughness =
            (ravineNoise(topology_, x, z, 5, strip.seed ^ 0x4c8bu, periodX_,
                         periodZ_) -
             .5) *
            .8;
        const double floor = terrain - depth_ * envelope * crossDepth +
                             roughness * envelope * crossDepth;
        result = std::min(result, std::max(double(SEA_LEVEL_Y + 1), floor));
    }
    return result;
}

void LandmarkField::build(const TerrainNeighborhood& data) {
    program_ =
        data.featureContext ? data.featureContext->catalog->landforms : nullptr;
    owners_.clear();
    regionOwners_.clear();
    hasWaterDistance_ = false;
    topology_ = data.topology;
    if (data.isSphere()) sphereField_ = data.field;
    width_ = data.width;
    height_ = data.height;
    periodX_ = data.periodX();
    periodZ_ = data.wrapsZ() ? data.periodZ() : 0;
    featureSeed_ = data.feature_seed;
    generatorVersion_ = data.generatorVersion;
    wrapsZ_ = data.wrapsZ();
    if (data.width <= 0 || data.height <= 0 ||
        data.generatorVersion < WorldMeta::LandformsVersion)
        return;
    gridCenterX_ = data.center.x;
    gridCenterZ_ = data.center.y;
    hasWaterDistance_ = true;
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx) {
            const auto& captured =
                data.at(int(data.center.x) + dx, int(data.center.y) + dz);
            const int distance = captured.region.water_distance;
            waterDistance_[(dz + 2) * 5 + dx + 2] =
                distance == std::numeric_limits<int>::max()
                    ? 8
                    : std::clamp(distance, 0, 8);
        }
    // A river region is water too, even when the coarse ocean distance does
    // not account for it. Mark it and its four neighbours so the badlands
    // fade reaches across a river that is not itself flagged.
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx) {
            const auto& captured =
                data.at(int(data.center.x) + dx, int(data.center.y) + dz);
            if (captured.region.river.flow != RiverFlowDirection::NO)
                waterDistance_[(dz + 2) * 5 + dx + 2] = 0;
        }
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx) {
            const int index = (dz + 2) * 5 + dx + 2;
            if (waterDistance_[index] == 0) continue;
            const bool besideRiver =
                (dx > -2 && waterDistance_[index - 1] == 0) ||
                (dx < 2 && waterDistance_[index + 1] == 0) ||
                (dz > -2 && waterDistance_[index - 5] == 0) ||
                (dz < 2 && waterDistance_[index + 5] == 0);
            if (besideRiver) waterDistance_[index] = 1;
        }
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx) {
            const auto& captured =
                data.at(int(data.center.x) + dx, int(data.center.y) + dz);
            LandmarkOwner owner;
            if (!landmarkOwnerAt(captured.region, data.feature_seed, data.width,
                                 data.height, data.generatorVersion, owner,
                                 &data.topology, data.featureContext.get()))
                continue;
            if (data.topology.isSphere() &&
                (data.generatorVersion < WorldMeta::SphereLandmarksVersion ||
                 !sphereLandmarkFamilyEnabled(owner.kind,
                                              data.generatorVersion)))
                continue;
            const bool duplicate = std::any_of(
                owners_.begin(), owners_.end(),
                [&](const auto& other) { return other.key == owner.key; });
            if (!duplicate) owners_.push_back(owner);
        }
    std::sort(owners_.begin(), owners_.end(),
              [](const LandmarkOwner& a, const LandmarkOwner& b) {
                  return a.key < b.key;
              });
    if (generatorVersion_ >= WorldMeta::LandformWetlandVersion) {
        // Base heights exclude bounded landforms themselves, so this is the
        // landscape a pool is cut into, not the pool's own shaped floor. An
        // owner two regions away cannot reach this chunk's columns, and its
        // own perimeter would fall outside the captured halo, so leave it
        // provisional.
        const auto relevant = [&](const LandmarkOwner& owner) {
            // A sphere cluster carries its shared pan/bench datum on every
            // member region instead of refining through a reference region
            // that may lie outside the captured halo.
            if (data.topology.isSphere() && owner.clusterShape.active)
                return false;
            if (data.isSphere() &&
                (wetlandKind(owner.kind) || owner.kind == LandmarkKind::Oasis))
                return true;
            const int64_t dx =
                data.width > 0
                    ? WorldWrap::delta(owner.region.x, int64_t(data.center.x),
                                       data.width)
                    : int64_t(owner.region.x) - data.center.x;
            const int64_t dz =
                data.wrapsZ() && data.height > 0
                    ? WorldWrap::delta(owner.region.y, int64_t(data.center.y),
                                       data.height)
                    : int64_t(owner.region.y) - data.center.y;
            if (dx == 0 && dz == 0) return true;
            // A wetland owner needs its local table even when it only borders
            // the sampled region: the shared mosaic crosses the border. Owners
            // at distance one still have their whole coast/cliff 3x3 inside
            // the captured halo, unlike the outer ring.
            return generatorVersion_ >= WorldMeta::ShallowWetlandVersion &&
                   wetlandKind(owner.kind) && std::abs(dx) <= 1 &&
                   std::abs(dz) <= 1;
        };
        const bool anyWetland = std::any_of(
            owners_.begin(), owners_.end(),
            [](const LandmarkOwner& owner) { return wetlandKind(owner.kind); });
        const bool anyClusteredSalt = std::any_of(
            owners_.begin(), owners_.end(), [](const LandmarkOwner& owner) {
                return owner.clusterShape.active &&
                       owner.kind == LandmarkKind::SaltFlats;
            });
        if (anyWetland)
            for (auto& owner : owners_) {
                if (!wetlandKind(owner.kind)) continue;
                owner.centerX = (owner.region.x + .5) * RegionSize;
                owner.centerZ = (owner.region.y + .5) * RegionSize;
                owner.radius = RegionSize * .5 + 2.0;
            }
        const bool anyRelevant =
            std::any_of(owners_.begin(), owners_.end(), relevant);
        if (anyWetland || anyRelevant || anyClusteredSalt) {
            TerrainSampler base(data, false, true);
            // Every salt-cluster member shares one pan level. The reference
            // region is deterministic for the cluster and lies within the
            // captured halo for members used by this chunk. Use its macro
            // height so the datum needs no wider sampler neighbourhood.
            if (anyClusteredSalt && !data.topology.isSphere())
                for (auto& owner : owners_) {
                    if (!owner.clusterShape.active ||
                        owner.kind != LandmarkKind::SaltFlats)
                        continue;
                    const int64_t dx =
                        WorldWrap::delta(owner.clusterShape.referenceRegionX,
                                         data.center.x, data.width);
                    const int64_t dz =
                        data.wrapsZ() ? WorldWrap::delta(
                                            owner.clusterShape.referenceRegionZ,
                                            data.center.y, data.height)
                                      : owner.clusterShape.referenceRegionZ -
                                            int64_t(data.center.y);
                    if (std::abs(dx) > 2 || std::abs(dz) > 2) continue;
                    const auto& reference =
                        data.at(int(owner.clusterShape.referenceRegionX),
                                int(owner.clusterShape.referenceRegionZ))
                            .region;
                    owner.floorY = reference.landform_level_m;
                    if (owner.floorY == std::numeric_limits<int>::min())
                        owner.floorY = saltPanLevel(
                            reference,
                            features::profiles(data.featureContext.get())
                                .pan.drop_m);
                    owner.rimY = std::max(owner.baseY + 8, owner.floorY + 8);
                }
            // Neighbouring owners only need a centre-level datum for the
            // shared table; the refined centre owner samples its whole region
            // below. Owners in the outer ring cannot afford the sampler's
            // coast/cliff neighbourhood, so they fall back to the macro
            // height.
            if (anyWetland && !data.isSphere())
                for (auto& owner : owners_) {
                    if (!wetlandKind(owner.kind)) continue;
                    const int64_t dx = WorldWrap::delta(
                        owner.region.x, data.center.x, data.width);
                    const int64_t dz =
                        data.wrapsZ()
                            ? WorldWrap::delta(owner.region.y, data.center.y,
                                               data.height)
                            : int64_t(owner.region.y) - data.center.y;
                    owner.wetlandBase =
                        std::abs(dx) <= 1 && std::abs(dz) <= 1
                            ? int(std::floor(base.baseHeight(owner.centerX,
                                                             owner.centerZ)))
                            : owner.baseY;
                }
            for (auto& owner : owners_) {
                if (!relevant(owner)) continue;
                refineOwner(owner, [&](double x, double z) {
                    return base.baseHeight(x, z);
                });
            }
        }
    }
    if (generatorVersion_ >= WorldMeta::LandformWetlandVersion) {
        for (auto& owner : owners_) {
            if (!wetlandKind(owner.kind) || topology_.isSphere()) continue;
            const auto neighbor = [&](int dx, int dz) {
                try {
                    return wetlandRegion(data.at(int(owner.region.x) + dx,
                                                 int(owner.region.y) + dz)
                                             .region);
                } catch (const std::out_of_range&) {
                    return false;
                }
            };
            owner.wetlandNeighbors =
                uint8_t((neighbor(-1, 0) ? 1 : 0) | (neighbor(1, 0) ? 2 : 0) |
                        (neighbor(0, -1) ? 4 : 0) | (neighbor(0, 1) ? 8 : 0));
        }
        const auto ownerAtRegion = [&](int rx, int rz) -> const LandmarkOwner* {
            for (const auto& owner : owners_)
                if (int(owner.region.x) == rx && int(owner.region.y) == rz)
                    return &owner;
            return nullptr;
        };
        if (generatorVersion_ < WorldMeta::ShallowWetlandVersion) {
            for (auto& owner : owners_) {
                if (!wetlandKind(owner.kind)) continue;
                int lowest = owner.wetlandBase;
                for (const auto [bit, dx, dz] :
                     std::array<std::array<int, 3>, 4>{
                         {{1, -1, 0}, {2, 1, 0}, {4, 0, -1}, {8, 0, 1}}}) {
                    if (!(owner.wetlandNeighbors & bit)) continue;
                    const auto* other = ownerAtRegion(int(owner.region.x) + dx,
                                                      int(owner.region.y) + dz);
                    if (other && wetlandKind(other->kind))
                        lowest = std::min(lowest, other->wetlandBase);
                }
                const int level = std::max(SEA_LEVEL_Y + 1, lowest + 1);
                auto& pocket = owner.pockets[0];
                pocket.levelY = level;
                pocket.bedY = std::max(
                    1, level - (owner.kind == LandmarkKind::Swamp ? 6 : 2));
                owner.rimY = std::max(owner.baseY + 8, level + 1);
                owner.floorY = pocket.bedY;
            }
        }
    }
}

void LandmarkField::buildWater(const World& world) {
    program_ = world.featureContext ? world.featureContext->catalog->landforms
                                    : nullptr;
    owners_.clear();
    regionOwners_.clear();
    hasWaterDistance_ = false;
    topology_ = world.topology();
    if (world.isSphere()) sphereField_ = SurfaceField::fromWorld(world);
    generatorVersion_ = world.generatorVersion;
    if (world.generatorVersion < WorldMeta::LandformsVersion ||
        world.width <= 0 || world.height <= 0 ||
        world.regions.size() != size_t(world.width) * world.height)
        return;
    width_ = world.width;
    height_ = world.height;
    const auto wrap = world.wrap();
    periodX_ =
        wrap.enabled() ? int(wrap.tiles) : world.width * TerrainTuning::RegionX;
    periodZ_ = wrap.wrapsZ() ? int(wrap.depth) : 0;
    featureSeed_ = world.genSettings.feature_seed;
    wrapsZ_ = wrap.wrapsZ();
    owners_.reserve(size_t(world.width) * size_t(world.height) / 32);
    for (const auto& region : world.regions) {
        LandmarkOwner owner;
        if (!landmarkOwnerAt(region, world.genSettings.feature_seed,
                             world.width, world.height, world.generatorVersion,
                             owner, &topology_, world.featureContext.get()) ||
            !owner.pocketCount)
            continue;
        if (world.isSphere() &&
            (world.generatorVersion < WorldMeta::SphereLandmarksVersion ||
             !sphereLandmarkFamilyEnabled(owner.kind, world.generatorVersion)))
            continue;
        owners_.push_back(owner);
    }
    std::sort(owners_.begin(), owners_.end(),
              [](const LandmarkOwner& a, const LandmarkOwner& b) {
                  return a.key < b.key;
              });
    if (world.generatorVersion >= WorldMeta::LandformWetlandVersion) {
        for (auto& owner : owners_) {
            if (!wetlandKind(owner.kind)) continue;
            owner.centerX = (owner.region.x + .5) * RegionSize;
            owner.centerZ = (owner.region.y + .5) * RegionSize;
            owner.radius = RegionSize * .5 + 2.0;
        }
        for (auto& owner : owners_) {
            const auto data =
                TerrainNeighborhood::baseCapture(world, owner.region);
            TerrainSampler base(data, false, true);
            refineOwner(owner, [&](double x, double z) {
                return base.baseHeight(x, z);
            });
        }
    }
    regionOwners_.assign(size_t(world.width) * size_t(world.height), -1);
    for (size_t i = 0; i < owners_.size(); ++i) {
        const auto& owner = owners_[i];
        const size_t index =
            size_t(owner.region.y) * world.width + owner.region.x;
        if (index < regionOwners_.size()) regionOwners_[index] = int32_t(i);
    }
    if (generatorVersion_ >= WorldMeta::LandformWetlandVersion) {
        const auto wetlandAt = [&](int rx, int rz) {
            if (world.wrap().enabled()) rx = int(world.wrap().wrapRegion(rx));
            if (world.wrap().wrapsZ()) rz = int(world.wrap().wrapRegionZ(rz));
            if (rx < 0 || rz < 0 || rx >= world.width || rz >= world.height)
                return false;
            return wetlandRegion(world.regions[size_t(rz) * world.width + rx]);
        };
        for (auto& owner : owners_) {
            if (!wetlandKind(owner.kind) || topology_.isSphere()) continue;
            owner.wetlandNeighbors = uint8_t(
                (wetlandAt(int(owner.region.x) - 1, int(owner.region.y)) ? 1
                                                                         : 0) |
                (wetlandAt(int(owner.region.x) + 1, int(owner.region.y)) ? 2
                                                                         : 0) |
                (wetlandAt(int(owner.region.x), int(owner.region.y) - 1) ? 4
                                                                         : 0) |
                (wetlandAt(int(owner.region.x), int(owner.region.y) + 1) ? 8
                                                                         : 0));
        }
        const auto neighbour = [&](const LandmarkOwner& owner, int dx,
                                   int dz) -> const LandmarkOwner* {
            int rx = int(owner.region.x) + dx, rz = int(owner.region.y) + dz;
            if (wrap.enabled()) rx = int(wrap.wrapRegion(rx));
            if (wrap.wrapsZ()) rz = int(wrap.wrapRegionZ(rz));
            if (rx < 0 || rz < 0 || rx >= world.width || rz >= world.height)
                return static_cast<const LandmarkOwner*>(nullptr);
            const int32_t index = regionOwners_[size_t(rz) * world.width + rx];
            return index < 0 ? nullptr : &owners_[size_t(index)];
        };
        if (generatorVersion_ < WorldMeta::ShallowWetlandVersion)
            for (auto& owner : owners_) {
                if (!wetlandKind(owner.kind)) continue;
                int lowest = owner.wetlandBase;
                for (const auto [bit, dx, dz] :
                     std::array<std::array<int, 3>, 4>{
                         {{1, -1, 0}, {2, 1, 0}, {4, 0, -1}, {8, 0, 1}}}) {
                    if (!(owner.wetlandNeighbors & bit)) continue;
                    const auto* other = neighbour(owner, dx, dz);
                    if (other && wetlandKind(other->kind))
                        lowest = std::min(lowest, other->wetlandBase);
                }
                const int level = std::max(SEA_LEVEL_Y + 1, lowest + 1);
                auto& pocket = owner.pockets[0];
                pocket.levelY = level;
                pocket.bedY = std::max(
                    1, level - (owner.kind == LandmarkKind::Swamp ? 6 : 2));
                owner.rimY = std::max(owner.baseY + 8, level + 1);
                owner.floorY = pocket.bedY;
            }
    }
}

double LandmarkField::ownerDistanceAt(double x, double z, double ownerX,
                                      double ownerZ) const {
    if (topology_.isSphere())
        return seam::ownerDistance(topology_, ownerX, ownerZ, x, z);
    return std::hypot(WorldWrap::deltaf(x, ownerX, periodX_),
                      WorldWrap::deltaf(z, ownerZ, periodZ_));
}

double LandmarkField::landmarkNoise(double x, double z, int scale,
                                    uint32_t seed) const {
    if (topology_.isSphere())
        return seam::fieldAt(topology_, x, z, scale, seed);
    return SoilGenerator::field(x, z, scale, seed, periodX_, periodZ_);
}

double LandmarkField::pocketDistance(const LandmarkPocket& pocket, double x,
                                     double z) const {
    const double base = ownerDistanceAt(x, z, pocket.x, pocket.z);
    if (pocket.radius <= 0) return base;
    const uint32_t seed = pocket.body ? pocket.body : 0x51a7u;
    const double broad = landmarkNoise(x, z, 11, seed ^ 0x2f41u) - .5;
    const double fine = landmarkNoise(x, z, 5, seed ^ 0x6b93u) - .5;
    return base + (broad * .25 + fine * .10) * pocket.radius;
}

namespace {
constexpr uint32_t WetlandClusterSalt = 0x57454c43u;  // WELC
constexpr double WetlandClusterFade = 2.0;            // regions
constexpr double WetlandClusterCell = 16.0;           // regions
constexpr double WetlandClusterRadiusMin = .33;       // of a lattice cell
constexpr double WetlandClusterRadiusMax = .44;       // of a lattice cell
constexpr double WetlandClusterChance = .100;         // of candidate cells

}  // namespace

wetland_cluster::Cluster wetland_cluster::clusterAt(int64_t x, int64_t z,
                                                    uint32_t featureSeed,
                                                    int periodX, int periodZ) {
    const int regionsX = periodX > 0 ? periodX / WorldWrap::RegionSize : 0;
    const int regionsZ = periodZ > 0 ? periodZ / WorldWrap::RegionSize : 0;
    const int span = regionsX > 0 && regionsZ > 0
                         ? std::min(regionsX, regionsZ)
                         : std::max(regionsX, regionsZ);
    // A ten-region bowl on a normal map; a small test world uses a smaller
    // lattice so it still holds a complete province.
    const double cellRegions =
        span > 0 ? std::clamp(span / 3.0, 6.0, WetlandClusterCell)
                 : WetlandClusterCell;
    const double cell = cellRegions * WorldWrap::RegionSize;
    const int64_t cellsX =
        periodX > 0 ? std::max<int64_t>(1, std::llround(periodX / cell)) : 0;
    const int64_t cellsZ =
        periodZ > 0 ? std::max<int64_t>(1, std::llround(periodZ / cell)) : 0;
    const int candidates =
        int(cellsX > 0 ? cellsX : 1) * int(cellsZ > 0 ? cellsZ : 1);
    // Guarantee a province on a small map only when the lattice has enough
    // cells to compare; a one-cell fixture would otherwise force a faded
    // province over the whole world.
    const double chance = candidates >= 4 ? std::max(WetlandClusterChance,
                                                     1.5 / double(candidates))
                                          : WetlandClusterChance;
    const int reach =
        std::max(1, int(std::ceil(WetlandClusterRadiusMax / cellRegions)) + 1);
    const int64_t px = int64_t(std::floor(double(x) / cell));
    const int64_t pz = int64_t(std::floor(double(z) / cell));
    Cluster best;
    double bestWeight = 0;
    for (int dz = -reach; dz <= reach; ++dz)
        for (int dx = -reach; dx <= reach; ++dx) {
            const int64_t cx = px + dx, cz = pz + dz;
            const int64_t hashX = cellsX > 0 ? WorldWrap::mod(cx, cellsX) : cx;
            const int64_t hashZ = cellsZ > 0 ? WorldWrap::mod(cz, cellsZ) : cz;
            const uint32_t salt = featureSeed ^ WetlandClusterSalt;
            if (unit(hashX, hashZ, salt) >= chance) continue;
            const double centerX =
                (double(cx) + .5) * cell +
                (unit(hashX, hashZ, salt ^ 0x1a31u) - .5) * cell * .5;
            const double centerZ =
                (double(cz) + .5) * cell +
                (unit(hashX, hashZ, salt ^ 0x2b47u) - .5) * cell * .5;
            const double radius =
                cellRegions *
                std::lerp(WetlandClusterRadiusMin, WetlandClusterRadiusMax,
                          unit(hashX, hashZ, salt ^ 0x3c59u)) *
                WorldWrap::RegionSize;
            const double d =
                std::hypot(WorldWrap::deltaf(double(x), centerX, periodX),
                           WorldWrap::deltaf(double(z), centerZ, periodZ));
            const double weight = smooth(
                (radius - d) / (WetlandClusterFade * WorldWrap::RegionSize));
            if (weight <= bestWeight) continue;
            bestWeight = weight;
            best.active = true;
            best.centerX = centerX;
            best.centerZ = centerZ;
            best.radius = radius;
            best.strength = weight;
        }
    return best;
}

wetland_cluster::Cluster wetland_cluster::clusterAt(
    double x, double z, uint32_t featureSeed, const SurfaceTopology& topology) {
    const int regions = int(topology.regionsX());
    if (regions <= 0) return {};
    const int cellRegions = std::clamp(regions / 3, 6, int(WetlandClusterCell));
    const int cells = (regions + cellRegions - 1) / cellRegions;
    const int candidateCount = cells * cells;
    const double chance =
        candidateCount >= 4
            ? std::max(WetlandClusterChance, 1.5 / double(candidateCount))
            : WetlandClusterChance;
    const double span = double(regions) * RegionSize;
    const double cell = double(cellRegions) * RegionSize;
    const double reach = std::min(span * .5, cell * WetlandClusterRadiusMax);
    const auto point = topology.canonicalPoint(x, z);
    Cluster best;
    const uint32_t salt = featureSeed ^ WetlandClusterSalt;
    // Query the finite set of images whose search disk touches the atlas.
    // Each image compares against clipped canonical cells in its own window.
    for (const auto& image :
         seam::ownerImagesTouching(topology, point.x, point.z, -reach, -reach,
                                   span + reach, span + reach)) {
        const int firstX =
            std::max(0, int(std::floor((image.x - reach) / cell)));
        const int firstZ =
            std::max(0, int(std::floor((image.z - reach) / cell)));
        const int lastX = std::min(cells - 1, int((image.x + reach) / cell));
        const int lastZ = std::min(cells - 1, int((image.z + reach) / cell));
        for (int cz = firstZ; cz <= lastZ; ++cz)
            for (int cx = firstX; cx <= lastX; ++cx) {
                if (unit(cx, cz, salt) >= chance) continue;
                const double left = cx * cell, top = cz * cell;
                const double centerX =
                    left + std::min(cell, span - left) *
                               (.25 + .5 * unit(cx, cz, salt ^ 0x1a31u));
                const double centerZ =
                    top + std::min(cell, span - top) *
                              (.25 + .5 * unit(cx, cz, salt ^ 0x2b47u));
                const double radius = std::min(
                    span * .5, cell * std::lerp(WetlandClusterRadiusMin,
                                                WetlandClusterRadiusMax,
                                                unit(cx, cz, salt ^ 0x3c59u)));
                const double distance =
                    std::hypot(image.x - centerX, image.z - centerZ);
                const double weight = smooth((radius - distance) /
                                             (WetlandClusterFade * RegionSize));
                if (weight > best.strength ||
                    (weight > 0 && weight == best.strength &&
                     std::pair{centerX, centerZ} <
                         std::pair{best.centerX, best.centerZ}))
                    best = {true, centerX, centerZ, radius, weight};
            }
    }
    return best;
}

bool LandmarkField::containsRegionSquare(const LandmarkOwner& owner, double x,
                                         double z) const {
    if (topology_.isSphere())
        return regionOwner(int64_t(std::floor(x)), int64_t(std::floor(z))) ==
               &owner;
    return insideRegionSquare(owner, x, z, periodX_, periodZ_);
}

double wetland_cluster::weightAt(const Cluster& cluster, double x, double z,
                                 int periodX, int periodZ) {
    if (!cluster.active) return 0;
    const double d = std::hypot(WorldWrap::deltaf(x, cluster.centerX, periodX),
                                WorldWrap::deltaf(z, cluster.centerZ, periodZ));
    return smooth((cluster.radius - d) /
                  (WetlandClusterFade * WorldWrap::RegionSize));
}

int LandmarkField::wetlandPoolDepth(const LandmarkOwner& owner, double x,
                                    double z) const {
    double strength = 1.0;
    if (owner.cluster.active) {
        if (topology_.isSphere()) {
            const double distance = ownerDistanceAt(x, z, owner.cluster.centerX,
                                                    owner.cluster.centerZ);
            strength = smooth((owner.cluster.radius - distance) /
                              (WetlandClusterFade * RegionSize));
        } else {
            strength = wetland_cluster::weightAt(owner.cluster, x, z, periodX_,
                                                 periodZ_);
        }
    }
    // One seed for the whole sphere mosaic, so neighbouring owners sample
    // the same field. Swamp and marsh still use their own pool densities.
    const uint32_t seed = topology_.isSphere() ? featureSeed_ : owner.seed;
    const bool swamp = owner.kind == LandmarkKind::Swamp;
    const auto& p = program_ ? *program_ : features::profiles(nullptr);
    const auto& mosaic = swamp ? p.core : p.fringe;
    if (strength < mosaic.strength_min) return 0;
    const double mask = swamp
                            ? landmarkNoise(x, z, 2, seed ^ 0x7a19u) * .30 +
                                  landmarkNoise(x, z, 7, seed ^ 0x1f31u) * .36 +
                                  landmarkNoise(x, z, 16, seed ^ 0x4c93u) * .34
                            : landmarkNoise(x, z, 2, seed ^ 0x7a19u) * .46 +
                                  landmarkNoise(x, z, 6, seed ^ 0x1f31u) * .32 +
                                  landmarkNoise(x, z, 13, seed ^ 0x4c93u) * .22;
    // The threshold rises toward the province edge, thinning the puddles to
    // nothing over several regions instead of ending at a region rectangle.
    const double threshold =
        mosaic.pool_gt + (1.0 - strength) * mosaic.edge_penalty;
    if (mask <= threshold) return 0;
    const int deepest = mosaic.max_depth_m;
    // Swamp pools deepen toward the cluster core, which lets the depth tint
    // shade across a basin instead of switching between two flat tones.
    return 1 + int(std::lround((deepest - 1) * strength));
}

WaterSurface LandmarkField::sphereWetlandWater(const LandmarkOwner& owner,
                                               double x, double z,
                                               int* bed) const {
    const auto tile =
        topology_.canonicalTile(int64_t(std::floor(x)), int64_t(std::floor(z)))
            .canonical;
    const int depth = wetlandPoolDepth(owner, tile.x + .5, tile.z + .5);
    if (!depth) return {};
    const int local = int(std::floor(sphereField_.surfaceYAt(tile.x, tile.z)));
    int spill = local;
    for (const auto [dx, dz] :
         std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
        const auto neighbor =
            topology_.canonicalTile(tile.x + dx, tile.z + dz).canonical;
        spill = std::min(
            spill,
            int(std::floor(sphereField_.surfaceYAt(neighbor.x, neighbor.z))));
    }
    // Keep the scrape shallow and leave downhill cells open. Every projected
    // pool starts below its lowest surrounding bank, including across a seam.
    if (spill < local || spill <= SEA_LEVEL_Y) return {};
    if (bed) *bed = spill - depth;
    return {spill + 1, owner.pockets[0].body};
}

void LandmarkField::refineOwner(
    LandmarkOwner& owner,
    const std::function<double(double, double)>& baseAt) const {
    // Clustered salt pans take their level from the cluster reference, not
    // from this region's own ring of samples. Clustered badlands use the
    // world-space province profile and need no local spill probe either.
    if (owner.clusterShape.active) return;
    // Wide plateaus and craters derive their whole profile from the anchor
    // region and do not sit in a water pocket, so the local spill probe has
    // nothing to refine and would sample well outside the captured halo.
    if (generatorVersion_ >= WorldMeta::PlateauCraterRevisionVersion &&
        (owner.kind == LandmarkKind::Plateau ||
         owner.kind == LandmarkKind::Crater))
        return;
    const auto height = [&](double x, double z) {
        return int(std::floor(baseAt(x, z)));
    };
    if (owner.kind == LandmarkKind::Swamp ||
        owner.kind == LandmarkKind::Marsh) {
        // One mosaic covers the whole region and continues into adjacent
        // wetland regions. Each region's table follows its own lowest sampled
        // ground, so a site is never left dry by a lower neighbour; the mask
        // only cuts pools into the band around that local table.
        const double centreX = (owner.region.x + .5) * RegionSize;
        const double centreZ = (owner.region.y + .5) * RegionSize;
        // Stay inside this owner's region square: a neighbouring owner's
        // base sample at a region edge would make the base sampler inspect a
        // coast or cliff region outside the captured halo. Generator 38
        // refines border owners too, so it uses the tighter window.
        const int steps =
            generatorVersion_ >= WorldMeta::ShallowWetlandVersion ? 3 : 4;
        std::array<int, 81> samples{};
        int count = 0;
        for (int zi = -steps; zi <= steps; ++zi)
            for (int xi = -steps; xi <= steps; ++xi)
                samples[size_t(count++)] =
                    height(centreX + xi * RegionSize / 8.0,
                           centreZ + zi * RegionSize / 8.0);
        std::sort(samples.begin(), samples.begin() + count);
        const int lowest = samples[0];
        // The representative table follows the lower quarter of the region,
        // not a single lowest sample, so a mostly flat wetland gets a sensible
        // body volume. The mosaic itself follows the local ground and does not
        // depend on this number.
        const int base =
            generatorVersion_ >= WorldMeta::ShallowWetlandVersion &&
                    !topology_.isSphere()
                ? samples[count / 4]
                : lowest;
        // Keep the table at least one water cell above that ground and round
        // it to a two-metre step: the halo and hydrology must derive the same
        // number from the same base samples.
        const int table = generatorVersion_ >= WorldMeta::ShallowWetlandVersion
                              ? (base / 2) * 2 + 2
                              : lowest + 1;
        const int level = std::max(SEA_LEVEL_Y + 1, table);
        owner.wetlandBase = lowest;
        if (generatorVersion_ >= WorldMeta::ShallowWetlandVersion)
            owner.cluster = topology_.isSphere()
                                ? wetland_cluster::clusterAt(
                                      centreX, centreZ, featureSeed_, topology_)
                                : wetland_cluster::clusterAt(
                                      int64_t(centreX), int64_t(centreZ),
                                      featureSeed_, periodX_, periodZ_);
        auto& pocket = owner.pockets[0];
        pocket.x = owner.centerX;
        pocket.z = owner.centerZ;
        pocket.radius = RegionSize * .71;
        pocket.levelY = level;
        pocket.bedY =
            std::max(1, level - (owner.kind == LandmarkKind::Swamp ? 6 : 2));
        owner.radius = RegionSize * .5 + 2.0;
        // A local pool can sit as high as the region's ground, so the water
        // ceiling follows the sampled top instead of the representative
        // table.
        owner.rimY = generatorVersion_ >= WorldMeta::ShallowWetlandVersion
                         ? std::max(owner.baseY + 8, samples[count - 1] + 8)
                         : std::max(owner.baseY + 8, level + 1);
        owner.floorY = pocket.bedY;
        return;
    }
    const int center = height(owner.centerX, owner.centerZ);
    double edgeRadius = owner.radius * .75;
    if (owner.kind == LandmarkKind::Oasis && owner.pocketCount)
        edgeRadius = owner.pockets[0].radius + 3.0;
    if (owner.kind == LandmarkKind::SaltFlats) edgeRadius = owner.radius * .92;
    int edge = center;
    // A closed pool needs a spill rim below every sampled bank. Twelve
    // perimeter points catch a downhill shoulder that a single centre sample
    // misses; the ring is deterministic, so the halo and global owner agree.
    for (int i = 0; i < 12; ++i) {
        const double angle = i * 0.5235987755982988;  // 30 degrees
        edge = std::min(edge,
                        height(owner.centerX + std::cos(angle) * edgeRadius,
                               owner.centerZ + std::sin(angle) * edgeRadius));
    }
    for (int i = 0; i < 8; ++i) {
        const double angle = i * 0.785398163397448 + 0.392699081698724;
        edge = std::min(
            edge, height(owner.centerX + std::cos(angle) * edgeRadius * .6,
                         owner.centerZ + std::sin(angle) * edgeRadius * .6));
    }
    const int spill = std::max(SEA_LEVEL_Y + 1, std::min(center, edge));
    if (owner.kind == LandmarkKind::Oasis && owner.pocketCount) {
        auto& pocket = owner.pockets[0];
        const auto& p =
            (program_ ? *program_ : features::profiles(nullptr)).pocket;
        const int depth = std::clamp(pocket.levelY - pocket.bedY, p.min_depth_m,
                                     p.max_depth_m);
        pocket.levelY = spill;
        pocket.bedY = std::max(1, spill - depth);
        owner.rimY = pocket.levelY + 2;
        owner.floorY = pocket.bedY;
    } else if (owner.kind == LandmarkKind::SaltFlats && !owner.depressionSalt) {
        // The pan only ever cuts down. That keeps a level salt floor without
        // lifting it into a round plateau above the surrounding terrain.
        owner.floorY = std::max(1, std::min(center, edge) - 2);
        owner.rimY = owner.baseY + 8;
    }
}

double LandmarkField::shoreFadeAt(double x, double z) const {
    if (!hasWaterDistance_) return 1.0;
    // Region centres are at (region + 0.5) * RegionSize. Interpolate the
    // coarse water-distance grid so the coast fade crosses region borders
    // without a step.
    const double gx = x / RegionSize - .5;
    const double gz = z / RegionSize - .5;
    const int64_t x0 = int64_t(std::floor(gx));
    const int64_t z0 = int64_t(std::floor(gz));
    const double tx = smooth(gx - x0);
    const double tz = smooth(gz - z0);
    const int periodRegionsX = periodX_ > 0 ? int(periodX_ / RegionSize) : 0;
    const int periodRegionsZ = periodZ_ > 0 ? int(periodZ_ / RegionSize) : 0;
    const auto valueAt = [&](int64_t rx, int64_t rz) {
        int64_t dx = 0;
        int64_t dz = 0;
        if (topology_.isSphere()) {
            // Resolve the sample's canonical region and then the signed image
            // nearest the captured halo centre. A far preimage returned by
            // pointImages must read the same local water-distance cell as the
            // identity image; raw signed offsets would fall outside the halo.
            const auto canonical = topology_.canonicalRegion(rx, rz);
            const auto image = topology_.nearestRegionImage(
                canonical, gridCenterX_, gridCenterZ_);
            dx = image.unwrappedX - gridCenterX_;
            dz = image.unwrappedZ - gridCenterZ_;
        } else {
            dx = periodRegionsX > 0
                     ? WorldWrap::delta(rx, gridCenterX_, periodRegionsX)
                     : rx - gridCenterX_;
            dz = periodRegionsZ > 0
                     ? WorldWrap::delta(rz, gridCenterZ_, periodRegionsZ)
                     : rz - gridCenterZ_;
            if (width_ > 0 && periodRegionsX == 0)
                dx = std::clamp<int64_t>(dx, -2, 2);
            if (height_ > 0 && periodRegionsZ == 0)
                dz = std::clamp<int64_t>(dz, -2, 2);
        }
        if (dx < -2 || dx > 2 || dz < -2 || dz > 2) return 8;
        return waterDistance_[(dz + 2) * 5 + dx + 2];
    };
    const double near = std::lerp(valueAt(x0, z0), valueAt(x0 + 1, z0), tx);
    const double far =
        std::lerp(valueAt(x0, z0 + 1), valueAt(x0 + 1, z0 + 1), tx);
    const double distance = std::lerp(near, far, tz);
    // Zero on the shoreline, full lift three regions inland.
    return smooth(
        (distance - .35) /
        (program_ ? *program_ : features::profiles(nullptr)).dome.shore_span);
}

namespace {
double benchWeight(const features::Bench& bench, double radius, double distance,
                   double broad, double fine) {
    const double inner = radius * bench.core;
    const double warp = (broad * .5 + fine * .2 + .35) * radius * bench.warp;
    const double edge = std::max(inner + 4.0, radius - warp);
    if (distance <= inner) return 1.0;
    return smooth((edge - distance) / std::max(4.0, edge - inner));
}
double bowlSurface(const features::Bowl& bowl, double base, double terrain,
                   double radius, double d, double depthRoll, double rim,
                   double noise) {
    const double depth = std::lerp(double(bowl.min_depth_m),
                                   double(bowl.max_depth_m), depthRoll);
    const double floor = std::max(double(SEA_LEVEL_Y + 2), base - depth);
    const double rimTop = base + rim;
    const double inner = radius * bowl.floor_fraction;
    const double rimInner = radius * bowl.rim_start;
    const double rimOuter = radius * bowl.rim_end;
    if (d < inner) return floor + (noise - .5) * 1.6;
    if (d < rimInner)
        return std::lerp(floor, rimTop,
                         smooth((d - inner) / (rimInner - inner)));
    if (d < rimOuter) return rimTop;
    return std::lerp(rimTop, terrain,
                     smooth((d - rimOuter) / (radius - rimOuter)));
}
}  // namespace

double localRelief(const TerrainNeighborhood& data, double x, double z,
                   double terrain) {
    const auto* context = data.featureContext.get();
    const auto& local = features::profiles(context).local;
    if (local.empty()) return terrain;
    if (data.isSphere()) {
        const auto point = data.topology.canonicalPoint(x, z);
        x = point.x;
        z = point.z;
    }
    const int rx = int(std::floor(x / RegionSize)),
              rz = int(std::floor(z / RegionSize));
    const double d =
        std::hypot(x - (rx + .5) * RegionSize, z - (rz + .5) * RegionSize);
    if (d >= 56) return terrain;
    const auto& region = data.at(rx, rz).region;
    for (const auto& [ref, profile] : local) {
        if (!context->pool.contains(region.features, ref)) continue;
        for (const auto& layer : profile.layers) {
            if (d >= layer.radius) continue;
            const auto noise = [&](int scale, uint32_t salt) {
                return data.isSphere()
                           ? seam::fieldAt(data.topology, x, z, scale, salt)
                           : SoilGenerator::field(x, z, scale, salt,
                                                  data.periodX(),
                                                  data.periodZ());
            };
            double weight, target;
            if (const auto* bench =
                    std::get_if<features::Bench>(&layer.shape)) {
                const auto seed = data.feature_seed ^ bench->salt;
                weight = benchWeight(*bench, layer.radius, d,
                                     noise(56, seed ^ 0x2f43u) - .5,
                                     noise(19, seed ^ 0x6b1du) - .5);
                target = region.land_height_m + double(bench->rise_m) +
                         (noise(64, seed ^ 0x2a77u) - .5) * .6;
            } else {
                const auto& bowl = std::get<features::Bowl>(layer.shape);
                const auto seed = data.feature_seed ^ bowl.salt;
                const double roll =
                    data.isSphere()
                        ? noise(8, seed ^ 0x8e31u)
                        : unit(int64_t(x), int64_t(z), seed ^ 0x8e31u);
                weight = smooth((layer.radius - d) /
                                std::max(6., layer.radius * .22));
                target =
                    bowlSurface(bowl, terrain, terrain, layer.radius, d, roll,
                                bowl.rim_m, noise(13, seed ^ 0x3b41u));
            }
            // Local layers cannot raise the existing regional culling bound.
            const double ceiling =
                std::max(terrain, double(region.land_height_m));
            terrain =
                std::lerp(terrain, std::clamp(target, 0., ceiling), weight);
        }
    }
    return terrain;
}

double LandmarkField::shapeWeight(const LandmarkOwner& owner, double x,
                                  double z, double distance) const {
    if (owner.clusterShape.active) {
        double weight = owner.clusterShape.weightAt(x, z, periodX_, periodZ_);
        // The province cell is the hard membership limit. The noise-warped
        // footprint can otherwise dip inside the cell while the neighbouring
        // cell is unflagged, cutting the raised dome along a straight region
        // border. Fade the last part of the cell so the badlands always
        // return to the local ground before that border.
        if (owner.kind == LandmarkKind::Badlands) {
            const auto& cluster = owner.clusterShape;
            const double edge = cluster.cellEdgeDistance(x, z);
            const double fade = std::max(
                24.0, std::min(cluster.radiusX, cluster.radiusZ) * .22);
            weight *= smooth(edge / fade);
        }
        return weight;
    }
    if (generatorVersion_ >= WorldMeta::LandformWetlandVersion &&
        wetlandKind(owner.kind)) {
        if (topology_.isSphere())
            return containsRegionSquare(owner, x, z) ? 1.0 : 0.0;
        const double half = RegionSize * .5;
        const double dx = WorldWrap::deltaf(x, owner.centerX, periodX_);
        const double dz = WorldWrap::deltaf(z, owner.centerZ, periodZ_);
        if (std::abs(dx) > half || std::abs(dz) > half) return 0;
        double edge = half;
        if (dx < 0 && !(owner.wetlandNeighbors & 1))
            edge = std::min(edge, half + dx);
        if (dx > 0 && !(owner.wetlandNeighbors & 2))
            edge = std::min(edge, half - dx);
        if (dz < 0 && !(owner.wetlandNeighbors & 4))
            edge = std::min(edge, half + dz);
        if (dz > 0 && !(owner.wetlandNeighbors & 8))
            edge = std::min(edge, half - dz);
        return smooth(edge / 8.0);
    }
    double fade = std::max(6.0, owner.radius * .22);
    if (generatorVersion_ >= WorldMeta::PlateauCraterRevisionVersion &&
        owner.kind == LandmarkKind::Plateau) {
        // A plateau is a raised bench, not a drawn disc. The level interior
        // ends at a fixed radius; two noise scales carve shallow bays and
        // lobes into the rim beyond it. The warp is non-negative, so the
        // footprint never reaches beyond `radius` and the captured halo and
        // ceiling bounds stay valid.
        const double broad = landmarkNoise(x, z, 56, owner.seed ^ 0x2f43u) - .5;
        const double fine = landmarkNoise(x, z, 19, owner.seed ^ 0x6b1du) - .5;
        const auto& bench =
            (program_ ? *program_ : features::profiles(nullptr)).bench;
        return benchWeight(bench, owner.radius, distance, broad, fine);
    }
    if (generatorVersion_ >= WorldMeta::LandformWetlandVersion &&
        owner.kind == LandmarkKind::SaltFlats) {
        // A noisy, lobed pan edge instead of a drawn circle.
        const double warp =
            (landmarkNoise(x, z, 23, owner.seed ^ 0x6e71u) - .5) *
            owner.radius * .55;
        return smooth((owner.radius - (distance + warp)) / fade);
    }
    return smooth((owner.radius - distance) / fade);
}

const LandmarkOwner* LandmarkField::regionOwner(int64_t x, int64_t z) const {
    if (width_ <= 0 || height_ <= 0) return nullptr;
    int rx = 0, rz = 0;
    if (topology_.isSphere()) {
        const int64_t cellX =
            int64_t(std::floor(double(x) / double(RegionSize)));
        const int64_t cellZ =
            int64_t(std::floor(double(z) / double(RegionSize)));
        const auto image = topology_.canonicalRegion(cellX, cellZ);
        rx = image.canonicalX;
        rz = image.canonicalZ;
    } else {
        int64_t cx = x, cz = z;
        if (periodX_ > 0) cx = WorldWrap::mod(x, periodX_);
        if (periodZ_ > 0)
            cz = WorldWrap::mod(z, periodZ_);
        else if (z < 0 || z >= int64_t(height_) * int64_t(RegionSize))
            return nullptr;
        rx = int(cx / RegionSize);
        rz = int(cz / RegionSize);
    }
    if (rx < 0 || rz < 0 || rx >= width_ || rz >= height_) return nullptr;
    if (!regionOwners_.empty()) {
        const size_t index = size_t(rz) * width_ + rx;
        if (index >= regionOwners_.size() || regionOwners_[index] < 0)
            return nullptr;
        return &owners_[size_t(regionOwners_[index])];
    }
    for (const auto& owner : owners_)
        if (int(owner.region.x) == rx && int(owner.region.y) == rz)
            return &owner;
    return nullptr;
}

const LandmarkOwner* LandmarkField::nearest(double x, double z,
                                            double* distance) const {
    if (generatorVersion_ >= WorldMeta::LandformWetlandVersion)
        if (const auto* regional =
                regionOwner(int64_t(std::floor(x)), int64_t(std::floor(z)));
            regional && wetlandKind(regional->kind)) {
            if (distance)
                *distance =
                    ownerDistanceAt(x, z, regional->centerX, regional->centerZ);
            return regional;
        }
    double bestDistance = std::numeric_limits<double>::max();
    // The global hydrology field owns every pocket in the world. Looking up
    // the canonical region keeps a terrain sample O(1); scanning all owners
    // here made every height sample on a loaded marsh map take milliseconds.
    if (!regionOwners_.empty() && width_ > 0 && height_ > 0) {
        const auto* owner =
            regionOwner(int64_t(std::floor(x)), int64_t(std::floor(z)));
        if (!owner) return nullptr;
        if (distance)
            *distance = ownerDistanceAt(x, z, owner->centerX, owner->centerZ);
        return owner;
    }
    const LandmarkOwner* best = nullptr;
    const LandmarkOwner* containingBest = nullptr;
    double containingDistance = std::numeric_limits<double>::max();
    const auto contains = [&](const LandmarkOwner& owner, double d) {
        const bool wetlandMosaic =
            generatorVersion_ >= WorldMeta::LandformWetlandVersion &&
            wetlandKind(owner.kind);
        if (owner.clusterShape.active)
            return owner.clusterShape.distanceAt(x, z, periodX_, periodZ_) <
                   1.0;
        if (wetlandMosaic) return containsRegionSquare(owner, x, z);
        return d < owner.radius;
    };
    for (const auto& owner : owners_) {
        const double d = ownerDistanceAt(x, z, owner.centerX, owner.centerZ);
        if (d < bestDistance) {
            bestDistance = d;
            best = &owner;
        }
        // Prefer an owner whose footprint contains the point over one whose
        // centre merely happens to be nearer. A small crater beside a wide
        // plateau must not shadow the plateau's interior just because its
        // centre is closer to some columns inside the plateau.
        if (d < containingDistance && contains(owner, d)) {
            containingDistance = d;
            containingBest = &owner;
        }
    }
    if (containingBest) {
        best = containingBest;
        bestDistance = containingDistance;
    }
    // A clustered owner spans many regions, but only its member regions own
    // the shaped surface. Use the containing region's owner so a lake, river
    // or mountain hole inside the footprint keeps its own terrain instead of
    // inheriting a neighbour's cluster profile.
    if (best && best->clusterShape.active) {
        const auto* containing =
            regionOwner(int64_t(std::floor(x)), int64_t(std::floor(z)));
        if (!containing || !containing->clusterShape.active ||
            containing->kind != best->kind)
            best = nullptr;
        else
            best = containing;
        if (best)
            bestDistance = ownerDistanceAt(x, z, best->centerX, best->centerZ);
    }
    if (distance) *distance = bestDistance;
    return best;
}

LandmarkSample LandmarkField::at(double x, double z) const {
    LandmarkSample result;
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    if (!owner) return result;
    const bool wetlandMosaic =
        generatorVersion_ >= WorldMeta::LandformWetlandVersion &&
        wetlandKind(owner->kind);
    const bool clustered = owner->clusterShape.active;
    const double clusterDistance =
        clustered ? owner->clusterShape.distanceAt(x, z, periodX_, periodZ_)
                  : std::numeric_limits<double>::infinity();
    if (clustered ? clusterDistance >= 1.0
                  : (wetlandMosaic ? !containsRegionSquare(*owner, x, z)
                                   : d >= owner->radius))
        return result;
    result.present = true;
    result.owner = owner->key;
    result.kind = owner->kind;
    result.baseY = owner->baseY;
    result.distance = d;
    result.radius = owner->radius;
    result.weight = shapeWeight(*owner, x, z, d);
    if (wetlandMosaic && topology_.isSphere()) {
        int bed = 0;
        const auto water = sphereWetlandWater(*owner, x, z, &bed);
        if (water.wet()) {
            result.pocket = true;
            result.bedY = bed;
            result.waterY = water.surfaceY;
            result.body = water.body;
            result.pocketRadius = owner->pockets[0].radius;
        }
        return result;
    }
    // Torus generator 38 puddles are adopted into local flow on edit.
    const bool independentWetland =
        wetlandMosaic && generatorVersion_ >= WorldMeta::ShallowWetlandVersion;
    double nearestPocket = std::numeric_limits<double>::max();
    for (int i = 0; i < owner->pocketCount; ++i) {
        const auto& pocket = owner->pockets[i];
        const double pd = wetlandMosaic ? d : pocketDistance(pocket, x, z);
        nearestPocket = std::min(nearestPocket, pd);
        const double radius = wetlandMosaic ? RegionSize * .5 : pocket.radius;
        if (wetlandMosaic || pd < radius) {
            result.pocket = true;
            result.bedY = pocket.bedY;
            result.waterY = pocket.levelY;
            result.pocketRadius = pocket.radius;
            result.body = independentWetland ? 0 : pocket.body;
        }
    }
    if (owner->kind == LandmarkKind::Oasis && !result.pocket) {
        if (!owner->pocketCount)
            result.bank = d < owner->radius;
        else
            result.bank =
                nearestPocket <=
                owner->pockets[0].radius +
                    (program_ ? *program_ : features::profiles(nullptr))
                        .pocket.bank_m;
    }
    if (owner->kind == LandmarkKind::SaltFlats)
        result.salt = result.weight > .5;
    if (owner->kind == LandmarkKind::Permafrost)
        result.frozen = result.weight > .35;
    return result;
}

double LandmarkField::shape(double x, double z, double terrain,
                            bool suppressWetland,
                            const TerrainSampler* base) const {
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    if (!owner) return terrain;
    const bool wetlandMosaic =
        generatorVersion_ >= WorldMeta::LandformWetlandVersion &&
        wetlandKind(owner->kind);
    const bool clustered = owner->clusterShape.active;
    const double clusterDistance =
        clustered ? owner->clusterShape.distanceAt(x, z, periodX_, periodZ_)
                  : std::numeric_limits<double>::infinity();
    if (clustered ? clusterDistance >= 1.0
                  : (wetlandMosaic ? !containsRegionSquare(*owner, x, z)
                                   : d >= owner->radius))
        return terrain;
    double weight = shapeWeight(*owner, x, z, d);
    double target = terrain;
    const auto noise = [&](int scale, uint32_t salt) {
        return landmarkNoise(x, z, scale, owner->seed ^ salt);
    };
    if (topology_.isSphere() && suppressWetland &&
        (wetlandMosaic || owner->kind == LandmarkKind::Oasis))
        return terrain;
    switch (owner->kind) {
        case LandmarkKind::Oasis: {
            for (int i = 0; i < owner->pocketCount; ++i) {
                const auto& pocket = owner->pockets[i];
                const double pd = pocketDistance(pocket, x, z);
                if (pd <= pocket.radius) {
                    const double t = std::clamp(pd / pocket.radius, 0.0, 1.0);
                    target =
                        pocket.bedY + (pocket.levelY - 1 - pocket.bedY) * t * t;
                } else if (pd <= pocket.radius + 2.0) {
                    target = std::max(target, double(pocket.levelY + 1));
                } else if (pd <= pocket.radius + 12.0) {
                    target = std::max(
                        target,
                        std::lerp(double(pocket.levelY + 1), terrain,
                                  smooth((pd - pocket.radius - 2.0) / 10.0)));
                }
            }
            break;
        }
        case LandmarkKind::Swamp:
        case LandmarkKind::Marsh: {
            if (topology_.isSphere()) {
                int bed = 0;
                if (!sphereWetlandWater(*owner, x, z, &bed).wet())
                    return terrain;
                return std::min(terrain, double(bed));
            }
            if (generatorVersion_ >= WorldMeta::ShallowWetlandVersion &&
                owner->pocketCount) {
                if (suppressWetland) break;
                // Shallow scrapes follow the local ground. The one-metre
                // world-space mask chooses the pools and each cell is cut
                // relative to its own surface, so the mosaic climbs a slope
                // with the terrain instead of gathering around one flat
                // region table. Marsh pools hold one metre of water, swamps
                // five. A hard owner edge is deliberate: the pool is local,
                // and fading it would leave a raised rim of water.
                const int depth = wetlandPoolDepth(*owner, x, z);
                if (depth > 0) {
                    // A pool is carved only when all four banks stand at its
                    // water top. A lower bank would leave an open side and a
                    // one-metre waterfall, especially where ramps step down.
                    bool enclosed = true;
                    if (base) {
                        const int top = int(std::floor(terrain));
                        for (const auto [dx, dz] :
                             std::array<Vec2i, 4>{Vec2i{1, 0}, Vec2i{-1, 0},
                                                  Vec2i{0, 1}, Vec2i{0, -1}})
                            if (int(std::floor(
                                    base->baseHeight(x + dx, z + dz))) < top) {
                                enclosed = false;
                                break;
                            }
                    }
                    if (enclosed) {
                        target = terrain - depth;
                        weight = 1.0;
                    }
                }
                break;
            }
            if (generatorVersion_ >= WorldMeta::LandformWetlandVersion &&
                owner->pocketCount) {
                // Legacy generator 37 mosaic. It lerped all the way from the
                // local ground to a region-wide wet floor, which sliced deep
                // holes through high ground; saved worlds keep that surface.
                const auto& pocket = owner->pockets[0];
                const bool swamp = owner->kind == LandmarkKind::Swamp;
                const double mask =
                    noise(12, 0x1f31u) * .7 + noise(5, 0x4c93u) * .3;
                const double threshold = swamp ? .44 : .52;
                const double wetness = smooth((mask - threshold) / .10);
                const double wetFloor =
                    double(pocket.levelY) - (swamp ? 6.0 : 2.0);
                target = std::lerp(terrain, wetFloor, wetness);
                weight = shapeWeight(*owner, x, z, d);
                break;
            }
            const double drop = owner->kind == LandmarkKind::Swamp ? 1.6 : 1.0;
            // Low-frequency pools, mid-scale hummocks and a little roughness
            // break the former single round pond into a wetland mosaic.
            const double hummock =
                (noise(21, 0x1f31u) - .5) *
                    (owner->kind == LandmarkKind::Swamp ? 4.8 : 4.2) +
                (noise(8, 0x2a77u) - .5) * 2.0 + (noise(3, 0x3b81u) - .5) * .8;
            target = terrain - drop + hummock;
            for (int i = 0; i < owner->pocketCount; ++i) {
                const auto& pocket = owner->pockets[i];
                const double pd = pocketDistance(pocket, x, z);
                if (pd <= pocket.radius) {
                    const double t = std::clamp(pd / pocket.radius, 0.0, 1.0);
                    const double bed =
                        pocket.bedY +
                        (pocket.levelY - 1 - pocket.bedY) * std::pow(t, 1.5);
                    const double island = (noise(10, 0x4c93u) - .5) * 5.6 +
                                          (noise(4, 0x5da1u) - .5) * 2.2;
                    target = std::min(target, bed + island);
                } else if (generatorVersion_ >= WorldMeta::MarshRimVersion) {
                    const double rim = pocket.levelY + 1.5;
                    if (pd <= pocket.radius + 3.0) {
                        target = std::max(target, rim);
                    } else if (pd <= pocket.radius + 35.0) {
                        const double t =
                            smooth((pd - pocket.radius - 3.0) / 32.0);
                        target =
                            std::max(target, std::lerp(rim, terrain + 1.0, t));
                    }
                }
            }
            break;
        }
        case LandmarkKind::Plateau: {
            const auto& bench =
                (program_ ? *program_ : features::profiles(nullptr)).bench;
            const double level = owner->baseY + double(bench.rise_m);
            const double residual = (noise(64, 0x2a77u) - .5) * .6;
            target = level + residual;
            // The interior stays level; the last fifth rises or falls into
            // the surrounding hills as a distinct rim. From generator 41 the
            // weight already follows the noise-warped outline from
            // shapeWeight(), so the bench is not a drawn circle.
            if (generatorVersion_ < WorldMeta::PlateauCraterRevisionVersion)
                weight =
                    smooth((owner->radius * .80 - d) / (owner->radius * .20));
            break;
        }
        case LandmarkKind::Crater: {
            const double radius = owner->radius;
            // Torus keeps the original per-cell depth roll. Sphere uses the
            // continuous field so the two atlas aliases of an edge point give
            // the same crater depth.
            const double depthRoll =
                topology_.isSphere()
                    ? landmarkNoise(x, z, 8, owner->seed ^ 0x8e31u)
                    : unit(int64_t(x), int64_t(z), owner->seed ^ 0x8e31u);
            const auto& bowl =
                (program_ ? *program_ : features::profiles(nullptr)).bowl;
            const double rim =
                generatorVersion_ >= WorldMeta::PlateauCraterRevisionVersion
                    ? double(bowl.rim_m)
                    : 7.0;
            target = bowlSurface(bowl, owner->baseY, terrain, radius, d,
                                 depthRoll, rim, noise(13, 0x3b41u));
            break;
        }
        case LandmarkKind::Badlands: {
            const auto& dome =
                (program_ ? *program_ : features::profiles(nullptr)).dome;
            const double rib = 1.0 - std::abs(2.0 * noise(17, 0x4c57u) - 1.0);
            const double branch = std::abs(2.0 * noise(6, 0x5d63u) - 1.0);
            const double groove = smooth((.58 - branch) / .26);
            if (owner->clusterShape.active) {
                // A connected badlands province: a broad dome rising to the
                // cluster summit, with the familiar ribs and branching
                // erosion grooves cut deeper toward the middle. The dome
                // reaches the local ground at the edge, so the cluster fades
                // back into ordinary terrain instead of ending in a wall.
                const double core = smooth(1.0 - clusterDistance);
                const double lift = owner->clusterShape.maxLift * core;
                const double scale = 1.0 + .9 * core;
                target = terrain + lift + (rib - .45) * dome.ribs * scale -
                         groove * dome.erosion * scale;
                // Badlands fade into shorelines instead of ending at a
                // region-sized cliff. The coarse water-distance grid is
                // interpolated, so the transition crosses region borders.
                target = terrain + (target - terrain) * shoreFadeAt(x, z);
            } else {
                target =
                    terrain + (rib - .45) * dome.ribs - groove * dome.erosion;
            }
            break;
        }
        case LandmarkKind::SaltFlats: {
            if (owner->depressionSalt) {
                if (generatorVersion_ < WorldMeta::DrainageNetworkVersion ||
                    owner->floorY < owner->baseY)
                    target = std::min(terrain, double(owner->floorY));
                break;
            }
            if (generatorVersion_ >= WorldMeta::LandformWetlandVersion) {
                // A salt pan is a single flat plane, radial to its edge.
                // Cluster members share this level, so the whole province
                // reads as one disc; at the rim the surrounding high ground
                // may step up abruptly.
                if (owner->clusterShape.active) {
                    target = double(owner->floorY);
                    break;
                }
                const double ripple = (noise(40, 0x7f81u) - .5) * 1.2;
                target = std::min(terrain, double(owner->floorY) + ripple);
            } else {
                const double level = owner->baseY - 1.0;
                target = level + (noise(40, 0x6e71u) - .5) * .8;
            }
            break;
        }
        case LandmarkKind::Permafrost: {
            target = terrain + (noise(20, 0x7f83u) - .5) * 3.0;
            break;
        }
    }
    return std::lerp(terrain, target, std::clamp(weight, 0.0, 1.0));
}

WaterSurface LandmarkField::waterAt(double x, double z, int groundY,
                                    bool suppressWetland) const {
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    if (!owner) return {};
    WaterSurface result;
    const bool wetland =
        generatorVersion_ >= WorldMeta::LandformWetlandVersion &&
        wetlandKind(owner->kind);
    if (wetland && !containsRegionSquare(*owner, x, z)) return result;
    if (topology_.isSphere()) {
        if (suppressWetland && (wetland || owner->kind == LandmarkKind::Oasis))
            return {};
        if (wetland) {
            const auto pool = sphereWetlandWater(*owner, x, z);
            return pool.surfaceY > groundY + 1 ? pool : WaterSurface{};
        }
    }
    for (int i = 0; i < owner->pocketCount; ++i) {
        const auto& pocket = owner->pockets[i];
        if (pocket.levelY <= pocket.bedY) continue;
        if (wetland) {
            // From generator 38 the pools follow the local ground: a pool
            // column is the one the shape carved, and its surface is the
            // original tile top, not a region-wide plane. The map query has
            // no ground and falls back to the representative body level.
            if (generatorVersion_ >= WorldMeta::ShallowWetlandVersion) {
                if (suppressWetland) continue;
                const int depth = wetlandPoolDepth(*owner, x, z);
                if (depth <= 0) continue;
                const int surface =
                    groundY >= 0 ? groundY + depth + 1 : pocket.levelY;
                if (surface > result.surfaceY) {
                    result.surfaceY = surface;
                    // Independent tile water: no reservoir body, no shared
                    // level and no refill. Local flow adopts it on an edit.
                    result.body = 0;
                    result.flow = {};
                }
                continue;
            }
            // Generator 37: wet patches are whole cells below the table.
            // The one-cell bank at the table stays dry.
            if (groundY + 1 >= pocket.levelY) continue;
        } else {
            if (pocket.levelY <= groundY + int(topology_.isSphere())) continue;
            const double pd = pocketDistance(pocket, x, z);
            if (pd > pocket.radius) continue;
        }
        if (pocket.levelY <= result.surfaceY) continue;
        result.surfaceY = pocket.levelY;
        result.body = pocket.body;
        result.flow = {};
    }
    if (result.wet()) result.topFill = WaterSurface::RestingFill;
    return result;
}

bool LandmarkField::needsLocalGround(double x, double z) const {
    if (generatorVersion_ < WorldMeta::ShallowWetlandVersion) return false;
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    if (!owner) return false;
    if (topology_.isSphere()) {
        if (owner->kind == LandmarkKind::Oasis)
            return owner->pocketCount &&
                   pocketDistance(owner->pockets[0], x, z) <=
                       owner->pockets[0].radius;
        return wetlandKind(owner->kind) &&
               sphereWetlandWater(*owner, x, z).wet();
    }
    if (!wetlandKind(owner->kind) || !containsRegionSquare(*owner, x, z))
        return false;
    return wetlandPoolDepth(*owner, x, z) > 0;
}

int LandmarkField::regionCeiling(int regionX, int regionZ) const {
    // Owners and region IDs are canonical. A sphere caller may ask through a
    // signed image of the region, so resolve it once through the joint parity
    // rule; the Torus branch keeps the original exact canonical lookup.
    if (topology_.isSphere()) {
        const auto image = topology_.canonicalRegion(regionX, regionZ);
        regionX = image.canonicalX;
        regionZ = image.canonicalZ;
    }
    if (topology_.isSphere() && !regionOwners_.empty()) {
        const auto* owner = regionOwner(int64_t(regionX) * RegionSize,
                                        int64_t(regionZ) * RegionSize);
        if (!owner) return -1;
        int ceiling = std::max({owner->rimY, owner->baseY + 8, owner->floorY});
        for (int i = 0; i < owner->pocketCount; ++i)
            ceiling = std::max(ceiling, owner->pockets[i].levelY);
        return ceiling;
    }
    int ceiling = -1;
    for (const auto& owner : owners_) {
        if (int(owner.region.x) != regionX || int(owner.region.y) != regionZ)
            continue;
        ceiling =
            std::max({ceiling, owner.rimY, owner.baseY + 8, owner.floorY});
        for (int i = 0; i < owner.pocketCount; ++i)
            ceiling = std::max(ceiling, owner.pockets[i].levelY);
    }
    return ceiling;
}

int LandmarkField::ceilingAt(double x, double z) const {
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    if (!owner) return -1;
    const bool wetland =
        generatorVersion_ >= WorldMeta::LandformWetlandVersion &&
        wetlandKind(owner->kind);
    const bool clustered = owner->clusterShape.active;
    const double clusterDistance =
        clustered ? owner->clusterShape.distanceAt(x, z, periodX_, periodZ_)
                  : std::numeric_limits<double>::infinity();
    if (clustered ? clusterDistance >= 1.0
                  : (wetland ? !containsRegionSquare(*owner, x, z)
                             : d >= owner->radius))
        return -1;
    int ceiling = std::max(owner->rimY, owner->baseY + 8);
    if (topology_.isSphere() && wetland) {
        const auto tile =
            topology_
                .canonicalTile(int64_t(std::floor(x)), int64_t(std::floor(z)))
                .canonical;
        ceiling = std::max(
            ceiling,
            int(std::floor(sphereField_.surfaceYAt(tile.x, tile.z))) + 1);
    }
    for (int i = 0; i < owner->pocketCount; ++i)
        ceiling = std::max(ceiling, owner->pockets[i].levelY);
    return ceiling;
}

const LandmarkOwner* LandmarkField::ownerForBody(uint32_t body) const {
    if (!body || body < LandmarkBodyBase) return nullptr;
    const uint32_t relative = body - LandmarkBodyBase;
    const uint32_t regionIndex = relative / 4;
    const uint32_t pocketIndex = relative % 4;
    if (!regionOwners_.empty() && regionIndex < regionOwners_.size()) {
        const int32_t ownerIndex = regionOwners_[regionIndex];
        if (ownerIndex < 0) return nullptr;
        const auto& owner = owners_[size_t(ownerIndex)];
        if (pocketIndex < uint32_t(owner.pocketCount) &&
            owner.pockets[pocketIndex].body == body)
            return &owner;
        return nullptr;
    }
    for (const auto& owner : owners_)
        for (int i = 0; i < owner.pocketCount; ++i)
            if (owner.pockets[i].body == body) return &owner;
    return nullptr;
}

bool LandmarkField::shallowWetlandBody(uint32_t body) const {
    if (topology_.isSphere() ||
        generatorVersion_ < WorldMeta::ShallowWetlandVersion)
        return false;
    const auto* owner = ownerForBody(body);
    return owner && wetlandKind(owner->kind);
}

const LandmarkPocket* LandmarkField::pocket(uint32_t body) const {
    const auto* owner = ownerForBody(body);
    if (!owner) return nullptr;
    const uint32_t pocketIndex = (body - LandmarkBodyBase) % 4;
    return pocketIndex < uint32_t(owner->pocketCount)
               ? &owner->pockets[pocketIndex]
               : nullptr;
}

bool LandmarkField::connectedAt(uint32_t body, int x, int z, int level) const {
    const auto* found = pocket(body);
    if (!found) return false;
    if (topology_.isSphere()) {
        const auto* owner = ownerForBody(body);
        if (wetlandKind(owner->kind)) {
            int bed = 0;
            const auto pool = sphereWetlandWater(*owner, x, z, &bed);
            return regionOwner(x, z) == owner && pool.wet() &&
                   level > bed + 1 && level <= pool.surfaceY;
        }
        return level > found->bedY && level <= found->levelY &&
               pocketDistance(*found, x, z) <= found->radius;
    }
    if (level <= found->bedY) return false;
    return ownerDistanceAt(double(x), double(z), found->x, found->z) <
           found->radius;
}

bool LandmarkField::mayContainBody(uint32_t body, int x0, int z0, int x1,
                                   int z1, int width) const {
    (void)width;
    const auto* found = pocket(body);
    if (!found) return false;
    const int r = int(std::ceil(found->radius)) + 1;
    if (topology_.isSphere()) {
        const auto images = seam::ownerImagesTouching(
            topology_, found->x, found->z, double(x0 - r), double(z0 - r),
            double(x1 + r), double(z1 + r));
        for (const auto& point : images)
            if (x0 <= point.x + r && x1 > point.x - r && z0 <= point.z + r &&
                z1 > point.z - r)
                return true;
        return false;
    }
    const auto intersects = [&](int shift) {
        return x0 <= found->x + shift + r && x1 > found->x + shift - r &&
               z0 <= found->z + r && z1 > found->z - r;
    };
    return intersects(0) ||
           (periodX_ > 0 && (intersects(periodX_) || intersects(-periodX_)));
}

int regionCeiling(const Region& region, uint32_t featureSeed, bool enabled,
                  const features::Context* context) {
    int ceiling = TerrainTuning::surfaceCeiling(region.land_height_m);
    if (!enabled) return ceiling;
    if (region.hasFeature(FeatureMask::VOLCANO)) {
        VolcanoOwner owner;
        if (ownerAt(region, featureSeed, owner, context))
            ceiling = std::max(ceiling, owner.peakY);
    }
    LandmarkOwner landmark;
    if (landmarkOwnerAt(region, featureSeed, 1, -1, WorldMeta::GeneratorVersion,
                        landmark, nullptr, context)) {
        ceiling = std::max({ceiling, landmark.rimY, landmark.baseY + 8});
        for (int i = 0; i < landmark.pocketCount; ++i)
            ceiling = std::max(ceiling, landmark.pockets[i].levelY);
    }
    return ceiling;
}

int regionCeiling(const World& world, int regionX, int regionZ, bool enabled) {
    if (!enabled || world.width <= 0 || world.height <= 0 ||
        world.regions.empty())
        return 0;
    if (world.isSphere()) {
        const SurfaceTopology topology = world.topology();
        const auto centerImage = topology.canonicalRegion(regionX, regionZ);
        const int64_t rx = centerImage.canonicalX;
        const int64_t rz = centerImage.canonicalZ;
        if (rx < 0 || rz < 0 || rx >= world.width || rz >= world.height)
            return 0;
        const Region& target =
            world.regions[size_t(rz) * world.width + size_t(rx)];
        int result = TerrainTuning::surfaceCeiling(target.land_height_m);
        const double x0 = double(rx) * RegionSize;
        const double x1 = x0 + RegionSize;
        const double z0 = double(rz) * RegionSize;
        const double z1 = z0 + RegionSize;
        const uint32_t seed = uint32_t(world.genSettings.feature_seed);
        // A relief footprint may cross an outer edge. Enumerate the finite
        // signed region neighbourhood and test every required image of each
        // owner against this canonical region square.
        for (int dz = -2; dz <= 2; ++dz)
            for (int dx = -2; dx <= 2; ++dx) {
                const auto image =
                    topology.canonicalRegion(regionX + dx, regionZ + dz);
                const auto* region = canonicalRegionAt(world, image.canonicalX,
                                                       image.canonicalZ);
                if (!region) continue;
                if (world.generatorVersion < WorldMeta::SphereLandmarksVersion)
                    continue;
                if (region->hasFeature(FeatureMask::VOLCANO)) {
                    VolcanoOwner owner;
                    if (!ownerAt(*region, seed, owner,
                                 world.featureContext.get()))
                        continue;
                    // A cone footprint may cross the seam. Test every required
                    // image of its canonical centre against this region square.
                    const double reach = owner.outerRadius + 2.0;
                    const auto images = seam::ownerImagesTouching(
                        topology, owner.centerX, owner.centerZ, x0 - reach,
                        z0 - reach, x1 + reach, z1 + reach);
                    bool touches = false;
                    for (const auto& point : images) {
                        const double gapX =
                            std::max({x0 - point.x, 0.0, point.x - x1});
                        const double gapZ =
                            std::max({z0 - point.z, 0.0, point.z - z1});
                        if (std::hypot(gapX, gapZ) > reach) continue;
                        touches = true;
                        break;
                    }
                    if (touches) result = std::max(result, owner.peakY);
                    continue;
                }
                LandmarkOwner landmark;
                if (!landmarkOwnerAt(*region, seed, world.width, world.height,
                                     world.generatorVersion, landmark,
                                     &topology, world.featureContext.get()) ||
                    !sphereLandmarkFamilyEnabled(landmark.kind,
                                                 world.generatorVersion))
                    continue;
                const double reach = landmark.radius + 2.0;
                const auto images = seam::ownerImagesTouching(
                    topology, landmark.centerX, landmark.centerZ, x0 - reach,
                    z0 - reach, x1 + reach, z1 + reach);
                bool touches = false;
                for (const auto& point : images) {
                    const double gapX =
                        std::max({x0 - point.x, 0.0, point.x - x1});
                    const double gapZ =
                        std::max({z0 - point.z, 0.0, point.z - z1});
                    if (std::hypot(gapX, gapZ) > reach) continue;
                    touches = true;
                    break;
                }
                if (!touches) continue;
                result = std::max({result, landmark.rimY, landmark.baseY + 8});
                for (int i = 0; i < landmark.pocketCount; ++i)
                    result = std::max(result, landmark.pockets[i].levelY);
            }
        return result;
    }
    const WorldWrap wrap = world.wrap();
    const auto regionAt = [&](int x, int z) -> const Region* {
        if (wrap.enabled()) x = int(wrap.wrapRegion(x));
        if (wrap.wrapsZ()) z = int(wrap.wrapRegionZ(z));
        if (x < 0 || z < 0 || x >= world.width || z >= world.height)
            return nullptr;
        return &world.regions[size_t(z) * world.width + x];
    };
    const auto* target = regionAt(regionX, regionZ);
    if (!target) return 0;
    int result = TerrainTuning::surfaceCeiling(target->land_height_m);
    const double targetX = (regionX + .5) * RegionSize;
    const double targetZ = (regionZ + .5) * RegionSize;
    const double x0 = double(regionX) * RegionSize;
    const double x1 = x0 + RegionSize;
    const double z0 = double(regionZ) * RegionSize;
    const double z1 = z0 + RegionSize;
    const int periodX = wrap.enabled() ? int(wrap.tiles) : 0;
    const int periodZ = wrap.wrapsZ() ? int(wrap.depth) : 0;
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx) {
            const auto* region = regionAt(regionX + dx, regionZ + dz);
            if (!region) continue;
            if (!region->hasFeature(FeatureMask::VOLCANO)) {
                LandmarkOwner landmark;
                if (landmarkOwnerAt(*region, world.genSettings.feature_seed,
                                    world.width, world.height,
                                    world.generatorVersion, landmark, nullptr,
                                    world.featureContext.get())) {
                    const double cx =
                        targetX +
                        WorldWrap::deltaf(landmark.centerX, targetX, periodX);
                    const double cz =
                        targetZ +
                        WorldWrap::deltaf(landmark.centerZ, targetZ, periodZ);
                    const double gapX = std::max({x0 - cx, 0.0, cx - x1});
                    const double gapZ = std::max({z0 - cz, 0.0, cz - z1});
                    if (std::hypot(gapX, gapZ) <= landmark.radius + 2.0)
                        result = std::max(result, std::max(landmark.rimY,
                                                           landmark.baseY + 8));
                }
                continue;
            }
            VolcanoOwner owner;
            if (!ownerAt(*region, world.genSettings.feature_seed, owner,
                         world.featureContext.get()))
                continue;
            // The owner's canonical centre may lie across a wrapped seam.
            const double cx =
                targetX + WorldWrap::deltaf(owner.centerX, targetX, periodX);
            const double cz =
                targetZ + WorldWrap::deltaf(owner.centerZ, targetZ, periodZ);
            const double gapX = std::max({x0 - cx, 0.0, cx - x1});
            const double gapZ = std::max({z0 - cz, 0.0, cz - z1});
            if (std::hypot(gapX, gapZ) > owner.outerRadius + 2.0) continue;
            result = std::max(result, owner.peakY);
        }
    return result;
}

void relabelDeltas(World& world) {
    if (world.generatorVersion < WorldMeta::DeltaVersion || !world.hydrology ||
        world.width <= 0 || world.height <= 0 || world.regions.empty())
        return;
    for (auto& region : world.regions) region.removeFeature(FeatureMask::DELTA);
    const auto mark = [&](double x, double z) {
        int rx = int(std::floor(x / RegionSize));
        int rz = int(std::floor(z / RegionSize));
        if (world.wrap().enabled()) rx = int(world.wrap().wrapRegion(rx));
        if (world.wrap().wrapsZ()) rz = int(world.wrap().wrapRegionZ(rz));
        if (rx < 0 || rz < 0 || rx >= world.width || rz >= world.height) return;
        auto& region = world.regions[size_t(rz) * world.width + rx];
        region.addFeature(FeatureMask::DELTA);
    };
    const auto& rule = features::profiles(world.featureContext.get()).fan;
    for (const auto& fan : world.hydrology->deltaFans()) {
        if (!rule.labels(fan.outlets.size())) continue;
        if (!fan.outlets.empty()) {
            const auto fork = world.topology()
                                  .canonicalTile(int64_t(fan.x), int64_t(fan.z))
                                  .canonical;
            if (rule.mark_fork) mark(fork.x, fork.z);
            for (const auto& outlet : fan.outlets) {
                if (rule.mark_inlets) mark(outlet.inlet.x, outlet.inlet.y);
                if (rule.mark_mouths) mark(outlet.mouth.x, outlet.mouth.y);
            }
            continue;
        }
        // Mark the fork and the shore end, plus the middle so a fan crossing
        // a region border labels the whole mouth rather than one side.
        if (rule.mark_fork) mark(fan.x, fan.z);
        if (rule.mark_inlets)
            mark(fan.x + fan.dirX * fan.length * .5,
                 fan.z + fan.dirZ * fan.length * .5);
        if (rule.mark_mouths)
            mark(fan.x + fan.dirX * fan.length, fan.z + fan.dirZ * fan.length);
    }
}

bool oasisBankAt(const World& world, double x, double z) {
    if (world.generatorVersion < WorldMeta::LandformsVersion ||
        world.width <= 0 || world.height <= 0 || world.regions.empty())
        return false;
    if (world.isSphere()) {
        if (world.generatorVersion < WorldMeta::SphereWetlandVersion)
            return false;
        const auto tile =
            world.topology()
                .canonicalTile(int64_t(std::floor(x)), int64_t(std::floor(z)))
                .canonical;
        const Vec2u region{unsigned(tile.x / RegionSize),
                           unsigned(tile.z / RegionSize)};
        if (!world.regions[size_t(region.y) * world.width + region.x]
                 .hasFeature(FeatureMask::OASIS))
            return false;
        const auto halo = TerrainNeighborhood::baseCapture(world, region);
        const TerrainSampler sampler(halo);
        return sampler.landmarkAt(tile.x, tile.z).bank;
    }
    const WorldWrap wrap = world.wrap();
    const int64_t w =
        wrap.enabled() ? wrap.tiles : int64_t(world.width) * RegionSize;
    const int64_t d =
        wrap.wrapsZ() ? wrap.depth : int64_t(world.height) * RegionSize;
    const int64_t cx = wrap.enabled() ? wrap.wrapTile(int64_t(std::floor(x)))
                                      : int64_t(std::floor(x));
    const int64_t cz = wrap.wrapsZ() ? wrap.wrapTileZ(int64_t(std::floor(z)))
                                     : int64_t(std::floor(z));
    if (cx < 0 || cz < 0 || cx >= w || cz >= d) return false;
    const int rx = int(cx / RegionSize), rz = int(cz / RegionSize);
    const int periodX = wrap.enabled() ? int(wrap.tiles) : 0;
    const int periodZ = wrap.wrapsZ() ? int(wrap.depth) : 0;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            int ox = rx + dx, oz = rz + dz;
            if (wrap.enabled()) ox = int(wrap.wrapRegion(ox));
            if (wrap.wrapsZ()) oz = int(wrap.wrapRegionZ(oz));
            if (ox < 0 || oz < 0 || ox >= world.width || oz >= world.height)
                continue;
            LandmarkOwner owner;
            if (!landmarkOwnerAt(world.regions[size_t(oz) * world.width + ox],
                                 world.genSettings.feature_seed, world.width,
                                 world.height, world.generatorVersion, owner,
                                 nullptr, world.featureContext.get()) ||
                owner.kind != LandmarkKind::Oasis)
                continue;
            if (!owner.pocketCount) {
                const double offsetX =
                    WorldWrap::deltaf(double(cx), owner.centerX, periodX);
                const double offsetZ =
                    WorldWrap::deltaf(double(cz), owner.centerZ, periodZ);
                if (std::hypot(offsetX, offsetZ) < owner.radius) return true;
                continue;
            }
            const auto& pocket = owner.pockets[0];
            const double offsetX =
                WorldWrap::deltaf(double(cx), pocket.x, periodX);
            const double offsetZ =
                WorldWrap::deltaf(double(cz), pocket.z, periodZ);
            const double base = std::hypot(offsetX, offsetZ);
            const uint32_t seed = pocket.body ? pocket.body : 0x51a7u;
            const double broad =
                SoilGenerator::field(double(cx), double(cz), 11, seed ^ 0x2f41u,
                                     periodX, periodZ) -
                .5;
            const double fine =
                SoilGenerator::field(double(cx), double(cz), 5, seed ^ 0x6b93u,
                                     periodX, periodZ) -
                .5;
            const double distance =
                base + (broad * .25 + fine * .10) * pocket.radius;
            if (distance > pocket.radius &&
                distance <= pocket.radius +
                                features::profiles(world.featureContext.get())
                                    .pocket.bank_m)
                return true;
        }
    return false;
}

bool saltFlatAt(const World& world, double x, double z) {
    if (world.generatorVersion < WorldMeta::LandformWetlandVersion ||
        world.width <= 0 || world.height <= 0 || world.regions.empty())
        return false;
    if (world.isSphere()) {
        if (world.generatorVersion < WorldMeta::SphereLandmarksVersion)
            return false;
        const SurfaceTopology topology = world.topology();
        const TileImage tile = topology.canonicalTile(int64_t(std::floor(x)),
                                                      int64_t(std::floor(z)));
        const int64_t cx = tile.canonical.x, cz = tile.canonical.z;
        const auto center =
            topology.canonicalRegion(cx / RegionSize, cz / RegionSize);
        const auto visit = [&](int rx, int rz) {
            const auto* region = canonicalRegionAt(world, rx, rz);
            if (!region) return false;
            LandmarkOwner owner;
            if (!landmarkOwnerAt(*region, world.genSettings.feature_seed,
                                 world.width, world.height,
                                 world.generatorVersion, owner, &topology,
                                 world.featureContext.get()) ||
                owner.kind != LandmarkKind::SaltFlats)
                return false;
            if (owner.clusterShape.active)
                return owner.clusterShape.weightAt(double(cx), double(cz), 0,
                                                   0) > .5;
            const double distance = seam::ownerDistance(
                topology, owner.centerX, owner.centerZ, double(cx), double(cz));
            const double warp = (seam::fieldAt(topology, double(cx), double(cz),
                                               23, owner.seed ^ 0x6e71u) -
                                 .5) *
                                owner.radius * .55;
            const double fade = std::max(6.0, owner.radius * .22);
            return smooth((owner.radius - (distance + warp)) / fade) > .5;
        };
        if (visit(center.canonicalX, center.canonicalZ)) return true;
        for (const auto& image : seam::regionNeighbours(
                 topology, center.canonicalX, center.canonicalZ))
            if (visit(image.canonicalX, image.canonicalZ)) return true;
        return false;
    }
    const WorldWrap wrap = world.wrap();
    const int64_t w =
        wrap.enabled() ? wrap.tiles : int64_t(world.width) * RegionSize;
    const int64_t d =
        wrap.wrapsZ() ? wrap.depth : int64_t(world.height) * RegionSize;
    const int64_t cx = wrap.enabled() ? wrap.wrapTile(int64_t(std::floor(x)))
                                      : int64_t(std::floor(x));
    const int64_t cz = wrap.wrapsZ() ? wrap.wrapTileZ(int64_t(std::floor(z)))
                                     : int64_t(std::floor(z));
    if (cx < 0 || cz < 0 || cx >= w || cz >= d) return false;
    const int rx = int(cx / RegionSize), rz = int(cz / RegionSize);
    const int periodX = wrap.enabled() ? int(wrap.tiles) : 0;
    const int periodZ = wrap.wrapsZ() ? int(wrap.depth) : 0;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            int ox = rx + dx, oz = rz + dz;
            if (wrap.enabled()) ox = int(wrap.wrapRegion(ox));
            if (wrap.wrapsZ()) oz = int(wrap.wrapRegionZ(oz));
            if (ox < 0 || oz < 0 || ox >= world.width || oz >= world.height)
                continue;
            LandmarkOwner owner;
            if (!landmarkOwnerAt(world.regions[size_t(oz) * world.width + ox],
                                 world.genSettings.feature_seed, world.width,
                                 world.height, world.generatorVersion, owner,
                                 nullptr, world.featureContext.get()) ||
                owner.kind != LandmarkKind::SaltFlats)
                continue;
            if (owner.clusterShape.active) {
                if (owner.clusterShape.weightAt(double(cx), double(cz), periodX,
                                                periodZ) > .5)
                    return true;
                continue;
            }
            const double distance = std::hypot(
                WorldWrap::deltaf(double(cx), owner.centerX, periodX),
                WorldWrap::deltaf(double(cz), owner.centerZ, periodZ));
            const double warp =
                (SoilGenerator::field(double(cx), double(cz), 23,
                                      owner.seed ^ 0x6e71u, periodX, periodZ) -
                 .5) *
                owner.radius * .55;
            const double fade = std::max(6.0, owner.radius * .22);
            if (smooth((owner.radius - (distance + warp)) / fade) > .5)
                return true;
        }
    return false;
}

bool dryAt(const World& world, int64_t x, int64_t z) {
    if (world.generatorVersion < WorldMeta::VolcanoVersion ||
        world.width <= 0 || world.height <= 0 || world.regions.empty())
        return false;
    if (world.isSphere()) {
        if (world.generatorVersion < WorldMeta::SphereLandmarksVersion)
            return false;
        const SurfaceTopology topology = world.topology();
        const auto tile = topology.canonicalTile(x, z);
        const int64_t cx = tile.canonical.x;
        const int64_t cz = tile.canonical.z;
        const auto center =
            topology.canonicalRegion(cx / RegionSize, cz / RegionSize);
        const auto visit = [&](int rx, int rz) {
            const auto* region = canonicalRegionAt(world, rx, rz);
            if (!region || !region->hasFeature(FeatureMask::VOLCANO))
                return false;
            VolcanoOwner owner;
            if (!ownerAt(*region, world.genSettings.feature_seed, owner,
                         world.featureContext.get()))
                return false;
            return seam::ownerDistance(topology, owner.centerX, owner.centerZ,
                                       double(cx),
                                       double(cz)) <= owner.rimOuter + 2.0;
        };
        if (visit(center.canonicalX, center.canonicalZ)) return true;
        for (const auto& image : seam::regionNeighbours(
                 topology, center.canonicalX, center.canonicalZ))
            if (visit(image.canonicalX, image.canonicalZ)) return true;
        return false;
    }
    const WorldWrap wrap = world.wrap();
    const int64_t w =
        wrap.enabled() ? wrap.tiles : int64_t(world.width) * RegionSize;
    const int64_t d =
        wrap.wrapsZ() ? wrap.depth : int64_t(world.height) * RegionSize;
    const int64_t cx = wrap.enabled() ? wrap.wrapTile(x) : x;
    const int64_t cz = wrap.wrapsZ() ? wrap.wrapTileZ(z) : z;
    if (cx < 0 || cz < 0 || cx >= w || cz >= d) return false;
    const int rx = int(cx / RegionSize);
    const int rz = int(cz / RegionSize);
    if (rx < 0 || rz < 0 || rx >= world.width || rz >= world.height)
        return false;
    const int periodX = wrap.enabled() ? int(wrap.tiles) : 0;
    const int periodZ = wrap.wrapsZ() ? int(wrap.depth) : 0;
    // The widest footprint is under two regions, so the owner of a crater
    // covering this point is always in the point's 3x3 region neighbourhood.
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            int ox = rx + dx, oz = rz + dz;
            if (wrap.enabled()) ox = int(wrap.wrapRegion(ox));
            if (wrap.wrapsZ()) oz = int(wrap.wrapRegionZ(oz));
            if (ox < 0 || oz < 0 || ox >= world.width || oz >= world.height)
                continue;
            const auto& region = world.regions[size_t(oz) * world.width + ox];
            if (!region.hasFeature(FeatureMask::VOLCANO)) continue;
            VolcanoOwner owner;
            if (!ownerAt(region, world.genSettings.feature_seed, owner,
                         world.featureContext.get()))
                continue;
            const double offsetX =
                WorldWrap::deltaf(double(cx), owner.centerX, periodX);
            const double offsetZ =
                WorldWrap::deltaf(double(cz), owner.centerZ, periodZ);
            if (std::hypot(offsetX, offsetZ) <= owner.rimOuter + 2.0)
                return true;
        }
    return false;
}

}  // namespace landforms
