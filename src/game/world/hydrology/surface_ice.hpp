#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "world/chunk/chunk.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/hydrology/water_surface.hpp"
#include "world/voxels/tile_piece.hpp"

class World;

// Surface ice driven by prolonged local temperature (docs/handoff/weather.md,
// step 19). Phase volume lives in Reservoirs beside the liquid it converts.
// This module only decides when a column gains or loses a stage and projects
// the resulting solid. Ice starts at the fractional mean waterline and grows
// down into the available water; a column shallower than the next stage
// freezes through first.
namespace surface_ice {

// Visible stage thicknesses in metres. Index 0 is no ice.
inline constexpr std::array<float, 7> StageThickness{0.f,  .05f, .10f, .25f,
                                                     .50f, .75f, 1.f};
inline constexpr uint8_t ThroughStage = 7;
// A feature-managed ice sheet or glacier is thicker than the ordinary 1 m
// stage ladder. Its exact thickness is the regional target.
inline constexpr uint8_t DeepStage = 8;
// Flowing reaches form ice more slowly than still water.
inline constexpr double FlowFreezeFactor = .25;
// Degrees per game hour. A prolonged cold spell advances one 5 cm stage in a
// few game hours at a few degrees below zero; the debug time controls make
// this observable without waiting a season.
inline constexpr double FreezeMetresPerHourPerC = .002;
inline constexpr double ThawMetresPerHourPerC = .004;
// Signed sub-stage progress, in millionths of a water unit per square metre.
// This keeps single-second updates non-zero while the ledger stays integral.
inline constexpr int64_t ProgressPerMetre =
    int64_t(IceSpecificGravity * WaterUnitsPerBlock * 1'000'000.0);

float stageThickness(uint8_t stage);
// Water equivalent of an ice layer over one square metre.
WaterVolume waterUnitsForMetres(double metres);
// Minimum seasonal thickness for a visible cover, including the colder
// freezing point of seawater. Small local films freeze through simulation.
float regionalThickness(WaterSurface water, float target);

struct Column {
    int ground = -1;
    WaterSurface water;
    bool transientFilm = false;
};

// Samples the dated climate field between region centres. Permanent ice
// features use the containing region's footprint.
float seasonalTargetAt(const World& world, std::span<const float> targets,
                       int tileX, int tileZ);

float seasonalTargetAt(const World& world, double worldDays, int tileX,
                       int tileZ);

class Regional {
   public:
    explicit Regional(const World& world) : world(world) {}

    // Recompute at most once per five game days. Returns true on a change.
    bool update(double worldDays);
    int featureDepthAt(int tileX, int tileZ, bool sea = true) const;
    float targetAt(int tileX, int tileZ) const;
    bool featureAt(int tileX, int tileZ) const;
    bool deepAt(int tileX, int tileZ) const {
        return targetAt(tileX, tileZ) > 1.01f;
    }
    const std::vector<float>& targets() const { return values; }
    const std::vector<uint8_t>& features() const { return feature; }
    int width = 0;
    int height = 0;
    uint64_t revision() const { return revision_; }

   private:
    const World& world;
    std::vector<float> values;
    std::vector<uint8_t> feature;
    int64_t lastStep = INT64_MIN;
    double lastDays = 0;
    uint64_t revision_ = 0;
};

// The permanent feature depth at a tile, blended from the per-region depths
// stored in a Regional::features() snapshot. A sphere resolves signed region
// neighbours through the atlas topology, so a seam tile selects the reflected
// region rather than the opposite edge; a torus keeps the independent X wrap
// and bounded Z clamp.
int regionalFeatureDepth(const World& world, std::span<const uint8_t> features,
                         int tileX, int tileZ, bool sea = true);

// The owner supplies loaded raw solids and the current projected water at a
// column. Unloaded columns return nullopt from `column`.
class Terrain {
   public:
    virtual ~Terrain() = default;
    virtual std::optional<Column> column(int x, int z) const = 0;
    virtual std::optional<tile_geometry::CellGeometry> cell(
        TilePos pos) const = 0;
    // Adopts plain generated tile water into the local ledger before a phase
    // change, so freeze/thaw can debit and credit it. Returns false for water
    // that already has an owner or is not a generated swamp/marsh cell.
    virtual bool adoptWater(int x, int y, int z) const {
        (void)x;
        (void)y;
        (void)z;
        return false;
    }
    virtual int wrapX(int x) const { return x; }
    virtual int wrapZ(int z) const { return z; }
    // Joint canonicalization for a stored ice column. Torus keeps the legacy
    // independent axis behavior; a sphere overrides this with the topology's
    // joint parity rule.
    virtual void canonicalize(int& x, int& z) const {
        x = wrapX(x);
        z = wrapZ(z);
    }
    virtual bool inBounds(int x, int z) const = 0;
    virtual int maxY() const = 0;
};

struct UpdateStats {
    size_t visited = 0;
    size_t changed = 0;
    WaterVolume frozen = 0;
    WaterVolume thawed = 0;
    std::vector<SurfaceKey> changedColumns;
};

class Simulation {
   public:
    using TemperatureFn =
        std::function<float(int x, int z, double waterline, double day)>;

    // Advances loaded water columns in a square around (centreX, centreZ).
    // `dtDays` is game time since the previous call. A zero or negative
    // time step does nothing. Start and budget index row-major footprints,
    // including out-of-bounds positions, so a sweep can span several frames.
    UpdateStats update(Reservoirs& water, const Terrain& terrain,
                       const TemperatureFn& temperature, double day,
                       double dtDays, int centreX, int centreZ, int radius,
                       size_t budget = 4096, size_t start = 0);
    bool breakPatch(Reservoirs& water, const Terrain& terrain, TilePos contact,
                    double day);
};

// Projects surface ice onto the same environment map as snow. The projection
// is rebuilt from the authoritative ledger; only changed chunk slabs compare
// unequal and trigger a remesh.
class IceCover {
   public:
    struct Lid {
        int32_t top = 0;  // millionths of a metre
        float thickness = 0;
        bool bedSupported = false;
    };

    void rebuild(
        Reservoirs& water, const Terrain& terrain, uint8_t iceBlock,
        const std::set<std::pair<unsigned, unsigned>>* changed = nullptr);
    void clear();
    const std::shared_ptr<const EnvironmentMap>& environment() const {
        return environment_;
    }
    EnvironmentCell cellAt(TilePos pos) const;
    int iceTop(int x, int z) const;
    std::optional<TilePos> contactAt(int x, int z, Vec2 local,
                                     float feet) const;
    const std::vector<ChunkCoord>& changedChunks() const { return changed_; }
    uint64_t revision() const { return revision_; }
    const Lid* lidAt(int x, int z) const;
    const auto& lids() const { return lids_; }
    void fillTops(unsigned chunkX, unsigned chunkZ,
                  std::map<std::pair<int, int>, int32_t>& out) const;
    size_t cellCount() const;
    bool hasLidsIn(std::pair<unsigned, unsigned> column) const;

   private:
    std::shared_ptr<const EnvironmentMap> environment_ =
        std::make_shared<const EnvironmentMap>();
    std::vector<ChunkCoord> changed_;
    std::map<std::pair<int, int>, Lid> lids_;
    uint64_t revision_ = 0;
};

}  // namespace surface_ice
