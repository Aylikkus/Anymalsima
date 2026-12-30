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

namespace {
struct Input {
    const Region& region;
    bool ocean;
    std::span<const uint8_t> membership{};
    const World* world = nullptr;
    const std::vector<bool>* oceans = nullptr;
    bool rotated = false;
};

bool matches(const Predicate& p, const Input& input) {
    auto child = [&](const Predicate& term) { return matches(term, input); };
    auto range = [&](double value) {
        return value >= p.low && value <= p.high;
    };
    const auto& r = input.region;
    switch (p.test) {
        case Test::All:
            return std::ranges::all_of(p.children, child);
        case Test::Any:
            return std::ranges::any_of(p.children, child);
        case Test::Not:
            return !child(p.children.front());
        case Test::Feature:
        case Test::Tag:
            return std::ranges::any_of(p.ids, [&](Id id) {
                if (!input.membership.empty()) return input.membership[id] != 0;
                if (!input.world)
                    throw std::logic_error("missing membership input");
                const auto& context = *input.world->featureContext;
                return context.pool.contains(r.features,
                                             context.catalog->references[id]);
            });
        case Test::Neighbor: {
            if (!input.world) throw std::logic_error("missing neighbor input");
            const auto& w = *input.world;
            auto image = w.topology().canonicalRegion(
                int64_t(r.coord.x) + p.dx, int64_t(r.coord.y) + p.dz);
            if (image.canonicalZ < 0 || image.canonicalZ >= w.height)
                return false;
            size_t i = size_t(image.canonicalZ) * w.width + image.canonicalX;
            bool ocean =
                input.oceans && !input.oceans->empty() && input.oceans->at(i);
            return matches(p.children.front(),
                           {w.regions.at(i),
                            ocean,
                            {},
                            &w,
                            input.oceans,
                            image.turn == SurfaceTurn::Rotate180});
        }
        case Test::Land:
            return p.mask.test(size_t(r.land));
        case Test::Vegetation:
            return p.mask.test(size_t(r.vegetation));
        case Test::Biome:
            return p.mask.test(size_t(r.biome));
        case Test::Crust:
            return p.mask.test(size_t(r.crust));
        case Test::Flow: {
            size_t direction = size_t(r.river.flow);
            if (input.rotated && direction) direction = 1 + (direction + 3) % 8;
            return p.mask.test(direction);
        }
        case Test::Ocean:
            return p.mask.test(input.ocean);
        case Test::Height:
            return range(r.height);
        case Test::Elevation:
            return range(r.land_height_sea_m);
        case Test::WaterDistance:
            return range(r.water_distance);
        case Test::Temperature:
            return range(r.temperature_c);
        case Test::Humidity:
            return range(r.humidity);
        case Test::Strength:
            return range(r.river.strength);
    }
    throw std::logic_error("invalid regional predicate");
}
}  // namespace

bool Rule::matchesFields(const Region& region, bool ocean) const {
    return matches(when, {region, ocean});
}

RegionalEvaluator::RegionalEvaluator(const World& world,
                                     const std::vector<bool>* oceans)
    : world(world),
      oceans(oceans),
      noise(world),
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
    bool match =
        matches(rule.when, {region, ocean, membership, &world, oceans});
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

void RegionalEvaluator::place(Region& region, bool ocean, Stage stage,
                              Members& result) {
    const auto& refs = context->catalog->references;
    for (size_t i = 0; i < refs.size(); ++i)
        membership[i] = context->pool.contains(region.features, refs[i]);
    for (const auto& rule : context->rules(stage)) {
        // Marine ice stays native until the water and climate migration.
        const auto flag = refs[rule.writer].flag;
        if (flag == FeatureMask::SEA_ICE || flag == FeatureMask::ICE_SHEET)
            continue;
        apply(rule, region, ocean);
    }
    result.clear();
    for (size_t i = 0; i < refs.size(); ++i)
        if (refs[i].flag == FeatureMask::None) {
            if (membership[i]) result.push_back(refs[i].key);
        } else if (membership[i])
            region.addFeature(refs[i].flag);
        else
            region.removeFeature(refs[i].flag);
}

void publishRegional(World& world, Stage stage,
                     const std::function<bool()>& cancelled,
                     const std::vector<bool>& ocean) {
    const auto& context = world.featureContext;
    if (!context || context->rules(stage).empty()) return;
    // A cancelled stage never invalidates earlier preview or halo handles.
    struct Candidate {
        Set set;
        VegetationType vegetation;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(world.regions.size());
    RegionalEvaluator evaluator(world, &ocean);
    Builder builder;
    Members members;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        if (i % world.width == 0 && cancelled && cancelled()) return;
        auto r = world.regions[i];
        evaluator.place(r, !ocean.empty() && ocean.at(i), stage, members);
        r.features.overflow = builder.intern(members);
        candidates.push_back({r.features, r.vegetation});
    }
    auto next = context;
    if (context->pool.sets.size() > 1 || builder.pool.sets.size() > 1)
        next = std::make_shared<const Context>(context->catalog, context->shape,
                                               context->seed,
                                               std::move(builder.pool));
    for (size_t i = 0; i < candidates.size(); ++i) {
        world.regions[i].features = candidates[i].set;
        world.regions[i].vegetation = candidates[i].vegetation;
    }
    world.featureContext = std::move(next);
}
}  // namespace features
