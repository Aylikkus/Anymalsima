#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "world/topology/sphere_octahedral.hpp"

// Sky-pass sun direction in the camera's chart tangent frame.
//
// A sphere chart rebases at an atlas seam by turning the camera yaw 180
// degrees. The local sun then appears on the opposite side of the sky if the
// sky pass keeps using the global direction unchanged. This presentation
// value is turned with the camera at the crossing and then eased toward the
// local spherical sun for the new position, so the sun and moon cross a seam
// gradually instead of snapping.
//
// The target is the full local direction, so elevation follows the planet's
// latitude and declination. That is what makes polar day and polar night work.
class SkySunPresentation {
   public:
    // Time constant of the easing. Long enough to read as motion, short enough
    // that the sun still sits where the local terrain shading expects it.
    static constexpr float SlewSeconds = 1.5f;

    bool valid() const { return current_[3] > 0.f; }

    const std::array<float, 4>& value() const { return current_; }

    void clear() { current_ = {}; }

    void set(const sphere_octahedral::SphereDirection& direction) {
        const double length =
            std::sqrt(direction.x * direction.x + direction.y * direction.y +
                      direction.z * direction.z);
        if (!(length > 0)) {
            clear();
            return;
        }
        current_ = {float(direction.x / length), float(direction.y / length),
                    float(direction.z / length), 1.f};
    }

    // The chart frame rotated with the camera's 180-degree seam rebase.
    void turn180() {
        if (valid()) {
            current_[0] = -current_[0];
            current_[2] = -current_[2];
        }
    }

    void update(const sphere_octahedral::SphereDirection& target, float dt) {
        const double length = std::sqrt(
            target.x * target.x + target.y * target.y + target.z * target.z);
        if (!(length > 0)) return;
        if (!valid()) {
            set(target);
            return;
        }
        const double tx = target.x / length;
        const double ty = target.y / length;
        const double tz = target.z / length;
        const double cx = current_[0];
        const double cy = current_[1];
        const double cz = current_[2];
        const double dot = std::clamp(cx * tx + cy * ty + cz * tz, -1.0, 1.0);
        const double angle = std::acos(dot);
        if (angle < 1e-6) return;
        const double blend = 1.0 - std::exp(-double(std::clamp(dt, 0.f, .25f)) /
                                            double(SlewSeconds));
        // Unit tangent at the current direction pointing along the great
        // circle toward the target. This also stays stable when the two
        // directions are nearly opposite, where a sin(angle) slerp loses
        // precision.
        double px = tx - cx * dot;
        double py = ty - cy * dot;
        double pz = tz - cz * dot;
        double perpendicular = std::sqrt(px * px + py * py + pz * pz);
        if (perpendicular < 1e-9) {
            // Exactly opposite: any perpendicular arc is equivalent. Prefer
            // the chart up axis, then X when the sun is at the zenith.
            px = 0;
            py = 1;
            pz = 0;
            const double up = cy;
            px -= cx * up;
            py -= cy * up;
            pz -= cz * up;
            perpendicular = std::sqrt(px * px + py * py + pz * pz);
        }
        if (perpendicular < 1e-9) {
            px = 1;
            py = 0;
            pz = 0;
            const double side = cx;
            px -= cx * side;
            py -= cy * side;
            pz -= cz * side;
            perpendicular = std::sqrt(px * px + py * py + pz * pz);
        }
        if (perpendicular < 1e-9) return;
        px /= perpendicular;
        py /= perpendicular;
        pz /= perpendicular;
        const double step = blend * angle;
        const double c = std::cos(step), s = std::sin(step);
        set({cx * c + px * s, cy * c + py * s, cz * c + pz * s});
    }

   private:
    std::array<float, 4> current_{};
};
