#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

#include "world/world_wrap.hpp"

// World-anchored decorations for the world-creation atlas.
//
// The rasterizer owns the projection and the palette; this header only names
// the geometry it can draw. Everything here is in world units (tiles), so a
// resize reprojects the same anchors instead of moving them.
namespace preview_symbols {

// One sampled point of a reach centreline. `width` is the full wetted width
// in tiles, not a radius.
struct RiverPoint {
    float x = 0.0f;
    float z = 0.0f;
    float width = 0.0f;
};

struct RiverPath {
    std::vector<RiverPoint> points;
    uint32_t reach = 0;
};

// One major piece of a landmark's wood, in metres from the anchor. `y` is up;
// the map projection decides whether it draws from above or at an angle.
struct LandmarkLimb {
    float ax = 0.0f, ay = 0.0f, az = 0.0f;
    float bx = 0.0f, by = 0.0f, bz = 0.0f;
    float ar = 0.0f, br = 0.0f;  // radius at each end
};

// One merged foliage mass for the atlas silhouette.
struct LandmarkCrown {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float radius = 0.0f;
};

// A species-representative reduced projection of a massive tree: the real
// major limbs and foliage masses, without voxelizing the tree. One shape is
// shared by every landmark with the same species, variant and rotation.
struct LandmarkShape {
    std::vector<LandmarkLimb> limbs;
    // Merged canopy masses for the atlas silhouette. The closer maps omit
    // them: leaves are not walkable blocks and would hide the ground below.
    std::vector<LandmarkCrown> crowns;
    float radius = 0.0f;  // widest crown/wood horizontal extent
    float height = 0.0f;
    float trunkRadius = 0.0f;

    bool valid() const { return !crowns.empty() || !limbs.empty(); }
    size_t bytes() const;
};

// A massive tree. The anchor, crown radius and height are in world tiles.
// `shape` indexes Data::landmarkShapes; `identity` is the stable site hash
// that chose the shape, variant and orientation. Marks without a shape keep
// the older generic symbol.
struct LandmarkTree {
    double x = 0.0;
    double z = 0.0;
    float radius = 0.0f;
    uint8_t species = 0;
    float height = 0.0f;
    uint32_t shape = static_cast<uint32_t>(-1);
    uint32_t identity = 0;
    uint8_t rotation = 0;
    uint8_t variant = 0;
};

// One ordinary tree at the start site, using the same generated anchor, age
// and crown as the far billboards of world entry. `radius` is the current
// initial-day crown radius in tiles; the rasterizer draws it overhead.
struct TreeMark {
    double x = 0.0;
    double z = 0.0;
    float radius = 0.0f;
    bool conifer = false;
    uint8_t species = 0;
    float height = 0.0f;
};

// One published hydrology span, copied out of the generator for preview use.
struct RiverSegmentInput {
    int fromX = 0;
    int fromZ = 0;
    int toX = 0;
    int toZ = 0;
    float radius0 = 0.0f;
    float radius1 = 0.0f;
    uint32_t reach = 0;
};

// A segment of a published river polyline: the span between `paths[path]`
// points `segment` and `segment + 1`.
struct RiverSpanRef {
    uint32_t path = 0;
    uint32_t segment = 0;

    bool operator==(const RiverSpanRef& other) const {
        return path == other.path && segment == other.segment;
    }
};

// Canonical region buckets over completed river polylines. Close views query
// the visible window plus a stroke margin instead of walking every reach in
// the world. Bucket coordinates are canonical, so a wrapped world and a
// polyline unwrapped across the seam resolve to the same cells.
class RiverIndex {
   public:
    void build(const std::vector<RiverPath>& paths, WorldWrap wrap,
               const std::function<bool()>& cancelled = {});
    void query(double x0, double z0, double x1, double z1, double marginTiles,
               std::vector<RiverSpanRef>& out) const;
    bool valid() const { return valid_; }
    size_t bytes() const;

   private:
    struct Bucket {
        std::vector<RiverSpanRef> spans;
    };

    bool valid_ = false;
    WorldWrap wrap_{};
    std::unordered_map<uint64_t, Bucket> buckets_;
};

// Landmark crowns indexed by their world anchor. A query expands by the
// widest crown so a tree rooted outside the view can still reach into it.
class LandmarkIndex {
   public:
    void build(const std::vector<LandmarkTree>& marks, WorldWrap wrap);
    void query(double x0, double z0, double x1, double z1,
               std::vector<uint32_t>& out) const;
    bool valid() const { return valid_; }
    size_t bytes() const;

   private:
    struct Entry {
        uint32_t mark = 0;
        double x = 0.0;
        double z = 0.0;
        float radius = 0.0f;
    };

    bool valid_ = false;
    WorldWrap wrap_{};
    double maxRadius_ = 0.0;
    std::unordered_map<uint64_t, std::vector<Entry>> buckets_;
};

struct Data {
    std::vector<RiverPath> rivers;
    std::vector<LandmarkTree> landmarkTrees;
    std::vector<LandmarkShape> landmarkShapes;
    std::vector<TreeMark> trees;

    // Built once for the finished world's geometry and read by closer views.
    // Locally assembled Data (the start site) leaves them empty and draws its
    // already-small collections directly.
    RiverIndex riverIndex;
    LandmarkIndex landmarkIndex;
    WorldWrap spatialWrap{};

    // Exact segment filter over the bucket candidates: a bucket can hold a
    // seam copy or a neighbour outside the requested window, so this removes
    // refs whose nearest wrapped segment does not intersect the window plus
    // `marginTiles`.
    void queryRivers(double x0, double z0, double x1, double z1,
                     double marginTiles, std::vector<RiverSpanRef>& out) const;

    void buildSpatialIndex(WorldWrap wrap,
                           const std::function<bool()>& cancelled = {}) {
        spatialWrap = wrap;
        riverIndex.build(rivers, wrap, cancelled);
        if (cancelled && cancelled()) return;
        landmarkIndex.build(landmarkTrees, wrap);
    }
};

// Optional diagnostics for the join pass. `endpointComparisons` counts
// distance evaluations against open path ends, not every accumulated path.
struct StitchStats {
    uint64_t spans = 0;
    uint64_t paths = 0;
    uint64_t endpointComparisons = 0;
    uint64_t bucketProbes = 0;
};

// Pull spans from a source without materialising an input vector. The source
// calls the supplied sink once for every span in publication order.
using RiverSegmentSink = std::function<void(const RiverSegmentInput&)>;
using RiverSegmentSource = std::function<void(const RiverSegmentSink&)>;

// Stitch spans into continuous polylines. Consecutive spans of one reach join
// by their nearest wrapped image, and separate branches (delta distributaries)
// stay separate paths. Open endpoints are indexed in canonical buckets that
// cover the join tolerance, so adding an unrelated reach does not rescan every
// accumulated path.
std::vector<RiverPath> stitchRiverPaths(
    std::span<const RiverSegmentInput> segments, WorldWrap wrap,
    StitchStats* stats = nullptr);

std::vector<RiverPath> stitchRiverPathsFrom(
    const RiverSegmentSource& source, WorldWrap wrap,
    StitchStats* stats = nullptr, const std::function<bool()>& cancelled = {});

// Projected width of a reach: width in tiles times atlas pixels per region,
// divided by 128 tiles per region.
double riverWidthPixels(float widthTiles, double pixelsPerRegion);
// Fade a projected reach in near one pixel and omit it below the tuned cutoff.
double riverCoverage(double widthPixels);

}  // namespace preview_symbols
