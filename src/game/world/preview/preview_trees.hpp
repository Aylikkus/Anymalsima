#pragma once

#include <array>
#include <memory>
#include <unordered_map>

#include "world/preview/preview_symbols.hpp"

class IAssets;
class World;
class TreeSpeciesTable;
class SurfaceInputCache;
struct TreeLandmark;
struct FloraMesh;

namespace preview_trees {

struct Sprite {
    static constexpr int Size = 64;
    static constexpr float Ground = .83f;
    std::array<uint8_t, Size * Size * 4> rgba{};
    bool visible = false;
};

Sprite bake(const FloraMesh& mesh, const IAssets& assets);

// Fill `data.landmarkTrees` and `data.landmarkShapes` from the placed
// massive-tree sites. A shape carries the generated major limbs and foliage
// masses for one species/variant/rotation, so the atlas, regional and site
// views project the same tree instead of drawing one generic crown.
void buildLandmarkSymbols(const TreeSpeciesTable& table,
                          const std::vector<TreeLandmark>& sites,
                          preview_symbols::Data& data,
                          const std::function<bool()>& cancelled = {});

// Select the placed sites with a dry gameplay footing before making symbols.
std::vector<TreeLandmark> drawableLandmarks(
    const TreeSpeciesTable& table, const World& world, const IAssets& assets,
    std::span<const TreeLandmark> sites,
    const std::function<bool()>& cancelled);

// One cache per worker. Each region stores already-thinned, starting-day
// placements. Every view uses the same species mesh as the gameplay renderer.
class Sampler {
   public:
    Sampler(const World& world, const IAssets& assets,
            std::shared_ptr<const std::vector<TreeLandmark>> landmarks,
            std::shared_ptr<SurfaceInputCache> terrain);
    const Sprite* sprite(uint8_t species);
    std::unordered_map<uint8_t, Sprite> bakeAtlasSprites(
        std::span<const preview_symbols::TreeMark> marks);
    std::vector<preview_symbols::TreeMark> view(
        double x0, double z0, double x1, double z1, bool site,
        const std::function<bool()>& cancelled);
    std::vector<preview_symbols::TreeMark> atlas(
        const std::function<bool()>& cancelled);

   private:
    Sampler(const World& world, const IAssets& assets,
            std::shared_ptr<const std::vector<TreeLandmark>> landmarks,
            std::shared_ptr<SurfaceInputCache> terrain,
            std::shared_ptr<const TreeSpeciesTable> table);
    const std::vector<preview_symbols::TreeMark>& region(int x, int z);

    const World& world;
    const IAssets& assets;
    std::shared_ptr<const std::vector<TreeLandmark>> landmarks;
    std::shared_ptr<SurfaceInputCache> terrain;
    std::shared_ptr<const TreeSpeciesTable> table;
    std::unordered_map<uint64_t, std::vector<preview_symbols::TreeMark>>
        regions;
    std::unordered_map<uint8_t, Sprite> sprites;
};

}  // namespace preview_trees
