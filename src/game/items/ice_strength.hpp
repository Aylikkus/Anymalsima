#pragma once

#include <cmath>
#include <stdexcept>

#include "serialization/serializable_api.hpp"

struct IceStrength {
    float strengthKgPerSquareMetre = 0;
    float lightProbeKg = 0;
    float heavyProbeKg = 0;

    bool breaks(float thickness, bool bedSupported, float loadKg) const {
        return !bedSupported && thickness > 0.f && thickness < 1.f &&
               loadKg > strengthKgPerSquareMetre * thickness * thickness;
    }
};

inline void from_json(const Json& json, IceStrength& strength) {
    json.at("strength_kg_per_square_metre")
        .get_to(strength.strengthKgPerSquareMetre);
    json.at("light_probe_kg").get_to(strength.lightProbeKg);
    json.at("heavy_probe_kg").get_to(strength.heavyProbeKg);
    if (!std::isfinite(strength.strengthKgPerSquareMetre) ||
        strength.strengthKgPerSquareMetre <= 0 ||
        !std::isfinite(strength.lightProbeKg) || strength.lightProbeKg <= 0 ||
        !std::isfinite(strength.heavyProbeKg) ||
        strength.heavyProbeKg <= strength.lightProbeKg)
        throw std::runtime_error("Invalid ice strength or probe loads");
}
