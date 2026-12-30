#pragma once

#include <memory>
#include <span>

#include "catalog.hpp"
#include "set.hpp"

namespace features {
// One binding per world. The schedule and its local IDs always come from
// the same immutable catalog, even after new assets have been registered.
struct Context {
    std::shared_ptr<const Catalog> catalog;
    WorldShape shape;
    uint32_t seed;
    Pool pool;

    std::span<const Rule> rules(Stage stage) const {
        const auto index = size_t(stage);
        return shape == WorldShape::SphereOctahedral ? catalog->sphere[index]
                                                     : catalog->torus[index];
    }
    std::span<const Rule> regionalRules() const {
        return rules(Stage::Regional);
    }
};

// Legacy headless probes without a registry still run the native generator.
inline std::shared_ptr<const Context> bindContext(
    std::shared_ptr<const Catalog> catalog, WorldShape shape, int featureSeed) {
    if (!catalog) return {};
    return std::make_shared<const Context>(std::move(catalog), shape,
                                           uint32_t(featureSeed));
}
}  // namespace features
