#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "core/geometry.hpp"
#include "serialization/serializable_api.hpp"
#include "world/world_wrap.hpp"

// Contents of a world's world.json: identity, timestamps, and the player's
// view. Unknown keys are preserved so newer saves round-trip through older
// builds.
struct WorldMeta : ISerializable {
    static constexpr int FormatVersion = 3;
    // Format 2 changed the vertical layout (1024-tall world); format 3 wraps
    // the world on X (periodic terrain noise, 512-region default width).
    // Older saves are not migrated.
    static constexpr int MinFormatVersion = 3;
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
    static constexpr int GeneratorVersion = SoilQualityVersion;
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
        Vec3 position{0, 0, 0};
        float yaw = 0;
        float pitch = -1.5f;
        float distance = 10;
    };

    int formatVersion = FormatVersion;
    int generatorVersion = GeneratorVersion;
    uint64_t seed = 0;
    int width = 0;
    int height = 0;
    std::string createdAt;   // local time, ISO 8601 "YYYY-MM-DDTHH:MM:SS"
    std::string lastPlayed;  // same format
    Vec2u startRegion{0, 0};
    std::optional<CameraState> camera;  // absent until first save in play
    // Game time (WorldClock): days since the world began. Absent in older
    // saves (day 0).
    double worldDays = 0;
    Json extra = Json::object();

    Json serialize() const override;
    void deserialize(const Json& j) override;

    static std::string now();
};
