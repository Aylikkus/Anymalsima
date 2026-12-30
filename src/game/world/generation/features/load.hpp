#pragma once

#include <filesystem>

#include "serialization/serializable_api.hpp"

class IAssets;

namespace features {
// Call after loading other data groups. Failure leaves the old catalog intact.
void loadCatalog(IAssets& assets, const Json& data,
                 const std::filesystem::path& root = {});
// An invalid installation blocks new generation only. Existing worlds
// have independent definitions and may still have all their dependencies.
struct CreationStatus {
    static constexpr auto TypeName = "feature_creation_status";
    std::string error;
};
void loadForCreation(IAssets& assets, const Json& data,
                     const std::filesystem::path& root = {});
}  // namespace features
