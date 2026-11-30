#pragma once

#include <array>
#include <cstdint>

#include "world/generation/region.hpp"

struct TerrainNeighborhood;
class World;

// Shared deterministic landmark layout. Each landmark family derives its
// owners from canonical region coordinates, the world feature seed and a
// family salt. Owners are looked up in the captured halo, distances use the
// nearest wrapped image, and overlaps resolve by stable owner key.
//
// Only the volcano family ships in this slice; the same owner-selection shape
// is used by the generators added later.
namespace landforms {

inline constexpr const char* BasaltBlockName = "blocks.basalt";
inline constexpr const char* VolcanicVentBlockName = "blocks.volcanic_vent";
// Volcano sites are grouped into provinces of this many regions per side.
inline constexpr int VolcanoProvinceSize = 6;

enum class VolcanoSize { Low, Medium, High };

// True when this region's province is an active volcano cluster.
bool volcanoProvinceActive(int regionX, int regionZ, uint32_t featureSeed);
// Cluster cores are high; their outer sites are medium or low. A background
// site outside a province gets a random size class.
VolcanoSize volcanoSizeAt(int regionX, int regionZ, uint32_t featureSeed);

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

class VolcanoField {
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

   private:
    static constexpr int MaxOwners = 9;
    const VolcanoOwner* nearest(double x, double z, double* distance) const;
    std::array<VolcanoOwner, MaxOwners> owners_{};
    int count_ = 0;
    int periodX_ = 0;
    int periodZ_ = 0;
};

// Site predicates shared by map generation and column sampling. A candidate
// must be dry continental land with no mapped river course.
bool siteEligible(const Region& region);

// Conservative top bound of one region's volcano family, used before a
// column has been sampled. `enabled` gates old saved generators.
int regionCeiling(const Region& region, uint32_t featureSeed, bool enabled);
// The same bound for a region that a nearby volcano's wide footprint reaches.
int regionCeiling(const World& world, int regionX, int regionZ, bool enabled);

// Water-exclusion test for samplers that do not own a captured neighborhood.
bool dryAt(const World& world, int64_t x, int64_t z);

}  // namespace landforms
