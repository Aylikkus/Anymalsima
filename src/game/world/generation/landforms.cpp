#include "world/generation/landforms.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "world/generation/height_profile.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/save/world_meta.hpp"
#include "world/world.hpp"

namespace landforms {
namespace {

constexpr uint32_t VolcanoSalt = 0x564f4c43u;  // "VOLC"
constexpr double RegionSize = WorldWrap::RegionSize;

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

bool ownerAt(const Region& region, uint32_t featureSeed, VolcanoOwner& out) {
    if (!siteEligible(region)) return false;
    const int64_t rx = region.coord.x, rz = region.coord.y;
    const uint32_t salt = featureSeed ^ VolcanoSalt;
    // A wide stratovolcano spans its centre region and the surrounding ring.
    const double radius = std::lerp(170.0, 190.0, unit(rx, rz, salt));
    // Keep the summit near the region centre so the surrounding ring shares
    // the same broad edifice.
    const double jitterX = (unit(rx, rz, salt ^ 0x1d2eu) * 2 - 1) * 2.0;
    const double jitterZ = (unit(rx, rz, salt ^ 0x7a11u) * 2 - 1) * 2.0;
    const double centerX = (rx + .5) * RegionSize + jitterX;
    const double centerZ = (rz + .5) * RegionSize + jitterZ;
    const double ventRadius = std::lerp(6.0, 8.0, unit(rx, rz, salt ^ 0x33c1u));

    const int baseY = region.land_height_m;
    const VolcanoSize size = volcanoSizeAt(int(rx), int(rz), featureSeed);
    const double variation = unit(rx, rz, salt ^ 0x3f2du);
    const double desired =
        size == VolcanoSize::Low      ? std::lerp(45.0, 75.0, variation)
        : size == VolcanoSize::Medium ? std::lerp(130.0, 190.0, variation)
                                      : std::lerp(240.0, 320.0, variation);
    const int ceiling = HeightProfile::PeakY - 4;
    int peakY = std::min(ceiling, baseY + int(std::lround(desired)));
    const int minimum = size == VolcanoSize::Low      ? 45
                        : size == VolcanoSize::Medium ? 130
                                                      : 240;
    if (peakY < baseY + minimum) peakY = std::min(ceiling, baseY + minimum);
    if (peakY <= baseY) peakY = std::min(ceiling, baseY + 32);

    const int bowlDepth =
        int(std::lround(std::clamp(double(peakY - baseY) * .09, 8.0, 26.0)));
    const int bedY = peakY - bowlDepth;
    // A shallow crater pool, below the lowest rim and only a few metres deep.
    const int lavaY = bedY + 4;

    out.key = (uint64_t(rx) << 32) | uint32_t(rz);
    out.region = region.coord;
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

VolcanoOwner makeOwner(const TerrainRegion& region, uint32_t featureSeed) {
    VolcanoOwner owner;
    if (!ownerAt(region.region, featureSeed, owner)) return {};
    owner.basaltBlock = region.basalt_block_id;
    owner.ventBlock = region.volcanic_vent_block_id;
    return owner;
}

}  // namespace

bool volcanoProvinceActive(int regionX, int regionZ, uint32_t featureSeed) {
    const double province =
        unit(regionX / VolcanoProvinceSize, regionZ / VolcanoProvinceSize,
             featureSeed ^ 0x564f5052u);
    return province < 0.012;
}

VolcanoSize volcanoSizeAt(int regionX, int regionZ, uint32_t featureSeed) {
    const double roll = unit(regionX, regionZ, featureSeed ^ 0x51abu);
    if (!volcanoProvinceActive(regionX, regionZ, featureSeed))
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

bool siteEligible(const Region& region) {
    return region.crust == CrustType::CONTINENTAL && dryLand(region) &&
           region.land_height_m <= HeightProfile::PeakY - 120 &&
           region.water_distance > 0 &&
           region.river.flow == RiverFlowDirection::NO &&
           !region.hasFeature(FeatureMask::ICE_GRAVE);
}

void VolcanoField::build(const TerrainNeighborhood& data) {
    count_ = 0;
    periodX_ = data.periodX();
    periodZ_ = data.wrapsZ() ? data.periodZ() : 0;
    if (data.width <= 0 || data.height <= 0 ||
        data.generatorVersion < WorldMeta::VolcanoVersion)
        return;
    for (int dz = -2; dz <= 2 && count_ < MaxOwners; ++dz)
        for (int dx = -2; dx <= 2 && count_ < MaxOwners; ++dx) {
            const auto& captured =
                data.at(int(data.center.x) + dx, int(data.center.y) + dz);
            if (!captured.region.hasFeature(FeatureMask::VOLCANO)) continue;
            VolcanoOwner owner = makeOwner(captured, data.feature_seed);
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

const VolcanoOwner* VolcanoField::nearest(double x, double z,
                                          double* distance) const {
    const VolcanoOwner* best = nullptr;
    double bestDistance = std::numeric_limits<double>::max();
    for (int i = 0; i < count_; ++i) {
        const auto& owner = owners_[i];
        const double dx = WorldWrap::deltaf(x, owner.centerX, periodX_);
        const double dz = WorldWrap::deltaf(z, owner.centerZ, periodZ_);
        const double d = std::hypot(dx, dz);
        if (d >= bestDistance) continue;
        bestDistance = d;
        best = &owner;
    }
    if (distance) *distance = bestDistance;
    return best;
}

VolcanoSample VolcanoField::at(double x, double z) const {
    VolcanoSample result;
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    if (!owner || d >= owner->outerRadius) return result;
    result.present = true;
    result.owner = owner->key;
    result.crater = d < owner->rimInner;
    result.vent = d <= owner->ventRadius;
    result.baseY = owner->baseY;
    result.rimY = owner->peakY;
    result.basaltBlock = owner->basaltBlock;
    result.ventBlock = owner->ventBlock;

    double rise = 0;
    if (d <= owner->ventRadius) {
        rise = owner->bedY - owner->baseY;
        result.floorY = owner->bedY;
    } else if (d <= owner->rimInner) {
        const double t = smooth((d - owner->ventRadius) /
                                (owner->rimInner - owner->ventRadius));
        const int floorRise = owner->bedY - owner->baseY;
        rise = floorRise + (owner->peakY - owner->bedY) * t;
        result.floorY = int(std::lround(owner->baseY + rise));
    } else if (d <= owner->rimOuter) {
        rise = owner->peakY - owner->baseY;
        result.floorY = owner->peakY;
    } else {
        // Concave flank: a broad, nearly level apron below a steeper upper
        // cone, like a stratovolcano rising out of the surrounding land.
        const double t =
            (owner->outerRadius - d) / (owner->outerRadius - owner->rimOuter);
        rise = (owner->peakY - owner->baseY) * std::pow(t, 2.2);
        result.floorY = int(std::lround(owner->baseY + rise));
    }
    if (result.vent && owner->lavaY > result.floorY) {
        result.lavaTopY = owner->lavaY;
        // Half a tile around the rounded centre selects exactly one column.
        const double dx = WorldWrap::deltaf(x, owner->centerX, periodX_);
        const double dz = WorldWrap::deltaf(z, owner->centerZ, periodZ_);
        result.ventCenter = std::abs(dx) < .5 && std::abs(dz) < .5;
    }
    return result;
}

double VolcanoField::shape(double x, double z, double terrain) const {
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    if (!owner || d >= owner->outerRadius) return terrain;
    double rise = 0;
    if (d <= owner->ventRadius) {
        rise = owner->bedY - owner->baseY;
    } else if (d <= owner->rimInner) {
        const double t = smooth((d - owner->ventRadius) /
                                (owner->rimInner - owner->ventRadius));
        rise = (owner->bedY - owner->baseY) + (owner->peakY - owner->bedY) * t;
    } else if (d <= owner->rimOuter) {
        rise = owner->peakY - owner->baseY;
    } else {
        // Concave flank: a broad, nearly level apron below a steeper upper
        // cone, like a stratovolcano rising out of the surrounding land.
        const double t =
            (owner->outerRadius - d) / (owner->outerRadius - owner->rimOuter);
        rise = (owner->peakY - owner->baseY) * std::pow(t, 2.2);
    }
    // Near the summit the cone uses the owner's absolute datum so the crater
    // and rim stay coherent. Farther out it hands over to the local terrain
    // plus the same rise, so the foot follows the surrounding height field
    // instead of standing on a regional pedestal.
    const double absolute = owner->baseY + rise;
    const double local = terrain + rise;
    const double anchor =
        smooth((d - owner->rimOuter) /
               std::max(1.0, owner->outerRadius - owner->rimOuter));
    const double shaped = std::lerp(absolute, local, anchor);
    // The wide cone fades over tens of tiles, so its foot grows out of the
    // surrounding hills instead of ending in a rock pedestal.
    const double fade = std::max(8.0, owner->outerRadius * .15);
    const double weight = smooth((owner->outerRadius - d) / fade);
    return std::lerp(terrain, shaped, weight);
}

int VolcanoField::ceilingAt(double x, double z) const {
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    return owner && d < owner->outerRadius ? owner->peakY : -1;
}

bool VolcanoField::dryAt(double x, double z) const {
    double d = 0;
    const auto* owner = nearest(x, z, &d);
    return owner && d <= owner->rimOuter + 2.0;
}

int regionCeiling(const Region& region, uint32_t featureSeed, bool enabled) {
    if (!enabled || !region.hasFeature(FeatureMask::VOLCANO))
        return TerrainTuning::surfaceCeiling(region.land_height_m);
    VolcanoOwner owner;
    if (!ownerAt(region, featureSeed, owner))
        return TerrainTuning::surfaceCeiling(region.land_height_m);
    return std::max(TerrainTuning::surfaceCeiling(region.land_height_m),
                    owner.peakY);
}

int regionCeiling(const World& world, int regionX, int regionZ, bool enabled) {
    if (!enabled || world.width <= 0 || world.height <= 0 ||
        world.regions.empty())
        return 0;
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
            if (!region || !region->hasFeature(FeatureMask::VOLCANO)) continue;
            VolcanoOwner owner;
            if (!ownerAt(*region, world.genSettings.feature_seed, owner))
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

bool dryAt(const World& world, int64_t x, int64_t z) {
    if (world.generatorVersion < WorldMeta::VolcanoVersion ||
        world.width <= 0 || world.height <= 0 || world.regions.empty())
        return false;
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
            if (!ownerAt(region, world.genSettings.feature_seed, owner))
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
