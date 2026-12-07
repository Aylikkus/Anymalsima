#pragma once

#include <string>
#include <unordered_map>
#include "serialization/serializable_api.hpp"
#include "signal.hpp"
#include "serialization/file_io.hpp"
#include "serialization/saveable.hpp"

enum class WorldOverview { Planet, FlatMap };

struct Settings : public Saveable {
public:
    static constexpr int MinFpsCap = 30;
    static constexpr int MaxFpsCap = 240;
    // The slider passes one step past the maximum to mean "no cap".
    static constexpr int UnlimitedFpsCap = MaxFpsCap + 1;

    void setUiScale(float v);
    void setMasterVolume(float v);
    void setMusicVolume(float v);
    void setSoundVolume(float v);
    void setFpsCap(int v);
    void setVsync(bool v);
    WorldOverview worldOverview() const {
        return getExtraOr<bool>("flatWorldAtlas", false)
                   ? WorldOverview::FlatMap
                   : WorldOverview::Planet;
    }

    void setWorldOverview(WorldOverview overview) {
        setExtra("flatWorldAtlas", overview == WorldOverview::FlatMap);
    }

    void setLanguage(const std::string& v);

    float getUiScale();
    float getMasterVolume();
    float getMusicVolume();
    float getSoundVolume();
    int getFpsCap() const;
    bool getVsync() const;
    bool isFpsUnlimited() const { return fpsCap >= UnlimitedFpsCap; }
    std::string getLanguage();

    template<typename T>
    T getExtraOr(const std::string& key, const T& defaultValue) const
    {
        auto it = extra.find(key);
        if (it == extra.end())
            return defaultValue;

        try {
            return it->second.get<T>();
        } catch (...) {
            return defaultValue;
        }
    }

    template<typename T>
    T getExtra(const std::string& key) const
    {
        auto it = extra.find(key);
        if (it == extra.end())
            throw std::runtime_error("Missing setting: " + key);

        return it->second.get<T>(); // will throw if wrong type
    }

    template<typename T>
    void setExtra(const std::string& key, const T& value)
    {
        auto it = extra.find(key);

        if (it != extra.end()) {
            try {
                if (it->second.get<T>() == value)
                    return;
            } catch (...) {}
        }

        extra[key] = value;
        onExtraChanged.emit(key, extra[key]);
    }

    Signal<float> onUiScaleChanged;
    Signal<float> onMasterVolumeChanged;
    Signal<float> onMusicVolumeChanged;
    Signal<float> onSoundVolumeChanged;
    Signal<int> onFpsCapChanged;
    Signal<bool> onVsyncChanged;
    Signal<const std::string&> onLanguageChanged;

    Signal<const std::string&, const Json&> onExtraChanged;

    Json serialize() const override;
    void deserialize(const Json& j) override;

private:
    // Core settings (fast, type-safe)
    int saveVersion = 1;
    float uiScale = 1.0f;
    float masterVolume = 50.0f;
    float musicVolume = 20.0f;
    float soundVolume = 20.0f;
    int fpsCap = UnlimitedFpsCap;
    bool vsync = false;
    std::string language = "en_US";

    // Extensible settings
    std::unordered_map<std::string, Json> extra;
};