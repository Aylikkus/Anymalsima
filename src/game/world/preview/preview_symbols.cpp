#include "world/preview/preview_symbols.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <unordered_set>

#include "core/measurement.hpp"
#include "world/generation/caves/cave_sampler.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/landforms.hpp"
#include "world/save/world_meta.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"

namespace preview_symbols {
namespace {

constexpr double JoinDistance = 1.6;  // tiles between two spans of one reach
constexpr int JoinBucketTiles = 8;    // covers JoinDistance with one ring
constexpr int IndexBucketTiles = WorldWrap::RegionSize;

bool samePoint(const RiverPoint& point, double x, double z) {
    return std::abs(double(point.x) - x) < 1e-3 &&
           std::abs(double(point.z) - z) < 1e-3;
}

int64_t floorDiv(double value, int64_t divisor) {
    return int64_t(std::floor(value / double(divisor)));
}

uint64_t bucketKey(int64_t x, int64_t z) {
    return (uint64_t(uint32_t(x)) << 32) | uint64_t(uint32_t(z));
}

int64_t bucketCount(int period) {
    return std::max<int64_t>(1, int64_t(period) / IndexBucketTiles);
}

struct StitchCancelled {};

struct JoinEndpoint {
    uint32_t path = 0;
    double x = 0.0;
    double z = 0.0;
};

}  // namespace

size_t LandmarkShape::bytes() const {
    return limbs.capacity() * sizeof(LandmarkLimb) +
           crowns.capacity() * sizeof(LandmarkCrown);
}

void RiverIndex::build(const std::vector<RiverPath>& paths, WorldWrap wrap,
                       const std::function<bool()>& cancelled) {
    buckets_.clear();
    wrap_ = wrap;
    valid_ = false;
    const int64_t countX =
        wrap.enabled() ? bucketCount(wrap.tiles) : int64_t(0);
    const int64_t countZ = wrap.wrapsZ() ? bucketCount(wrap.depth) : int64_t(0);

    const auto canonical = [](int64_t bucket, bool wraps, int64_t count) {
        return wraps ? WorldWrap::mod(bucket, count) : bucket;
    };

    for (uint32_t pathIndex = 0; pathIndex < paths.size(); ++pathIndex) {
        if (cancelled && (pathIndex & 255u) == 0 && cancelled()) {
            buckets_.clear();
            return;
        }
        const RiverPath& path = paths[pathIndex];
        if (path.points.size() < 2) continue;
        for (uint32_t segment = 0; segment + 1 < uint32_t(path.points.size());
             ++segment) {
            const RiverPoint& a = path.points[segment];
            const RiverPoint& b = path.points[segment + 1];
            int64_t bx0 = floorDiv(std::min(a.x, b.x), IndexBucketTiles);
            int64_t bx1 = floorDiv(std::max(a.x, b.x), IndexBucketTiles);
            int64_t bz0 = floorDiv(std::min(a.z, b.z), IndexBucketTiles);
            int64_t bz1 = floorDiv(std::max(a.z, b.z), IndexBucketTiles);
            if (countX > 0 && bx1 - bx0 + 1 > countX) {
                bx0 = 0;
                bx1 = countX - 1;
            }
            if (countZ > 0 && bz1 - bz0 + 1 > countZ) {
                bz0 = 0;
                bz1 = countZ - 1;
            }
            for (int64_t bz = bz0; bz <= bz1; ++bz) {
                const int64_t cz = canonical(bz, wrap.wrapsZ(), countZ);
                for (int64_t bx = bx0; bx <= bx1; ++bx) {
                    const int64_t cx = canonical(bx, wrap.enabled(), countX);
                    buckets_[preview_symbols::bucketKey(cx, cz)]
                        .spans.push_back({pathIndex, segment});
                }
            }
        }
    }
    valid_ = !buckets_.empty();
    anym::measure::count("preview river index buckets", buckets_.size());
}

void RiverIndex::query(double x0, double z0, double x1, double z1,
                       double marginTiles,
                       std::vector<RiverSpanRef>& out) const {
    out.clear();
    if (!valid_) return;
    int64_t bx0 = floorDiv(x0 - marginTiles, IndexBucketTiles);
    int64_t bx1 = floorDiv(x1 + marginTiles, IndexBucketTiles);
    int64_t bz0 = floorDiv(z0 - marginTiles, IndexBucketTiles);
    int64_t bz1 = floorDiv(z1 + marginTiles, IndexBucketTiles);
    const int64_t countX =
        wrap_.enabled() ? bucketCount(wrap_.tiles) : int64_t(0);
    const int64_t countZ =
        wrap_.wrapsZ() ? bucketCount(wrap_.depth) : int64_t(0);
    if (countX > 0 && bx1 - bx0 + 1 > countX) {
        bx0 = 0;
        bx1 = countX - 1;
    }
    if (countZ > 0 && bz1 - bz0 + 1 > countZ) {
        bz0 = 0;
        bz1 = countZ - 1;
    }

    for (int64_t bz = bz0; bz <= bz1; ++bz) {
        const int64_t cz = wrap_.wrapsZ() ? WorldWrap::mod(bz, countZ) : bz;
        for (int64_t bx = bx0; bx <= bx1; ++bx) {
            const int64_t cx =
                wrap_.enabled() ? WorldWrap::mod(bx, countX) : bx;
            const auto found =
                buckets_.find(preview_symbols::bucketKey(cx, cz));
            if (found == buckets_.end()) continue;
            out.insert(out.end(), found->second.spans.begin(),
                       found->second.spans.end());
        }
    }

    std::sort(out.begin(), out.end(),
              [](const RiverSpanRef& a, const RiverSpanRef& b) {
                  if (a.path != b.path) return a.path < b.path;
                  return a.segment < b.segment;
              });
    out.erase(std::unique(out.begin(), out.end()), out.end());
    anym::measure::count("preview river index queries");
    anym::measure::count("preview river index refs", out.size());
}

size_t RiverIndex::bytes() const {
    size_t total = 0;
    for (const auto& [key, bucket] : buckets_) {
        (void)key;
        total += sizeof(key) + sizeof(bucket) +
                 bucket.spans.capacity() * sizeof(RiverSpanRef);
    }
    return total;
}

void LandmarkIndex::build(const std::vector<LandmarkTree>& marks,
                          WorldWrap wrap) {
    buckets_.clear();
    wrap_ = wrap;
    maxRadius_ = 0.0;
    const int64_t countX =
        wrap.enabled() ? bucketCount(wrap.tiles) : int64_t(0);
    const int64_t countZ = wrap.wrapsZ() ? bucketCount(wrap.depth) : int64_t(0);
    for (uint32_t index = 0; index < marks.size(); ++index) {
        const LandmarkTree& mark = marks[index];
        int64_t bx = floorDiv(mark.x, IndexBucketTiles);
        int64_t bz = floorDiv(mark.z, IndexBucketTiles);
        if (countX > 0) bx = WorldWrap::mod(bx, countX);
        if (countZ > 0) bz = WorldWrap::mod(bz, countZ);
        const float reach =
            std::max(mark.radius, .85f * mark.height + .42f * mark.radius);
        buckets_[bucketKey(bx, bz)].push_back({index, mark.x, mark.z, reach});
        maxRadius_ = std::max(maxRadius_, double(reach));
    }
    valid_ = !buckets_.empty();
}

void LandmarkIndex::query(double x0, double z0, double x1, double z1,
                          std::vector<uint32_t>& out) const {
    out.clear();
    if (!valid_) return;
    const double margin = maxRadius_ + double(IndexBucketTiles);
    int64_t bx0 = floorDiv(x0 - margin, IndexBucketTiles);
    int64_t bx1 = floorDiv(x1 + margin, IndexBucketTiles);
    int64_t bz0 = floorDiv(z0 - margin, IndexBucketTiles);
    int64_t bz1 = floorDiv(z1 + margin, IndexBucketTiles);
    const int64_t countX =
        wrap_.enabled() ? bucketCount(wrap_.tiles) : int64_t(0);
    const int64_t countZ =
        wrap_.wrapsZ() ? bucketCount(wrap_.depth) : int64_t(0);
    if (countX > 0 && bx1 - bx0 + 1 > countX) {
        bx0 = 0;
        bx1 = countX - 1;
    }
    if (countZ > 0 && bz1 - bz0 + 1 > countZ) {
        bz0 = 0;
        bz1 = countZ - 1;
    }
    const double centerX = 0.5 * (x0 + x1);
    const double centerZ = 0.5 * (z0 + z1);

    for (int64_t bz = bz0; bz <= bz1; ++bz) {
        const int64_t cz = wrap_.wrapsZ() ? WorldWrap::mod(bz, countZ) : bz;
        for (int64_t bx = bx0; bx <= bx1; ++bx) {
            const int64_t cx =
                wrap_.enabled() ? WorldWrap::mod(bx, countX) : bx;
            const auto found =
                buckets_.find(preview_symbols::bucketKey(cx, cz));
            if (found == buckets_.end()) continue;
            for (const Entry& entry : found->second) {
                const double x =
                    wrap_.enabled() ? wrap_.imageX(entry.x, centerX) : entry.x;
                const double z =
                    wrap_.wrapsZ() ? wrap_.imageZ(entry.z, centerZ) : entry.z;
                const double radius = double(entry.radius);
                if (x + radius < x0 || x - radius > x1 || z + radius < z0 ||
                    z - radius > z1)
                    continue;
                out.push_back(entry.mark);
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

size_t LandmarkIndex::bytes() const {
    size_t total = 0;
    for (const auto& [key, entries] : buckets_) {
        (void)key;
        total +=
            sizeof(key) + sizeof(entries) + entries.capacity() * sizeof(Entry);
    }
    return total;
}

void FeatureSymbolIndex::build(std::span<const FeatureSymbol> marks,
                               WorldWrap wrap) {
    buckets_.clear();
    wrap_ = wrap;
    const int64_t countX =
        wrap.enabled() ? bucketCount(wrap.tiles) : int64_t(0);
    const int64_t countZ = wrap.wrapsZ() ? bucketCount(wrap.depth) : int64_t(0);
    for (uint32_t index = 0; index < marks.size(); ++index) {
        const FeatureSymbol& mark = marks[index];
        int64_t bx = floorDiv(mark.x, IndexBucketTiles);
        int64_t bz = floorDiv(mark.z, IndexBucketTiles);
        if (countX > 0) bx = WorldWrap::mod(bx, countX);
        if (countZ > 0) bz = WorldWrap::mod(bz, countZ);
        buckets_[bucketKey(bx, bz)].push_back({index, mark.x, mark.z});
    }
    valid_ = !buckets_.empty();
}

void FeatureSymbolIndex::query(double x0, double z0, double x1, double z1,
                               double marginTiles,
                               std::vector<uint32_t>& out) const {
    out.clear();
    if (!valid_) return;
    int64_t bx0 = floorDiv(x0 - marginTiles, IndexBucketTiles);
    int64_t bx1 = floorDiv(x1 + marginTiles, IndexBucketTiles);
    int64_t bz0 = floorDiv(z0 - marginTiles, IndexBucketTiles);
    int64_t bz1 = floorDiv(z1 + marginTiles, IndexBucketTiles);
    const int64_t countX =
        wrap_.enabled() ? bucketCount(wrap_.tiles) : int64_t(0);
    const int64_t countZ =
        wrap_.wrapsZ() ? bucketCount(wrap_.depth) : int64_t(0);
    if (countX > 0 && bx1 - bx0 + 1 > countX) {
        bx0 = 0;
        bx1 = countX - 1;
    }
    if (countZ > 0 && bz1 - bz0 + 1 > countZ) {
        bz0 = 0;
        bz1 = countZ - 1;
    }
    const double centerX = 0.5 * (x0 + x1);
    const double centerZ = 0.5 * (z0 + z1);
    for (int64_t bz = bz0; bz <= bz1; ++bz) {
        const int64_t cz = wrap_.wrapsZ() ? WorldWrap::mod(bz, countZ) : bz;
        for (int64_t bx = bx0; bx <= bx1; ++bx) {
            const int64_t cx =
                wrap_.enabled() ? WorldWrap::mod(bx, countX) : bx;
            const auto found = buckets_.find(bucketKey(cx, cz));
            if (found == buckets_.end()) continue;
            for (const Entry& entry : found->second) {
                const double x =
                    wrap_.enabled() ? wrap_.imageX(entry.x, centerX) : entry.x;
                const double z =
                    wrap_.wrapsZ() ? wrap_.imageZ(entry.z, centerZ) : entry.z;
                if (x < x0 - marginTiles || x > x1 + marginTiles ||
                    z < z0 - marginTiles || z > z1 + marginTiles)
                    continue;
                out.push_back(entry.mark);
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

size_t FeatureSymbolIndex::bytes() const {
    size_t total = 0;
    for (const auto& [key, entries] : buckets_) {
        (void)key;
        total +=
            sizeof(key) + sizeof(entries) + entries.capacity() * sizeof(Entry);
    }
    return total;
}

namespace {
SymbolView symbolView(const features::AtlasView& view) {
    SymbolView out;
    out.image = view.image;
    out.pivotX = view.pivotX;
    out.pivotY = view.pivotY;
    out.minPx = view.minPx;
    out.maxPx = view.maxPx;
    if (view.source == features::AtlasViewSource::Texture)
        out.style = SymbolStyle::Texture;
    else if (view.style == features::ProceduralStyle::Caldera)
        out.style = SymbolStyle::Caldera;
    else
        out.style = SymbolStyle::MountainProfile;
    return out;
}

uint64_t packRegion(int x, int z) {
    return (uint64_t(uint32_t(x)) << 32) | uint64_t(uint32_t(z));
}

struct ResolvedOwner {
    bool valid = false;
    uint64_t key = 0;
    double x = 0.0;
    double z = 0.0;
    double footprint = 0.0;
    double relief = 0.0;
    double peak = 0.0;
};

ResolvedOwner regionCentre(int rx, int rz) {
    ResolvedOwner out;
    out.valid = true;
    out.key = packRegion(rx, rz);
    out.x = (double(rx) + 0.5) * WorldWrap::RegionSize;
    out.z = (double(rz) + 0.5) * WorldWrap::RegionSize;
    out.footprint = WorldWrap::RegionSize * 0.5;
    return out;
}

ResolvedOwner resolveOwner(features::AtlasAnchor anchor, TerrainOp slot, int rx,
                           int rz, int baseY, uint32_t featureSeed, int width,
                           int height, bool sphere,
                           const SurfaceTopology& topology,
                           const features::Context* context) {
    if (anchor == features::AtlasAnchor::Region || slot == TerrainOp::None)
        return regionCentre(rx, rz);
    if (slot == TerrainOp::Cone) {
        landforms::VolcanoOwner owner;
        if (!landforms::volcanoOwnerForCell(rx, rz, baseY, featureSeed, owner,
                                            context))
            return {};
        ResolvedOwner out;
        out.valid = true;
        out.key = owner.key;
        out.x = owner.centerX;
        out.z = owner.centerZ;
        out.footprint = owner.outerRadius;
        out.relief = double(owner.peakY - owner.baseY);
        out.peak = double(owner.peakY);
        return out;
    }
    if (slot == TerrainOp::Ridge) {
        const auto cell = landforms::cliffCellAt(rx, rz, width, height);
        if (!cell.valid()) return {};
        ResolvedOwner out;
        out.valid = true;
        out.key = packRegion(cell.startX, cell.startZ);
        out.x = (double(cell.centerX) + 0.5) * WorldWrap::RegionSize;
        out.z = (double(cell.centerZ) + 0.5) * WorldWrap::RegionSize;
        out.footprint = WorldWrap::RegionSize * 1.5;
        return out;
    }
    if (slot == TerrainOp::Dome || slot == TerrainOp::Pan) {
        const auto family = slot == TerrainOp::Dome
                                ? landforms::ClusterFamily::Badlands
                                : landforms::ClusterFamily::SaltFlats;
        const auto cluster =
            sphere ? landforms::clusterAtSphere(family, rx, rz, featureSeed,
                                                topology, context)
                   : landforms::clusterAt(family, rx, rz, featureSeed, context);
        if (!cluster.active) return regionCentre(rx, rz);
        ResolvedOwner out;
        out.valid = true;
        out.key =
            packRegion(cluster.referenceRegionX, cluster.referenceRegionZ);
        out.x = cluster.centerX;
        out.z = cluster.centerZ;
        out.footprint = std::max(cluster.radiusX, cluster.radiusZ);
        out.relief = cluster.maxLift;
        return out;
    }
    if (slot == TerrainOp::IceMass) {
        const auto glacier = landforms::glacierAt(rx, rz, featureSeed, context);
        ResolvedOwner out;
        out.valid = true;
        out.key = packRegion(rx, rz);
        out.x = glacier.centerX;
        out.z = glacier.centerZ;
        out.footprint = glacier.extent;
        out.relief = double(glacier.rise);
        return out;
    }
    return regionCentre(rx, rz);
}

void appendSymbol(std::vector<FeatureSymbol>& result,
                  std::unordered_set<uint64_t>& seen,
                  const features::Catalog& presentation, features::Id feature,
                  const features::FeatureAtlas& atlas,
                  const ResolvedOwner& owner) {
    if (!owner.valid || !seen.insert(owner.key).second) return;
    FeatureSymbol symbol;
    symbol.featureKey = presentation.keys[feature];
    symbol.featureToken = presentation.references[feature].key;
    symbol.owner = owner.key;
    symbol.x = owner.x;
    symbol.z = owner.z;
    symbol.footprint = owner.footprint;
    symbol.relief = owner.relief;
    symbol.peak = owner.peak;
    symbol.layer = atlas.layer;
    symbol.priority = atlas.priority;
    if (atlas.topDown) {
        symbol.hasTopDown = true;
        symbol.topDown = symbolView(*atlas.topDown);
    }
    if (atlas.side) {
        symbol.hasSide = true;
        symbol.side = symbolView(*atlas.side);
    }
    result.push_back(std::move(symbol));
}

int viewExtentPx(const features::AtlasView& view) {
    if (view.source == features::AtlasViewSource::Procedural) {
        if (view.style == features::ProceduralStyle::Caldera)
            return int(std::ceil(double(view.maxPx) * 1.5));
        return std::max(view.maxPx,
                        int(std::ceil(double(view.maxPx) * 0.85 + 6.0)));
    }
    double aspect = 1.0;
    if (view.image && view.image->width > 0)
        aspect = double(view.image->height) / double(view.image->width);
    return int(std::ceil(double(view.maxPx) * std::max(1.0, aspect)));
}

int viewExtentPx(const SymbolView& view) {
    if (view.style == SymbolStyle::Caldera)
        return int(std::ceil(double(view.maxPx) * 1.5));
    if (view.style == SymbolStyle::MountainProfile)
        return std::max(view.maxPx,
                        int(std::ceil(double(view.maxPx) * 0.85 + 6.0)));
    double aspect = 1.0;
    if (view.image && view.image->width > 0)
        aspect = double(view.image->height) / double(view.image->width);
    return int(std::ceil(double(view.maxPx) * std::max(1.0, aspect)));
}
}  // namespace

int symbolViewMaxExtentPx(const SymbolView& view) { return viewExtentPx(view); }

int symbolMaxExtentPx(const features::Catalog& presentation) {
    int result = 0;
    for (const auto& atlas : presentation.atlases) {
        if (!atlas) continue;
        if (atlas->topDown)
            result = std::max(result, viewExtentPx(*atlas->topDown));
        if (atlas->side) result = std::max(result, viewExtentPx(*atlas->side));
    }
    return result;
}

std::vector<FeatureSymbol> collectFeatureSymbols(
    const World& world, const features::Catalog* presentation,
    const std::function<bool()>& cancelled) {
    std::vector<FeatureSymbol> result;
    if (!presentation || world.width <= 0 || world.height <= 0 ||
        world.regions.size() != size_t(world.width) * size_t(world.height))
        return result;
    const auto* context = world.featureContext.get();
    if (!context) return result;
    // Creation previews precede World::ensureCaverns. Borrow the stationary
    // world only for this pass, never retain it in the presentation cache.
    if (world.generatorVersion >= WorldMeta::CavernVersion &&
        !context->catalog->entrances.empty()) {
        caves::Fields fields(world);
        std::unordered_set<uint64_t> seen;
        for (int z = 0; z < world.height; ++z) {
            if (cancelled && cancelled()) return result;
            for (int x = 0; x < world.width; ++x) {
                if (world.regions[size_t(z) * world.width + x].land_height_m <=
                    SEA_LEVEL_Y)
                    continue;
                for (const auto& n : fields.planner().regionPlan(x, z).nodes) {
                    if (n.kind != caves::CaveNodeKind::Entrance) continue;
                    const int id = fields.entranceFeature(n);
                    if (id < 0) continue;
                    auto feature =
                        presentation->findFeature(context->catalog->keys[id]);
                    if (!feature || !presentation->atlases[*feature]) continue;
                    appendSymbol(
                        result, seen, *presentation, *feature,
                        *presentation->atlases[*feature],
                        {true, n.id, n.x, n.z, 16., 0., double(n.surfaceY)});
                }
            }
        }
    }
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    const bool sphere = world.isSphere();
    const SurfaceTopology topology =
        sphere ? SurfaceTopology::forSphere(world.width * WorldWrap::RegionSize)
               : SurfaceTopology::forTorus(world.wrap());
    if (cancelled && cancelled()) return result;
    for (size_t feature = 0; feature < presentation->atlases.size();
         ++feature) {
        const auto& atlas = presentation->atlases[feature];
        if (!atlas) continue;
        auto id = context->catalog->findFeature(presentation->keys[feature]);
        if (!id) continue;
        const auto& ref = context->catalog->references[*id];
        std::unordered_set<uint64_t> seen;
        for (int rz = 0; rz < world.height; ++rz) {
            if (cancelled && cancelled()) return result;
            for (int rx = 0; rx < world.width; ++rx) {
                const Region& region =
                    world.regions[size_t(rz) * world.width + size_t(rx)];
                if (!context->pool.contains(region.features, ref)) continue;
                PreviewCell cell;
                cell.features = region.features;
                cell.landHeightM = region.land_height_m;
                const auto slot = ref.operation;
                const auto owner = resolveOwner(
                    atlas->anchor, slot, rx, rz, cell.landHeightM, seed,
                    world.width, world.height, sphere, topology, context);
                appendSymbol(result, seen, *presentation, features::Id(feature),
                             *atlas, owner);
            }
        }
    }
    return result;
}

std::vector<FeatureSymbol> scanFeatureSymbols(
    const features::Catalog* presentation, const features::Context* context,
    uint32_t featureSeed, int regionsX, int regionsZ, bool sphere,
    WorldWrap wrap, const std::function<PreviewCell(int, int)>& cellAt,
    double x0, double z0, double x1, double z1, int marginRegions,
    const std::function<bool()>& cancelled) {
    std::vector<FeatureSymbol> result;
    if (!presentation || regionsX <= 0 || regionsZ <= 0 || !cellAt)
        return result;
    if (!context) return result;
    const SurfaceTopology topology =
        sphere ? SurfaceTopology::forSphere(regionsX * WorldWrap::RegionSize)
               : SurfaceTopology{};
    const int firstX = int(std::floor(x0)) - marginRegions;
    const int lastX = int(std::ceil(x1)) + marginRegions;
    const int firstZ = int(std::floor(z0)) - marginRegions;
    const int lastZ = int(std::ceil(z1)) + marginRegions;
    const auto canonicalX = [&](int raw) -> int {
        if (wrap.enabled()) return int(WorldWrap::mod(raw, regionsX));
        return raw < 0 || raw >= regionsX ? -1 : raw;
    };
    const auto canonicalZ = [&](int raw) -> int {
        if (wrap.wrapsZ()) return int(WorldWrap::mod(raw, regionsZ));
        return raw < 0 || raw >= regionsZ ? -1 : raw;
    };
    if (cancelled && cancelled()) return result;
    for (size_t feature = 0; feature < presentation->atlases.size();
         ++feature) {
        const auto& atlas = presentation->atlases[feature];
        if (!atlas) continue;
        auto id = context->catalog->findFeature(presentation->keys[feature]);
        if (!id) continue;
        const auto& ref = context->catalog->references[*id];
        std::unordered_set<uint64_t> seen;
        for (int rz = firstZ; rz <= lastZ; ++rz) {
            if (cancelled && cancelled()) return result;
            const int cz = canonicalZ(rz);
            if (cz < 0) continue;
            for (int rx = firstX; rx <= lastX; ++rx) {
                const int cx = canonicalX(rx);
                if (cx < 0) continue;
                const PreviewCell cell = cellAt(cx, cz);
                if (!context->pool.contains(cell.features, ref)) continue;
                const auto owner = resolveOwner(
                    atlas->anchor, ref.operation, cx, cz, cell.landHeightM,
                    featureSeed, regionsX, regionsZ, sphere, topology, context);
                appendSymbol(result, seen, *presentation, features::Id(feature),
                             *atlas, owner);
            }
        }
    }
    return result;
}

void Data::queryRivers(double x0, double z0, double x1, double z1,
                       double marginTiles,
                       std::vector<RiverSpanRef>& out) const {
    riverIndex.query(x0, z0, x1, z1, marginTiles, out);
    if (out.empty()) return;
    const double centerX = 0.5 * (x0 + x1);
    const double centerZ = 0.5 * (z0 + z1);
    const double expandedX0 = x0 - marginTiles;
    const double expandedX1 = x1 + marginTiles;
    const double expandedZ0 = z0 - marginTiles;
    const double expandedZ1 = z1 + marginTiles;
    out.erase(
        std::remove_if(
            out.begin(), out.end(),
            [&](const RiverSpanRef& ref) {
                if (ref.path >= rivers.size()) return true;
                const RiverPath& path = rivers[ref.path];
                if (size_t(ref.segment) + 1 >= path.points.size()) return true;
                const RiverPoint& a = path.points[ref.segment];
                const RiverPoint& b = path.points[ref.segment + 1];
                const double midX = 0.5 * (double(a.x) + double(b.x));
                const double midZ = 0.5 * (double(a.z) + double(b.z));
                const double shiftX =
                    spatialWrap.enabled()
                        ? spatialWrap.imageX(midX, centerX) - midX
                        : 0.0;
                const double shiftZ =
                    spatialWrap.wrapsZ()
                        ? spatialWrap.imageZ(midZ, centerZ) - midZ
                        : 0.0;
                const double minX = std::min(double(a.x), double(b.x)) + shiftX;
                const double maxX = std::max(double(a.x), double(b.x)) + shiftX;
                const double minZ = std::min(double(a.z), double(b.z)) + shiftZ;
                const double maxZ = std::max(double(a.z), double(b.z)) + shiftZ;
                return maxX < expandedX0 || minX > expandedX1 ||
                       maxZ < expandedZ0 || minZ > expandedZ1;
            }),
        out.end());
}

// Independent path joining for published reach spans. Joining boundary or
// river segments into continuous paths while preserving branches and endpoints
// was inspired by Choochoo's FantasyMapGenerator (Terrain/Terrain.cs, revision
// ddc5305); no upstream code is copied. See THIRD-PARTY-NOTICES.md.
std::vector<RiverPath> stitchRiverPathsFrom(
    const RiverSegmentSource& source, WorldWrap wrap, StitchStats* statsOut,
    const std::function<bool()>& cancelled) {
    anym::measure::ScopedPhase phase("Preview symbols/stitch rivers");
    StitchStats stats;
    std::vector<RiverPath> paths;
    if (!source) {
        if (statsOut) *statsOut = stats;
        return paths;
    }

    const int64_t countX =
        wrap.enabled() ? std::max<int64_t>(1, wrap.tiles / JoinBucketTiles) : 0;
    const int64_t countZ =
        wrap.wrapsZ() ? std::max<int64_t>(1, wrap.depth / JoinBucketTiles) : 0;
    const auto canonicalBucket = [](int64_t bucket, bool wraps, int64_t count) {
        return wraps ? WorldWrap::mod(bucket, count) : bucket;
    };
    const auto bucketIndex = [](double value) {
        return int64_t(std::floor(value / double(JoinBucketTiles)));
    };

    std::unordered_map<uint64_t, std::vector<JoinEndpoint>> open;
    open.reserve(1024);

    const auto removeEndpoint = [&](uint32_t pathIndex) {
        if (paths[pathIndex].points.empty()) return;
        const RiverPoint& point = paths[pathIndex].points.back();
        int64_t bx =
            canonicalBucket(bucketIndex(point.x), wrap.enabled(), countX);
        int64_t bz =
            canonicalBucket(bucketIndex(point.z), wrap.wrapsZ(), countZ);
        auto found = open.find(bucketKey(bx, bz));
        if (found == open.end()) return;
        auto& entries = found->second;
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [pathIndex](const JoinEndpoint& entry) {
                                         return entry.path == pathIndex;
                                     }),
                      entries.end());
        if (entries.empty()) open.erase(found);
    };

    const auto insertEndpoint = [&](uint32_t pathIndex) {
        if (paths[pathIndex].points.empty()) return;
        const RiverPoint& point = paths[pathIndex].points.back();
        int64_t bx =
            canonicalBucket(bucketIndex(point.x), wrap.enabled(), countX);
        int64_t bz =
            canonicalBucket(bucketIndex(point.z), wrap.wrapsZ(), countZ);
        open[bucketKey(bx, bz)].push_back(
            {pathIndex, double(point.x), double(point.z)});
    };

    const auto findTarget = [&](uint32_t reach, double x,
                                double z) -> uint32_t {
        int64_t bx = canonicalBucket(bucketIndex(x), wrap.enabled(), countX);
        int64_t bz = canonicalBucket(bucketIndex(z), wrap.wrapsZ(), countZ);
        uint32_t bestPath = std::numeric_limits<uint32_t>::max();
        double bestDistance = JoinDistance;
        for (int dz = -1; dz <= 1; ++dz) {
            const int64_t cz = canonicalBucket(bz + dz, wrap.wrapsZ(), countZ);
            for (int dx = -1; dx <= 1; ++dx) {
                const int64_t cx =
                    canonicalBucket(bx + dx, wrap.enabled(), countX);
                const auto found = open.find(bucketKey(cx, cz));
                if (found == open.end()) continue;
                ++stats.bucketProbes;
                for (const JoinEndpoint& entry : found->second) {
                    const RiverPath& path = paths[entry.path];
                    if (path.reach != reach || path.points.empty()) continue;
                    // A bucket can briefly hold an endpoint that was already
                    // extended; validate against the live polyline.
                    if (!samePoint(path.points.back(), entry.x, entry.z))
                        continue;
                    ++stats.endpointComparisons;
                    const double deltaX =
                        wrap.enabled() ? wrap.deltaX(x, entry.x) : x - entry.x;
                    const double deltaZ =
                        wrap.wrapsZ() ? wrap.deltaZ(z, entry.z) : z - entry.z;
                    const double distance = std::hypot(deltaX, deltaZ);
                    if (distance < bestDistance ||
                        (distance == bestDistance && entry.path < bestPath)) {
                        bestDistance = distance;
                        bestPath = entry.path;
                    }
                }
            }
        }
        return bestPath;
    };

    const auto process = [&](const RiverSegmentInput& segment) {
        if (segment.reach == 0) return;
        if (cancelled && cancelled()) throw StitchCancelled{};
        ++stats.spans;
        const double fromX = segment.fromX;
        const double fromZ = segment.fromZ;

        uint32_t target = findTarget(segment.reach, fromX, fromZ);
        if (target == std::numeric_limits<uint32_t>::max()) {
            RiverPath path;
            path.reach = segment.reach;
            path.points.push_back(
                {float(fromX), float(fromZ), segment.radius0 * 2.0f});
            paths.push_back(std::move(path));
            target = uint32_t(paths.size() - 1);
        } else {
            removeEndpoint(target);
        }

        // Project this span's start onto the unwrapped polyline. A gap of a
        // fraction of a tile after rounding becomes a short bridge; a seam
        // copy of the same point adds nothing.
        RiverPoint& last = paths[target].points.back();
        const double startDeltaX = wrap.enabled()
                                       ? wrap.deltaX(fromX, double(last.x))
                                       : fromX - double(last.x);
        const double startDeltaZ = wrap.wrapsZ()
                                       ? wrap.deltaZ(fromZ, double(last.z))
                                       : fromZ - double(last.z);
        const double startX = double(last.x) + startDeltaX;
        const double startZ = double(last.z) + startDeltaZ;
        if (std::hypot(startDeltaX, startDeltaZ) > 1e-3)
            paths[target].points.push_back(
                {float(startX), float(startZ), segment.radius0 * 2.0f});

        const double dx =
            wrap.enabled()
                ? wrap.deltaX(double(segment.toX), double(segment.fromX))
                : double(segment.toX) - double(segment.fromX);
        const double dz =
            wrap.wrapsZ()
                ? wrap.deltaZ(double(segment.toZ), double(segment.fromZ))
                : double(segment.toZ) - double(segment.fromZ);
        const double x = startX + dx;
        const double z = startZ + dz;
        if (!samePoint(paths[target].points.back(), x, z))
            paths[target].points.push_back(
                {float(x), float(z), segment.radius1 * 2.0f});
        insertEndpoint(target);
    };

    try {
        source(process);
    } catch (const StitchCancelled&) {
        // The owner discards a cancelled atlas; return what is coherent.
    }

    stats.paths = paths.size();
    phase.addWork(stats.endpointComparisons);
    anym::measure::count("river stitch endpoint comparisons",
                         stats.endpointComparisons);
    anym::measure::count("river stitch bucket probes", stats.bucketProbes);
    anym::measure::count("river stitch spans", stats.spans);
    anym::measure::count("river stitch paths", paths.size());
    if (statsOut) *statsOut = stats;
    return paths;
}

std::vector<RiverPath> stitchRiverPaths(
    std::span<const RiverSegmentInput> segments, WorldWrap wrap,
    StitchStats* stats) {
    RiverSegmentSource source = [segments](const RiverSegmentSink& sink) {
        for (const RiverSegmentInput& segment : segments) sink(segment);
    };
    return stitchRiverPathsFrom(source, wrap, stats);
}

double riverWidthPixels(float widthTiles, double pixelsPerRegion) {
    return double(widthTiles) * pixelsPerRegion / double(WorldWrap::RegionSize);
}

double riverCoverage(double widthPixels) {
    // Below the cutoff a reach is smaller than a stable subpixel stroke; near
    // one pixel it fades in, and from about 1.25 pixels it is solid.
    constexpr double Minimum = 0.35;
    constexpr double Full = 1.25;
    if (!(widthPixels > Minimum)) return 0.0;
    return std::clamp((widthPixels - Minimum) / (Full - Minimum), 0.0, 1.0);
}

}  // namespace preview_symbols
