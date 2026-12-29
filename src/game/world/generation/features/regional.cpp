#include "regional.hpp"

#include <algorithm>
#include <stdexcept>

#include "world/generation/soil_generator.hpp"

namespace features {
RegionalNoise::RegionalNoise(const World& world)
    : context(world.featureContext),
      width(world.width),
      height(world.height),
      surface(SurfaceField::fromWorld(world)) {
    if (!context || context->shape != world.shape || width <= 0 ||
        height <= 0 || !validWorldDimensions(world.shape, width, height))
        throw std::invalid_argument("regional noise needs a bound world");
    cache.resize(context->catalog->noiseFields.size());
    if (!world.isSphere() && !cache.empty()) perlin.emplace(context->seed);
}

double RegionalNoise::sample(Id field, int x, int z) {
    if (x < 0 || x >= width || z < 0 || z >= height)
        throw std::out_of_range("noncanonical noise coordinates");
    auto& entry = cache.at(field);
    if (entry.x == x && entry.z == z) return entry.value;
    const auto& spec = context->catalog->noiseFields[field];
    double value;
    if (context->shape == WorldShape::Torus) {
        const auto& n = std::get<TorusNoise>(spec);
        // The legacy offsets multiply the signed seed before division.
        const auto seed = static_cast<int32_t>(context->seed);
        const float sx = x + seed * n.seedX;
        const float sz = z + seed * n.seedZ;
        value = perlin->fbmTileable(sx / n.scaleRegions, sz / n.scaleRegions,
                                    width / n.scaleRegions,
                                    height / n.scaleRegions);
    } else {
        constexpr double side = WorldWrap::RegionSize;
        const auto direction = sphere_octahedral::directionFromAtlas(
            (x + .5) * side, (z + .5) * side, int(width * side));
        value = surface.sphereValue(
            direction, std::get<SphereNoise>(spec).frequency, context->seed);
    }
    entry = {x, z, value};
    return value;
}

RegionalEvaluator::RegionalEvaluator(const World& world)
    : noise(world),
      context(world.featureContext),
      membership(context->catalog->keys.size()) {}

VegetationType RegionalEvaluator::evaluate(Region region, bool ocean,
                                           Stage through) {
    std::ranges::fill(membership, 0);
    // Every scheduled writer overwrites its slot before any read of it.
    for (size_t s = 0; s <= size_t(through); ++s) {
        for (const auto& rule : context->rules(Stage(s))) {
            bool match = rule.matchesFields(region, ocean);
            if (match && rule.prerequisite)
                match = contains(*rule.prerequisite) != rule.exclude;
            if (match && rule.noise)
                match = rule.noise->range.contains(noise.sample(
                    rule.noise->field, region.coord.x, region.coord.y));
            if (match && rule.roll)
                match = SoilGenerator::unit(region.coord.x, region.coord.y,
                                            context->seed ^ rule.roll->salt) <
                        rule.roll->below;
            membership[rule.writer] = match;
            if (match && rule.clearFeature) membership[*rule.clearFeature] = 0;
            if (match && rule.clearVegetation)
                region.vegetation = VegetationType::NONE;
        }
    }
    return region.vegetation;
}
}  // namespace features
