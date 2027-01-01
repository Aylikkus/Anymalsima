#pragma once

#include <climits>
#include <cstdint>
#include <type_traits>
#include <variant>

#include "core/geometry.hpp"
#include "features/context.hpp"
#include "items/rock.hpp"
#include "world/enums.hpp"

// Pack the flow byte beside the three byte enums in Region. The float
// remains naturally aligned (checked below).
#pragma pack(push, 1)
struct RiverInfo {
    RiverFlowDirection flow = RiverFlowDirection::NO;
    float strength = 0.0f;
};

#pragma pack(pop)
enum class RegionLayerType { Rock, Soil };

struct RegionLayer {
    RegionLayerType type;
    uint8_t block_id;
    int thickness_m;
    int depth_from_surface_m;
    float aquifer_saturation = 0.0f;
    uint8_t data_id;
    bool topsoil = false;
};

// Shared by initial land classification and hydrology replay for depressions.
inline LandType elevationLandType(float height) {
    if (height < .33f) return LandType::DEEP_WATER;
    if (height < .45f) return LandType::WATER;
    if (height < .5f) return LandType::SHORE;
    if (height < .65f) return LandType::PLAINS;
    if (height < .7f) return LandType::HILLS;
    if (height < .85f) return LandType::MOUNTAINS;
    return LandType::PEAK;
}

struct Region {
    Vec2u coord;

    float height;  // высота
    float temperature;
    float temperature_c;  // конвертируется автоматически из temperature
    float humidity;
    float energy;  // потом

    int land_height_m;      // Absolute surface height in tiles: 64 = ocean
                            // floor, 384 = sea level, 896 = peak.
    int land_height_sea_m;  // Surface height relative to sea level: 0 = 384,
                            // -320 = 64 ocean floor, 512 = 896 peak.
    int water_distance = INT_MAX;

    // Shared flat level of a clustered salt pan, or INT_MIN when the region
    // is not part of one. Terrain generation uses this instead of the
    // region's macro height so every chunk of the province sees one dent.
    int landform_level_m = INT_MIN;

    features::Set features;

    BiomeType biome;
    LandType land;
    VegetationType vegetation;
    RiverInfo river;
    CrustType crust;

    // Chosen ravine strip code for every member region, or 0 when none. The
    // code selects the axis, direction, length, in-cell offset and row; the
    // remaining geometry comes from the cell seed. It is stored on every
    // member so a sampler can recover the owner from its own captured halo.
    uint16_t ravine = 0;

    // Entities are rare in generated worlds and were the largest dense
    // per-region allocation. World owns them in a sparse map indexed by the
    // canonical region slot; see World::entitiesFor.

    bool hasFeature(features::Reference ref,
                    const features::Context* context) const {
        if (ref.operation != TerrainOp::None)
            return hasOperation(ref.operation);
        if (!context) return false;
        const auto& catalog = *context->catalog;
        if (!ref.resolved)
            for (auto id : catalog.owners)
                if (id && catalog.references[*id].key == ref.key)
                    return hasOperation(catalog.references[*id].operation);
        return context->pool.contains(features, ref);
    }
    bool hasOperation(TerrainOps ops) const {
        return features.operations.any(ops);
    }
    void addOperation(TerrainOps ops) { features.operations.add(ops); }
    void removeOperation(TerrainOps ops) { features.operations.remove(ops); }
};

// The dense region array is the largest always-resident owner. Keep its
// accidental growth visible: entities moved out to sparse World storage.
static_assert((offsetof(Region, river) + offsetof(RiverInfo, strength)) %
                  alignof(float) ==
              0);
static_assert(sizeof(Region) <= 64, "Region is too large for a 2048^2 world");