#include "world/preview/preview_trees.hpp"

#include <cmath>
#include <limits>

#include "world/generation/surface_sampler.hpp"
#include "world/save/save_catalog.hpp"
#include "world/trees/tree_foliage_builder.hpp"
#include "world/trees/tree_generator.hpp"

namespace preview_trees {
namespace {

struct Point {
    float x, y, depth;
};

Point project(const FoliageVertex& v, float vertical) {
    const float side = .9063f * v.x - .4226f * v.z;
    const float depth = .4226f * v.x + .9063f * v.z;
    return {(.5f + .47f * side) * Sprite::Size,
            (Sprite::Ground - vertical * v.y + .14f * depth) * Sprite::Size,
            depth + .32f * v.y};
}

float cross(Point a, Point b, float x, float y) {
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
}

}  // namespace

Sprite bake(const FloraMesh& mesh, const IAssets& assets) {
    Sprite sprite;
    if (!assets.hasStorage<FoliageMaterial>()) return sprite;
    const auto& materials = assets.getStorage<FoliageMaterial>().items;
    std::array<float, Sprite::Size * Sprite::Size> depths;
    depths.fill(-std::numeric_limits<float>::infinity());
    const float vertical = .66f / std::max(1.f, mesh.height);
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const auto& a = mesh.vertices[mesh.indices[i]];
        const auto& b = mesh.vertices[mesh.indices[i + 1]];
        const auto& c = mesh.vertices[mesh.indices[i + 2]];
        const auto p = project(a, vertical), q = project(b, vertical),
                   r = project(c, vertical);
        const float area = cross(p, q, r.x, r.y);
        if (std::abs(area) < 1e-4f) continue;
        MaterialImage texture;
        if (a.layer >= 0) {
            const auto layer = size_t(a.layer);
            if (layer >= materials.size()) continue;
            texture = assets.materialImage(materials[layer].albedo);
            if (!texture.size.x || !texture.size.y ||
                texture.rgba.size() !=
                    size_t(texture.size.x) * texture.size.y * 4)
                continue;
        }
        const int left =
            std::max(0, int(std::floor(std::min({p.x, q.x, r.x}))));
        const int right =
            std::min(Sprite::Size, int(std::ceil(std::max({p.x, q.x, r.x}))));
        const int top = std::max(0, int(std::floor(std::min({p.y, q.y, r.y}))));
        const int bottom =
            std::min(Sprite::Size, int(std::ceil(std::max({p.y, q.y, r.y}))));
        for (int y = top; y < bottom; ++y) {
            for (int x = left; x < right; ++x) {
                const float u = cross(q, r, x + .5f, y + .5f) / area;
                const float v = cross(r, p, x + .5f, y + .5f) / area;
                const float w = 1.f - u - v;
                if (std::min({u, v, w}) < 0) continue;
                const float depth = u * p.depth + v * q.depth + w * r.depth;
                const size_t j = size_t(y) * Sprite::Size + x;
                if (depth <= depths[j]) continue;
                const uint8_t* texel = nullptr;
                if (!texture.rgba.empty()) {
                    const auto sample = [&](float ua, float ub, float uc,
                                            unsigned n) {
                        return std::min(
                            n - 1,
                            unsigned(std::max(0.f, u * ua + v * ub + w * uc) *
                                     n));
                    };
                    const auto tx = sample(a.u, b.u, c.u, texture.size.x);
                    const auto ty = sample(a.v, b.v, c.v, texture.size.y);
                    texel =
                        &texture.rgba[(size_t(ty) * texture.size.x + tx) * 4];
                    if (texel[3] < 80) continue;
                }
                depths[j] = depth;
                for (int channel = 0; channel < 3; ++channel) {
                    const int shift = channel * 8;
                    const float tint = u * ((a.color >> shift) & 255) +
                                       v * ((b.color >> shift) & 255) +
                                       w * ((c.color >> shift) & 255);
                    const float albedo = texel ? texel[channel] / 255.f : 1.f;
                    sprite.rgba[j * 4 + channel] = uint8_t(std::clamp(
                        tint * (.56f + .55f * albedo) + 17.f, 0.f, 255.f));
                }
                sprite.rgba[j * 4 + 3] = texel ? texel[3] : 255;
                sprite.visible = true;
            }
        }
    }
    return sprite;
}

Sampler::Sampler(const World& world, const IAssets& assets,
                 std::shared_ptr<const std::vector<TreeLandmark>> landmarks,
                 std::shared_ptr<SurfaceInputCache> terrain)
    : world(world),
      assets(assets),
      landmarks(std::move(landmarks)),
      terrain(std::move(terrain)),
      table(std::make_shared<const TreeSpeciesTable>(assets)) {}

const Sprite* Sampler::sprite(uint8_t species) {
    auto [it, added] = sprites.try_emplace(species);
    if (added && assets.hasStorage<FoliageMaterial>()) {
        const auto* rule = table->find(species);
        const auto shape = table->variant(species, 0, 0);
        if (rule && shape)
            it->second = bake(tree_foliage::buildBillboard(
                                  *shape, rule->species,
                                  assets.getStorage<FoliageMaterial>()),
                              assets);
    }
    return it->second.visible ? &it->second : nullptr;
}

