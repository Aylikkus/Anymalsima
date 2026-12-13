#pragma once
#include <cstdint>
#include <type_traits>

enum class FeatureMask {
    None = 0,
    LAKE = 1 << 0,
    DELTA = 1 << 1,
    OASIS = 1 << 2,
    ICE_SHEET = 1 << 3,
    GLACIER = 1 << 4,
    PERMAFROST = 1 << 5,
    SEA_ICE = 1 << 6,
    RAVINE = 1 << 7,
    CLIFF = 1 << 8,
    PLATEAU = 1 << 9,
    VOLCANO = 1 << 10,
    CRATER = 1 << 11,
    SWAMP = 1 << 12,
    MARSH = 1 << 13,
    // Bits 14 and 15 are reserved for retired feature IDs.
    DENSE_FOREST = 1 << 16,
    CLEARING = 1 << 17,
    DEAD_ZONE = 1 << 18,
    BURNED_AREA = 1 << 19,
    DESERT_DUNES = 1 << 20,
    SALT_FLATS = 1 << 21,
    BADLANDS = 1 << 22,
    BEACH = 1 << 23,
    CORAL_REEF = 1 << 24,
    ICE_GRAVE = 1 << 25
};

// Overload the OR operator so we can combine flags
inline FeatureMask operator|(FeatureMask lhs, FeatureMask rhs) {
    return static_cast<FeatureMask>(
        static_cast<std::underlying_type_t<FeatureMask>>(lhs) |
        static_cast<std::underlying_type_t<FeatureMask>>(rhs));
}

// Overload the AND operator for checking flags
inline FeatureMask operator&(FeatureMask lhs, FeatureMask rhs) {
    return static_cast<FeatureMask>(
        static_cast<std::underlying_type_t<FeatureMask>>(lhs) &
        static_cast<std::underlying_type_t<FeatureMask>>(rhs));
}

inline FeatureMask operator~(FeatureMask m) {
    return static_cast<FeatureMask>(
        ~static_cast<std::underlying_type_t<FeatureMask>>(m));
}

// Horizontal world topology. Torus is the existing wrapped rectangular world
// and stays the default. SphereOctahedral is the normalized square-domain
// octahedral atlas described in docs/handoff/sphere-world.md. Keep this with
// the other shared world enums so settings and save metadata can name a shape
// without depending on the topology implementation.
enum class WorldShape : uint8_t {
    Torus,
    SphereOctahedral,
};

// Projection convention recorded beside a world's shape. A later projection
// change is a new version, never a silent reinterpretation of old worlds.
inline constexpr int TorusProjectionVersion = 0;
inline constexpr int SphereOctahedralProjectionVersion = 1;

inline constexpr int defaultProjectionVersion(WorldShape shape) {
    return shape == WorldShape::SphereOctahedral
               ? SphereOctahedralProjectionVersion
               : TorusProjectionVersion;
}

// A sphere atlas is square and positive; a torus keeps two independent region
// axes and the legacy map-less (zero) fixture behavior.
inline constexpr bool validWorldDimensions(WorldShape shape, int width,
                                           int height) {
    if (shape != WorldShape::SphereOctahedral) return true;
    return width > 0 && height == width;
}

// Per-region classifications stay one byte wide: a 2048 x 2048 world holds
// 4,194,304 regions, so every byte in the dense array costs 4 MiB.
enum class BiomeType : uint8_t {
    POLAR,
    TUNDRA,
    TEMPERATE,
    SUBTROPICAL,
    TROPICAL,
    SCORCHING
};

enum class LandType : uint8_t {
    DEEP_WATER,
    WATER,
    SHORE,
    PLAINS,
    HILLS,
    MOUNTAINS,
    PEAK,
    DEPRESSION
};

enum class VegetationType : uint8_t {
    NONE,
    GRASS,
    SHRUB,
    FOREST,
    RAINFOREST,
};

enum class RiverFlowDirection : uint8_t { NO, NW, N, NE, E, SE, S, SW, W };

enum class CrustType : uint8_t {
    CONTINENTAL,
    OCEANIC,
    TRANSITIONAL  // coasts, shelves
};

enum class LayerType { WATER, LAND, COUNT };