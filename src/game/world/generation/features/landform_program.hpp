#pragma once
#include "context.hpp"
namespace features {
struct Bench {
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
    double depression_chance = 0.15;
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
struct Landform {
    FeatureMask slot;
    std::variant<Dome, Pan, Bowl, Bench, std::monostate> parameters;
};
struct LandformProgram {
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
