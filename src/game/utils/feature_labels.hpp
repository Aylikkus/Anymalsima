#pragma once
#include <string>
#include <vector>

#include "gettext_wrapper.hpp"
#include "world/generation/features/context.hpp"

namespace feature_labels {
inline std::vector<std::string> active(const features::Set& set,
                                       const features::Context* context) {
    std::vector<std::string> result;
    if (!context) return result;
    const auto& catalog = *context->catalog;
    for (auto id : catalog.displayOrder) {
        if (!context->pool.contains(set, catalog.references[id])) continue;
        const auto& label = catalog.labels[id];
        result.push_back(label.empty() ? catalog.keys[id] : i18n::tr(label));
    }
    return result;
}
}  // namespace feature_labels
