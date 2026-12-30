#pragma once

#include <algorithm>
#include <cmath>

class World;

namespace features {
struct Context;
struct PolarCap {
    bool enabled = false;
    bool suppress_vegetation = false, freeze_to_bed = false;
    int min_torus_rows = 0, min_sphere_width = 0;
    double fade_regions = 0;
    float cooling_fraction = 0;
    float temperature_lt_c = 0;
    int torus_rows_per_100 = 0, sphere_width_per_512 = 0, snow_m = 0;

    bool eligible(float baselineC) const {
        return enabled && baselineC < temperature_lt_c;
    }
    int torusRows(int height) const;
    int sphereWidth(int side) const;
    bool candidateRow(int z, int height) const;
    bool candidateSphereRegion(int x, int z, int side) const;
    bool selects(const World& world, int x, int z, float baselineC) const;
    float temperature(float ordinary, float minimum, float weight) const {
        return ordinary + (minimum - ordinary) * (weight * cooling_fraction);
    }

    // Both the live world and captured terrain use local chart distances.
    // The caller resolves signed neighbour coordinates through its topology.
    template <class Contains>
    float weight(double rx, double rz, int cx, int cz,
                 Contains contains) const {
        if (!enabled) return 0;
        if (contains(cx, cz)) return 1;
        if (fade_regions == 0) return 0;
        double best = fade_regions;
        for (int z = cz - 1; z <= cz + 1; ++z)
            for (int x = cx - 1; x <= cx + 1; ++x) {
                if ((x == cx && z == cz) || !contains(x, z)) continue;
                const double dx = std::max({x - rx, 0., rx - (x + 1)});
                const double dz = std::max({z - rz, 0., rz - (z + 1)});
                best = std::min(best, std::hypot(dx, dz));
            }
        return float(1. - best / fade_regions);
    }
};
const PolarCap& polarCap(const World& world);
float polarWeight(const World& world, double x, double z);
inline float polarFreezeWeight(const World& world, double x, double z) {
    return polarCap(world).freeze_to_bed ? polarWeight(world, x, z) : 0.f;
}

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
