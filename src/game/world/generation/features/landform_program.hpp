#pragma once
#include <cmath>

#include "context.hpp"
#include "ice_profile.hpp"
namespace features {
// Defaults support context-free terrain probes. Parsed profiles require
// every field and are installed once, before publishing the world.

// Parsed profiles are installed once by the compiler before publishing the
// world. The zero-initialized defaults are disabled probes, never a second
// copy of the shipped tuning.
struct Bench {
    int priority = 0;
    uint32_t salt = 0;
    double chance = 0;
    float height_gt = 0;
    float height_lt = 0;
    double min_radius = 0;
    double max_radius = 0;
    int rise_m = 0;
    double core = 0;
    double warp = 0;
};
struct Bowl {
    int priority = 0;
    uint32_t salt = 0;
    double chance = 0;
    bool fallback = false;
    double min_radius = 0;
    double max_radius = 0;
    int min_depth_m = 0;
    int max_depth_m = 0;
    int rim_m = 0;
    double floor_fraction = 0;
    double rim_start = 0;
    double rim_end = 0;
};
struct Pan {
    uint32_t salt = 0;
    double chance = 0;
    float humidity_lt = 0;
    int temperature_gt_c = 0;
    int drop_m = 0;
    double edge_fade = 0;
    double warp = 0;
    double depression_chance = 0;
};
struct Dome {
    uint32_t salt = 0;
    double chance = 0;
    float humidity_lt = 0;
    double min_half = 0;
    double max_half = 0;
    double edge_fade = 0;
    double warp = 0;
    int min_lift_m = 0;
    int max_lift_m = 0;
    double ribs = 0;
    double erosion = 0;
    double shore_span = 0;
};
struct Cone {
    uint32_t salt = 0;
    uint32_t province_salt = 0;
    uint32_t site_salt = 0;
    double province_chance = 0;
    double cluster_gt = 1;
    double background_gt = 1;
    double min_radius = 0;
    double max_radius = 0;
    double min_vent = 0;
    double max_vent = 0;
    int low_m = 0;
    int low_max_m = 0;
    int medium_m = 0;
    int medium_max_m = 0;
    int high_m = 0;
    int high_max_m = 0;
    double flank_power = 0;
    double bowl_fraction = 0;
    int lava_m = 0;
    double basalt_fraction = 0;
    bool fill_bowl = false;
    bool vent_heat = false;
};
struct Strip {
    uint32_t salt = 0;
    uint32_t choice_salt = 0;
    double chance = 0;
    int min_members = 0;
    int max_members = 0;
    int min_drop_m = 0;
    int depth_m = 0;
    double bend = 0;
    double bend_span = 0;
    double floor_half = 0;
    double floor_span = 0;
    double wall = 0;
    double wall_span = 0;
    bool prefer_plains = false;
};
struct Ridge {
    uint32_t salt = 0;
    uint32_t site_salt = 0;
    double chance = 0;
    double jitter = 0;
    double half_length = 0;
    double length_span = 0;
    double width = 0;
    int max_rise_m = 0;
    double taper = 0;
    double crest_power = 0;
    double shoulder = 0;
    double clearance = 0;
    double overhang_start = 0;
    bool exclude_snowfields = false;
    double widthAt(double t) const {
        return .035 + .965 * std::pow(1. - t, taper);
    }
    FeatureMask exclusions() const {
        auto mask = FeatureMask::BADLANDS | FeatureMask::SALT_FLATS |
                    FeatureMask::PLATEAU | FeatureMask::CRATER |
                    FeatureMask::VOLCANO | FeatureMask::RAVINE;
        return exclude_snowfields
                   ? mask | FeatureMask::ICE_SHEET | FeatureMask::GLACIER
                   : mask;
    }
};
struct IceMass {
    uint32_t salt = 0;
    uint32_t site_salt = 0;
    int temperature_lt_c = 0;
    double coast_chance = 0;
    double sea_chance = 0;
    double land_chance = 0;
    double relief_bonus = 0;
    int relief_m = 0;
    double min_extent = 0;
    double max_extent = 0;
    double mound_chance = 0;
    double pointed_chance = 0;
    int min_rise_m = 0;
    int max_rise_m = 0;
    double min_bend = 0;
    double max_bend = 0;
    bool ground_to_sea = false;
};
struct Pocket {
    bool enabled = false;
    uint32_t salt = 0;
    double chance = 0;
    float saturation_gt = 0;
    double min_radius = 0, max_radius = 0;
    int min_depth_m = 0, max_depth_m = 0;
    double bank_m = 0;
    bool lake_bank = false;
};
struct Mosaic {
    bool enabled = false;
    uint32_t salt = 0;
    float saturation_gt = 0, humidity_gt = 0;
    double strength_min = 0, strength_gt = 0, pool_gt = 0, edge_penalty = 0;
    int max_depth_m = 0;
    bool accepts(double strength) const {
        return enabled && strength >= strength_min && strength > strength_gt;
    }
};
struct Basin {
    bool enabled = false;
    int coverage_min = 0;
    float desert_temperature_gte_c = 0, desert_humidity_lt = 0;
    uint32_t desert_salt = 0;
    double desert_chance = 0;
    bool keep_sphere_pocket = false;
    bool covers(bool sea, int tiles) const {
        return enabled && !sea && tiles >= coverage_min;
    }
};
struct Distributary {
    bool enabled = false;
    uint32_t salt = 0;
    double chance = 0;
    float strength_min = 0, wide_min = 0, guaranteed_min = 0;
    double half_width_min = 0;
    int outlets_min = 0;
    bool mark_fork = false, mark_inlets = false, mark_mouths = false;
    bool qualifies(bool wide, float strength, double roll) const {
        return enabled &&
               (wide ? strength >= wide_min &&
                           (strength >= guaranteed_min || roll < chance)
                     : strength >= strength_min && roll < chance);
    }
    bool labels(size_t outlets) const {
        return enabled && outlets >= size_t(outlets_min);
    }
};
// Region-local shapes share the native surface operations, but placement
// and membership belong to the enclosing feature, without a native slot.
struct LocalLayer {
    double radius;
    std::variant<Bench, Bowl> shape;
};
struct LocalRelief {
    std::vector<LocalLayer> layers;
};
struct Landform {
    FeatureMask slot;
    std::variant<LocalRelief, PolarCap, FrozenCover, Basin, Distributary,
                 Pocket, Mosaic, IceMass, Ridge, Strip, Cone, Dome, Pan, Bowl,
                 Bench>
        parameters;
};
struct LandformProgram {
    // Resolve compatibility slots to persistent keys without scanning the
    // catalog for every instance in a world map.
    std::array<std::optional<Id>, NativeKeys.size()> owners{};

    std::vector<std::pair<Reference, LocalRelief>> local;
    IceProfile ice;
    Basin basin;
    Distributary fan;
    Pocket pocket;
    Mosaic core;
    Mosaic fringe;
    IceMass ice_mass;
    Ridge ridge;
    Strip strip;
    Cone cone;
    Dome dome;
    Pan pan;
    Bowl bowl;
    Bench bench;
};
inline const LandformProgram& profiles(const Context* context) {
    // A binding without a compiled landform program has no enabled operations.
    static constexpr LandformProgram disabled{};
    return context && context->catalog->landforms ? *context->catalog->landforms
                                                  : disabled;
}
}  // namespace features

struct TerrainNeighborhood;
namespace landforms {
double localRelief(const TerrainNeighborhood& data, double x, double z,
                   double terrain);
}
