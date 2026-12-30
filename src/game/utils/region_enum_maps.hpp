#pragma once

#include <string>
#include <unordered_map>

#include "gettext_wrapper.hpp"
#include "serialization/serializable_api.hpp"
#include "world/enums.hpp"
#include "world/generation/features/set.hpp"

struct RegionEnumMaps {
    // Forward maps (string -> enum) - raw untranslated strings
    static const std::unordered_map<std::string, LandType>& land() {
        static const std::unordered_map<std::string, LandType> m = {
            {__("Deep Water"), LandType::DEEP_WATER},
            {__("Water"), LandType::WATER},
            {__("Shore"), LandType::SHORE},
            {__("Plains"), LandType::PLAINS},
            {__("Hills"), LandType::HILLS},
            {__("Mountains"), LandType::MOUNTAINS},
            {__("Peak"), LandType::PEAK},
            {__("Depression"), LandType::DEPRESSION}};
        return m;
    }

    // Reverse maps (enum -> untranslated string) - raw untranslated strings
    static const std::unordered_map<LandType, std::string>& landReverse() {
        static const std::unordered_map<LandType, std::string> m = []() {
            std::unordered_map<LandType, std::string> reverse;
            for (const auto& [str, val] : land()) {
                reverse[val] = str;
            }
            return reverse;
        }();
        return m;
    }

    // Localized reverse map (enum -> translated string) - mutable, rebuilt on
    // locale change
    static std::unordered_map<LandType, std::string>& landReverseLocalized() {
        static std::unordered_map<LandType, std::string> m;
        return m;
    }

    static const std::unordered_map<std::string, FeatureMask>& features() {
        static const std::unordered_map<std::string, FeatureMask> m = {
            {__("Lake"), FeatureMask::LAKE},
            {__("Delta"), FeatureMask::DELTA},
            {__("Oasis"), FeatureMask::OASIS},
            {__("Ice Sheet"), FeatureMask::ICE_SHEET},
            {__("Glacier"), FeatureMask::GLACIER},
            {__("Permafrost"), FeatureMask::PERMAFROST},
            {__("Sea Ice"), FeatureMask::SEA_ICE},
            {__("Ravine"), FeatureMask::RAVINE},
            {__("Cliff"), FeatureMask::CLIFF},
            {__("Plateau"), FeatureMask::PLATEAU},
            {__("Volcano"), FeatureMask::VOLCANO},
            {__("Crater"), FeatureMask::CRATER},
            {__("Swamp"), FeatureMask::SWAMP},
            {__("Marsh"), FeatureMask::MARSH},
            {__("Dense Forest"), FeatureMask::DENSE_FOREST},
            {__("Clearing"), FeatureMask::CLEARING},
            {__("Dead Zone"), FeatureMask::DEAD_ZONE},
            {__("Burned Area"), FeatureMask::BURNED_AREA},
            {__("Desert Dunes"), FeatureMask::DESERT_DUNES},
            {__("Salt Flats"), FeatureMask::SALT_FLATS},
            {__("Badlands"), FeatureMask::BADLANDS},
            {__("Beach"), FeatureMask::BEACH},
            {__("Coral Reef"), FeatureMask::CORAL_REEF},
            {__("Ice Grave"), FeatureMask::ICE_GRAVE}};
        return m;
    }

