#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "core/geometry.hpp"
#include "serialization/serializable_api.hpp"
#include "world/enums.hpp"
#include "world/world_wrap.hpp"

// Contents of a world's world.json: identity, timestamps, and the player's
// view. Unknown keys are preserved so newer saves round-trip through older
// builds.
struct WorldMeta : ISerializable {
    // Format 4 establishes the liquid revision's new-world boundary. Format 5
    // records the horizontal shape and projection; it is the first format a
    // sphere world can use, so older builds that accept only format 4 cannot
    // reinterpret a sphere as a torus. Lower formats stay visible in the load
    // list but require a new world because they predate the liquid revision.
    static constexpr int MinSupportedFormatVersion = 4;
    static constexpr int FormatVersion = 5;
    bool supportsWorldLoad() const {
        return formatVersion >= MinSupportedFormatVersion &&
               formatVersion <= FormatVersion;
    }
    // Bump when chunk generation output changes. 6: ground cover on the
    // surface topsoil tile. 7: plants (FLOR). 8: trees (living wood).
    // 9: surface ceiling blended across region borders (no beach steps).
    // 10: prototype roots. 11: branching roots. 12: bark and inner wood.
    // 13: uphill root contact. 14: generated standing basins.
    static constexpr int HydrologyVersion = 14;
    static constexpr int RiverVersion = 15;
    static constexpr int NaturalRiverVersion = 16;
    static constexpr int BoundedRiverVersion = 17;
    static constexpr int RiverSedimentVersion = 18;
    static constexpr int LakeOutletVersion = 19;
    static constexpr int CoastalBasinVersion = 20;
    static constexpr int OceanShoreVersion = 21;
    // 22 levels generated water surfaces without changing terrain or IDs.
    // Projected water in existing worlds also uses the leveled surfaces.
    // 23 projects coastal water through connected tiles past region borders.
    // Existing coastal worlds get the corrected projection with stable IDs.
    // 24 leaves freeboard on generated standing water; existing projected
    // surfaces use the same resting elevation. Terrain and IDs stay stable.
    // 25 cuts natural one-metre ramps and their junctions into eligible
    // surface columns. Existing worlds keep cube-only terrain until they are
    // recreated; explicit shape edits still load in them.
    // 26 lets ramps meet each other and a higher wall, so terrace edges and
    // short ridges fill with slopes instead of alternating whole blocks. A
    // 25 world keeps the narrow cube-landing rule.
    // 27 cuts diagonal corner ramps where the surface steps down in both
    // horizontal axes. A 26 world keeps its block corners.
    // 28 introduces established polar snow from the starting climate.
    // 29 writes feature ice and its snow cap directly into generated chunk
    // columns. Existing worlds migrate those columns as their chunks load.
    static constexpr int PolarPackVersion = 28;
    static constexpr int FeatureIceVersion = 29;
    // 30 curves the generated ice margin between adjacent region features.
    static constexpr int ShapedIceMarginVersion = 30;
    // 31 wraps the whole world on Z as well as X and selects the Ice Grave.
    // Existing saves keep their bounded Z and generated baselines.
    static constexpr int ZWrapVersion = WorldWrap::ZWrapGeneratorVersion;
    static constexpr int IceGraveVersion = ZWrapVersion;
    // 32 derives broad landmark owners and ships the first family: a
    // tapering volcano cone with a summit bowl, lava vent and thermal vent
    // block. Older saves keep their generated surface and water.
    static constexpr int VolcanoVersion = 32;
    // 33 makes soil quality a per-column field: cover density comes from the
    // quality curve, growth toward maturity and regrowth use its rate, and
    // warm coastal shelves grow reefs. Older saves keep their generated
    // cover, growth and plant candidates.
    static constexpr int SoilQualityVersion = 33;
    // 34 shapes oases, wetlands, plateaus, craters, badlands,
    // salt flats and permafrost, and registers their deterministic water
    // pockets with the hydrology owner. Older saves keep their surface,
    // water and reservoir baselines.
    static constexpr int LandformsVersion = 34;
    // 35 closes swamp and marsh pocket rims above their water level. Older
    // landform worlds keep their generated banks; the shoreline-intake guard
    // still prevents them from draining through an untouched natural bank.
    static constexpr int MarshRimVersion = 35;
    // 36 derived wetland and oasis levels from the local terrain instead of
    // the region's macro height. 37 replaces the per-region wetland basin
    // with a world-space mosaic of pools that joins across adjacent wetland
    // regions, and keeps salt flats below their surroundings while excluding
    // trees from the crust. Older landform worlds keep their generated
    // surface and candidates.
    static constexpr int LandformWetlandVersion = 37;
    // 38 cuts each swamp and marsh pool relative to its own tile instead of
    // lerping the column to a region-wide wet floor, so the one-metre mosaic
    // follows the terrain, never leaves raised water pedestals and never
    // dries a higher region against a lower neighbour's table. Wetlands are
    // rare province bowls rather than every wet shoreline, and the mosaic
    // fades to bare ground before the province boundary so no region
    // rectangle shows. Marsh pools hold one metre and swamp pools up to five;
    // a representative body level still follows the lower quarter of the
    // region's ground for the ledger and bounds. Worlds saved at 37 keep
    // their generated surface.
    static constexpr int ShallowWetlandVersion = 38;
    // 39 keeps relief families clear of existing river regions.
    static constexpr int RiverReliefExclusionVersion = 39;
    // 40 turns badlands and salt flats into connected regional clusters.
    // Badlands cells span up to twenty regions and lift their centre by up
    // to thirty metres, with the existing ribs and erosion grooves cut into
    // the raised block. Salt flats use five-region radial pans with one
    // shared flat level, resolved from the lowest local ground and stored on
    // each region; interior regions take that level as their height while
    // rim regions keep their original height for the cliff. Worlds saved at
    // 39 keep their scattered single-region flags and surface.
    static constexpr int ClusteredLandformVersion = 40;
    // 41 lets plateaus and craters span up to a 3x3 region square like a
    // volcano: plateaus range from one to three regions across, craters from
    // a small bowl to the full footprint, and their sites avoid any river
    // inside that square. Plateau outlines are noise-warped instead of round,
    // crater rims sit about four metres above the ground and crater rarity
    // matches plateaus. Worlds saved at 40 keep their single-region discs and
    // taller rims.
    static constexpr int PlateauCraterRevisionVersion = 41;
    // 42 turns a river mouth into a delta when its coastal region carries
    // FeatureMask::DELTA: several shallow distributary channels spread from a
    // fork inland of the shore, and the land between them is cut into a low
    // alluvial plain.
    static constexpr int DeltaVersion = 42;
    // 43 keeps open water scarce in hot, dry regions. A desert dune region no
    // longer becomes an oasis just because its aquifer is saturated: only a
    // sparse deterministic subset does. A standing basin whose seed region is
    // desert is suppressed unless a much rarer roll admits it, and a lake that
    // reaches a refused hot, dry region stops at that bank. Most deserts carry
    // no water at all and a real desert lake is a landmark. Worlds saved at 42
    // keep their generated oasis and lake flags, terrain and water baselines.
    static constexpr int SparseDesertWaterVersion = 43;
    // 44 turns CLIFF from a raised edge into an attached rock overhang: a
    // bounded roof projects past the canonical high-side edge over a
    // traversable recess, with bare rock underneath and walkable ground on
    // top. Worlds saved at 43 keep their old cliff lift and generated chunks.
    static constexpr int CliffVersion = 44;
    // 45 replaces the per-edge roof with one cliff landmark per 3x3 region
    // cell. A rotated ridge rises gradually from low ground to an overhanging
    // tip, with a narrower support body and a walkable cap. Worlds saved at 44
    // keep the generator-44 edge roof and generated chunks.
    static constexpr int CliffLandmarkVersion = 45;
    // 46 tapers the landmark to an arrowhead and raises the underside from
    // mid-ridge onward. Saved landmarks retain their original voxel spans.
    static constexpr int CliffArrowVersion = 46;
    // 47 evaluates the soil at a cliff foot against the ground below the lip.
    static constexpr int CliffFootSoilVersion = 47;
    // 48 turns RAVINE into a bounded landmark: a narrow, gently curved dent
    // line spanning two to five regions. It starts in upland, keeps a roughly
    // twenty-metre depth across descending ground, and fades back to grade at
    // its plains mouth. Worlds saved at 47 keep the former region-edge lift.
    static constexpr int RavineLandmarkVersion = 48;
    // 49 applies the four density flags as local vegetation modifiers:
    // dense forest raises quality toward 100, clearing caps it at 50, dead
    // cores collapse it to zero with sparse survivors, and burned areas keep
    // their quality while sparse ash patches replace the surface.
    static constexpr int VegetationFlagsVersion = 49;
    // 50 rolls for rare burned regions and square dead zones on vegetated
    // land. Existing worlds retain the feature flags in their saved maps.
    static constexpr int RareVegetationFeaturesVersion = 50;
    // Final hydrology classifies dry lowlands and screens dry landmarks.
    static constexpr int DryLowlandVersion = 51;
    static constexpr int CraterFrequencyVersion = 52;
    // 53 leaves dry marine basins barren, adds salt pans, and warps the
    // boundaries between marine and neighboring bedrock stacks.
    static constexpr int DepressionTerrainVersion = 53;
    // 54 routes major rivers and their tributaries through a filled drainage
    // graph. Older worlds rebuild profiles from their saved river paths.
    static constexpr int DrainageNetworkVersion = 54;
    // 55 gives resolved channels more space and widens trunks with runoff.
    static constexpr int WideRiverVersion = 55;
    // 56 branches generation on the saved world shape. The torus path keeps
    // the generator-55 output because every sphere-only branch is selected by
    // shape, not by this number.
    static constexpr int SphereOctahedralVersion = 56;
    // 57 recalibrates the sphere elevation to the Torus distribution: a lower
    // median, about two thirds water, far fewer mountains and no large flat
    // surface clamped at the mountain profile top. Torus output is unchanged.
    static constexpr int SphereHeightVersion = 57;
    // 58 evaluates the sphere chunk surface from the continuous height curve
    // instead of the integer region-height rounding, so gentle ground no
    // longer forms a one-metre staircase that strips soil to bare rock.
    static constexpr int SphereSoilVersion = 58;
    // Sphere worlds now build carved reaches, lake/basin bodies and the same
    // refined hydrology projection as a torus. Older sphere saves keep their
    // uncarved coarse rivers.
    static constexpr int SphereHydrologyVersion = 59;
    // Sphere worlds select and shape landmark families through the shared
    // seam-safe feature pass. A sphere saved before this version keeps its
    // stored region array (no landmark flags) and its previous water map.
    static constexpr int SphereLandmarksVersion = 60;
    // Sphere seas use connected ocean footprints and the climate admits
    // warm, dry inland regions. Torus river valleys retain their lowland label.
    static constexpr int TerrainParityVersion = 61;
    // Sphere columns use the shared natural ramp and corner rules. Older
    // sphere saves retain their cube baseline for chunk regeneration.
    static constexpr int SphereNaturalShapeVersion = 62;
    // Sphere ground cover can establish topsoil outside vegetation regions.
    // Deeply cold water uses the continuous sphere climate for feature ice.
    static constexpr int SphereSurfaceCoverVersion = 63;
    // Sphere aquifer wetlands use seam-safe terrain and generated bodies.
    static constexpr int SphereWetlandVersion = 65;
    // 68 blends exposed depressions into the neighboring soil profile.
    static constexpr int DepressionShoulderVersion = 68;
    static constexpr int RiverOutletVersion = 70;
    static constexpr int CertifiedDeltaVersion = 72;
    static constexpr int DeltaShoalVersion = 74;
    static constexpr int GroundedSpringVersion = 76;
    static constexpr int ContainedRiverVersion = 78;
    static constexpr int IncisedRiverVersion = 80;
    static constexpr int LevelRiverVersion = 82;
    static constexpr int CraterPoolVersion = 84;
    // 86/87 retain local topsoil cover on dry cliff floors.
    static constexpr int GlacierLandformVersion = 88;
    // 89 selects bounded glacier owners on land and at sea.
    // 90 gives sphere worlds Ice Grave polar caps: candidate regions around
    // the atlas centre and four corners, weighted by the same continuous
    // column field as the Torus polar bands. The caps are 39x39 at 512
    // regions so both poles cover roughly the same area share as the Torus
    // bands. Older sphere saves keep their stored maps and generate
    // ordinarily.
    static constexpr int SphereIceGraveVersion = 90;
    // 91 builds rock strata from shared absolute bands selected by world-space
    // noise, so neighboring regions agree at the same Y, and blends different
    // rock columns across every region contact including dry land. Older saves
    // are not given a rock-generation compatibility path.
    static constexpr int RockStrataVersion = 91;
    // 92 evaluates ground-cover placement against each column's dry or
    // submerged state, so exposed ground inside a water region can grow land
    // cover while submerged columns can select allow_underwater covers.
    static constexpr int GroundCoverWaterColumnVersion = 92;
    static constexpr int TorusGeneratorVersion = GroundCoverWaterColumnVersion;
    static constexpr int GeneratorVersion = GroundCoverWaterColumnVersion;
    // First generator that selects natural surface shapes. Kept separate from
    // the codec versions: shape payloads are understood by every format that
    // can read the current chunk data.
    static constexpr int NaturalShapeVersion = 25;
    // First generator whose ramps match shared edges instead of requiring
    // cube landings on both sides.
    static constexpr int NaturalShapeRidgeVersion = 26;
    // First generator that uses the single-plane diagonal corner ramp.
    static constexpr int NaturalShapeDiagonalVersion = 27;
    // Oldest generator version supported by terrain edit comparisons.
    // Later surface changes are selected by the saved generator version.
    static constexpr int SurfaceVersion = 9;

