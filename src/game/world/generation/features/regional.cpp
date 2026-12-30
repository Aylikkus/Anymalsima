#include "regional.hpp"

#include <algorithm>
#include <stdexcept>

#include "generation/noise_3d.hpp"
#include "world/generation/soil_generator.hpp"

namespace features {
StandingWater::StandingWater(const World& world)
    : context(world.featureContext) {
    if (context)
        if (auto tag = context->catalog->findTag("standing_water"))
            taggedIds = context->catalog->taggedFeatures(*tag);
}
bool StandingWater::tagged(const Region& region) const {
    return std::ranges::any_of(taggedIds, [&](Id id) {
        return region.hasFeature(context->catalog->references[id],
                                 context.get());
    });
}
bool StandingWater::contains(const Region& region) const {
    return region.hasFeature(FeatureMask::SWAMP | FeatureMask::MARSH |
                             FeatureMask::OASIS | FeatureMask::LAKE |
                             FeatureMask::DELTA) ||
           tagged(region);
}

RegionalNoise::RegionalNoise(const World& world)
    : context(world.featureContext),
      width(world.width),
      height(world.height),
      surface(SurfaceField::fromWorld(world)) {
    if (!context || context->shape != world.shape || width <= 0 ||
        height <= 0 || !validWorldDimensions(world.shape, width, height))
        throw std::invalid_argument("regional noise needs a bound world");
    cache.resize(context->catalog->noiseFields.size());
    perlin.resize(context->catalog->noiseFields.size());
}

double RegionalNoise::sample(Id field, int x, int z) {
    if (x < 0 || x >= width || z < 0 || z >= height)
        throw std::out_of_range("noncanonical noise coordinates");
    auto& entry = cache.at(field);
    if (entry.x == x && entry.z == z) return entry.value;
    const auto& spec = context->catalog->noiseFields[field];
    double value;
    if (context->shape == WorldShape::Torus) {
        if (const auto* n = std::get_if<TorusNoise>(&spec)) {
            const uint32_t seed = context->seed ^ n->seedSalt;
            auto& noise = perlin.at(field);
            if (!noise) noise.emplace(seed);
            // The legacy offsets multiply the signed seed before division.
            const auto signedSeed = static_cast<int32_t>(seed);
            const float sx = x + signedSeed * n->seedX;
            const float sz = z + signedSeed * n->seedZ;
            value = noise->fbmTileable(
                sx / n->scaleRegions, sz / n->scaleRegions,
                width / n->scaleRegions, height / n->scaleRegions);
        } else {
            const auto& valueNoise = std::get<TorusValueNoise>(spec);
            const uint32_t seed = context->seed ^ valueNoise.seedSalt;
            const auto signedSeed = static_cast<int32_t>(seed);
            const float sx = x + signedSeed * valueNoise.seedX;
            const float sz = z + signedSeed * valueNoise.seedZ;
            value = SoilGenerator::field(sx, sz, valueNoise.scaleRegions, seed,
                                         width, height);
        }
    } else {
        constexpr double side = WorldWrap::RegionSize;
        const auto direction = sphere_octahedral::directionFromAtlas(
            (x + .5) * side, (z + .5) * side, int(width * side));
        if (const auto* n = std::get_if<SphereNoise>(&spec)) {
            value = surface.sphereValue(direction, n->frequency,
                                        context->seed ^ n->seedSalt);
        } else {
            const auto& valueNoise = std::get<SphereValueNoise>(spec);
            const double frequency = valueNoise.frequency;
            value = generation::Noise3D(context->seed ^ valueNoise.seedSalt)
                        .value(direction.x * frequency, direction.y * frequency,
                               direction.z * frequency);
        }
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
            apply(rule, region, ocean);
        }
    }
    return region.vegetation;
}

void RegionalEvaluator::apply(const Rule& rule, Region& region, bool ocean) {
    bool match = rule.matchesFields(region, ocean);
    if (match && rule.prerequisite)
        match = contains(*rule.prerequisite) != rule.exclude;
    if (match && rule.noise)
        match = rule.noise->range.contains(
            noise.sample(rule.noise->field, region.coord.x, region.coord.y));
    if (match && rule.roll)
        match = SoilGenerator::unit(region.coord.x, region.coord.y,
                                    context->seed ^ rule.roll->salt) <
                rule.roll->below;
    membership[rule.writer] = match;
    if (match) {
        for (Id cleared : rule.clearFeatures) membership[cleared] = 0;
        if (rule.vegetationWrite) region.vegetation = *rule.vegetationWrite;
    }
}

void RegionalEvaluator::extend(Region& region, bool ocean, Stage stage,
                               Members& result) {
    const auto& refs = context->catalog->references;
    for (size_t i = 0; i < refs.size(); ++i)
        membership[i] = context->pool.contains(region.features, refs[i]);
    for (const auto& rule : context->rules(stage)) {
        if (refs[rule.writer].flag != FeatureMask::None) continue;
        apply(rule, region, ocean);
        if (contains(rule.writer))
            for (auto id : rule.clearFeatures)
                region.removeFeature(refs[id].flag);
    }
    result.clear();
    for (size_t i = 0; i < refs.size(); ++i)
        if (membership[i] && refs[i].flag == FeatureMask::None)
            result.push_back(refs[i].key);
}

void publishExtensions(World& world, Stage stage,
                       const std::function<bool()>& cancelled,
                       const std::vector<bool>& ocean) {
    const auto& context = world.featureContext;
    if (!context ||
        std::ranges::none_of(context->rules(stage), [&](const Rule& rule) {
            return context->catalog->references[rule.writer].flag ==
                   FeatureMask::None;
        }))
        return;
    // A cancelled stage never invalidates earlier preview or halo handles.
    struct Candidate {
        Set set;
        VegetationType vegetation;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(world.regions.size());
    RegionalEvaluator evaluator(world);
    Builder builder;
    Members members;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        if (i % world.width == 0 && cancelled && cancelled()) return;
        auto r = world.regions[i];
        evaluator.extend(r, !ocean.empty() && ocean.at(i), stage, members);
        r.features.overflow = builder.intern(members);
        candidates.push_back({r.features, r.vegetation});
    }
    auto next =
        std::make_shared<const Context>(context->catalog, context->shape,
                                        context->seed, std::move(builder.pool));
    for (size_t i = 0; i < candidates.size(); ++i) {
        world.regions[i].features = candidates[i].set;
        world.regions[i].vegetation = candidates[i].vegetation;
    }
    world.featureContext = std::move(next);
}
}  // namespace features
