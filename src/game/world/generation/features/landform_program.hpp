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
struct Landform {
    FeatureMask slot;
    std::variant<Bowl, Bench, std::monostate> parameters;
};
struct LandformProgram {
    Bowl bowl;
    Bench bench;
};
inline const LandformProgram& profiles(const Context* context) {
    static constexpr LandformProgram defaults{};
    return context && context->catalog->landforms ? *context->catalog->landforms
                                                  : defaults;
}
}  // namespace features
