#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "world/generation/region.hpp"
#include "world/hydrology/water_surface.hpp"
#include "world/topology/surface_field.hpp"
#include "world/topology/surface_topology.hpp"

namespace features {
struct LandformProgram;
}
struct TerrainNeighborhood;
class TerrainSampler;
class World;

// Shared deterministic landmark layout. Each landmark family derives its
// owners from canonical region coordinates, the world feature seed and a
// family salt. Owners are looked up in the captured halo, distances use the
// nearest wrapped image, and overlaps resolve by stable owner key.
namespace landforms {
// Read-only inspection of reconstructed owners by the Gate A exporter.
struct FeatureGeometryProbe;

// One owner in the middle of a 3x3 region square. All dimensions are
// measured in tiles, relative to the owner's canonical centre.
inline constexpr int GlacierMaxRise = 30;
struct Glacier {
    enum class Shape { Mound, Ridge };
    Shape shape;
    double centerX, centerZ;
    double extent, halfWidth;
    double dirX, dirZ, bend;
    int rise;
    bool pointed;
    uint32_t seed;

    int heightAt(double x, double z) const;
};

Glacier glacierAt(int rx, int rz, uint32_t featureSeed,
                  const features::Context* context = nullptr);
void selectGlaciers(World& world,
                    const std::function<bool()>& shouldCancel = {});

inline constexpr const char* BasaltBlockName = "blocks.basalt";
inline constexpr const char* VolcanicVentBlockName = "blocks.volcanic_vent";
// Volcano sites are grouped into provinces of this many regions per side.
inline constexpr int VolcanoProvinceSize = 6;

enum class VolcanoSize { Low, Medium, High };

// True when this region's province is an active volcano cluster.
bool volcanoProvinceActive(int regionX, int regionZ, uint32_t featureSeed,
                           const features::Context* context = nullptr);
// Cluster cores are high; their outer sites are medium or low. A background
// site outside a province gets a random size class.
VolcanoSize volcanoSizeAt(int regionX, int regionZ, uint32_t featureSeed,
                          const features::Context* context = nullptr);

// Canonical volcano selection roll for the sphere feature pass. It uses the
// shared province layout and a stable per-region hash, so a footprint that
// crosses an atlas seam resolves to the same owner key and size from either
// image. A Torus keeps its row-major random stream and does not call this.
bool volcanoSiteSelected(int64_t regionX, int64_t regionZ, uint32_t featureSeed,
                         const features::Context* context = nullptr);

// A point sample of the active landmark family.
struct VolcanoSample {
    bool present = false;
    bool crater = false;      // inside the summit rim
    bool vent = false;        // inside the vent radius
    bool ventCenter = false;  // the single vent-bed column
    int baseY = 0;            // surrounding macro surface
    int floorY = -1;          // crater floor at this point
    int rimY = -1;            // highest rim surface
    int lavaTopY = -1;        // highest lava tile, -1 when dry
    uint8_t basaltBlock = 0;  // bare rock id on steep slopes
    uint8_t ventBlock = 0;    // thermal vent block id
    uint64_t owner = 0;
};

struct VolcanoOwner {
    uint64_t key = 0;
    Vec2u region{};
    double centerX = 0;
    double centerZ = 0;
    double outerRadius = 0;
    double rimInner = 0;
    double rimOuter = 0;
    double ventRadius = 0;
    int baseY = 0;
    int peakY = 0;
    int bedY = 0;
    int lavaY = -1;
    uint8_t basaltBlock = 0;
    uint8_t ventBlock = 0;
};

// Deterministic centre, extent and summit form for a region that already
// carries FeatureMask::VOLCANO. Shared by terrain shaping, column sampling and
// the map preview, so an atlas cone sits on the generated edifice. `baseY` is
// the region's land height in metres.
bool volcanoOwnerForCell(int regionX, int regionZ, int baseY,
                         uint32_t featureSeed, VolcanoOwner& out,
                         const features::Context* context = nullptr);

class VolcanoField {
    friend struct FeatureGeometryProbe;

