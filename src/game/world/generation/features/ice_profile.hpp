#pragma once

namespace features {
struct Context;
struct PolarCap {
    bool enabled = false;
    float temperature_lt_c = 0;
    int torus_rows_per_100 = 0, sphere_width_per_512 = 0, snow_m = 0;
};
struct FrozenCover {
    int depth_m = 0;
    double sphere_temperature_lt_c = 0;
};
struct IceProfile {
    PolarCap polar;
    FrozenCover thin;
    FrozenCover sheet{};
    // Interpolate the historical thin/sheet classes first. Changing physical
    // depth must not move the shelf or the noisy margin between classes.
    int depth(int cover) const {
        return cover == 16 ? sheet.depth_m : cover == 1 ? thin.depth_m : 0;
    }
};
const IceProfile& iceProfile(const Context* context);
}  // namespace features
