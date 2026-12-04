#include "world/preview/preview_trees.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <limits>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>

#include "core/measurement.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/save/save_catalog.hpp"
#include "world/trees/tree_foliage_builder.hpp"
#include "world/trees/tree_generator.hpp"

namespace preview_trees {
namespace {

constexpr size_t MaxLandmarkLimbs = 192;
constexpr size_t MaxLandmarkCrowns = 16384;
constexpr int LandmarkShapeVariants = 4;
constexpr int LandmarkAtlasCells = 24;

struct Point {
    float x, y, depth;
};

uint64_t crownCellKey(int x, int z) {
    return (uint64_t(uint32_t(x)) << 32) | uint32_t(z);
}

struct CrownAccum {
    double x = 0, y = 0, z = 0, weight = 0, radiusSquared = 0;
};

// Merge neighbouring generated clumps into canopy masses for the atlas
// silhouette. The closer maps deliberately draw no foliage: leaves are not
// walkable blocks and must not hide the ground the player will visit.
std::vector<preview_symbols::LandmarkCrown> mergeLandmarkCrowns(
    const std::vector<preview_symbols::LandmarkCrown>& crowns,
    float crownRadius, int cellsPerAxis) {
    if (crowns.empty()) return {};
    const float cell =
        std::max(2.0f, 2.0f * crownRadius / float(std::max(1, cellsPerAxis)));
    std::unordered_map<uint64_t, CrownAccum> cells;
    cells.reserve(crowns.size());
    for (const auto& crown : crowns) {
        const int cx = int(std::floor((crown.x + crownRadius) / cell));
        const int cz = int(std::floor((crown.z + crownRadius) / cell));
        CrownAccum& accum = cells[crownCellKey(cx, cz)];
        const double area = double(crown.radius) * crown.radius;
        accum.x += double(crown.x) * area;
        accum.z += double(crown.z) * area;
        accum.y = std::max(accum.y, double(crown.y));
        accum.weight += area;
        accum.radiusSquared += area;
    }
    std::vector<preview_symbols::LandmarkCrown> merged;
    merged.reserve(cells.size());
    for (const auto& [key, accum] : cells) {
        (void)key;
        if (accum.weight <= 0.0) continue;
        merged.push_back(
            {float(accum.x / accum.weight), float(accum.y),
             float(accum.z / accum.weight),
             float(std::min(double(cell) * 0.7,
                            std::sqrt(std::max(accum.radiusSquared, 1e-6))))});
    }
    return merged;
}

// Keep the real limbs and foliage masses, but at map scale. The trunk and
// major limbs survive; twigs and the youngest shed foliage do not. Neighbouring
// crown clumps merge into the compact masses stored for the atlas silhouette.
preview_symbols::LandmarkShape makeLandmarkShape(const TreeSkeleton& skeleton,
                                                 int rotation) {
    // The generated quarter turns only rotate positions. Reduce the shared
    // variant directly, preserving the rotated crown grid without copying
    // the full skeleton or generating the same geometry a second time.
    const auto turn = [rotation](TreeVec v) {
        switch (rotation) {
            case 1:
                return TreeVec{v.z, v.y, -v.x};
            case 2:
                return TreeVec{-v.x, v.y, -v.z};
            case 3:
                return TreeVec{-v.z, v.y, v.x};
            default:
                return v;
        }
    };
    preview_symbols::LandmarkShape shape;
    shape.height = skeleton.height;
    shape.trunkRadius = skeleton.trunkRadius;

    const float minimumLimb = std::max(0.35f, skeleton.crownRadius * 0.004f);
    for (const TreeSegment& segment : skeleton.segments) {
        if (!segment.live()) continue;
        if (segment.flags & (TreeSegment::RootPlate | TreeSegment::RootCollar |
                             TreeSegment::StiltRoot))
            continue;
        const float weight = std::max(segment.r0, segment.r1);
        if (weight < minimumLimb) continue;
        const auto a = turn(segment.a), b = turn(segment.b);
        shape.limbs.push_back(
            {a.x, a.y, a.z, b.x, b.y, b.z, segment.r0, segment.r1});
    }
    if (shape.limbs.size() > MaxLandmarkLimbs) {
        std::nth_element(shape.limbs.begin(),
                         shape.limbs.begin() + MaxLandmarkLimbs,
                         shape.limbs.end(), [](const auto& a, const auto& b) {
                             return std::max(a.ar, a.br) > std::max(b.ar, b.br);
                         });
        shape.limbs.resize(MaxLandmarkLimbs);
    }

    std::vector<preview_symbols::LandmarkCrown> detailedCrowns;
    const float minimumCrown = std::max(0.25f, skeleton.crownRadius * 0.002f);
    for (const TreeFoliageSite& site : skeleton.foliage) {
        if (site.pruned || !std::isinf(site.death)) continue;
        const float radius = site.size * 0.5f;
        if (radius < minimumCrown) continue;
        const auto position = turn(site.position);
        detailedCrowns.push_back({position.x, position.y, position.z, radius});
    }
    if (detailedCrowns.size() > MaxLandmarkCrowns) {
        std::nth_element(
            detailedCrowns.begin(), detailedCrowns.begin() + MaxLandmarkCrowns,
            detailedCrowns.end(),
            [](const auto& a, const auto& b) { return a.radius > b.radius; });
        detailedCrowns.resize(MaxLandmarkCrowns);
    }

    float radius = 0.0f;
    const auto include = [&](float x, float y, float z, float r) {
        (void)y;
        radius = std::max(radius, std::hypot(x, z) + r);
    };
    for (const auto& limb : shape.limbs) {
        include(limb.ax, limb.ay, limb.az, limb.ar);
        include(limb.bx, limb.by, limb.bz, limb.br);
        shape.height = std::max(shape.height, std::max(limb.ay, limb.by));
    }
    for (const auto& crown : detailedCrowns)
        include(crown.x, crown.y, crown.z, crown.radius);
    shape.radius = radius;

    shape.crowns = mergeLandmarkCrowns(detailedCrowns, skeleton.crownRadius,
                                       LandmarkAtlasCells);
    if (shape.crowns.empty()) shape.crowns = std::move(detailedCrowns);
    const auto byHeight = [](const auto& a, const auto& b) {
        if (a.y != b.y) return a.y < b.y;
        if (a.z != b.z) return a.z < b.z;
        return a.x < b.x;
    };
    std::sort(shape.crowns.begin(), shape.crowns.end(), byHeight);
    return shape;
}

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

std::vector<TreeLandmark> drawableLandmarks(
    const TreeSpeciesTable& table, const World& world, const IAssets& assets,
    std::span<const TreeLandmark> sites,
    const std::function<bool()>& cancelled) {
    std::vector<TreeLandmark> result;
    SurfaceInputCache inputs(96);
    for (const auto& site : sites) {
        if (cancelled && cancelled()) return {};
        const auto* rule = table.find(site.species);
        if (!rule) continue;
        const Vec2u region{unsigned(site.x / WorldWrap::RegionSize),
                           unsigned(site.z / WorldWrap::RegionSize)};
        const auto terrain = inputs.neighborhood(world, region, assets);
        const TerrainSampler sampler(terrain);
        if (treeLandmarkBase(*rule, site, terrain, sampler))
            result.push_back(site);
    }
    return result;
}

void buildLandmarkSymbols(const TreeSpeciesTable& table,
                          const std::vector<TreeLandmark>& sites,
                          preview_symbols::Data& data,
                          const std::function<bool()>& cancelled) {
    data.landmarkTrees.clear();
    data.landmarkShapes.clear();
    std::unordered_map<uint32_t, uint32_t> shapeIndex;
    data.landmarkTrees.reserve(sites.size());
    for (const TreeLandmark& site : sites) {
        if (cancelled && cancelled()) return;
        const TreeSpeciesRule* rule = table.find(site.species);
        if (!rule) continue;
        const uint8_t variant = uint8_t(site.hash % LandmarkShapeVariants);
        const uint8_t rotation = uint8_t((site.hash >> 8) & 3u);
        const uint32_t key = uint32_t(site.species) | (uint32_t(variant) << 8) |
                             (uint32_t(rotation) << 16);
        uint32_t shape = static_cast<uint32_t>(-1);
        if (const auto found = shapeIndex.find(key);
            found != shapeIndex.end()) {
            shape = found->second;
        } else {
            if (const TreeSkeletonPtr skeleton =
                    table.variant(site.species, variant, 0)) {
                preview_symbols::LandmarkShape reduced =
                    makeLandmarkShape(*skeleton, rotation);
                if (reduced.valid()) {
                    shape = uint32_t(data.landmarkShapes.size());
                    data.landmarkShapes.push_back(std::move(reduced));
                }
            }
            shapeIndex.emplace(key, shape);
        }
        preview_symbols::LandmarkTree mark;
        mark.x = double(site.x);
        mark.z = double(site.z);
        mark.species = site.species;
        mark.identity = site.hash;
        mark.rotation = rotation;
        mark.variant = variant;
        mark.shape = shape;
        if (shape != static_cast<uint32_t>(-1) &&
            shape < data.landmarkShapes.size()) {
            const auto& built = data.landmarkShapes[shape];
            mark.radius = std::max(built.radius, built.trunkRadius);
            mark.height = built.height;
        } else {
            mark.radius = rule->species.extent();
            mark.height = rule->species.size.height_m.max;
        }
        data.landmarkTrees.push_back(mark);
    }

    size_t shapeBytes = 0;
    size_t limbCount = 0;
    size_t crownCount = 0;
    for (const auto& shape : data.landmarkShapes) {
        shapeBytes += shape.bytes();
        limbCount += shape.limbs.size();
        crownCount += shape.crowns.size();
    }
    anym::measure::count("preview landmark shapes", data.landmarkShapes.size());
    anym::measure::count("preview landmark limbs", limbCount);
    anym::measure::count("preview landmark crowns", crownCount);
    anym::measure::noteScalar("preview landmark shape bytes", shapeBytes);
}

Sampler::Sampler(const World& world, const IAssets& assets,
                 std::shared_ptr<const std::vector<TreeLandmark>> landmarks,
                 std::shared_ptr<SurfaceInputCache> terrain)
    : Sampler(world, assets, std::move(landmarks), std::move(terrain),
              std::make_shared<const TreeSpeciesTable>(assets)) {}

Sampler::Sampler(const World& world, const IAssets& assets,
                 std::shared_ptr<const std::vector<TreeLandmark>> landmarks,
                 std::shared_ptr<SurfaceInputCache> terrain,
                 std::shared_ptr<const TreeSpeciesTable> rules)
    : world(world),
      assets(assets),
      landmarks(std::move(landmarks)),
      terrain(std::move(terrain)),
      table(std::move(rules)) {}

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

std::unordered_map<uint8_t, Sprite> Sampler::bakeAtlasSprites(
    std::span<const preview_symbols::TreeMark> marks) {
    anym::measure::ScopedPhase phase("Preview atlas/bake tree sprites");
    for (const auto& mark : marks) sprite(mark.species);
    return std::exchange(sprites, {});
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
    anym::measure::ScopedPhase phase("Preview atlas/ordinary tree placement");
    std::vector<preview_symbols::TreeMark> result;
    if (table->empty()) return result;
    std::vector<Vec2u> patches;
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
            patches.push_back(best->coord);
        }
    }
    if (patches.empty()) return result;

    std::vector<std::optional<preview_symbols::TreeMark>> marks(patches.size());
    std::atomic_size_t next = 0;
    auto sample = [&](Sampler& sampler) {
        while (!cancelled || !cancelled()) {
            const size_t i = next.fetch_add(1, std::memory_order_relaxed);
            if (i >= patches.size()) return;
            const auto coord = patches[i];
            const auto& placed = sampler.region(int(coord.x), int(coord.y));
            if (!placed.empty()) marks[i] = placed.front();
        }
    };
    // One bounded region job per lane. Inputs and variants are shared;
    // terrain scratch and the small region cache are local to each lane.
    const unsigned helpers =
        std::min({3u, unsigned(patches.size() - 1),
                  std::max(1u, std::thread::hardware_concurrency()) - 1});
    std::vector<std::future<void>> jobs;
    for (unsigned i = 0; i < helpers; ++i)
        jobs.push_back(std::async(std::launch::async, [&] {
            Sampler sampler(world, assets, landmarks, terrain, table);
            sample(sampler);
        }));
    sample(*this);
    for (auto& job : jobs) job.get();
    if (cancelled && cancelled()) return {};
    for (const auto& mark : marks)
        if (mark) result.push_back(*mark);
    return result;
}

}  // namespace preview_trees