   public:
    void build(const TerrainNeighborhood& data);
    bool any() const { return count_ > 0; }
    VolcanoSample at(double x, double z) const;
    // Shapes a terrain height with the nearest owner's cone and summit bowl.
    double shape(double x, double z, double terrain) const;
    // Conservative top bound inside a footprint, for slab/cull decisions.
    int ceilingAt(double x, double z) const;
    // Wetlands, ponds and crater water are excluded from the summit block.
    bool dryAt(double x, double z) const;
    bool summitIntersects(double x, double z, double radius) const;

   private:
    static constexpr int MaxOwners = 9;
    const VolcanoOwner* nearest(double x, double z, double* distance) const;
    double flankPower_ = 2.2;
    bool fillBowl = false;
    std::array<VolcanoOwner, MaxOwners> owners_{};
    int count_ = 0;
    int periodX_ = 0;
    int periodZ_ = 0;
    // Shape-aware seam kernel for later landmark queries. Torus delegates to
    // the existing WorldWrap periods; sphere uses the joint parity rule.
    SurfaceTopology topology_{};
};

// Ravines are narrow dents, not lifted region edges. One candidate occupies a
// six-region square; an active strip crosses two to five of its regions in one
// row, with a gently curved centreline. The path stays inside that row, so a
// captured halo can recover its owner from any member region. The depth is
// measured below the local ground, which keeps it constant while the strip
// descends from upland to a plains mouth.
inline constexpr int RavineCellRegions = 6;
inline constexpr double RavineCellChance = .22;
inline constexpr double RavineDepth = 20.0;
// A selector packs axis, direction, region count, in-cell offset and row.
// Codes above the range are inactive. Every member region stores the chosen
// code, so the sampler recovers the strip from its own halo.
inline constexpr uint16_t RavineSelectorMax = 1024;
// Deterministic salt that picks among the eligible layouts of one active cell.
inline constexpr uint32_t RavineSelectSalt = 0x52415653u;  // "RAVS"

struct RavineStrip {
    bool active = false;
    uint64_t key = 0;
    uint16_t selector = 0;
    // Axis 0 = X, 1 = Z. The direction is the high-to-low travel direction.
    int axis = 0;
    int cellX = 0;
    int cellZ = 0;
    int startRegionX = 0;
    int startRegionZ = 0;
    int endRegionX = 0;
    int endRegionZ = 0;
    int regionCount = 0;
    double startX = 0;
    double startZ = 0;
    double dirX = 1;
    double dirZ = 0;
    double length = 0;
    double curveAmplitude = 0;
    double curvePhase = 0;
    double floorHalfWidth = 0;
    double wallWidth = 0;
    double rimHalfWidth = 0;
    double headFade = 0;
    double mouthFade = 0;
    uint32_t seed = 0;
    // True when the canonical region belongs to this strip's one-region row.
    bool containsRegion(int64_t regionX, int64_t regionZ) const;
};

// A cell's deterministic ravine candidate. Terrain eligibility is decided by
// the caller. The cell must fit completely inside the world, like the other
// clustered landmarks.
RavineStrip ravineStripAtCellStart(int cellStartX, int cellStartZ,
                                   uint32_t featureSeed, int widthRegions,
                                   int heightRegions, uint16_t selector,
                                   const features::Context* context = nullptr);
// Recover the same candidate from any member region. Returns an inactive strip
// for regions outside the candidate row.
RavineStrip ravineStripForRegion(int64_t regionX, int64_t regionZ,
                                 uint32_t featureSeed, int widthRegions,
                                 int heightRegions, uint16_t selector,
                                 const features::Context* context = nullptr);

// Canonical sphere ravine cell. Cells are anchored at canonical multiples of
// RavineCellRegions; the final cell on each axis is clipped to the atlas, so
// every canonical region belongs to exactly one cell. A strip lies inside its
// cell's one-region row, and its continuous dent may still be viewed through
// a signed seam image; the sampler resolves that through SurfaceTopology. The
// owner key and seed use the canonical cell anchor, so both aliases of a
// clipped edge cell reconstruct the same strip.
RavineStrip ravineStripAtCanonicalCell(
    int64_t cellStartX, int64_t cellStartZ, uint32_t featureSeed, int cellSizeX,
    int cellSizeZ, uint16_t selector,
    const features::Context* context = nullptr);
// Recover the canonical sphere candidate from any member region. The atlas
// width and height select the clipped final cell; a region outside the atlas
// returns an inactive strip.
RavineStrip sphereRavineStripForRegion(
    int64_t regionX, int64_t regionZ, uint32_t featureSeed, int widthRegions,
    int heightRegions, uint16_t selector,
    const features::Context* context = nullptr);

// Shared ravine eligibility. A member must be dry continental upland with no
// river, lake, wetland or lifted landmark. The strip must start on
// higher ground, end lower and keep every member eligible. Both world shapes
// call these so the conflict rules cannot drift.
bool ravineRegionEligible(const Region& region);
bool ravineStripEligible(const World& world, const RavineStrip& strip);

// Deterministically select at most one bounded ravine line per ravine cell.
// Torus keeps the original full-cell lattice and selection order; a sphere
// uses canonical clipped cells. Every member region stores the same selector.
void selectRavines(World& world,
                   const std::function<bool()>& shouldCancel = {});

// Shapes the ravine on top of the base landform. The field is built from the
// flagged member regions in the captured halo, so every member can reconstruct
// the one owner.
class RavineField {
    friend struct FeatureGeometryProbe;

