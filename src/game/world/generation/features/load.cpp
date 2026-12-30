#include "load.hpp"

#include <algorithm>
#include <iostream>

#include "catalog.hpp"
#include "core/assets_api.hpp"
#include "serialization/file_io.hpp"

namespace features {
void loadCatalog(IAssets& assets, const Json& data,
                 const std::filesystem::path& root) {
    if (!data.is_array())
        throw std::runtime_error("manifest: expected data array");
    std::vector<std::string> files;
    for (const auto& entry : data) {
        if (entry.at("type") != Catalog::TypeName) continue;
        if (!files.empty())
            throw std::runtime_error("manifest: duplicate features group");
        if (!entry.contains("files") || !entry.at("files").is_array() ||
            entry.at("files").empty())
            throw std::runtime_error(
                "manifest: expected nonempty features.files array");
        files = entry.at("files").get<std::vector<std::string>>();
    }
    if (files.empty())
        throw std::runtime_error("manifest: missing features group");

    // Keep first-error diagnostics stable without disturbing saved block IDs.
    std::ranges::sort(files);
    std::vector<Definition> definitions;
    definitions.reserve(files.size());
    for (const auto& file : files) {
        auto bytes = FileIO::readBytes(root / file);
        if (bytes.empty())
            throw std::runtime_error(file + " [<unknown>] $: empty file");
        std::string_view source(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
        definitions.push_back(parse(file, source));
    }
    const auto worldMaterials =
        std::ranges::count_if(definitions, [](const Definition& d) {
            return d.kind == DefinitionKind::WorldMaterials;
        });
    if (worldMaterials != 1)
        throw std::runtime_error(
            "manifest: expected one world_materials definition");
    assets.registerCatalog(compile(std::move(definitions), &assets));
}

void loadForCreation(IAssets& assets, const Json& data,
                     const std::filesystem::path& root) {
    CreationStatus status;
    try {
        loadCatalog(assets, data, root);
    } catch (const std::exception& e) {
        status.error = e.what();
        std::cerr << "Feature definitions unavailable for new worlds: "
                  << status.error << '\n';
    }
    assets.registerCatalog(
        std::make_shared<const CreationStatus>(std::move(status)));
}
}  // namespace features
