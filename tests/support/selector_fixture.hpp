#pragma once

#include "serialization/file_io.hpp"
#include "world/generation/features/catalog.hpp"

namespace test {
// Unit probes supply partial data registries or no assets at all. Keep the
// actual selectors, excluding material operations that need a full registry.
// The differential exporter supplies the complete catalog explicitly.
inline std::shared_ptr<const features::Catalog> selectorFixture() {
    static const auto catalog = [] {
        std::vector<features::Definition> definitions;
        auto manifest =
            FileIO::readJson(SELECTOR_ROOT "/assets/definitions.json");
        for (const auto& group : manifest.at("data")) {
            if (group.at("type") != "features") continue;
            for (const auto& path : group.at("files")) {
                auto file = path.get<std::string>();
                auto doc = FileIO::readJson(
                    std::filesystem::path(SELECTOR_ROOT) / file);
                if (doc.value("kind", "feature") != "feature") continue;
                doc.erase("materials");
                doc.erase("soil_effects");
                doc.erase("effects");
                if (!doc.contains("placement")) continue;
                doc.erase("landform");
                definitions.push_back(features::parse(file, doc.dump()));
            }
        }
        if (definitions.empty())
            throw std::runtime_error("missing selector fixtures");
        return features::compile(std::move(definitions));
    }();
    return catalog;
}
}  // namespace test