    static std::vector<features::Reference> featureFilter(const Json& j,
                                                          const char* field) {
        std::vector<features::Reference> result;
        if (!j.contains(field)) return result;
        const auto& values = j.at(field);
        if (!values.is_array())
            throw std::runtime_error(std::string(field) + ": expected array");
        for (const auto& item : values) {
            auto name = item.get<std::string>();
            auto legacy = features().find(name);
            if (legacy != features().end()) {
                result.emplace_back(legacy->second);
                continue;
            }
            auto sep = name.find(':');
            if (name.size() > 128 || sep == 0 || sep == name.npos ||
                sep + 1 == name.size() || name.rfind(':') != sep ||
                name.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyz0123456789_:") != name.npos)
                throw std::runtime_error(std::string(field) +
                                         ": unknown feature " + name);
            result.emplace_back(name);
        }
        return result;
    }
    static const std::unordered_map<FeatureMask, std::string>&
    featuresReverse() {
        static const std::unordered_map<FeatureMask, std::string> m = []() {
            std::unordered_map<FeatureMask, std::string> reverse;
            for (const auto& [str, val] : features()) {
                reverse[val] = str;
            }
            return reverse;
        }();
        return m;
    }

    static std::unordered_map<FeatureMask, std::string>&
    featuresReverseLocalized() {
        static std::unordered_map<FeatureMask, std::string> m;
        return m;
    }

    static const std::unordered_map<std::string, CrustType>& crust() {
        static const std::unordered_map<std::string, CrustType> m = {
            {__("Continental"), CrustType::CONTINENTAL},
            {__("Oceanic"), CrustType::OCEANIC},
            {__("Transitional"), CrustType::TRANSITIONAL}};
        return m;
    }

    static const std::unordered_map<CrustType, std::string>& crustReverse() {
        static const std::unordered_map<CrustType, std::string> m = []() {
            std::unordered_map<CrustType, std::string> reverse;
            for (const auto& [str, val] : crust()) {
                reverse[val] = str;
            }
            return reverse;
        }();
        return m;
    }

    static std::unordered_map<CrustType, std::string>& crustReverseLocalized() {
        static std::unordered_map<CrustType, std::string> m;
        return m;
    }

    static const std::unordered_map<std::string, BiomeType>& biome() {
        static const std::unordered_map<std::string, BiomeType> m = {
            {__("Polar"), BiomeType::POLAR},
            {__("Scorching"), BiomeType::SCORCHING},
            {__("Subtropical"), BiomeType::SUBTROPICAL},
            {__("Temperate"), BiomeType::TEMPERATE},
            {__("Tropical"), BiomeType::TROPICAL},
            {__("Tundra"), BiomeType::TUNDRA}};
        return m;
    }

    static const std::unordered_map<BiomeType, std::string>& biomeReverse() {
        static const std::unordered_map<BiomeType, std::string> m = []() {
            std::unordered_map<BiomeType, std::string> reverse;
            for (const auto& [str, val] : biome()) {
                reverse[val] = str;
            }
            return reverse;
        }();
        return m;
    }

    static std::unordered_map<BiomeType, std::string>& biomeReverseLocalized() {
        static std::unordered_map<BiomeType, std::string> m;
        return m;
    }

    static const std::unordered_map<std::string, VegetationType>& vegetation() {
        static const std::unordered_map<std::string, VegetationType> m = {
            {__("Forest"), VegetationType::FOREST},
            {__("Grass"), VegetationType::GRASS},
            {__("None"), VegetationType::NONE},
            {__("Rainforest"), VegetationType::RAINFOREST},
            {__("Shrub"), VegetationType::SHRUB}};
        return m;
    }

    static const std::unordered_map<VegetationType, std::string>&
    vegetationReverse() {
        static const std::unordered_map<VegetationType, std::string> m = []() {
            std::unordered_map<VegetationType, std::string> reverse;
            for (const auto& [str, val] : vegetation()) {
                reverse[val] = str;
            }
            return reverse;
        }();
        return m;
    }

    static std::unordered_map<VegetationType, std::string>&
    vegetationReverseLocalized() {
        static std::unordered_map<VegetationType, std::string> m;
        return m;
    }

    static const std::unordered_map<std::string, RiverFlowDirection>&
    flowDirection() {
        static const std::unordered_map<std::string, RiverFlowDirection> m = {
            {__("East"), RiverFlowDirection::E},
            {__("North"), RiverFlowDirection::N},
            {__("North-East"), RiverFlowDirection::NE},
            {__("None"), RiverFlowDirection::NO},
            {__("Nort-West"), RiverFlowDirection::NW},
            {__("South"), RiverFlowDirection::S},
            {__("South-East"), RiverFlowDirection::SE},
            {__("South-West"), RiverFlowDirection::SW},
            {__("West"), RiverFlowDirection::W},
        };
        return m;
    }

    static const std::unordered_map<RiverFlowDirection, std::string>&
    flowDirectionReverse() {
        static const std::unordered_map<RiverFlowDirection, std::string> m =
            []() {
                std::unordered_map<RiverFlowDirection, std::string> reverse;
                for (const auto& [str, val] : flowDirection()) {
                    reverse[val] = str;
                }
                return reverse;
            }();
        return m;
    }

    static std::unordered_map<RiverFlowDirection, std::string>&
    flowDirectionReverseLocalized() {
        static std::unordered_map<RiverFlowDirection, std::string> m;
        return m;
    }

    // Build localized maps - call whenever locale changes
    static void buildLocalized() {
        buildLandLocalized();
        buildFeaturesLocalized();
        buildCrustLocalized();
        buildBiomeLocalized();
        buildVegetationLocalized();
        buildFlowDirectionLocalized();
    }

   private:
    static void buildLandLocalized() {
        auto& reverse = landReverse();
        auto& localized = landReverseLocalized();
        localized.clear();
        for (const auto& [val, str] : reverse) {
            localized[val] = i18n::tr(str);
        }
    }

    static void buildFeaturesLocalized() {
        auto& reverse = featuresReverse();
        auto& localized = featuresReverseLocalized();
        localized.clear();
        for (const auto& [val, str] : reverse) {
            localized[val] = i18n::tr(str);
        }
    }

    static void buildCrustLocalized() {
        auto& reverse = crustReverse();
        auto& localized = crustReverseLocalized();
        localized.clear();
        for (const auto& [val, str] : reverse) {
            localized[val] = i18n::tr(str);
        }
    }

    static void buildBiomeLocalized() {
        auto& reverse = biomeReverse();
        auto& localized = biomeReverseLocalized();
        localized.clear();
        for (const auto& [val, str] : reverse) {
            localized[val] = i18n::tr(str);
        }
    }

    static void buildVegetationLocalized() {
        auto& reverse = vegetationReverse();
        auto& localized = vegetationReverseLocalized();
        localized.clear();
        for (const auto& [val, str] : reverse) {
            localized[val] = i18n::tr(str);
        }
    }

    static void buildFlowDirectionLocalized() {
        auto& reverse = flowDirectionReverse();
        auto& localized = flowDirectionReverseLocalized();
        localized.clear();
        for (const auto& [val, str] : reverse) {
            localized[val] = i18n::tr(str);
        }
    }
};