#pragma once

#if defined(SELECTOR_ROOT)
#define FEATURE_FIXTURE_ROOT SELECTOR_ROOT
#else
#define FEATURE_FIXTURE_ROOT ASSET_ROOT
#endif

#include "serialization/file_io.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/context.hpp"
#include "world/world.hpp"

namespace test {
// Unit probes supply partial data registries or no assets at all. Keep the
// actual selectors, excluding material operations that need a full registry.
// The differential exporter supplies the complete catalog explicitly.
inline std::shared_ptr<const features::Catalog> selectorFixture() {
    static const auto catalog = [] {
        std::vector<features::Definition> definitions;
        auto manifest =
            FileIO::readJson(FEATURE_FIXTURE_ROOT "/assets/definitions.json");
        for (const auto& group : manifest.at("data")) {
            if (group.at("type") != "features") continue;
            for (const auto& path : group.at("files")) {
                auto file = path.get<std::string>();
                auto doc = FileIO::readJson(
                    std::filesystem::path(FEATURE_FIXTURE_ROOT) / file);
                if (doc.value("kind", "feature") != "feature") continue;
                doc.erase("materials");
                doc.erase("soil_effects");
                doc.erase("effects");
                if (!doc.contains("placement") && !doc.contains("landform") &&
                    !doc.contains("cave_entrance"))
                    continue;
                definitions.push_back(features::parse(file, doc.dump()));
            }
        }
        if (definitions.empty())
            throw std::runtime_error("missing selector fixtures");
        return features::compile(std::move(definitions));
    }();
    return catalog;
}

// Test-only binding for manual worlds and individual landform probes. The
// production generator always receives the installed catalog explicitly.
inline std::shared_ptr<const features::Context> selectorContext(
    WorldShape shape = WorldShape::Torus, uint32_t seed = 0) {
    return features::bindContext(selectorFixture(), shape, seed);
}

inline const features::Context* selectorProbe(
    WorldShape shape = WorldShape::Torus) {
    static const auto torus = selectorContext(WorldShape::Torus, 0);
    static const auto sphere = selectorContext(WorldShape::SphereOctahedral, 0);
    return (shape == WorldShape::SphereOctahedral ? sphere : torus).get();
}

inline void bindSelector(World& world) {
    world.featureContext =
        selectorContext(world.shape, uint32_t(world.genSettings.feature_seed));
}
// Seed a synthetic world through the same binding used by generation.
inline void markCentre(World& world,
                       std::shared_ptr<const features::Catalog> catalog,
                       std::string_view key) {
    features::Builder builder;
    if (!key.empty()) {
        const auto ref =
            catalog->references.at(catalog->findFeature(key).value());
        auto& region = world.regions.at(world.regions.size() / 2);
        if (ref.operation != TerrainOp::None)
            region.addOperation(ref.operation);
        else {
            features::Members members{ref.key};
            region.features.overflow = builder.intern(members);
        }
    }
    world.featureContext = std::make_shared<const features::Context>(
        catalog, world.shape, uint32_t(world.genSettings.feature_seed),
        std::move(builder.pool));
}
}  // namespace test
