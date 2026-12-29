#pragma once

#include <filesystem>

#include "serialization/serializable_api.hpp"

class IAssets;

namespace features {
// Call after loading other data groups. Failure leaves the old catalog intact.
void loadCatalog(IAssets& assets, const Json& data,
                 const std::filesystem::path& root = {});
}  // namespace features
