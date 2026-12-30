#pragma once
#include <cmath>

#include "context.hpp"
#include "ice_profile.hpp"
namespace features {
// Defaults support context-free terrain probes. Parsed profiles require
// every field and are installed once, before publishing the world.

struct Bench {
    int priority = 0;
    uint32_t salt = 0x504c4154u;
    double chance = 0.005;
    float height_gt = 0.58f;
    float height_lt = 0.7f;
    double min_radius = 0.61;
    double max_radius = 1.5;
    int rise_m = 6;
    double core = 0.65;
    double warp = 0.25;
};
struct Bowl {
    int priority = 0;
    uint32_t salt = 0x43524154u;
    double chance = 0.005;
    bool fallback = true;
    double min_radius = 0.1;
    double max_radius = 1.5;
    int min_depth_m = 10;
    int max_depth_m = 16;
    int rim_m = 4;
    double floor_fraction = 0.46;
    double rim_start = 0.58;
    double rim_end = 0.72;
};
struct Pan {
    uint32_t salt = 0x53414c54u;
    double chance = 0.05;
    float humidity_lt = 0.5f;
    int temperature_gt_c = 10;
    int drop_m = 4;
    double edge_fade = 0.05;
    double warp = 0.06;
    double depression_chance = 3 * .05;
};
struct Dome {
    uint32_t salt = 0x4241444cu;
    double chance = 0.2;
    float humidity_lt = 0.5f;
    double min_half = 3.0;
    double max_half = 10.0;
    double edge_fade = 0.22;
    double warp = 0.14;
    int min_lift_m = 20;
    int max_lift_m = 30;
    double ribs = 3.2;
    double erosion = 4.8;
    double shore_span = 2.65;
};
struct Cone {
    uint32_t salt = 0x564f4c43u;
    uint32_t province_salt = 0x564f5052u;
    uint32_t site_salt = 0x564c4353u;
    double province_chance = 0.012;
    double cluster_gt = 0.88;
    double background_gt = 0.9995;
    double min_radius = 170.0;
    double max_radius = 190.0;
    double min_vent = 6.0;
    double max_vent = 8.0;
    int low_m = 45;
    int low_max_m = 75;
    int medium_m = 130;
    int medium_max_m = 190;
    int high_m = 240;
    int high_max_m = 320;
    double flank_power = 2.2;
    double bowl_fraction = 0.09;
    int lava_m = 4;
    double basalt_fraction = 0.5;
    bool fill_bowl = true;
    bool vent_heat = true;
};
struct Strip {
    uint32_t salt = 0x52415649u;
    uint32_t choice_salt = 0x52415653u;
    double chance = 0.22;
    int min_members = 2;
    int max_members = 5;
    int min_drop_m = 24;
    int depth_m = 20;
    double bend = 12.0;
    double bend_span = 14.0;
    double floor_half = 3.0;
    double floor_span = 2.0;
    double wall = 4.0;
    double wall_span = 3.0;
    bool prefer_plains = true;
};
struct Ridge {
    uint32_t salt = 0x434c4c46u;
    uint32_t site_salt = 0x434c4946u;
    double chance = 0.01;
    double jitter = 0.25;
    double half_length = 0.92;
    double length_span = 0.28;
    double width = 0.47;
    int max_rise_m = 256;
    double taper = 1.25;
    double crest_power = 1.35;
    double shoulder = 0.24;
    double clearance = 0.93;
    double overhang_start = 0.47;
    bool exclude_snowfields = true;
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
    uint32_t salt = 0x474c4143u;
    uint32_t site_salt = 0x474c5345u;
    int temperature_lt_c = -5;
    double coast_chance = 0.025;
    double sea_chance = 0.002;
    double land_chance = 0.004;
    double relief_bonus = 0.014;
    int relief_m = 85;
    double min_extent = 32.0;
    double max_extent = 192.0;
    double mound_chance = 0.55;
    double pointed_chance = 0.45;
    int min_rise_m = 5;
    int max_rise_m = 30;
    double min_bend = 0.24;
    double max_bend = 0.5;
    bool ground_to_sea = true;
};
struct Pocket {
    bool enabled = true;
    uint32_t salt = 0x4f415349;
    double chance = .02;
    float saturation_gt = .2f;
    double min_radius = 6, max_radius = 10;
    int min_depth_m = 5, max_depth_m = 9;
    double bank_m = 11;
    bool lake_bank = true;
};
struct Mosaic {
    bool enabled = true;
    uint32_t salt = 0x53574150;
    float saturation_gt = .28f, humidity_gt = .4f;
    double strength_min = .05, strength_gt = .6, pool_gt = .60,
           edge_penalty = .32;
    int max_depth_m = 5;
    bool accepts(double strength) const {
        return enabled && strength >= strength_min && strength > strength_gt;
    }
};
struct Basin {
    bool enabled = true;
    int coverage_min = 2048;
    float desert_temperature_gte_c = 18, desert_humidity_lt = .3f;
    uint32_t desert_salt = 0x4c414b45;
    double desert_chance = .04;
    bool keep_sphere_pocket = true;
    bool covers(bool sea, int tiles) const {
        return enabled && !sea && tiles >= coverage_min;
    }
};
struct Distributary {
    bool enabled = true;
    uint32_t salt = 0x44454c54;
    double chance = .65;
    float strength_min = 18, wide_min = 28, guaranteed_min = 128;
    double half_width_min = 6;
    int outlets_min = 0;
    bool mark_fork = true, mark_inlets = true, mark_mouths = true;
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
    Mosaic fringe{true, 0x4d415253, .18f, -1, .05, -1, .65, .32, 1};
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
    static constexpr LandformProgram defaults{};
    return context && context->catalog->landforms ? *context->catalog->landforms
                                                  : defaults;
}
}  // namespace features

struct TerrainNeighborhood;
namespace landforms {
double localRelief(const TerrainNeighborhood& data, double x, double z,
                   double terrain);
}