   public:
    void build(const TerrainNeighborhood& data);
    bool any() const { return !strips_.empty(); }
    // True inside the outer rim of a strip.
    bool inside(double x, double z) const;
    bool intersects(double x, double z, double radius) const;
    // Returns the original terrain outside the strip and a dented surface
    // inside it. The head and mouth fade the depth to zero at grade.
    double shape(double x, double z, double terrain) const;

   private:
    struct Hit {
        const RavineStrip* strip = nullptr;
        double along = 0;
        double distance = 0;
    };
    bool hit(const RavineStrip& strip, double x, double z, Hit& out) const;
    // One image of the strip evaluated in the caller's signed chart.
    bool hitFrame(const RavineStrip& strip, double dx, double dz, double dirX,
                  double dirZ, Hit& out) const;
    double depth_ = RavineDepth;
    std::vector<RavineStrip> strips_;
    int periodX_ = 0;
    int periodZ_ = 0;
    SurfaceTopology topology_{};
};

// Landmark water bodies live above the generated basin and reach IDs and
// below the runtime edited-body range (0x80000000+). Each flagged region can
// own a handful of pockets, so an index times four leaves room without
// touching ids already persisted by older worlds.
inline constexpr uint32_t LandmarkBodyBase = 0x40000000u;
inline constexpr const char* SaltCrustBlockName = "blocks.salt_crust";
inline constexpr const char* PermafrostBlockName = "blocks.permafrost";

// The bounded surface families shipped after the volcano. A region carries
// one dominant family; wetlands win over a dry landform, then the remaining
// landforms resolve by the order below.
enum class LandmarkKind : uint8_t {
    Oasis,
    Swamp,
    Marsh,
    Plateau,
    Crater,
    Badlands,
    SaltFlats,
    Permafrost,
};

// Deterministic centre and maximum reach of an owner's footprint. World
// feature selection and terrain shaping both use it, so two nearby plateaus or
// craters can be rejected before they overlap.
struct LandmarkFootprint {
    double centerX = 0;
    double centerZ = 0;
    double radius = 0;
};

LandmarkFootprint landmarkFootprint(LandmarkKind kind, int64_t regionX,
                                    int64_t regionZ, uint32_t featureSeed,
                                    int generatorVersion,
                                    const features::Context* context = nullptr);

struct LandmarkPocket {
    double x = 0;
    double z = 0;
    double radius = 0;
    int bedY = -1;
    int levelY = -1;
    uint32_t body = 0;
};

// Badlands and salt flats are regional landmarks, not per-region specks.
// Each family partitions the region grid into cells and at most one cluster
// may own a cell. The cluster is contained in its cell, so membership and
// shaping need only the region coordinate and the feature seed. Salt flats
// use a five-region cell; badlands may fill up to a twenty-region square.
inline constexpr int SaltFlatsCellRegions = 5;
inline constexpr int BadlandsCellRegions = 20;
inline constexpr double SaltFlatsChance = .05;

enum class ClusterFamily : uint8_t { Badlands, SaltFlats };

struct LandformCluster {
    bool active = false;
    ClusterFamily family = ClusterFamily::Badlands;
    int64_t referenceRegionX = 0;
    int64_t referenceRegionZ = 0;
    int cellStartX = 0;
    int cellStartZ = 0;
    // Torus keeps the original square cell size. A sphere clips the final
    // partial cell at the atlas edge, so the owned extents are kept separately.
    int cellSize = 0;
    int cellSizeX = 0;
    int cellSizeZ = 0;
    double centerX = 0;  // tiles; canonical atlas point on a sphere
    double centerZ = 0;
    double radiusX = 0;  // half extent in tiles
    double radiusZ = 0;
    double exponent = 2;    // superellipse shape: 2 = ellipse, higher = boxier
    double maxLift = 0;     // badlands summit rise in metres
    double edgeFade = .22;  // fraction of the radius used by the outer fade
    uint32_t seed = 0;
    // Sphere geometry resolves the nearest required image through the joint
    // parity rule. A Torus keeps the original independent X/Z periods.
    SurfaceTopology topology{};
    // Zero at the centre, one at the nominal edge. The noisy warp makes the
    // footprint ragged instead of a drawn ellipse. Period arguments use the
    // same wrapped distance as the terrain field; a sphere ignores them and
    // resolves its nearest image through `topology`.
    double distanceAt(double x, double z, int periodX, int periodZ) const;
    double weightAt(double x, double z, int periodX, int periodZ) const;
    // True when a region belongs to this cluster's cell.
    bool containsCellRegion(int64_t regionX, int64_t regionZ) const;
    // True when a region centre is close enough to the footprint that the
    // whole region square must be flagged. A small margin keeps every shaped
    // column inside a region whose owner exists.
    bool coversRegionCenter(int64_t regionX, int64_t regionZ) const;
    // Clusters are never split by the world seam: a province must fit fully
    // inside the canonical region grid. A negative height skips the depth
    // check for callers that only need a region-local ceiling.
    bool fitsWorld(int widthRegions, int heightRegions) const;
    // Sphere fit rule: the footprint must stay inside half the atlas on each
    // axis so its nearest required image is unambiguous.
    bool fitsSphere(int widthRegions, int heightRegions) const;
    // Distance from a sample to the nearest edge of the owner's cell, in
    // tiles. A sphere resolves the sample in the canonical atlas and measures
    // the arc inside the clipped cell, so the badlands cell fade continues
    // across a signed seam image.
    double cellEdgeDistance(double x, double z) const;
};

// The single candidate cluster owning a region's cell, if its activation
// roll passed. Terrain eligibility is decided by the caller. A sphere uses
// the canonical clipped cell and the seam kernel, so both atlas images of a
// region reconstruct the same owner.
LandformCluster clusterAt(ClusterFamily family, int64_t regionX,
                          int64_t regionZ, uint32_t featureSeed,
                          const features::Context* context = nullptr);
LandformCluster clusterAtSphere(ClusterFamily family, int64_t regionX,
                                int64_t regionZ, uint32_t featureSeed,
                                const SurfaceTopology& topology,
                                const features::Context* context = nullptr);

namespace wetland_cluster {
// Wetlands are rare, coherent provinces rather than every wet shoreline. A
// small number of candidate centres each own a ten-region bowl; `Minimum` is
// where the tile mosaic fades to nothing, so the province never shows a
// region rectangle.
constexpr double Minimum = 0.05;
constexpr double SwampCore = 0.60;
struct Cluster {
    bool active = false;
    double centerX = 0;
    double centerZ = 0;
    double radius = 0;
    double strength = 0;
};
// Nearest active province centre at a point, derived from the region-sized
// candidate lattice and the feature seed.
Cluster clusterAt(int64_t x, int64_t z, uint32_t featureSeed, int periodX,
                  int periodZ);
Cluster clusterAt(double x, double z, uint32_t featureSeed,
                  const SurfaceTopology& topology);
// Smooth 0..1 strength of a stored cluster at a tile.
double weightAt(const Cluster& cluster, double x, double z, int periodX,
                int periodZ);
}  // namespace wetland_cluster

struct LandmarkOwner {
    uint64_t key = 0;
    Vec2u region{};
    LandmarkKind kind = LandmarkKind::Plateau;
    double centerX = 0;
    double centerZ = 0;
    double radius = 0;
    int baseY = 0;
    int rimY = 0;
    int floorY = 0;
    uint32_t seed = 0;
    // Lowest ground sampled for a wetland's local water table.
    int wetlandBase = 0;
    // Wetland province at the region centre. An inactive cluster means the
    // region was flagged explicitly (a fixture or an older world) and keeps
    // full mosaic strength; generated provinces fade toward their edge.
    wetland_cluster::Cluster cluster{};
    // Swamp/marsh sides that continue into another wetland region. Those
    // sides skip the outer fade so the mosaic joins across the border.
    uint8_t wetlandNeighbors = 0;
    // Badlands and salt flats selected as part of a clustered landmark.
    // Empty for older worlds and explicit single-region fixtures, which keep
    // the former per-region footprint and profile.
    LandformCluster clusterShape{};
    bool depressionSalt = false;
    std::array<LandmarkPocket, 3> pockets{};
    int pocketCount = 0;
};

// One 3x3-region cliff cell. The canonical region containing a point selects
// the cell; the cell never overlaps its neighbours. Edge cells are clipped to
// the world instead of wrapping, so every canonical region belongs to exactly
// one cell. A ridge in a clipped edge cell can still reach an atlas seam; the
// sampler reconstructs its rotated signed image through SurfaceTopology.
struct CliffCell {
    int startX = 0, startZ = 0;
    int endX = 0, endZ = 0;
    int centerX = 0, centerZ = 0;
    bool valid() const { return endX > startX && endZ > startZ; }
};
CliffCell cliffCellAt(int regionX, int regionZ, int width, int height);

// One cliff landmark per 3x3-region cell. The roll is a stable hash of the
// canonical cell anchor, so both atlas images of a seam-crossing cell agree.
inline constexpr double CliffCellChance = .010;
bool cliffSiteSelected(int64_t cellStartX, int64_t cellStartZ,
                       uint32_t featureSeed,
                       const features::Context* context = nullptr);

// A point sample of the bounded landform family.
struct LandmarkSample {
    bool present = false;
    bool bank = false;    // moist oasis bank around the pocket
    bool salt = false;    // exposed salt crust on dry ground
    bool frozen = false;  // persistent frozen soil horizon
    bool pocket = false;  // wet pocket column
    LandmarkKind kind = LandmarkKind::Plateau;
    uint64_t owner = 0;
    double weight = 0;
    double distance = 0;
    double radius = 0;
    int baseY = 0;
    int bedY = -1;
    int waterY = -1;
    double pocketRadius = 0;
    uint32_t body = 0;
};

// Derives one bounded site per flagged region and shapes it over the base
// landform. The same owner data feeds terrain samples and the hydrology
// owner, so detailed chunks, distant patches, unloaded queries and the
// reservoir ledger share one footprint and level.
class LandmarkField {
    std::shared_ptr<const features::LandformProgram> program_;
    friend struct FeatureGeometryProbe;