const std::vector<preview_symbols::TreeMark>& Sampler::region(int x, int z) {
    const auto wrap = world.wrap();
    x = int(wrap.wrapRegion(x));
    z = wrap.wrapsZ() ? int(wrap.wrapRegionZ(z))
                      : std::clamp(z, 0, world.height - 1);
    const auto key = uint64_t(z) * world.width + x;
    if (auto it = regions.find(key); it != regions.end()) return it->second;
    if (regions.size() >= 256) regions.clear();
    auto& result = regions[key];
    if (table->empty()) return result;
    const auto& cell = world.regions[key];
    if (cell.land_height_m < SEA_LEVEL_Y - 8) return result;
    const Vec2u coord{unsigned(x), unsigned(z)};
    const auto input = terrain->neighborhood(world, coord, assets);
    std::vector<TreeLandmark> near;
    if (landmarks)
        for (const auto& tree : *landmarks)
            if (std::abs(wrap.deltaRegion(tree.x / WorldWrap::RegionSize, x)) <=
                    2 &&
                std::abs(
                    wrap.deltaRegionZ(tree.z / WorldWrap::RegionSize, z)) <= 2)
                near.push_back(tree);
    for (const auto& tree : regionBillboards(
             {table.get(), &input, coord, treeGenerationSeed(world), &near})) {
        const double age = (save_catalog::NewWorldStartDay - tree.birthDay) *
                           soil_quality::growthRate(tree.soilQuality);
        if (age <= 0 || age >= tree.lifespan) continue;
        const double progress = std::clamp(age / tree.maturity, 0., 1.);
        const float growth = float(1 - std::pow(1 - progress, tree.curve));
        if (growth < .2f) continue;
        result.push_back({tree.x, tree.z, tree.crown * growth, false,
                          tree.species, tree.height * growth});
        if (result.size() == 24) break;
    }
    return result;
}

std::vector<preview_symbols::TreeMark> Sampler::view(
    double x0, double z0, double x1, double z1, bool site,
    const std::function<bool()>& cancelled) {
    std::vector<preview_symbols::TreeMark> result;
    if (table->empty()) return result;
    const int size = WorldWrap::RegionSize;
    const double margin = std::max(double(size) * .75, table->maxExtent() * 2.);
    const int firstZ = int(std::floor((z0 - margin) / size));
    const int lastZ = int(std::floor((z1 + margin) / size));
    const int firstX = int(std::floor((x0 - margin) / size));
    const int lastX = int(std::floor((x1 + margin) / size));
    const auto wrap = world.wrap();
    for (int z = firstZ; z <= lastZ; ++z) {
        if (!wrap.wrapsZ() && (z < 0 || z >= world.height)) continue;
        for (int x = firstX; x <= lastX; ++x) {
            if (cancelled && cancelled()) return {};
            const auto cx = uint32_t(wrap.wrapRegion(x));
            const auto cz = uint32_t(wrap.wrapRegionZ(z));
            // Reuse the same sparse set in every streamed tile. The site
            // can carry more actual crowns at its closer scale.
            if (!site && (cx * 0x61c88647u ^ cz * 0x9e3779b1u ^
                          world.genSettings.feature_seed) %
                                 3u !=
                             0u)
                continue;
            const auto& marks = region(x, z);
            const size_t limit = std::min(marks.size(), size_t(site ? 24 : 3));
            result.insert(result.end(), marks.begin(), marks.begin() + limit);
        }
    }
    return result;
}

std::vector<preview_symbols::TreeMark> Sampler::atlas(
    const std::function<bool()>& cancelled) {
    std::vector<preview_symbols::TreeMark> result;
    if (table->empty()) return result;
    const int stride = std::max(4, std::max(world.width, world.height) / 13);
    for (int z = 0; z < world.height; z += stride) {
        for (int x = 0; x < world.width; x += stride) {
            if (cancelled && cancelled()) return {};
            // Pick a wooded patch inside each window and draw a genuine tree
            // from its gameplay placements. Bound the generation work.
            const Region* best = nullptr;
            float score = -1;
            for (int rz = z; rz < std::min(z + stride, world.height); ++rz)
                for (int rx = x; rx < std::min(x + stride, world.width); ++rx) {
                    const auto& cell =
                        world.regions[size_t(rz) * world.width + rx];
                    if (cell.land_height_m < SEA_LEVEL_Y ||
                        (cell.vegetation != VegetationType::FOREST &&
                         cell.vegetation != VegetationType::RAINFOREST))
                        continue;
                    const float rank = cell.humidity -
                                       float(std::hypot(rx - x - stride * .5,
                                                        rz - z - stride * .5)) /
                                           float(stride) * .35f;
                    if (rank > score) {
                        score = rank;
                        best = &cell;
                    }
                }
            if (!best) continue;
            const auto& marks = region(int(best->coord.x), int(best->coord.y));
            if (!marks.empty()) result.push_back(marks.front());
        }
    }
    return result;
}

}  // namespace preview_trees
