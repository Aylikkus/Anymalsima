#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/definition.hpp"

namespace test {
// The shipped volcano definition, compiled with its procedural atlas styles
// and without any block/material dependency.
inline std::shared_ptr<const features::Catalog> shippedVolcanoCatalog() {
    static const auto catalog = [] {
        test::FloraAssets assets;
        test::loadFeatureContent(assets);
        const auto bytes =
            FileIO::readBytes(std::string(ASSET_ROOT) +
                              "/assets/data/features/landforms/volcano.json");
        const std::string_view source(
            reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return features::compile({features::parse("volcano.json", source)},
                                 &assets);
    }();
    return catalog;
}

inline const features::Catalog* volcanoPresentation() {
    return shippedVolcanoCatalog().get();
}
}  // namespace test