   public:
    void build(const TerrainNeighborhood& data);
    // World-owner variant for hydrology. It keeps only families with a
    // water pocket, so the global surface families cost no hydrology memory.
    void buildWater(const World& world);
    bool any() const { return !owners_.empty(); }
    LandmarkSample at(double x, double z) const;
    // Shapes a base height. Called before hydrology carving so rivers follow
    // the final benches, hollows and rims. `suppressWetland` leaves a
    // swamp/marsh scrape out of a river's wet bank; `base` lets a pool cell
    // verify that all four banks stand at its water top.
    double shape(double x, double z, double terrain,
                 bool suppressWetland = false,
                 const TerrainSampler* base = nullptr) const;
    // Water of a deterministic pocket at a column, if the ground is below
    // its level. Sphere wetland banks read the uncarved base field, so this
    // can also run while hydrology surveys standing footprints.
    // `suppressWetland` leaves swamp/marsh water out of a river's wet bank;
    // the reach owns those cells.
    WaterSurface waterAt(double x, double z, int groundY,
                         bool suppressWetland = false) const;
    // Distant sampling needs the actual bed at a wetland pocket to decide
    // whether water can occupy the column.
    bool needsLocalGround(double x, double z) const;
    // Region-wide ceiling used by slabs, chunk culling and distant water.
    int regionCeiling(int regionX, int regionZ) const;
    int ceilingAt(double x, double z) const;
    const LandmarkPocket* pocket(uint32_t body) const;
    // Owner that carries a body, or null. The canonical region in the owner
    // lets the reservoir ledger rebuild a wetland's storage from its mosaic.
    const LandmarkOwner* ownerForBody(uint32_t body) const;
    // True for the former generator-38 swamp/marsh body id. Current wetland
    // water is plain tiles; this only identifies old reservoir records.
    bool shallowWetlandBody(uint32_t body) const;
    bool connectedAt(uint32_t body, int x, int z, int level) const;
    bool mayContainBody(uint32_t body, int x0, int z0, int x1, int z1,
                        int width) const;