    struct CameraState {
        Vec3d position{0, 0, 0};
        float yaw = 0;
        float pitch = -1.5f;
        float distance = 10;
    };

    int formatVersion = FormatVersion;
    int generatorVersion = GeneratorVersion;
    uint64_t seed = 0;
    int width = 0;
    int height = 0;
    // Horizontal topology. Missing in format-4 saves, which are Torus.
    WorldShape shape = WorldShape::Torus;
    // The exact projection convention, not a generator version. Someday an
    // equal-area or otherwise changed projection is a new value here.
    int projectionVersion = TorusProjectionVersion;
    std::string createdAt;   // local time, ISO 8601 "YYYY-MM-DDTHH:MM:SS"
    std::string lastPlayed;  // same format
    Vec2u startRegion{0, 0};
    // Canonical terrain tile (X/Z) chosen on the world-creation map. Absent in
    // legacy region-only saves. When present it is authoritative and
    // startRegion is derived from it for existing region consumers.
    std::optional<Vec2u> startTile;
    std::optional<CameraState> camera;  // absent until first save in play
    // The column play starts at: the selected tile, or the centre tile of
    // startRegion for a legacy region-only save.
    Vec2u startColumn() const {
        if (startTile) return *startTile;
        return {
            startRegion.x * WorldWrap::RegionSize + WorldWrap::RegionSize / 2,
            startRegion.y * WorldWrap::RegionSize + WorldWrap::RegionSize / 2};
    }
    // Selects an exact column and keeps the region consumers in step.
    void setStartTile(Vec2u tile) {
        startTile = tile;
        startRegion = {tile.x / WorldWrap::RegionSize,
                       tile.y / WorldWrap::RegionSize};
    }
    // Game time (WorldClock): days since the world began. Absent in older
    // saves (day 0).
    double worldDays = 0;
    Json extra = Json::object();

    Json serialize() const override;
    void deserialize(const Json& j) override;

    static std::string now();
};
