#pragma once

#include <array>
#include <cmath>

// Track the fractional texel displacement of the camera in light space.
// Projecting the absolute eye each frame would rotate the sampling lattice
// about the world origin, magnifying tiny solar motions by the atlas size.
class SunShadowGrid {
   public:
    using Eye = std::array<double, 3>;
    void advance(const Eye& eye, const float* view, double largestTexel) {
        if (initialized) {
            for (int axis = 0; axis < 2; ++axis) {
                double travel = 0;
                for (int k = 0; k < 3; ++k)
                    travel += (eye[k] - previous[k]) * view[4 * k + axis];
                // Each smaller cascade divides the largest texel evenly.
                phase[axis] =
                    std::remainder(phase[axis] + travel, largestTexel);
            }
        }
        previous = eye;
        initialized = true;
    }

    float offset(int axis, double texel) const {
        return float(std::remainder(phase[axis], texel));
    }

   private:
    Eye previous{};
    std::array<double, 2> phase{};
    bool initialized = false;
};
