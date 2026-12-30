#pragma once

#include <bgfx/bgfx.h>

#include <any>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>

#include "core/color.hpp"
#include "core/geometry.hpp"
#include "serialization/data_storage_api.hpp"
#include "serialization/serializable_api.hpp"

struct MaterialImage {
    Vec2u size{};
    std::span<const uint8_t> rgba;
};

struct TextureImage {
    Vec2u size{};
    std::span<const uint8_t> rgba;
};

class IAssets {
   public:
    virtual Vec2u getTextureSize(const std::string& key) = 0;

    // Optional CPU texture lookup for presentation art such as feature atlas
    // icons. Borrowed pixels stay valid for the lifetime of the loaded assets.
    virtual bool hasTexture(const std::string&) const { return false; }
    virtual TextureImage textureImage(const std::string&) const { return {}; }

    virtual uint16_t getMaterialAlbedoLayer(
        const std::string& materialId) const = 0;
    virtual uint16_t getMaterialNormalLayer(
        const std::string& materialId) const = 0;

    virtual Color getMaterialAlbedoSwatch(uint16_t) const {
        return {145, 126, 105, 255};
    }

    virtual bgfx::TextureHandle getMaterialAlbedoArray() const = 0;
    virtual bgfx::TextureHandle getMaterialNormalArray() const = 0;
    // Plant card arrays: layer = FoliageMaterial id - 1 (albedo with alpha
    // cutout; normal at the same layer). Invalid without foliage data.
    virtual bgfx::TextureHandle getFoliageAlbedoArray() const {
        return BGFX_INVALID_HANDLE;
    }
    virtual bgfx::TextureHandle getFoliageNormalArray() const {
        return BGFX_INVALID_HANDLE;
    }
    // Optional shader program lookup that returns an invalid handle instead
    // of throwing when a program is absent (feature-detected passes).
    virtual bgfx::ProgramHandle findProgram(const std::string&) const {
        return BGFX_INVALID_HANDLE;
    }

    // Borrowed CPU pixels, valid for the lifetime of the loaded assets.
    virtual MaterialImage materialImage(const std::string&) const { return {}; }

    // Ordered canonical inputs, independent of source paths and file splits.
    // Callers choose which data groups participate in a saved dependency.
    uint64_t dataFingerprint(const std::string& type) const {
        auto it = fingerprints.find(type);
        return it == fingerprints.end() ? 0 : it->second;
    }
    template <typename T>
    void registerDataType();

    template <typename T>
    bool hasStorage() const {
        return dataStorages.contains(T::TypeName);
    }

    template <typename T>
    const DataStorage<T>& getStorage() const;

    // Whole catalogs resolve references across files before publication.
    // Retaining this snapshot keeps its local IDs valid across replacement.
    template <typename T>
    std::shared_ptr<const T> findCatalog() const {
        const auto it = catalogs.find(T::TypeName);
        if (it == catalogs.end()) return {};
        return std::any_cast<std::shared_ptr<const T>>(it->second);
    }

    template <typename T>
    std::shared_ptr<const T> getCatalog() const {
        auto catalog = findCatalog<T>();
        if (!catalog) throw std::out_of_range(T::TypeName);
        return catalog;
    }

    template <typename T>
    void registerCatalog(std::shared_ptr<const T> catalog) {
        if (!catalog) throw std::invalid_argument("null asset catalog");
        catalogs.insert_or_assign(T::TypeName, std::move(catalog));
    }

   private:
    std::unordered_map<std::string, std::any> catalogs;
    std::unordered_map<std::string, uint64_t> fingerprints;

   protected:
    std::unordered_map<std::string, std::unique_ptr<IDataStorage>> dataStorages;
    using LoaderFunc = std::function<void(IAssets&, const Json&)>;
    std::unordered_map<std::string, LoaderFunc> loaders;
};

template <typename T>
void IAssets::registerDataType() {
    const std::string& typeName = T::TypeName;
    T::counter = 1;
    fingerprints[typeName] = 14695981039346656037ull;
    dataStorages[typeName] = std::make_unique<DataStorage<T>>();

    loaders[typeName] = [typeName](IAssets& rm, const Json& j) {
        auto& storage =
            static_cast<DataStorage<T>&>(*rm.dataStorages[typeName]);

        if (!j.is_array())
            throw std::runtime_error(typeName + ": expected data array");
        for (const auto& entry : j) {
            T item = entry.get<T>();  // requires from_json
            if (storage.indexByName.contains(item.name))
                throw std::runtime_error(typeName + ": duplicate name " +
                                         item.name);
            if (storage.items.size() >=
                std::numeric_limits<decltype(item.id)>::max())
                throw std::runtime_error(typeName + ": ID capacity exceeded");
            item.id = static_cast<decltype(item.id)>(storage.items.size() + 1);
            T::counter =
                item.id == std::numeric_limits<decltype(item.id)>::max()
                    ? 0
                    : item.id + 1;
            storage.indexByName[item.name] = storage.items.size();
            storage.items.push_back(std::move(item));
            auto& hash = rm.fingerprints.at(typeName);
            for (unsigned char c : entry.dump())
                hash = (hash ^ c) * 1099511628211ull;
        }
    };
}

template <typename T>
const DataStorage<T>& IAssets::getStorage() const {
    auto it = dataStorages.find(T::TypeName);
    return static_cast<const DataStorage<T>&>(*it->second);
}