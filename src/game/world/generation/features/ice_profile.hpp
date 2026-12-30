#pragma once

namespace features {
struct Context;
struct PolarCap {
    bool enabled = true;
    float temperature_lt_c = -15;
    int torus_rows_per_100 = 1, sphere_width_per_512 = 39, snow_m = 16;
};
struct FrozenCover {
    int depth_m = 1;
    double sphere_temperature_lt_c = -15;
};
struct IceProfile {
    PolarCap polar;
    FrozenCover thin;
    FrozenCover sheet{16};
    // Interpolate the historical thin/sheet classes first. Changing physical
    // depth must not move the shelf or the noisy margin between classes.
    int depth(int cover) const {
        return cover == 16 ? sheet.depth_m : cover == 1 ? thin.depth_m : 0;
    }
};
const IceProfile& iceProfile(const Context* context);
}  // namespace features
