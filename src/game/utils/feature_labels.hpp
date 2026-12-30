#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "gettext_wrapper.hpp"
#include "utils/region_enum_maps.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/features/set.hpp"

// Human-readable feature names for inspection UI. Legacy base IDs keep their
// existing labels and NativeKeys ordering; mods fall back to their stable key.
namespace feature_labels {
inline const std::unordered_map<std::string_view, FeatureMask>& legacyMasks() {
    static const auto masks = [] {
        std::unordered_map<std::string_view, FeatureMask> result;
        for (size_t i = 0; i < features::NativeKeys.size(); ++i) {
            if (features::NativeKeys[i].empty()) continue;
            result.emplace(features::NativeKeys[i], FeatureMask(1u << i));
        }
        return result;
    }();
    return masks;
}

inline std::string label(std::string_view key) {
    const auto masks = legacyMasks();
    const auto found = masks.find(key);
    if (found == masks.end()) return std::string(key);
    const auto& reverse = RegionEnumMaps::featuresReverse();
    const auto text = reverse.find(found->second);
    if (text == reverse.end()) return std::string(key);
    const auto& localized = RegionEnumMaps::featuresReverseLocalized();
    const auto translated = localized.find(found->second);
    return translated != localized.end() ? translated->second
                                         : i18n::tr(text->second);
}

inline std::vector<std::string> active(const features::Set& set,
                                       const features::Context* context) {
    std::vector<std::string> result;
    if (!context) {
        for (size_t i = 0; i < features::NativeKeys.size(); ++i) {
            const auto key = features::NativeKeys[i];
            if (key.empty()) continue;
            if ((set & FeatureMask(1u << i)) != FeatureMask::None)
                result.push_back(label(key));
        }
        return result;
    }
    const auto& catalog = *context->catalog;
    std::vector<bool> emitted(catalog.references.size(), false);
    for (size_t i = 0; i < features::NativeKeys.size(); ++i) {
        const auto key = features::NativeKeys[i];
        if (key.empty()) continue;
        const FeatureMask flag = FeatureMask(1u << i);
        bool represented = false;
        for (size_t j = 0; j < catalog.references.size(); ++j) {
            const auto& ref = catalog.references[j];
            if (ref.flag != flag) continue;
            represented = true;
            if (context->pool.contains(set, ref)) {
                result.push_back(label(catalog.keys[j]));
                emitted[j] = true;
            }
            break;
        }
        if (!represented && (set & flag) != FeatureMask::None) {
            result.push_back(label(key));
        }
    }
    for (size_t j = 0; j < catalog.references.size(); ++j) {
        if (emitted[j] || catalog.references[j].flag != FeatureMask::None)
            continue;
        if (context->pool.contains(set, catalog.references[j]))
            result.push_back(label(catalog.keys[j]));
    }
    return result;
}
}  // namespace feature_labels
