#include "render/model_cache.hpp"

#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "utils/stable_hash.hpp"

namespace anym::render {
namespace {

bool hashFile(const std::filesystem::path& path, std::uint64_t& result) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (length < 0) return false;
    input.seekg(0, std::ios::beg);
    std::string bytes(static_cast<std::size_t>(length), '\0');
    if (length > 0) input.read(bytes.data(), length);
    if (!input && length > 0) return false;
    result = stable_hash::fnv1a64(bytes);
    return true;
}

std::filesystem::path assetDirectory(const std::filesystem::path& assetRoot) {
    return (assetRoot.empty() ? std::filesystem::current_path() : assetRoot) /
           "assets";
}

}  // namespace

struct ModelCache::Impl {
    struct Entry {
        std::uint64_t sourceHash = 0;
        std::shared_ptr<const ModelAsset> asset;
    };

    explicit Impl(ModelImportOptions value) : options(std::move(value)) {}

    ModelImportOptions options;
    mutable std::mutex mutex;
    std::map<std::string, Entry> entries;
};

ModelCache::ModelCache(ModelImportOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

ModelCache::~ModelCache() = default;

std::shared_ptr<const ModelAsset> ModelCache::load(
    const std::filesystem::path& asset_root, std::string_view relative_path,
    std::string* error) {
    if (error) error->clear();
    std::string resolveError;
    const std::filesystem::path resolved =
        resolveAssetPath(asset_root, relative_path, &resolveError);
    if (resolved.empty()) {
        if (error) *error = std::move(resolveError);
        return nullptr;
    }
    std::error_code canonicalError;
    const std::filesystem::path canonical =
        std::filesystem::weakly_canonical(resolved, canonicalError);
    if (canonicalError) {
        if (error) *error = canonicalError.message();
        return nullptr;
    }
    std::uint64_t sourceHash = 0;
    if (!hashFile(canonical, sourceHash)) {
        if (error) *error = "cannot read model source " + canonical.string();
        return nullptr;
    }

    const std::filesystem::path dependencyRoot =
        impl_->options.asset_root.empty() ? assetDirectory(asset_root)
                                          : impl_->options.asset_root;
    std::lock_guard lock(impl_->mutex);
    const std::string key = canonical.generic_string();
    if (const auto found = impl_->entries.find(key);
        found != impl_->entries.end()) {
        const auto& entry = found->second;
        bool valid = entry.sourceHash == sourceHash;
        if (valid) {
            for (const ModelDependency& dependency :
                 entry.asset->dependencies) {
                std::uint64_t hash = 0;
                if (!hashFile(dependencyRoot /
                                  std::filesystem::path(
                                      std::string(dependency.relative_path)),
                              hash) ||
                    hash != dependency.hash) {
                    valid = false;
                    break;
                }
            }
        }
        if (valid) return entry.asset;
    }

    ModelImportOptions options = impl_->options;
    if (options.asset_root.empty()) options.asset_root = dependencyRoot;
    ModelImportResult imported = importModel(canonical, options);
    if (!imported) {
        if (error) *error = std::move(imported.error);
        return nullptr;
    }
    impl_->entries[key] = {sourceHash, imported.asset};
    return imported.asset;
}

void ModelCache::clear() {
    std::lock_guard lock(impl_->mutex);
    impl_->entries.clear();
}

std::size_t ModelCache::size() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->entries.size();
}

const ModelImportOptions& ModelCache::options() const { return impl_->options; }

}  // namespace anym::render
