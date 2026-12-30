#include "regional.hpp"

#include <algorithm>
#include <stdexcept>

#include "generation/noise_3d.hpp"
#include "spatial.hpp"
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
            // A neighbor offset is expressed in the predicate's frame. A
            // turned footprint image reverses both axes before canonicalizing.
            const int dx = input.rotated ? -p.dx : p.dx;
            const int dz = input.rotated ? -p.dz : p.dz;
            auto image = w.topology().canonicalRegion(int64_t(r.coord.x) + dx,
                                                      int64_t(r.coord.y) + dz);
            if (image.canonicalZ < 0 || image.canonicalZ >= w.height)
                return false;
            size_t i = size_t(image.canonicalZ) * w.width + image.canonicalX;
            bool ocean =
                input.oceans && !input.oceans->empty() && input.oceans->at(i);
            const bool rotated =
                (image.turn == SurfaceTurn::Rotate180) != input.rotated;
            return matches(
                p.children.front(),
                {w.regions.at(i), ocean, {}, &w, input.oceans, rotated});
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
            if (rule.spatial)
                throw std::logic_error("spatial rules need a world pass");
            apply(rule, region, ocean);
        }
    }
    return region.vegetation;
}

bool RegionalEvaluator::eligible(const Rule& rule, const Region& region,
                                 bool ocean) {
    bool match =
        matches(rule.when, {region, ocean, membership, &world, oceans});
    if (match && rule.prerequisite)
        match = contains(*rule.prerequisite) != rule.exclude;
    if (match && rule.noise)
        match = rule.noise->range.contains(
            noise.sample(rule.noise->field, region.coord.x, region.coord.y));
    return match;
}

void RegionalEvaluator::apply(const Rule& rule, Region& region, bool ocean) {
    bool match = eligible(rule, region, ocean);
    if (match && rule.roll)
        match = SoilGenerator::unit(region.coord.x, region.coord.y,
                                    context->seed ^ rule.roll->salt) <
                rule.roll->below;
    write(rule, region, match);
}

void RegionalEvaluator::write(const Rule& rule, Region& region, bool match) {
    membership[rule.writer] = match;
    if (match) {
        for (Id cleared : rule.clearFeatures) membership[cleared] = 0;
        if (rule.vegetationWrite) region.vegetation = *rule.vegetationWrite;
    }
}

void RegionalEvaluator::load(const Region& region, const Pool& pool) {
    const auto& refs = context->catalog->references;
    for (size_t i = 0; i < refs.size(); ++i)
        membership[i] = pool.contains(region.features, refs[i]);
}

void RegionalEvaluator::collect(Region& region, Members& result) {
    const auto& refs = context->catalog->references;
    result.clear();
    for (size_t i = 0; i < refs.size(); ++i)
        if (refs[i].flag == FeatureMask::None) {
            if (membership[i]) result.push_back(refs[i].key);
        } else if (membership[i])
            region.addFeature(refs[i].flag);
        else
            region.removeFeature(refs[i].flag);
}

// Work on compact sets and vegetation. Consecutive local rules share one
// traversal. Spatial reductions see the previous batch, never partial writes.
// Neighbor lookups always use the original immutable stage input.
void RegionalEvaluator::publish(World& target, Stage stage,
                                const std::function<bool()>& cancelled) {
    struct Candidate {
        Set set;
        VegetationType vegetation;
    };
    const auto rules = context->rules(stage);
    const size_t count = world.regions.size();
    std::vector<Candidate> candidates;
    candidates.reserve(count);
    Pool scratch;
    const Pool* pool = &context->pool;
    Members members;
    auto wet = [&](size_t i) {
        return oceans && !oceans->empty() && oceans->at(i);
    };
    auto read = [&](size_t i) {
        auto r = world.regions[i];
        if (i < candidates.size()) {
            r.features = candidates[i].set;
            r.vegetation = candidates[i].vegetation;
        }
        load(r, *pool);
        return r;
    };
    auto batch = [&](auto execute) {
        Builder builder;
        for (size_t i = 0; i < count; ++i) {
            if (i % world.width == 0 && cancelled && cancelled()) return false;
            auto r = read(i);
            execute(i, r);
            collect(r, members);
            r.features.overflow = builder.intern(members);
            Candidate result{r.features, r.vegetation};
            if (i == candidates.size())
                candidates.push_back(result);
            else
                candidates[i] = result;
        }
        scratch = std::move(builder.pool);
        pool = &scratch;
        return true;
    };
    auto pending = rules;
    std::vector<const Rule*> removals;
    while (!pending.empty()) {
        const auto& rule = pending.front();
        if (!rule.spatial) {
            size_t n = 1;
            while (n < pending.size() && !pending[n].spatial) ++n;
            if (!batch([&](size_t i, Region& r) {
                    for (const auto& local : pending.first(n)) {
                        // Sea ice and ice sheets remain native until Gate G.
                        auto flag =
                            context->catalog->references[local.writer].flag;
                        if (flag != FeatureMask::SEA_ICE &&
                            flag != FeatureMask::ICE_SHEET)
                            apply(local, r, wet(i));
                    }
                }))
                return;
            pending = pending.subspan(n);
            continue;
        }

        SiteTests tests;
        tests.eligible = [&](size_t i) {
            auto r = read(i);
            return eligible(rule, r, wet(i));
        };
        tests.excluded = [&](size_t i, SurfaceTurn turn) {
            auto r = read(i);
            return matches(*rule.spatial->excludeIf,
                           {r, wet(i), membership, &world, oceans,
                            turn == SurfaceTurn::Rotate180});
        };
        auto selected = selectSites(world, rule, tests, cancelled);
        if (selected.empty()) return;
        if (!batch([&](size_t i, Region& r) { write(rule, r, selected[i]); }))
            return;
        if (rule.spatial->removeWhen) removals.push_back(&rule);
        pending = pending.subspan(1);
    }
    // Evaluate every veto against the same completed memberships before
    // clearing any of them. Vegetation and earlier clears are independent.
    std::vector<Id> remove;
    if (!removals.empty() && !batch([&](size_t i, Region& r) {
            remove.clear();
            for (auto rule : removals)
                if (contains(rule->writer) &&
                    matches(*rule->spatial->removeWhen,
                            {r, wet(i), membership, &world, oceans}))
                    remove.push_back(rule->writer);
            for (auto id : remove) membership[id] = 0;
        }))
        return;
    if (cancelled && cancelled()) return;
    auto next = context;
    if (context->pool.sets.size() > 1 || scratch.sets.size() > 1)
        next =
            std::make_shared<const Context>(context->catalog, context->shape,
                                            context->seed, std::move(scratch));
    for (size_t i = 0; i < candidates.size(); ++i) {
        target.regions[i].features = candidates[i].set;
        target.regions[i].vegetation = candidates[i].vegetation;
    }
    target.featureContext = std::move(next);
}

void publishRegional(World& world, Stage stage,
                     const std::function<bool()>& cancelled,
                     const std::vector<bool>& ocean) {
    if (!world.featureContext || world.featureContext->rules(stage).empty())
        return;
    RegionalEvaluator(world, &ocean).publish(world, stage, cancelled);
}
}  // namespace features