   private:
    const LandmarkOwner* nearest(double x, double z, double* distance) const;
    // Signed chart distance to a canonical owner centre. A sphere resolves
    // the required owner image through the joint parity rule; a Torus keeps
    // the existing independent X/Z wrap.
    double ownerDistanceAt(double x, double z, double ownerX,
                           double ownerZ) const;
    // Seam-safe small-scale noise for a landmark profile. Torus delegates to
    // the original periodic SoilGenerator field; sphere uses the shared unit
    // direction so a profile is C0 across every atlas seam.
    double landmarkNoise(double x, double z, int scale, uint32_t seed) const;
    // Region owner for the region containing a point. Swamp and marsh apply
    // one pattern across their whole region, not a circle around the centre.
    const LandmarkOwner* regionOwner(int64_t x, int64_t z) const;
    // Irregular pocket edge shared by terrain shaping, the water query and
    // the bank marker, so the shoreline reads as one place.
    bool containsRegionSquare(const LandmarkOwner& owner, double x,
                              double z) const;
    WaterSurface sphereWetlandWater(const LandmarkOwner& owner, double x,
                                    double z, int* bed = nullptr) const;
    double pocketDistance(const LandmarkPocket& pocket, double x,
                          double z) const;
    // One-metre wetland tile mosaic. The same field shapes the scrape and
    // decides where its local water sits, so a pool's surface follows the
    // surrounding ground instead of a region-wide plane. Returns 0 for dry
    // ground, otherwise the pool depth in metres (deeper toward a cluster
    // core, shallower toward its edge).
    int wetlandPoolDepth(const LandmarkOwner& owner, double x, double z) const;
    // Local terrain datum and water bed for one owner. Wetland pools sit in
    // the lowest part of their own site instead of on the region's macro
    // height, so a marsh can no longer float above its surroundings.
    void refineOwner(LandmarkOwner& owner,
                     const std::function<double(double, double)>& baseAt) const;
    // Owner influence with a noisy edge for salt pans.
    double shapeWeight(const LandmarkOwner& owner, double x, double z,
                       double distance) const;
    // Smooth proximity to water from the captured region grid. Badlands lift
    // and erosion fade into shorelines instead of ending in a cliff at a
    // region border; the grid is bilinear so the fade crosses borders.
    double shoreFadeAt(double x, double z) const;
    std::vector<LandmarkOwner> owners_;
    std::array<int, 25> waterDistance_{};
    int64_t gridCenterX_ = 0;
    int64_t gridCenterZ_ = 0;
    bool hasWaterDistance_ = false;
    // Global hydrology field: owner index by canonical region. Halo fields
    // keep this empty and scan their handful of owners instead.
    std::vector<int32_t> regionOwners_;
    int width_ = 0;
    int height_ = 0;
    int periodX_ = 0;
    int periodZ_ = 0;
    uint32_t featureSeed_ = 0;
    int generatorVersion_ = 0;
    bool wrapsZ_ = false;
    SurfaceTopology topology_{};
    SurfaceField sphereField_{};
};

// Site predicates shared by map generation and column sampling. A candidate
// must be dry continental land with no mapped river course.
bool siteEligible(const Region& region);

// A broad relief site (plateau or crater) selected from a region's own rolls,
// before overlap resolution. The same rule runs for Torus and sphere feature
// passes, so a world shape cannot change which region carries which family.
struct ReliefSite {
    bool candidate = false;
    LandmarkKind kind = LandmarkKind::Plateau;
    LandmarkFootprint footprint{};
};

// True when a river runs through the candidate's 3x3 region square. A sphere
// resolves the square through the joint topology parity, never independent
// X/Z wrapping.
bool riverInLandmarkSquare(const World& world, int64_t regionX,
                           int64_t regionZ);

// The relief candidate a region would select from its own land, height and
// roll values. Pure: it does not read or write feature flags, so overlap
// resolution is stable regardless of worker scheduling.
ReliefSite reliefSiteAt(const World& world, int64_t regionX, int64_t regionZ);

// True when a higher-priority relief site overlaps `self`. With
// `checkSelected`, only already-flagged relief regions are considered (the
// small-world fallback). A sphere compares footprints through the seam-safe
// owner distance, so a pair meeting across an outer edge is still rejected.
bool reliefOverlapsSelected(const World& world, int64_t regionX,
                            int64_t regionZ, const LandmarkFootprint& self,
                            bool checkSelected = false);

// Run after all relief flags are final, including the fallback crater.
void excludeVolcanoesOnRelief(World& world);

// The raw crater roll a region uses for the shared relief selector. The
// small-world fallback exposes it so both shapes can choose the same unused
// candidate instead of duplicating the salt.
double reliefCraterRoll(int64_t regionX, int64_t regionZ, uint32_t featureSeed);

// Small-world fallback shared by the Torus and sphere feature passes. When no
// eligible crater was selected, flag the dry region with the lowest untouched
// crater roll. Shells with no candidates stay unchanged. A sphere scans
// canonical region coordinates and resolves rivers and overlaps through the
// atlas topology, so images of the same site cannot be chosen twice.
bool selectMissingCrater(World& world,
                         const std::function<bool()>& shouldCancel = {});

// Conservative top bound of one region's volcano family, used before a
// column has been sampled. `enabled` gates old saved generators.
int regionCeiling(const Region& region, uint32_t featureSeed, bool enabled,
                  const features::Context* context = nullptr);
// The same bound for a region that a nearby volcano's wide footprint reaches.
int regionCeiling(const World& world, int regionX, int regionZ, bool enabled);

// Water-exclusion test for samplers that do not own a captured neighborhood.
bool dryAt(const World& world, int64_t x, int64_t z);

// Moist bank around an oasis pocket. Tree and plant placement can use the
// local habitat without greening the surrounding dunes.
bool oasisBankAt(const World& world, double x, double z);

// Exposed salt crust (not the rim of the pan). Ordinary plants and trees are
// excluded from these columns after LandformWetlandVersion.
bool saltFlatAt(const World& world, double x, double z);

// Move FeatureMask::DELTA from the river's traced coast cells to the regions
// that actually carry a generated fan. Generation and load both call it after
// hydrology exists, so a map label only promises a branching mouth.
void relabelDeltas(World& world);

}  // namespace landforms
