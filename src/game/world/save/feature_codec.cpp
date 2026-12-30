#include "feature_codec.hpp"

#include <algorithm>

#include "world/consts.hpp"
#include "world/generation/features/landform_program.hpp"
#include "world/generation/landforms.hpp"
#include "world/save/world_meta.hpp"

namespace feature_codec {
namespace {
using namespace features;
constexpr uint32_t OperationsVersion = 5;
constexpr size_t MaxDefinition = 1 << 20;

void check(bool ok, const char* message) {
    if (!ok) throw SerializationError(message);
}
std::string_view operationKey(const Catalog& catalog, TerrainOp operation) {
    auto id = catalog.owners.at(size_t(operation));
    check(id.has_value(), "unbound terrain operation");
    return catalog.keys[*id];
}

std::shared_ptr<const Catalog> readSnapshot(World& world, ByteView bytes,
                                            const IAssets* assets) {
    BinaryReader in(bytes);
    check(in.read<uint32_t>() == OperationsVersion,
          "unsupported feature operations version");
    check(in.read<int32_t>() == WorldMeta::GeneratorVersion,
          "unsupported native feature generator");
    auto shape = in.read<WorldShape>();
    check(
        (shape == WorldShape::Torus || shape == WorldShape::SphereOctahedral) &&
            validWorldDimensions(shape, world.width, world.height) &&
            in.read<int32_t>() == defaultProjectionVersion(shape),
        "invalid feature topology");
    world.setShape(shape);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    check(in.read<uint64_t>() == world.genSettings.seed &&
              in.read<uint32_t>() == uint32_t(world.genSettings.feature_seed),
          "feature seed mismatch");
    auto dependencyCount = in.read<uint32_t>();
    check(dependencyCount <= 64 && (!assets || dependencyCount),
          "invalid feature dependency count");
    std::vector<std::pair<std::string, uint64_t>> dependencies;
    for (unsigned i = 0; i < dependencyCount; ++i) {
        auto type = in.readString(128);
        auto hash = in.read<uint64_t>();
        if (!assets || assets->dataFingerprint(type) != hash)
            throw SerializationError(
                "restore original generation dependencies: " + type +
                " definitions or ID order changed");
        dependencies.emplace_back(type, hash);
    }
    auto count = in.read<uint32_t>();
    check(count <= 65537 && count <= in.remaining() &&
              (!dependencyCount || count),
          "invalid feature definition count");
    std::vector<Definition> definitions;
    try {
        for (unsigned i = 0; i < count; ++i) {
            auto source = in.readString(MaxDefinition);
            auto d = parse("world_map.dat/FGEN/" + std::to_string(i), source);
            check(d.snapshot == source,
                  "noncanonical or incomplete feature definition");
            definitions.push_back(std::move(d));
        }
        check(in.atEnd(), "trailing feature snapshot");
        auto catalog =
            compile(std::move(definitions), dependencyCount ? assets : nullptr);
        check(catalog->dependencies == dependencies,
              "incomplete generation dependency list");
        return catalog;
    } catch (const std::exception& e) {
        throw SerializationError(
            std::string("cannot restore saved generation rules: ") + e.what());
    }
}
}  // namespace
uint32_t Table::intern(features::Set set) {
    auto [it, fresh] = indices.try_emplace(set, uint32_t(sets.size()));
    if (fresh) sets.push_back(set);
    return it->second;
}

Bytes snapshot(const World& world) {
    const auto& context = world.featureContext;
    auto catalog = context ? context->catalog : features::compile({});
    check(
        !context || (context->shape == world.shape &&
                     context->seed == uint32_t(world.genSettings.feature_seed)),
        "stale generation context");
    BinaryWriter out;
    out.write(OperationsVersion);
    out.write(int32_t(WorldMeta::GeneratorVersion));
    out.write(world.shape);
    out.write(int32_t(world.projectionVersion));
    out.write(world.genSettings.seed);
    out.write(uint32_t(world.genSettings.feature_seed));
    out.write(uint32_t(catalog->dependencies.size()));
    for (const auto& [type, hash] : catalog->dependencies) {
        out.writeString(type);
        out.write(hash);
    }
    out.write(uint32_t(catalog->snapshot.size()));
    for (const auto& d : catalog->snapshot) {
        check(!d.empty() && d.size() <= MaxDefinition,
              "missing or oversized generation definition");
        out.writeString(d);
    }
    return out.take();
}

Bytes memberships(const World& world, const Table& table) {
    const auto& context = world.featureContext;
    auto catalog = context ? context->catalog : features::compile({});
    const auto& keys = catalog->keys;
    BinaryWriter out;
    out.write(uint32_t(keys.size()));
    std::map<Token, uint32_t> ids;
    for (uint32_t i = 0; i < keys.size(); ++i) {
        out.writeString(keys[i]);
        check(ids.emplace(token(keys[i]), i).second, "ambiguous feature key");
    }
    out.write(uint32_t(table.sets.size()));
    std::vector<uint32_t> members;
    for (auto set : table.sets) {
        members.clear();
        for (size_t i = 0; i < catalog->owners.size(); ++i) {
            if (!set.operations.any(TerrainOp(i))) continue;
            const auto owner = catalog->owners[i];
            check(owner.has_value(), "unbound terrain operation");
            members.push_back(*owner);
        }
        if (set.overflow) {
            check(context && set.overflow < context->pool.sets.size(),
                  "invalid feature set handle");
            for (auto key : context->pool.sets[set.overflow]) {
                check(ids.contains(key), "unknown feature in overflow");
                members.push_back(ids.at(key));
            }
        }
        std::ranges::sort(members);
        check(std::ranges::adjacent_find(members) == members.end(),
              "duplicate set member");
        out.write(uint32_t(members.size()));
        for (auto id : members) out.write(id);
    }
    return out.take();
}

Table restore(World& world, ByteView snapshot, ByteView memberships,
              const IAssets* assets) {
    auto catalog = readSnapshot(world, snapshot, assets);
    const auto& keys = catalog->keys;
    BinaryReader in(memberships);
    check(in.read<uint32_t>() == keys.size(),
          "feature dictionary size mismatch");
    for (const auto& name : keys)
        check(in.readString(128) == name,
              "duplicate or incompatible feature key");
    Builder builder;
    Table table;
    auto count = in.read<uint32_t>();
    check(count && count <= size_t(world.width) * world.height &&
              count <= in.remaining() / 4,
          "invalid feature set count");
    Members members;
    for (uint32_t i = 0; i < count; ++i) {
        Set set;
        members.clear();
        auto n = in.read<uint32_t>();
        check(n <= keys.size() && n <= in.remaining() / 4,
              "invalid set length");
        uint32_t previous = 0;
        for (uint32_t j = 0; j < n; ++j) {
            auto id = in.read<uint32_t>();
            check(id < catalog->references.size() && (!j || id > previous),
                  "duplicate or invalid feature index");
            previous = id;
            auto ref = catalog->references[id];
            if (ref.operation == TerrainOp::None)
                members.push_back(ref.key);
            else
                set.operations.add(ref.operation);
        }
        set.overflow = builder.intern(members);
        check(table.intern(set) == i, "duplicate feature set");
    }
    check(in.atEnd(), "trailing feature sets");
    world.featureContext = std::make_shared<const Context>(
        catalog, world.shape, uint32_t(world.genSettings.feature_seed),
        std::move(builder.pool));
    return table;
}

namespace {
// Only ravines and salt bodies have non-derivable data in generator 92.
// Other footprints are reconstructed from owner coordinates and seeds by
// the same landform queries used during generation.
struct Instance {
    int32_t parameter;
    std::vector<uint32_t> footprint;
};
using Owner = std::pair<std::string_view, uint32_t>;
Owner ownerFor(const World& world, uint32_t index, bool strip, int parameter) {
    const auto& r = world.regions[index];
    int x = index % world.width, z = index / world.width;
    uint32_t seed = world.genSettings.feature_seed;
    if (strip) {
        check(parameter > 0 && parameter <= landforms::RavineSelectorMax &&
                  r.hasOperation(TerrainOp::Strip),
              "invalid ravine selector or membership");
        auto resolve = world.isSphere() ? landforms::sphereRavineStripForRegion
                                        : landforms::ravineStripForRegion;
        auto body = resolve(x, z, seed, world.width, world.height,
                            uint16_t(parameter), world.featureContext.get());
        check(body.active, "invalid ravine footprint");
        for (int dz = std::min(body.startRegionZ, body.endRegionZ);
             dz <= std::max(body.startRegionZ, body.endRegionZ); ++dz)
            for (int dx = std::min(body.startRegionX, body.endRegionX);
                 dx <= std::max(body.startRegionX, body.endRegionX); ++dx)
                check(world.regions.at(size_t(dz) * world.width + dx)
                          .hasOperation(TerrainOp::Strip),
                      "partial ravine footprint");
        check(bool(world.featureContext), "missing strip catalog");
        return {operationKey(*world.featureContext->catalog, TerrainOp::Strip),
                uint32_t(body.startRegionZ * world.width + body.startRegionX)};
    }
    check(parameter > 0 && parameter < WORLD_HEIGHT_Y &&
              r.hasOperation(TerrainOp::Pan),
          "invalid salt level or membership");
    check(bool(world.featureContext), "missing pan catalog");
    const auto pan =
        operationKey(*world.featureContext->catalog, TerrainOp::Pan);
    if (r.land == LandType::DEPRESSION && !world.isSphere())
        return {pan, index};
    constexpr auto family = landforms::ClusterFamily::SaltFlats;
    auto body =
        world.isSphere()
            ? landforms::clusterAtSphere(family, x, z, seed, world.topology(),
                                         world.featureContext.get())
            : landforms::clusterAt(family, x, z, seed,
                                   world.featureContext.get());
    check(
        body.active && body.coversRegionCenter(x, z) &&
            body.referenceRegionX >= 0 && body.referenceRegionX < world.width &&
            body.referenceRegionZ >= 0 && body.referenceRegionZ < world.height,
        "invalid salt pan owner");
    return {pan, uint32_t(body.referenceRegionZ * world.width +
                          body.referenceRegionX)};
}
}  // namespace
Bytes instances(const World& world) {
    std::map<Owner, Instance> bodies;
    for (uint32_t i = 0; i < world.regions.size(); ++i) {
        const auto& r = world.regions[i];
        auto add = [&](bool strip, int value) {
            auto& instance = bodies[ownerFor(world, i, strip, value)];
            check(instance.footprint.empty() || instance.parameter == value,
                  "conflicting feature instance parameters");
            instance.parameter = value;
            instance.footprint.push_back(i);
        };
        if (r.ravine || r.hasOperation(TerrainOp::Strip)) add(true, r.ravine);
        if (r.landform_level_m != INT_MIN || r.hasOperation(TerrainOp::Pan))
            add(false, r.landform_level_m);
    }
    BinaryWriter out;
    out.write(uint32_t(bodies.size()));
    for (auto& [key, body] : bodies) {
        out.writeString(key.first);
        out.write(key.second);
        out.write(body.parameter);
        out.write(uint32_t(body.footprint.size()));
        for (auto i : body.footprint) out.write(i);
    }
    return out.take();
}
void restoreInstances(World& world, ByteView data) {
    BinaryReader in(data);
    auto count = in.read<uint32_t>();
    check(count <= world.regions.size() * 2 && count <= in.remaining() / 16,
          "invalid instance count");
    for (unsigned i = 0; i < count; ++i) {
        auto key = in.readString(128);
        const auto& catalog = *world.featureContext->catalog;
        auto id = catalog.findFeature(key);
        check(id.has_value(), "unknown feature instance");
        const auto op = catalog.references[*id].operation;
        bool strip = op == TerrainOp::Strip;
        check(strip || op == TerrainOp::Pan, "invalid instance operation");
        auto owner = in.read<uint32_t>();
        auto value = in.read<int32_t>();
        auto size = in.read<uint32_t>();
        check(owner < world.regions.size() && size &&
                  size <= world.regions.size() && size <= in.remaining() / 4,
              "invalid feature owner or footprint");
        for (unsigned j = 0; j < size; ++j) {
            auto index = in.read<uint32_t>();
            check(index < world.regions.size(), "invalid instance member");
            auto& region = world.regions[index];
            if (strip) {
                check(!region.ravine && value > 0 &&
                          value <= landforms::RavineSelectorMax,
                      "duplicate or invalid ravine");
                region.ravine = uint16_t(value);
            } else {
                check(region.landform_level_m == INT_MIN && value > 0,
                      "duplicate or invalid salt pan");
                region.landform_level_m = value;
            }
        }
    }
    check(in.atEnd(), "trailing instance data");
    // Rebuild using the native topology, checking canonical order, owners,
    // all required parameters and agreement with the membership stream.
    auto canonical = instances(world);
    check(std::ranges::equal(data, canonical),
          "inconsistent feature instances");
}
}  // namespace feature_codec
