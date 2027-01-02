#include <climits>
#include <cmath>
#include <compare>
#include <set>
#include <tuple>

#include "flora_assets.hpp"
#include "world/climate/world_clock.hpp"
#include "world/editing/terrain_edits.hpp"
#include "world/editing/world_editor.hpp"
#include "world/flora/flora_generator.hpp"
#include "world/flora/flora_mesh_builder.hpp"
#include "world/flora/flora_simulation.hpp"
#include "world/flora/grass.hpp"
#include "world/lighting/block_light_propagator.hpp"
#include "world/lighting/diffuse_skylight.hpp"
#include "world/lod/cave_mesh.hpp"
#include "world/save/flora_codec.hpp"
#include "world/save/region_file.hpp"
#include "world/save/world_meta.hpp"
#include "world/sky/day_night.hpp"
#include "world/sky/sky_height_map.hpp"
#include "world_fixture.hpp"

// Plants (docs/handoff/flora.md, step 5): deterministic per-chunk
// generation, persistence and edit rules.
namespace {
World meadowWorld(int width = 6, int height = 5) {
    World world{};
    world.width = width;
    world.height = height;
    world.genSettings.width = width;
    world.genSettings.height = height;
    world.genSettings.height_seed = 1234;
    world.genSettings.feature_seed = 5678;
    world.regions.resize(width * height);
    for (int z = 0; z < height; ++z)
        for (int x = 0; x < width; ++x) {
            auto& r = world.regions[z * width + x];
            r = test::regionAt(SEA_LEVEL_Y + 24);
            r.coord = {unsigned(x), unsigned(z)};
            r.land = LandType::PLAINS;
            r.biome = BiomeType::TEMPERATE;
            r.vegetation = VegetationType::GRASS;
            r.humidity = .65f;
            r.temperature_c = 16;
        }
    return world;
}

struct Generated {
    ChunkCoord coord;
    FloraLayer layer;
};

// Plants of every slab of chunk column (cx, cz).
std::vector<Generated> plantsOf(const World& world, const IAssets& assets,
                                const FloraSpeciesTable& table, unsigned cx,
                                unsigned cz, Vec2u captureRegion,
                                uint32_t seed = 99) {
    const auto own = TerrainNeighborhood::capture(
        world, {cx / CHUNKS_PER_REGION, cz / CHUNKS_PER_REGION}, assets);
    const auto columns = TerrainSampler(own).columns(cx, cz);
    const auto terrain =
        TerrainNeighborhood::capture(world, captureRegion, assets);
    std::vector<Generated> out;
    for (unsigned y = 20; y < 40; ++y) {
        auto layer =
            generateFlora({&table, &terrain, &columns, {cx, y, cz}, seed});
        if (!layer.empty()) out.push_back({{cx, y, cz}, std::move(layer)});
    }
    return out;
}

struct Placed {
    FloraVolume volume;
    const FloraSpeciesRule* rule;
};

bool overlaps(const Placed& a, const Placed& b) {
    const double gap = std::max(a.rule->spacing, b.rule->spacing);
    return a.volume.minX - gap < b.volume.minX + b.volume.sizeX + gap &&
           b.volume.minX - gap < a.volume.minX + a.volume.sizeX + gap &&
           a.volume.minZ - gap < b.volume.minZ + b.volume.sizeZ + gap &&
           b.volume.minZ - gap < a.volume.minZ + a.volume.sizeZ + gap;
}
}  // namespace

TEST(flora_codec_roundtrip) {
    FloraLayer layer;
    for (int i = 0; i < 40; ++i)
        layer.instances.push_back({uint8_t(1 + i % 3), uint8_t(i % 2),
                                   uint16_t(i * 977), uint8_t(i * 5),
                                   uint8_t(255 - i), uint8_t(i % 16),
                                   uint8_t(i * 7), -i * 13, i * 3});
    layer.resolvedDay = 42;
    // v3 header: version, resolvedDay, tree stamp (day, version), count.
    constexpr size_t Header = 1 + 4 + 4 + 2 + 2;
    const TreeStamp stamp{77, 3};
    const auto bytes = flora_codec::encode(layer, stamp);
    EQUAL(bytes.size(), size_t(Header + 40 * 16), "16 bytes per plant");
    TreeStamp decoded;
    CHECK(flora_codec::decode(bytes, &decoded) == layer);
    CHECK(decoded == stamp);
    flora_codec::decode(flora_codec::encode({}), &decoded);
    CHECK(!decoded.placed());  // no trees placed by default
    CHECK(flora_codec::decode(flora_codec::encode({})).empty());
    const auto rejects = [](Bytes bad, const char* context) {
        test::expectThrows([&] { flora_codec::decode(bad); }, context);
    };
    auto version = bytes;
    version[0] = std::byte{9};
    rejects(version, "version");
    auto truncated = bytes;
    truncated.resize(truncated.size() - 1);
    rejects(truncated, "truncated");
    auto trailing = bytes;
    trailing.push_back(std::byte{0});
    rejects(trailing, "trailing bytes");
    auto species = bytes;
    species[Header] = std::byte{0};
    rejects(species, "no species");
    auto anchor = bytes;
    anchor[Header + 6] = std::byte{16};
    rejects(anchor, "anchor outside the chunk");
    for (uint8_t version : {1, 2}) {
        auto obsolete = bytes;
        obsolete.front() = std::byte{version};
        rejects(obsolete, "obsolete flora format");
    }

    // Region files keep plants per chunk in FLOR.
    RegionSnapshot snapshot;
    snapshot.chunks.emplace_back(70, std::make_shared<const Chunk>());
    snapshot.flora.emplace_back(70, std::make_shared<const FloraLayer>(layer));
    snapshot.chunks.emplace_back(71, std::make_shared<const Chunk>());
    snapshot.flora.emplace_back(71, nullptr);  // emptied: saved as empty
    snapshot.trees.emplace_back(71, stamp);
    const auto data = region_file::decode(
        region_file::encode(region_file::merge(RegionData{}, snapshot)));
    EQUAL(data.flora.size(), size_t(2), "flora entries");
    CHECK(flora_codec::decode(*data.flora.at(70)) == layer);
    CHECK(flora_codec::decode(*data.flora.at(71), &decoded).empty());
    CHECK(decoded == stamp);  // stamps travel with empty layers too
    CHECK(data.extra.find("FLOR") == nullptr);
}

TEST(flora_growth_stages) {
    auto annual = Json::parse(R"({
        "name": "flora.annual", "kind": "flower",
        "placement": { "climate": [ {} ] },
        "growth": { "stages": { "seedling": 2, "young": 3, "mature": 5,
                                "flowering": 4, "withering": 2 } },
        "parts": [ { "type": "leaf_card", "material": "m" } ] })")
                      .get<Flora>();
    const auto at = [&](const Flora& f, double age) {
        return flora_growth::at(f, 7, age);
    };
    CHECK(at(annual, 0).stage == FloraStage::Seedling);
    CHECK(at(annual, 2.5).stage == FloraStage::Young);
    EQUAL(at(annual, 2.5).progress, 0.5f / 3.f, "progress in stage");
    CHECK(at(annual, 11).stage == FloraStage::Flowering);
    CHECK(at(annual, 15).stage == FloraStage::Withering &&
          at(annual, 15).alive);
    CHECK(!at(annual, 17).alive);
    auto perennial = annual;
    perennial.growth.perennial = true;
    perennial.growth.lifespan_days = ValueRange(100);
    // Grows up once, then cycles mature (5) and flowering (4).
    CHECK(at(perennial, 6).stage == FloraStage::Mature);
    CHECK(at(perennial, 11).stage == FloraStage::Flowering);
    CHECK(at(perennial, 15).stage == FloraStage::Mature);
    CHECK(at(perennial, 101).stage == FloraStage::Withering);
    CHECK(at(perennial, 101).alive && !at(perennial, 103).alive);
}

TEST(flora_generation_borders) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto world = meadowWorld();
    const FloraSpeciesTable table(assets);
    CHECK(!table.empty());
    CHECK(table.reach() > table.verdict());
    // An 4x4 block of chunk columns across the region border at chunk 24.
    std::vector<Placed> large;
    std::map<uint8_t, int> counts;
    std::vector<std::pair<int64_t, int64_t>> small;
    for (unsigned cz = 22; cz < 26; ++cz)
        for (unsigned cx = 22; cx < 26; ++cx) {
            const auto mine =
                plantsOf(world, assets, table, cx, cz, {cx / 8, cz / 8});
            // Job order and the captured neighbourhood do not matter.
            const auto again = plantsOf(world, assets, table, cx, cz, {3, 3});
            CHECK(mine.size() == again.size());
            for (size_t i = 0; i < mine.size(); ++i)
                CHECK(mine[i].layer == again[i].layer);
            for (const auto& g : mine)
                for (const auto& p : g.layer.instances) {
                    ++counts[p.species];
                    const auto* rule = table.find(p.species);
                    CHECK(rule != nullptr);
                    const auto volume = floraVolume(p, g.coord, *rule);
                    if (rule->large)
                        large.push_back({volume, rule});
                    else
                        small.push_back({volume.minX, volume.minZ});
                }
        }
    CHECK(large.size() >= 2);
    CHECK(!small.empty());
    CHECK(!table.grass().empty());
    for (const auto& rule : table.grass())
        CHECK(!counts.contains(rule.site.id));
    // Large plants stand on level ground with nothing rising beside them,
    // so their canopy never grows into a terrace wall.
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    const TerrainSampler sampler(data);
    for (const auto& b : large)
        for (int64_t dz = -1; dz <= b.volume.sizeZ; ++dz)
            for (int64_t dx = -1; dx <= b.volume.sizeX; ++dx) {
                const int y =
                    sampler.sample(b.volume.minX + dx, b.volume.minZ + dz)
                        .surface_y;
                const bool under = dx >= 0 && dz >= 0 && dx < b.volume.sizeX &&
                                   dz < b.volume.sizeZ;
                if (under)
                    EQUAL(y, b.volume.anchorY, "level footprint");
                else
                    CHECK(y <= b.volume.anchorY);
            }
    // No two large plants overlap (with clearance), even across chunks.
    for (size_t i = 0; i < large.size(); ++i)
        for (size_t j = i + 1; j < large.size(); ++j)
            CHECK(!overlaps(large[i], large[j]));
    // Small plants never stand inside a large footprint.
    for (const auto& [x, z] : small)
        for (const auto& b : large)
            CHECK(!(x >= b.volume.minX && x < b.volume.minX + b.volume.sizeX &&
                    z >= b.volume.minZ && z < b.volume.minZ + b.volume.sizeZ));
    // Several species grow here (ferns, flowers, bushes).
    CHECK(counts.size() >= 3);
    // A different world seed gives different plants.
    const auto other = plantsOf(world, assets, table, 22, 22, {2, 2}, 100);
    const auto base = plantsOf(world, assets, table, 22, 22, {2, 2});
    CHECK(other.empty() || base.empty() || !(other[0].layer == base[0].layer));
}

TEST(flora_region_billboards_match_chunks) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto world = meadowWorld();
    const FloraSpeciesTable table(assets);
    CHECK(table.anyLarge());
    const auto terrain = TerrainNeighborhood::capture(world, {2, 2}, assets);
    const Vec2u region{2, 2};
    const auto billboards =
        regionFloraBillboards({&table, &terrain, region, 99, 0});
    CHECK(!billboards.empty());
    for (const auto& b : billboards) {
        const auto* rule = table.find(b.species);
        CHECK(rule && rule->large);
    }
    // A second call is deterministic.
    CHECK(regionFloraBillboards({&table, &terrain, region, 99, 0}) ==
          billboards);
    // Every large plant generated for the chunks of this region has the
    // same billboard (positions quantized to the instance grid).
    struct PlantKey {
        uint8_t species;
        float x, z;
        int32_t birthDay;
        uint16_t seed;
        uint8_t rotation;
        auto operator<=>(const PlantKey&) const = default;
    };
    std::vector<PlantKey> generated;
    TerrainSampler sampler(terrain);
    for (unsigned cz = region.y * 8; cz < region.y * 8 + 8; ++cz)
        for (unsigned cx = region.x * 8; cx < region.x * 8 + 8; ++cx) {
            const auto columns = TerrainSampler(terrain).columns(cx, cz);
            int low = INT_MAX, high = INT_MIN;
            for (const auto& c : columns.columns) {
                low = std::min(low, c.surface_y);
                high = std::max(high, c.surface_y);
            }
            for (int y = low / Chunk::SIZE_Y - 1; y <= high / Chunk::SIZE_Y + 1;
                 ++y) {
                auto layer = generateFlora(
                    {&table, &terrain, &columns, {cx, unsigned(y), cz}, 99});
                for (const auto& p : layer.instances) {
                    const auto* rule = table.find(p.species);
                    if (!rule || !rule->large) continue;
                    generated.push_back(
                        {p.species,
                         float(double(cx) * Chunk::SIZE_X + p.localX()),
                         float(double(cz) * Chunk::SIZE_Z + p.localZ()),
                         p.birthDay, p.seed, p.rotation});
                }
            }
        }
    CHECK(generated.size() == billboards.size());
    const auto generatedKey = [](const PlantKey& p) {
        return std::tuple(p.species, p.birthDay, p.seed, p.rotation);
    };
    const auto billboardKey = [](const FloraBillboard& b) {
        return std::tuple(b.species, b.birthDay, uint16_t(b.hash >> 16),
                          uint8_t(b.hash >> 8));
    };
    std::sort(generated.begin(), generated.end(),
              [&](const auto& a, const auto& b) {
                  return generatedKey(a) < generatedKey(b);
              });
    std::vector<FloraBillboard> sorted = billboards;
    std::sort(sorted.begin(), sorted.end(), [&](const auto& a, const auto& b) {
        return billboardKey(a) < billboardKey(b);
    });
    for (size_t i = 0; i < sorted.size(); ++i) {
        EQUAL(int(sorted[i].species), int(generated[i].species), "species");
        CHECK(std::abs(sorted[i].x - generated[i].x) < .07f);
        CHECK(std::abs(sorted[i].z - generated[i].z) < .07f);
        EQUAL(sorted[i].birthDay, generated[i].birthDay, "birth day");
    }
    // The far billboard mesh is normalized and has the bush dimensions.
    const auto& floras = assets.getStorage<Flora>();
    const auto it = floras.indexByName.find("flora.round_bush");
    CHECK(it != floras.indexByName.end());
    const FloraMeshBuilder builder(assets);
    const auto billboard = builder.buildBillboard(floras.items[it->second].id);
    CHECK(!billboard.mesh.empty());
    CHECK(billboard.height > .8f && billboard.radius > .8f);
    CHECK(billboard.mesh.height == 1 && billboard.mesh.radius == 1);
}

TEST(flora_generation_wraps_seam) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto world = meadowWorld(16, 2);  // W = 2048 tiles, 128 chunks
    const FloraSpeciesTable table(assets);
    // Chunk 0 decided from the east side of the seam is the same.
    const auto west = plantsOf(world, assets, table, 0, 5, {0, 0});
    const auto east = plantsOf(world, assets, table, 0, 5, {15, 0});
    CHECK(!west.empty());
    CHECK(west.size() == east.size());
    for (size_t i = 0; i < west.size(); ++i)
        CHECK(west[i].layer == east[i].layer);
    // Large plants on both sides of the seam do not overlap.
    std::vector<Placed> large;
    for (unsigned cx : {126u, 127u, 0u, 1u})
        for (unsigned cz = 3; cz < 8; ++cz)
            for (const auto& g :
                 plantsOf(world, assets, table, cx, cz, {cx / 8, 0}))
                for (const auto& p : g.layer.instances)
                    if (const auto* r = table.find(p.species); r->large) {
                        auto v = floraVolume(p, g.coord, *r);
                        if (v.minX >= 1024) v.minX -= 2048;  // one frame
                        large.push_back({v, r});
                    }
    for (size_t i = 0; i < large.size(); ++i)
        for (size_t j = i + 1; j < large.size(); ++j)
            CHECK(!overlaps(large[i], large[j]));
}

namespace {
struct FloraStream {
    test::FloraAssets assets;
    World world = meadowWorld();
    LocationGenerator generator;
    ThreadPool pool{2};
    ChunkMesher mesher{assets};
    std::unique_ptr<ChunkManager> chunks;
    TerrainEdits skyEdits;
    std::unique_ptr<SkyHeightMap> skyMap;

    void prepareSky(const std::vector<ChunkCoord>& columns) {
        skyMap = std::make_unique<SkyHeightMap>(
            *chunks, skyEdits, assets.getStorage<Block>(), pool);
        for (const auto& c : columns) skyMap->request(c.x, c.z);
        do {
            chunks->update();
            skyMap->update();
            CHECK(pool.wait_for(std::chrono::seconds(10)));
        } while (!skyMap->isIdle());
    }
    // extraFlora: species added after the shipped ones.
    explicit FloraStream(const Json& extraFlora = Json::array()) {
        test::loadAllContent(assets);
        if (!extraFlora.empty()) assets.load<Flora>(extraFlora);
        chunks = std::make_unique<ChunkManager>(generator, pool, &mesher, world,
                                                &assets);
    }
    ~FloraStream() { pool.wait(); }
    // The slab of (cx, cz) with the most plants.
    ChunkCoord load(unsigned cx, unsigned cz, ChunkBlob stored = nullptr,
                    ChunkBlob storedFlora = nullptr, int onlyY = -1) {
        const auto& region = world.regions[(cz / 8) * world.width + cx / 8];
        ChunkCoord best{cx, 0, cz};
        size_t most = 0;
        // Like LocationManager, register the column's lowest slab too:
        // ChunkManager::generatedColumns finds the region through it.
        if (!chunks->isRegistered({cx, 0, cz}))
            chunks->registerChunk({cx, 0, cz}, {(cx / 8) * 8, 0, (cz / 8) * 8},
                                  &region);
        for (unsigned y = 20; y < 40; ++y) {
            if (onlyY >= 0 && int(y) != onlyY) continue;
            const ChunkCoord c{cx, y, cz};
            chunks->registerChunk(c, {(cx / 8) * 8, 0, (cz / 8) * 8}, &region,
                                  stored, storedFlora);
            chunks->request(c);
        }
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(10);
        do {
            chunks->update();
            CHECK(pool.wait_for(std::chrono::seconds(3)));
            CHECK(std::chrono::steady_clock::now() < deadline);
        } while (chunks->hasGenerationWork());
        for (unsigned y = 20; y < 40; ++y) {
            const auto layer = chunks->flora({cx, y, cz});
            if (layer && layer->instances.size() > most) {
                most = layer->instances.size();
                best = {cx, y, cz};
            }
        }
        return best;
    }
};
}  // namespace

TEST(flora_light_on_surface) {
    auto species = Json::parse(R"({
        "name":"flora.test_glow","kind":"flower",
        "placement":{"climate":[{}]},
        "lightning":{"radius":6,"color":[0.2,0.7,1]},
        "parts":[{"type":"leaf_card","material":"foliage.fern"}]})");
    FloraStream f(Json::array({species}));
    auto id = f.assets.getStorage<Flora>().get("flora.test_glow").id;
    CHECK(!f.chunks->floraSpecies().find(id)->underground);
    species["lightning"]["radius"] = 20;
    test::expectThrows([&] { species.get<Flora>(); }, "local radius");
    f.load(17, 18, nullptr, nullptr, 30);
    const ChunkCoord c{17, 30, 18};
    BlockLightPropagator light(*f.chunks, f.assets.getStorage<Block>(), f.pool);
    auto layer = std::make_shared<FloraLayer>();
    layer->instances.push_back({id, 0, 1, 72, 72, 3});
    f.chunks->setFlora(c, layer);
    auto level = [&] {
        for (int i = 0; i < 100; ++i) {
            light.update();
            CHECK(f.pool.wait_for(std::chrono::seconds(3)));
            if (light.isIdle()) break;
        }
        CHECK(light.isIdle());
        auto tile = f.chunks->tileAt(17 * 16 + 4, 30 * 16 + 4, 18 * 16 + 4);
        CHECK(tile);
        return int(tile->lightLevel.artificial_light);
    };
    CHECK(level() > 0);
    CHECK(light.chroma(c));
    f.chunks->setFlora(c, nullptr);
    CHECK(level() == 0);
}

TEST(flora_cavern_light_lod) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto& species = assets.getStorage<Flora>();
    auto id = species.get("flora.lantern_fern").id;
    FloraSpeciesTable table(assets);
    auto world = meadowWorld(8, 8);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.genSettings.seed = 4242;
    world.ensureCaverns();
    SurfaceSampler ground(world, assets);
    for (int rz = 0; rz < 8; ++rz)
        for (int rx = 0; rx < 8; ++rx) {
            for (auto node :
                 world.caverns->planner().regionPlan(rx, rz).nodes) {
                if (node.kind != caves::CaveNodeKind::Chamber) continue;
                const unsigned cx = unsigned(node.x) / 16,
                               cz = unsigned(node.z) / 16;
                const auto terrain = TerrainNeighborhood::capture(
                    world, {unsigned(rx), unsigned(rz)}, assets);
                auto columns = TerrainSampler(terrain).columns(cx, cz);
                const ChunkCoord c{cx, unsigned(node.minY - 1) / 16, cz};
                auto layer = generateFlora({&table, &terrain, &columns, c, 99});
                if (layer.instances.size() < 4) continue;
                CHECK(layer ==
                      generateFlora({&table, &terrain, &columns, c, 777}));
                Chunk chunk;
                LocationGenerator{}.generateChunk(
                    chunk, c, {}, world.regions[rz * 8 + rx],
                    {{RegionLayerType::Soil, 1, 1024, 0, 0, 0}}, {}, &columns);
                for (auto p : layer.instances) {
                    CHECK(p.species == id);
                    CHECK(chunk.tiles[p.tileZ()][p.y][p.tileX()].block_id ==
                          assets.getStorage<Block>().get("blocks.loam").id);
                }
                for (int spacing : {2, 4}) {
                    ChunkMesh mesh;
                    caves::appendWalls(mesh, c, world, ground, nullptr, spacing,
                                       {}, species.items);
                    CHECK(std::ranges::any_of(mesh.vertices, [](const auto& v) {
                        return (v.tint & 0xff00) != 0;
                    }));
                }
                return;
            }
        }
    CHECK(false);
}

TEST(flora_streaming_persists) {
    FloraStream f;
    const auto coord = f.load(17, 18);
    const auto generated = f.chunks->flora(coord);
    CHECK(generated && !generated->empty());
    CHECK(f.chunks->isPersistDirty(coord));
    // Saving captures the plants beside the tiles.
    const auto snapshot = f.chunks->snapshotRegion({2, 2});
    const auto index = RegionData::localIndex(coord);
    const auto data = region_file::decode(
        region_file::encode(region_file::merge(RegionData{}, snapshot)));
    CHECK(data.flora.contains(index));
    // Edited plants are what reloads, not regenerated ones.
    auto edited = std::make_shared<FloraLayer>(*generated);
    edited->instances.resize(1);
    f.chunks->setFlora(coord, edited);
    const auto saved = f.chunks->snapshotRegion({2, 2});
    const auto edits = region_file::merge(data, saved);
    f.chunks->unregister(coord);
    f.load(17, 18, edits.chunks.at(index), edits.flora.at(index), int(coord.y));
    CHECK(f.chunks->flora(coord) && *f.chunks->flora(coord) == *edited);
    CHECK(!f.chunks->isPersistDirty(coord));
    // A saved chunk without plants (older saves) regrows them and saves.
    f.chunks->unregister(coord);
    f.load(17, 18, edits.chunks.at(index), nullptr, int(coord.y));
    CHECK(f.chunks->flora(coord) && *f.chunks->flora(coord) == *generated);
    CHECK(f.chunks->isPersistDirty(coord));
}

TEST(flora_edits) {
    FloraStream f;
    const auto& table = f.chunks->floraSpecies();
    WorldEditor editor(*f.chunks, nullptr, f.assets.getStorage<Block>());
    // Find a chunk with a blocking bush and one with a small plant.
    std::optional<std::pair<ChunkCoord, FloraInstance>> bush, small;
    for (unsigned cx = 16; cx < 22 && !(bush && small); ++cx)
        for (unsigned cz = 16; cz < 22 && !(bush && small); ++cz) {
            const auto c = f.load(cx, cz);
            if (const auto layer = f.chunks->flora(c))
                for (const auto& p : layer->instances) {
                    const auto* r = table.find(p.species);
                    // Interior plants only: neighbours are not loaded.
                    const auto v = floraVolume(p, c, *r);
                    const bool inside = v.minX >= c.x * 16 &&
                                        v.minX + v.sizeX <= c.x * 16 + 16 &&
                                        v.minZ >= c.z * 16 &&
                                        v.minZ + v.sizeZ <= c.z * 16 + 16 &&
                                        p.y + 1 < 16;
                    if (!inside) continue;
                    if (r->blocksPlacement && !bush) bush = {{c, p}};
                    if (!r->large && !small) small = {{c, p}};
                }
        }
    CHECK(bush && small);
    const auto count = [&](ChunkCoord c) {
        const auto layer = f.chunks->flora(c);
        return layer ? layer->instances.size() : size_t(0);
    };
    const auto& [bc, bp] = *bush;
    const auto bv = floraVolume(bp, bc, *table.find(bp.species));
    const TilePos inBush{int(bv.minX), bv.anchorY + 1, int(bv.minZ)};
    EQUAL(int(editor.placeBlock(inBush, 1)), int(EditStatus::Blocked),
          "bush footprint blocks placement");
    // Digging the ground under the bush removes it. The layer keeps its
    // resolved day: a reset day makes FloraSimulation re-sample the chunk
    // after a year (regression).
    {
        auto stamped = std::make_shared<FloraLayer>(*f.chunks->flora(bc));
        stamped->resolvedDay = 500;
        f.chunks->setFlora(bc, std::move(stamped));
    }
    const auto before = count(bc);
    EQUAL(int(editor.removeBlock({int(bv.minX), bv.anchorY, int(bv.minZ)})),
          int(EditStatus::Applied), "dig under the bush");
    EQUAL(count(bc), before - 1, "bush removed with its ground");
    EQUAL(f.chunks->flora(bc)->resolvedDay, 500,
          "edits keep the layer's resolved day");
    CHECK(f.chunks->isPersistDirty(bc));
    // A block placed on a small plant removes it.
    const auto& [sc, sp] = *small;
    const auto sv = floraVolume(sp, sc, *table.find(sp.species));
    const auto smallBefore = count(sc);
    int removed = 0;
    for (const auto& p : f.chunks->flora(sc)->instances)
        if (const auto v = floraVolume(p, sc, *table.find(p.species));
            v.contains(sv.minX, sv.anchorY + 1, sv.minZ))
            ++removed;
    EQUAL(
        int(editor.placeBlock({int(sv.minX), sv.anchorY + 1, int(sv.minZ)}, 1)),
        int(EditStatus::Applied), "place on a small plant");
    EQUAL(count(sc), smallBefore - removed, "small plants in the tile removed");
    CHECK(removed >= 1);
}

TEST(flora_shaped_support) {
    FloraStream f;
    const auto coord = f.load(17, 18);
    auto layer = std::make_shared<FloraLayer>();
    layer->resolvedDay = 20;
    const auto& table = f.chunks->floraSpecies();
    const auto small =
        std::find_if(table.species().begin(), table.species().end(),
                     [](const auto& rule) { return !rule.large; });
    CHECK(small != table.species().end());
    // Quantized anchor at (0.53125, 0.28125) inside this tile.
    FloraInstance plant{.species = small->id, .x = 120, .z = 116, .y = 7};
    const TilePos at{int(coord.x) * 16 + plant.tileX(),
                     int(coord.y) * 16 + plant.y,
                     int(coord.z) * 16 + plant.tileZ()};
    const auto slab = TileShape::make(TileShapeProfile::Slab);
    const auto ramp = TileShape::make(TileShapeProfile::RampThirdLow);
    const auto wall = TileShape::make(TileShapeProfile::Wall10);
    const Tile solid{.block_id = 1, .lightLevel = {}};
    auto rule = *small;
    rule.maxSlope = .5f;
    CHECK(floraSupportHeight(rule, {solid, ramp}, .53125f, .28125f) ==
          .28125f / 3);
    CHECK(floraSupportHeight(rule, {solid, ramp.rotated(2)}, .53125f,
                             .28125f) == .71875f / 3);
    rule.maxSlope = .1f;
    CHECK(!floraSupportHeight(rule, {solid, ramp}, .53125f, .28125f));
    rule.radius = .06f;
    CHECK(!floraSupportHeight(rule, {solid, wall}, .5f, .95f));
    rule.radius = .04f;
    CHECK(floraSupportHeight(rule, {solid, wall}, .5f, .95f) == 1);
    rule.large = true;
    CHECK(!floraSupportHeight(rule, {solid, slab}, .5f, .5f));

    WorldEditor editor(*f.chunks, nullptr, f.assets.getStorage<Block>());
    CHECK(editor.setBlock(at, 1, slab) == EditStatus::Applied);
    layer->instances.push_back(plant);
    f.chunks->setFlora(coord, layer);
    CHECK(f.chunks->floraAnchorHeight(coord, plant, *small) == .5f);
    CHECK(editor.setBlock(at, 1) == EditStatus::Applied);
    CHECK(f.chunks->floraAnchorHeight(coord, plant, *small) == 1.f);
    CHECK(f.chunks->flora(coord)->instances == layer->instances);
    // The wall supports nothing at this anchor after rotation.
    CHECK(editor.setBlock(at, 1, wall.rotated(1)) == EditStatus::Applied);
    CHECK(!f.chunks->flora(coord));

    // A saved layer can outlive an edit to its support. Validate even on
    // the same simulation day, and keep plants with valid shaped anchors.
    CHECK(editor.setBlock({at.x + 1, at.y, at.z}, 1, slab) ==
          EditStatus::Applied);
    auto supported = plant;
    supported.x += 16;
    layer->instances.push_back(supported);
    f.chunks->setFlora(coord, layer);
    const auto saved =
        region_file::merge(RegionData{}, f.chunks->snapshotRegion({2, 2}));
    const auto index = RegionData::localIndex(coord);
    f.prepareSky({coord});
    FloraSimulation simulation(*f.chunks, f.assets, f.world, *f.skyMap);
    f.chunks->unregister(coord);
    f.load(coord.x, coord.z, saved.chunks.at(index), saved.flora.at(index),
           int(coord.y));
    simulation.update(20);
    const auto live = f.chunks->flora(coord);
    CHECK(live && live->instances == std::vector{supported});
    CHECK(f.chunks->floraAnchorHeight(coord, supported, *small) == .5f);
}

TEST(flora_meshes) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const FloraMeshBuilder builder(assets);
    const auto& species = assets.getStorage<Flora>();
    const auto& materials = assets.getStorage<FoliageMaterial>();
    const auto id = [&](const char* name) {
        return species.get(std::string(name)).id;
    };
    // Every shipped species, stage and variant builds a valid mesh.
    for (const auto& f : species.items)
        for (int stage = 0; stage < FloraStageCount; ++stage)
            for (int variant = 0; variant < FloraMeshBuilder::Variants;
                 ++variant) {
                const auto mesh =
                    builder.build(f.id, variant, FloraStage(stage));
                CHECK(mesh.indices.size() % 3 == 0);
                for (const auto i : mesh.indices)
                    CHECK(i < mesh.vertices.size());
                for (const auto& v : mesh.vertices) {
                    CHECK(v.height >= 0 && v.height <= 1);
                    CHECK(v.layer < float(materials.items.size()));
                    CHECK(std::abs(v.nx * v.nx + v.ny * v.ny + v.nz * v.nz -
                                   1) < 1e-3f);
                    // Low clump cards may dip into the ground (it hides
                    // the seam), but only a little.
                    CHECK(v.y >= -0.35f && v.y <= mesh.height + 1e-4f);
                }
            }
    // Deterministic per variant; variants differ.
    const auto bush = id("flora.round_bush");
    const auto a = builder.build(bush, 2, FloraStage::Mature);
    const auto b = builder.build(bush, 2, FloraStage::Mature);
    const auto c = builder.build(bush, 3, FloraStage::Mature);
    CHECK(a.vertices.size() == b.vertices.size());
    CHECK(std::equal(a.indices.begin(), a.indices.end(), b.indices.begin()));
    CHECK(a.vertices.size() != c.vertices.size() || a.height != c.height);
    // Every bush variant keeps its canopy over its 2x2 footprint (plus the
    // 0.3 m overhang) at the largest instance scale.
    for (int variant = 0; variant < FloraMeshBuilder::Variants; ++variant)
        for (int stage = 0; stage < FloraStageCount; ++stage)
            for (const auto& v :
                 builder.build(bush, variant, FloraStage(stage)).vertices) {
                CHECK(std::abs(v.x) * 1.15f <= 1.3f + 1e-3f);
                CHECK(std::abs(v.z) * 1.15f <= 1.3f + 1e-3f);
            }
    // A bush is a rounded volume about its recipe's size, shaded with
    // spherical normals.
    CHECK(a.height > 0.8f && a.height < 2.6f);
    CHECK(a.radius > 0.5f && a.radius < 2.f);
    int shaped = 0;
    for (const auto& v : a.vertices) shaped += v.normalMode > 0.5f;
    CHECK(shaped > int(a.vertices.size()) * 9 / 10);
    // Berries only while fruiting; seedlings are small.
    const float berry =
        float(materials.get(std::string("foliage.red_berry")).id - 1);
    const auto hasLayer = [](const FloraMesh& m, float layer) {
        return std::any_of(m.vertices.begin(), m.vertices.end(),
                           [&](const auto& v) { return v.layer == layer; });
    };
    CHECK(!hasLayer(a, berry));
    CHECK(hasLayer(builder.build(bush, 2, FloraStage::Fruiting), berry));
    CHECK(builder.build(bush, 2, FloraStage::Seedling).height <
          a.height * 0.5f);
    // A flowering flower has a stem (untextured), petals and its centre.
    const auto flower =
        builder.build(id("flora.meadow_flower"), 0, FloraStage::Flowering);
    CHECK(hasLayer(flower, -1));
    CHECK(hasLayer(
        flower,
        float(materials.get(std::string("foliage.meadow_petal")).id - 1)));
    CHECK(hasLayer(
        flower,
        float(materials.get(std::string("foliage.flower_center")).id - 1)));
    CHECK(!hasLayer(
        builder.build(id("flora.meadow_flower"), 0, FloraStage::Young),
        float(materials.get(std::string("foliage.meadow_petal")).id - 1)));
    // Dense grass never enters the ordinary mesh builder.
    CHECK(builder.build(id("flora.grass_tuft"), 0, FloraStage::Flowering)
              .empty());
    CHECK(builder.build(0, 0, FloraStage::Mature).empty());
}

TEST(flora_world_clock) {
    WorldClock clock;
    EQUAL(clock.day(), int64_t(0), "starts at day 0");
    constexpr auto shape = WorldShape::SphereOctahedral;
    const auto midnight = skyAtTime(clock.days(), 0, shape).sun;
    // Day 0 is northern midwinter: the sun is south of the equator and on the
    // far side of the reference meridian at midnight.
    CHECK(midnight[2] < -0.9f);
    clock.advance(WorldClock::DayLengthSeconds / 4);
    const auto sunrise = skyAtTime(clock.days(), 0, shape).sun;
    CHECK(sunrise[0] < -0.9f);
    clock.advance(WorldClock::DayLengthSeconds / 4);
    EQUAL(clock.timeOfDay(), 0.5, "noon after half a day");
    const auto noon = skyAtTime(clock.days(), 0, shape).sun;
    CHECK(noon[2] > 0.9f);
    CHECK(midnight[3] < sunrise[3] && sunrise[3] < noon[3]);
    // The shared solar path has local daylight: the reference equator is dark
    // at midnight and lit at noon even though the sun's own Y is the
    // declination.
    CHECK(daylightFactor(skyAtTime(0.0, 0, shape), 0, 0, 1) < .1f);
    CHECK(daylightFactor(skyAtTime(0.5, 0, shape), 0, 0, 1) > .9f);
    const auto seededSky = skyAtTime(0.0, 17, shape);
    CHECK(seededSky.seed == skyAtTime(0.5, 17, shape).seed);
    CHECK(seededSky.seed !=
          skyAtTime(0.0, 17 + (uint64_t{1} << 63), shape).seed);
    CHECK(seededSky.sun == midnight);
    clock.setSpeed(60);
    clock.advance(WorldClock::DayLengthSeconds * 2);
    EQUAL(clock.day(), int64_t(120), "debug speed");
    clock.advance(-5);
    EQUAL(clock.day(), int64_t(120), "time never runs backwards");
    clock.set(-3);
    EQUAL(clock.days(), 0.0, "clamped at 0");
    // world.json keeps the clock; older files start at day 0.
    WorldMeta meta;
    meta.seed = 1;
    meta.width = meta.height = 1;
    meta.worldDays = 12.25;
    WorldMeta loaded;
    loaded.deserialize(meta.serialize());
    EQUAL(loaded.worldDays, 12.25, "saved game time");
    clock.set(loaded.worldDays);
    EQUAL(clock.timeOfDay(), 0.25, "saved time of day");
    CHECK(skyAtTime(clock.days(), 0, shape).sun != sunrise);
    auto old = meta.serialize();
    old.erase("worldDays");
    loaded.deserialize(old);
    EQUAL(loaded.worldDays, 0.0, "older saves");
    CHECK(!loaded.extra.contains("worldDays"));
}

TEST(flora_world_clock_torus_reference_sky) {
    // skyAtTime's torus value is the reference meridian (X = 0); local torus
    // sky is sampled at the position's local days by world_time.
    CHECK(skyAtTime(0.0).sun[1] < -0.9f);
    CHECK(skyAtTime(0.5).sun[1] > 0.9f);
}

TEST(flora_life_cycle) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto& species = assets.getStorage<Flora>();
    const auto& bush = species.get(std::string("flora.round_bush"));
    const auto& flower = species.get(std::string("flora.meadow_flower"));
    FloraLayer layer;
    layer.instances.push_back({flower.id, 0, 777, 40, 40, 3, 0, -5, 0});
    layer.instances.push_back({bush.id, 0, 4242, 80, 80, 3, 0, -10, 0});
    layer.instances.push_back({flower.id, 0, 123, 90, 90, 3, 0, 50, 0});
    // Before anyone dies nothing changes; a seed waits for its day.
    auto same = layer;
    CHECK(!advanceFlora(same, species, 1));
    CHECK(!flora_growth::at(flower, 123, 1 - 50).alive);
    // Plants past their death age are gone: no rebirth in place.
    auto later = layer;
    const double death = -5 + flora_growth::deathAge(flower, 777);
    CHECK(advanceFlora(later, species, death + 1));
    for (const auto& p : later.instances) CHECK(p.seed != 777);
    // The bush (born -10, living 400+ days) outlives the flower.
    CHECK(std::any_of(later.instances.begin(), later.instances.end(),
                      [&](const auto& p) { return p.species == bush.id; }));
    auto empty = layer;
    advanceFlora(empty, species, 100000);
    CHECK(empty.instances.empty());
    // A harvested bush regrows after regrow_after_harvest_days.
    auto picked = layer;
    picked.instances[1].flags = FloraInstance::Harvested;
    picked.instances[1].harvestDay = 0;
    CHECK(!advanceFlora(picked, species, 5));
    CHECK(picked.instances[1].flags & FloraInstance::Harvested);
    CHECK(advanceFlora(picked, species, 25));
    CHECK(!(picked.instances[1].flags & FloraInstance::Harvested));
    // Seeds drop at the end of the seed stage of each cycle.
    const auto days = flora_growth::durations(bush, 4242);
    EQUAL(flora_growth::seedDrop(bush, 4242),
          days[int(FloraStage::Mature)] + days[int(FloraStage::Flowering)] +
              days[int(FloraStage::Fruiting)],
          "bush: end of fruiting");
    const auto flowerDays = flora_growth::durations(flower, 9);
    double toFlowerEnd = 0;
    for (int st = 0; st <= int(FloraStage::Flowering); ++st)
        toFlowerEnd += flowerDays[st];
    EQUAL(flora_growth::seedDrop(flower, 9), toFlowerEnd,
          "annual flower: end of flowering");
    // Every shipped species leaves enough seedlings to sustain itself where
    // nothing crowds it, but not absurdly many (crowding holds the rest).
    for (const auto& f : species.items)
        if (!f.grass)
            for (uint16_t seed : {1, 999, 40000}) {
                const double r0 = flora_growth::replacementRatio(f, seed);
                CHECK(r0 >= 1.5 && r0 <= 40);
            }
}

TEST(flora_catchup_uses_direct_sky) {
    FloraStream f;
    const auto coord = f.load(18, 18);
    f.prepareSky({coord});
    const auto original = f.chunks->flora(coord);
    CHECK(original && !original->empty());
    FloraSimulation sim(*f.chunks, f.assets, f.world, *f.skyMap);
    const double today = FloraSimulation::CatchUpDays + 1;
    sim.update(today);
    const auto open = f.chunks->flora(coord);
    CHECK(open && open->resolvedDay == int(today));

    // Place an overhead roof in the heightmap beyond the loaded slabs.
    // The old near-field light in the plant's chunk is unchanged.
    constexpr int Roof = 800;
    CHECK(!f.chunks->isReady({coord.x, Roof / Chunk::SIZE_Y, coord.z}));
    sky::Overrides overrides;
    const auto key = SkyHeightMap::columnKey(coord.x, coord.z);
    for (int i = 0; i < sky::Tile::Size; ++i) overrides[key][i].opaque = Roof;
    const auto& plant = original->instances.front();
    const TilePos probe{int(coord.x) * Chunk::SIZE_X + plant.tileX(),
                        int(coord.y) * Chunk::SIZE_Y + plant.y + 1,
                        int(coord.z) * Chunk::SIZE_Z + plant.tileZ()};
    f.skyMap->setOverrides(std::move(overrides));
    const auto roof = f.skyMap->column(probe.x, probe.z);
    CHECK(roof && roof->opaque == Roof);
    // Model a known air gap under the suspended roof, open on all sides.
    // A positive diffuse reading must not rescue these plants.
    sky::Column clear;
    sky::DiffuseSkylight field(
        {f.chunks->topology(),
         [&](int x, int z) {
             return x / Chunk::SIZE_X == int(coord.x) &&
                            z / Chunk::SIZE_Z == int(coord.z)
                        ? &*roof
                        : &clear;
         },
         [](TilePos p) -> std::optional<voxel_light::Cell> {
             if (p.y < Roof) return voxel_light::Cell{};
             return std::nullopt;
         }});
    CHECK(field.sample(probe).exposure() > 0);
    CHECK(f.skyMap->directSky(probe.x, probe.y, probe.z) == 0);
    f.chunks->setFlora(coord, original);
    // The slow sweep reaches the chunk again, using the same elapsed days.
    sim.update(today);
    CHECK(!f.chunks->flora(coord));
}

TEST(flora_simulation_spread_harvest_regrow) {
    FloraStream f;
    WorldEditor editor(*f.chunks, nullptr, f.assets.getStorage<Block>());
    // Load a 5x5 block of chunk columns (their plants resolve on load);
    // populations are measured in the inner 3x3, away from the unloaded
    // edge where seeds are lost (the game loads all around the camera).
    std::vector<ChunkCoord> surface, all;
    for (unsigned cz = 16; cz < 21; ++cz)
        for (unsigned cx = 16; cx < 21; ++cx) {
            const auto c = f.load(cx, cz);
            all.push_back(c);
            if (cx > 16 && cx < 20 && cz > 16 && cz < 20) surface.push_back(c);
        }
    const auto inner = [](const ChunkCoord& c) {
        return c.x > 16 && c.x < 20 && c.z > 16 && c.z < 20;
    };
    f.prepareSky(all);
    TerrainEdits edits;
    FloraSimulation sim(*f.chunks, f.assets, f.world, *f.skyMap);
    sim.setGrassEdits(&edits);
    sim.watch(editor);
    const auto count = [&] {
        size_t n = 0;
        f.chunks->forEachReady([&](const ChunkCoord& c, Chunk&) {
            if (const auto l = f.chunks->flora(c)) n += l->instances.size();
        });
        return n;
    };
    const auto settle = [&](double day) {
        for (int i = 0; i < 200; ++i) sim.update(day);
    };
    settle(0.5);
    const auto start = count();
    const auto center = f.chunks->flora(surface[4]);
    CHECK(center != nullptr);
    // Resolving again on the same day changes nothing.
    settle(0.9);
    CHECK(f.chunks->flora(surface[4]) == center);
    // Three in-game years in 5-day steps: plants die and seeds replace
    // them. Crowding holds every species near its generated population:
    // it neither collapses into hollows nor overgrows.
    const auto& table = f.chunks->floraSpecies();
    const auto perSpecies = [&] {
        std::map<uint8_t, size_t> n;
        f.chunks->forEachReady([&](const ChunkCoord& c, Chunk&) {
            if (!inner(c)) return;
            if (const auto l = f.chunks->flora(c))
                for (const auto& p : l->instances) ++n[p.species];
        });
        return n;
    };
    const auto initial = perSpecies();
    std::map<uint8_t, size_t> highest = initial, lowest = initial;
    std::map<uint8_t, double> lastYear;  // summed over the third year
    int lastYearSamples = 0;
    double day = 1;
    for (; day <= 1100; day += 5) {
        settle(day);
        const auto now = perSpecies();
        for (const auto& [sp, n0] : initial) {
            const size_t n = now.count(sp) ? now.at(sp) : 0;
            highest[sp] = std::max(highest[sp], n);
            lowest[sp] = std::min(lowest[sp], n);
            if (day > 730) lastYear[sp] += double(n);
        }
        if (day > 730) ++lastYearSamples;
    }
    for (const auto& [sp, n0] : initial) {
        if (n0 < 10) continue;  // too few for statistics
        // Annuals rise and fall with their generations: judge the average.
        const double mean = lastYear[sp] / lastYearSamples;
        CHECK(mean > 0.5 * n0 && mean < 1.8 * n0);
        CHECK(highest[sp] < n0 * 2.2);  // no overgrowth
        CHECK(lowest[sp] > 0);          // never dies out
    }
    // No two plants of a species share a spot or a seed.
    f.chunks->forEachReady([&](const ChunkCoord& c, Chunk&) {
        const auto l = f.chunks->flora(c);
        if (!l) return;
        EQUAL(l->resolvedDay, int32_t(day - 5), "resolved to today");
        std::set<std::tuple<int, int, int, int>> spots;
        for (const auto& p : l->instances)
            CHECK(spots.insert({p.species, p.x, p.z, p.y}).second);
    });
    // Idempotent: the same day again plants nothing new.
    const auto settled = perSpecies();
    settle(day - 5 + 0.5);
    CHECK(perSpecies() == settled);
    day -= 5;

    // A long absence (over a year) re-samples plants at equilibrium: about
    // the generated population, with today's ages.
    day += 500;
    settle(day);
    const auto resampled = perSpecies();
    for (const auto& [sp, n0] : initial) {
        if (n0 < 10) continue;
        // A fresh sample of the same density: within sampling noise (40%,
        // or three standard deviations of a Poisson count when small).
        const double n = double(resampled.count(sp) ? resampled.at(sp) : 0);
        const double tolerance =
            std::max(0.4 * double(n0), 3 * std::sqrt(double(n0)));
        CHECK(std::abs(n - double(n0)) <= tolerance);
    }
    f.chunks->forEachReady([&](const ChunkCoord& c, Chunk&) {
        const auto l = f.chunks->flora(c);
        if (!l) return;
        EQUAL(l->resolvedDay, int32_t(day), "re-sampled today");
        for (const auto& p : l->instances) CHECK(p.birthDay <= day + 10);
    });
    (void)table;
    (void)center;
    (void)start;

    // Harvest: find a fruiting bush (scan days for one), pick its berries.
    const auto& species = f.assets.getStorage<Flora>();
    std::optional<TilePos> bushTile;
    const double searchEnd = day + 500;
    while (day < searchEnd && !bushTile) {
        day += 3;
        settle(day);
        f.chunks->forEachReady([&](const ChunkCoord& c, Chunk&) {
            const auto l = f.chunks->flora(c);
            if (!l || bushTile) return;
            for (const auto& p : l->instances) {
                const auto& sp = species.get(p.species);
                if (sp.forage.empty() || !sp.growth.regrow_after_harvest_days)
                    continue;
                if (flora_growth::at(sp, p.seed, day - p.birthDay).stage !=
                    FloraStage::Fruiting)
                    continue;
                const auto v = floraVolume(p, c, *table.find(p.species));
                bushTile = TilePos{int(v.minX), v.anchorY, int(v.minZ)};
                return;
            }
        });
    }
    CHECK(bushTile.has_value());
    const auto yields = sim.harvest(*bushTile, day);
    CHECK(!yields.empty());
    EQUAL(yields[0].item, std::string("items.red_berry"), "forage item");
    CHECK(yields[0].count >= 2 && yields[0].count <= 6);
    CHECK(sim.harvest(*bushTile, day).empty());  // already picked
    bool marked = false;
    for (const auto& info : sim.plantsAt(*bushTile, day))
        marked = marked || (info.plant.flags & FloraInstance::Harvested);
    CHECK(marked);

    // Ground cover regrows on exposed topsoil: smother some grass with a
    // block, take the block away, and wait.
    std::optional<TilePos> grass;
    for (const auto& c : surface) {
        f.chunks->withChunkLocked(c, [&](Chunk& chunk) {
            for (int z = 2; z < 14 && !grass; ++z)
                for (int x = 2; x < 14 && !grass; ++x)
                    for (int y = 0; y + 1 < 16 && !grass; ++y)
                        if (chunk.tiles[z][y][x].coverDensity() >= 4 &&
                            chunk.tiles[z][y + 1][x].isAir())
                            grass =
                                TilePos{int(c.x * 16 + x), int(c.y * 16 + y),
                                        int(c.z * 16 + z)};
        });
        if (grass) break;
    }
    CHECK(grass.has_value());
    const auto above = TilePos{grass->x, grass->y + 1, grass->z};
    const auto density =
        f.chunks->tileAt(grass->x, grass->y, grass->z)->coverDensity();
    CHECK(editor.placeBlock(above, 1) == EditStatus::Applied ||
          editor.placeBlock(above, 1) == EditStatus::Blocked);
    if (f.chunks->tileAt(above.x, above.y, above.z)->isSolid()) {
        CHECK(f.chunks->tileAt(grass->x, grass->y, grass->z)->cover == 0);
        editor.removeBlock(above);
        const_cast<Tile*>(f.chunks->tileAt(above.x, above.y, above.z))
            ->lightLevel.sun_exposure = 15;
        settle(day + 0.5);
        CHECK(f.chunks->tileAt(grass->x, grass->y, grass->z)->cover == 0);
        settle(day + 1.2);
        const int early =
            f.chunks->tileAt(grass->x, grass->y, grass->z)->coverDensity();
        CHECK(early > 0 && early < density);
        settle(day + 20);
        EQUAL(
            int(f.chunks->tileAt(grass->x, grass->y, grass->z)->coverDensity()),
            int(density), "grows back to the generated density");
        EQUAL(sim.coverChunks(), size_t(0), "nothing left to regrow");
    }
}

namespace {
// A rare perennial flower: about two plants per hectare, kept at its sites
// across epochs, reproducing through seeds.
Json moonflower(bool persistent = true, double density = 0.02,
                const char* name = "flora.test_moonflower") {
    auto j = Json::parse(R"({
        "kind": "flower",
        "footprint": {"radius_m": 0.15},
        "placement": {"climate": [{}], "max_slope": 0.8},
        "growth": {
            "stages": {"seedling": [3, 5], "young": [5, 10], "mature": [20, 30],
                       "flowering": [10, 20], "withering": [5, 8]},
            "perennial": true,
            "lifespan_days": [150, 250],
            "spread": {"radius_m": 4, "seeds": [2, 4], "germination": 0.7}
        },
        "parts": [
            {"type": "stem", "height_m": 0.3, "material": "foliage.small_leaf"},
            {"type": "petal_ring", "count": 6, "attach": "stem_tip",
             "material": "foliage.meadow_petal"}
        ]})");
    j["name"] = name;
    j["placement"]["density_per_100m2"] = density;
    j["placement"]["persistent_sites"] = persistent;
    return j;
}

// Plants of one species in chunk columns [x0, x1) x [z0, z1), generated
// with the flora seed salted by `salt` (cluster patches and persistent
// sites from the unsalted seed, as ChunkManager does).
std::vector<std::pair<double, double>> sites(const World& world,
                                             const IAssets& assets,
                                             const FloraSpeciesTable& table,
                                             uint8_t species, unsigned x0,
                                             unsigned x1, unsigned z0,
                                             unsigned z1, uint32_t salt) {
    std::vector<std::pair<double, double>> out;
    std::unordered_map<uint64_t, TerrainNeighborhood> captures;
    for (unsigned cz = z0; cz < z1; ++cz)
        for (unsigned cx = x0; cx < x1; ++cx) {
            const uint64_t key = uint64_t(cx / 8) << 32 | (cz / 8);
            auto it = captures.find(key);
            if (it == captures.end())
                it = captures
                         .emplace(key, TerrainNeighborhood::capture(
                                           world, {cx / 8, cz / 8}, assets))
                         .first;
            const auto columns = TerrainSampler(it->second).columns(cx, cz);
            int low = INT_MAX, high = INT_MIN;
            for (const auto& c : columns.columns) {
                low = std::min(low, c.surface_y);
                high = std::max(high, c.surface_y);
            }
            for (int y = low / 16; y <= high / 16; ++y) {
                const auto layer = generateFlora({&table,
                                                  &it->second,
                                                  &columns,
                                                  {cx, unsigned(y), cz},
                                                  99 ^ salt,
                                                  nullptr,
                                                  99});
                for (const auto& p : layer.instances)
                    if (p.species == species)
                        out.push_back(
                            {cx * 16 + p.localX(), cz * 16 + p.localZ()});
            }
        }
    return out;
}
}  // namespace

TEST(flora_rare_species) {
    // Only rare species, so generation over a wide area stays cheap.
    test::FloraAssets rareOnly;
    for (const auto* file : {"materials/rocks.json", "materials/soils.json",
                             "materials/vegetation.json"})
        rareOnly.loadContent<Material>(file);
    for (const auto* file : {"blocks/rocks.json", "blocks/soils.json"})
        rareOnly.loadContent<Block>(file);
    rareOnly.loadContent<Soil>("soils/soils.json");
    rareOnly.loadContent<GroundCover>("ground_covers/ground_covers.json");
    rareOnly.loadContent<FoliageMaterial>(
        "foliage_materials/foliage_materials.json");
    rareOnly.load<Flora>(Json::array(
        {moonflower(true), moonflower(false, 0.02, "flora.test_drifter")}));
    const FloraSpeciesTable table(rareOnly);
    const auto* rule = table.find(1);
    CHECK(rule && rule->persistentSites);
    // Cells as large as the density asks: ~70 m for 2 per hectare.
    CHECK(rule->cell >= 60 && rule->cell <= 80);
    const auto world = meadowWorld();
    // 40x24 chunks = 640x384 m = 24.6 ha: about 49 sites where the ground
    // allows (a pure function of the seed).
    const auto here = sites(world, rareOnly, table, 1, 4, 44, 8, 32, 0);
    CHECK(here.size() >= 15 && here.size() <= 80);
    // Persistent sites survive an epoch change; ordinary ones move.
    const auto salt = ChunkManager::floraEpochSalt(800);
    CHECK(salt != 0);
    CHECK(sites(world, rareOnly, table, 1, 4, 44, 8, 32, salt) == here);
    const auto drift = sites(world, rareOnly, table, 2, 4, 44, 8, 32, 0);
    CHECK(sites(world, rareOnly, table, 2, 4, 44, 8, 32, salt) != drift);
    // A lone plant can replace itself (crowding is measured over an area
    // holding about three plants at this density).
    CHECK(flora_growth::replacementRatio(rareOnly.getStorage<Flora>().get(1),
                                         5) > 2);
}

TEST(flora_rare_species_persists) {
    // A rare species in the streamed meadow: plant one by hand, then let
    // three years pass. Seeds keep it alive near where it was; crowding
    // keeps it rare.
    FloraStream f(Json::array({moonflower(true, 0.02)}));
    std::vector<ChunkCoord> all;
    for (unsigned cz = 16; cz < 21; ++cz)
        for (unsigned cx = 16; cx < 21; ++cx) all.push_back(f.load(cx, cz));
    f.prepareSky(all);
    FloraSimulation sim(*f.chunks, f.assets, f.world, *f.skyMap);
    const auto& species = f.assets.getStorage<Flora>();
    const auto rare = species.get(std::string("flora.test_moonflower")).id;
    // Plant one where a grass tuft grows (suitable ground), in the middle.
    const auto centre = f.chunks->flora(all[12]);
    CHECK(centre && !centre->instances.empty());
    auto layer = *centre;
    FloraInstance flower = layer.instances.front();
    flower.species = rare;
    flower.seed = 31337;
    flower.birthDay = -20;
    layer.instances.push_back(flower);
    f.chunks->setFlora(all[12], std::make_shared<const FloraLayer>(layer));
    const auto count = [&] {
        int n = 0;
        f.chunks->forEachReady([&](const ChunkCoord& c, Chunk&) {
            if (const auto l = f.chunks->flora(c))
                for (const auto& p : l->instances) n += p.species == rare;
        });
        return n;
    };
    const int start = count();
    CHECK(start >= 1);
    int lowest = start, highest = start;
    for (double day = 1; day <= 1100; day += 5) {
        for (int i = 0; i < 200; ++i) sim.update(day);
        lowest = std::min(lowest, count());
        highest = std::max(highest, count());
    }
    // Alive through several generations, and still rare: a few around the
    // original site at most.
    CHECK(lowest >= 1);
    CHECK(highest <= start + 8);
}

#include "world/flora/grass_mesh.hpp"

TEST(dense_grass_sampling) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto& f = assets.getStorage<Flora>().items.front();
    FloraSpeciesTable table(assets);
    CHECK(!table.find(f.id));
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto w = meadowWorld(16, 16);
        w.shape = shape;
        w.generatorVersion = 94;
        FloraSite s;
        s.region = &w.regions.front();
        s.surfaceY = SEA_LEVEL_Y + 24;
        s.soil = 1;
        s.cover = assets.getStorage<GroundCover>()
                      .get(std::string("ground_covers.meadow_grass"))
                      .id;
        s.coverDensity = 15;
        s.generatorVersion = 94;
        auto sample = [&](int x, int z, int q) {
            return grass::sample(table, w, x, z, s, q);
        };
        auto patch = sample(15, 16, 50);
        CHECK(patch.height > 0 && patch.coverage == 1);
        CHECK(sample(15, 16, 75).height == patch.height);
        CHECK(sample(15, 16, 100).height == patch.height);
        CHECK(sample(15, 16, 10).height < patch.height);
        auto image = w.topology().canonicalTile(-1, 16).canonical;
        CHECK(sample(-1, 16, 50).seed == sample(image.x, image.z, 50).seed);
        ++s.surfaceY;
        CHECK(sample(15, 16, 50).seed != patch.seed);
        s.submerged = true;
        CHECK(!sample(15, 16, 50).rule);
        s.submerged = false;
        s.coverDensity = 0;
        CHECK(!sample(15, 16, 50).rule);
    }
}

TEST(dense_grass_mesh) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto key = grass::MeshFlag | (1u << 16) |
               TileShape::make(TileShapeProfile::Ramp).code();
    auto near = grass::mesh(assets, key);
    CHECK(!near.empty());
    for (unsigned band : {1, 2}) {
        auto mesh = grass::mesh(assets, key | (band << 24));
        CHECK(!mesh.empty() && mesh.indices.size() < near.indices.size());
        for (size_t i = 0; i < mesh.vertices.size(); i += 2 * (4 - band)) {
            auto& v = mesh.vertices[i];
            auto& base = near.vertices[i / (2 * (4 - band)) * 8];
            CHECK(v.x == base.x && v.y == base.y && v.z == base.z && v.y > 0 &&
                  v.y < 1);
        }
    }
}

#include "world/save/terrain_edits_codec.hpp"
TEST(soil_quality_stacked_beds) {
    FloraStream f;
    f.world.generatorVersion = WorldMeta::GeneratorVersion;
    auto& chunks = *f.chunks;
    chunks.setTerrainEdits(f.skyEdits);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor(chunks, nullptr, blocks);
    f.load(17, 18);
    const auto columns = chunks.generatedColumns(17, 18);
    CHECK(columns);
    const uint8_t loam = blocks.get(std::string("blocks.loam")).id;
    const uint8_t sand = blocks.get(std::string("blocks.sand")).id;
    TilePos top{};
    for (int i = 0; i < 256; ++i) {
        TilePos p{17 * 16 + i % 16, columns->columns[i].surface_y,
                  18 * 16 + i / 16};
        if (chunks.soilQualityAt(p) &&
            chunks.soilQualityAt({p.x, p.y - 1, p.z})) {
            top = p;
            break;
        }
    }
    CHECK(top.y);
    TilePos below{top.x, top.y - 1, top.z}, bed{top.x, top.y + 32, top.z};
    CHECK(f.skyEdits.snapshot()->soils.empty());
    CHECK(chunks.soilQualityAt(top) == f.world.soilQualityAt(top.x, top.z));
    auto buried = chunks.soilQualityAt(below);
    CHECK(buried == f.world.naturalSoilQuality(below, top.y));
    CHECK(!chunks.soilQualityAt(bed) && !chunks.setSoilQuality(bed, 100));
    CHECK(editor.setBlock(bed, loam) == EditStatus::Applied);
    CHECK(chunks.soilQualityAt(bed) == 35);
    const auto snapshot = f.skyEdits.snapshot();
    CHECK(chunks.setSoilQuality(top, 100));
    CHECK(chunks.growthRateAt(top) == 1.5);
    CHECK(chunks.growthRateAt(bed) == 1.);
    CHECK(chunks.soilQualityAt(below) == buried);
    CHECK(!snapshot->soilAt(top));
    CHECK(!chunks.setSoilQuality(top, 101));
    CHECK(
        chunks.setSoilQuality({bed.x + f.world.wrap().tiles, bed.y, bed.z}, 0));
    CHECK(chunks.soilQualityAt(bed) == 0 && chunks.soilQualityAt(top) == 100);
    const auto bytes = terrain_edits_codec::encode(*f.skyEdits.snapshot());
    auto file = terrain_edits_codec::decode(bytes);
    CHECK(file.columns.soilAt(bed) == 0 && file.columns.soilAt(top) == 100);
    CHECK(terrain_edits_codec::encode(file.columns, file.extra) == bytes);
    auto invalid = file.columns;
    auto badCells = std::make_shared<SoilCells>();
    (*badCells)[grass::index(top)] = 101;
    invalid.soils[grass::column(top)] = badCells;
    test::expectThrows(
        [&] {
            terrain_edits_codec::decode(terrain_edits_codec::encode(invalid));
        },
        "out-of-range SOIL quality");
    TerrainEdits restored(std::move(file.columns));
    const ChunkCoord coord{17, unsigned(bed.y / 16), 18};
    const auto saved =
        region_file::merge(RegionData{}, chunks.snapshotRegion({2, 2}));
    chunks.unregister(coord);
    CHECK(!chunks.soilQualityAt(bed));
    chunks.setTerrainEdits(restored);
    f.load(17, 18, saved.chunks.at(RegionData::localIndex(coord)), nullptr,
           int(coord.y));
    CHECK(chunks.soilQualityAt(bed) == 0);
    CHECK(editor.removeBlock(top) == EditStatus::Applied);
    CHECK(!restored.snapshot()->soilAt(top) && !chunks.soilQualityAt(top));
    CHECK(chunks.soilQualityAt(below) == buried);
    CHECK(editor.setBlock(top, loam) == EditStatus::Applied);
    CHECK(chunks.soilQualityAt(top) == 35);
    CHECK(editor.setBlock(bed, sand) == EditStatus::Applied);
    CHECK(chunks.soilQualityAt(bed) == 5);
}

TEST(dense_grass_save) {
    TerrainEdits edits;
    auto natural = edits.snapshot();
    grass::Event event{grass::State::Cut, 1, 2, 1, 15, 1.25};
    for (auto p :
         {TilePos{15, 20, 0}, TilePos{15, 36, 0}, TilePos{16, 20, 0}}) {
        edits.setGrass(p, event);
        event.state = grass::State(int(event.state) + 1);
    }
    auto regrow = event;
    regrow.state = grass::State::Regrowing;
    regrow.species = 0;  // natural regrowth without dense grass
    edits.setGrass({17, 20, 0}, regrow);
    CHECK(natural->fields.empty());
    auto bytes = terrain_edits_codec::encode(*edits.snapshot());
    auto restored = terrain_edits_codec::decode(bytes);
    CHECK(restored.columns.grassAt({15, 20, 0})->day == 1.25);
    CHECK(restored.columns.grassAt({15, 36, 0})->state ==
          grass::State::Cleared);
    CHECK(restored.columns.grassAt({16, 20, 0})->state ==
          grass::State::Planted);
    CHECK(restored.columns.grassAt({17, 20, 0})->state ==
          grass::State::Regrowing);
    CHECK(restored.columns.grassAt({17, 20, 0})->species == 0);
    edits.growGrass(99, [](auto, auto, double) { return true; });
    CHECK(!edits.snapshot()->grassAt({15, 20, 0}));
    CHECK(!edits.snapshot()->grassAt({17, 20, 0}));
    CHECK(edits.snapshot()->grassAt({15, 36, 0}));
    event.day = -1;
    edits.setGrass({15, 20, 0}, event);
    test::expectThrows(
        [&] {
            terrain_edits_codec::decode(
                terrain_edits_codec::encode(*edits.snapshot()));
        },
        "bad event date");
}

TEST(flora_cover_regrows_on_any_soil) {
    FloraStream f;
    WorldEditor editor(*f.chunks, nullptr, f.assets.getStorage<Block>());
    std::vector<ChunkCoord> surface;
    for (unsigned cz = 16; cz < 19; ++cz)
        for (unsigned cx = 16; cx < 19; ++cx) surface.push_back(f.load(cx, cz));
    f.prepareSky(surface);
    TerrainEdits edits;
    FloraSimulation sim(*f.chunks, f.assets, f.world, *f.skyMap);
    sim.setGrassEdits(&edits);
    sim.watch(editor);
    const auto settle = [&](double day) {
        for (int i = 0; i < 200; ++i) sim.update(day);
    };
    settle(0.5);
    const auto& table = f.chunks->floraSpecies();
    const auto& blocks = f.assets.getStorage<Block>();
    const auto& covers = f.assets.getStorage<GroundCover>();
    const uint8_t peat = blocks.get(std::string("blocks.peat")).id;
    const uint8_t meadow =
        covers.get(std::string("ground_covers.meadow_grass")).id;
    const auto findTopsoil = [&](const TilePos& avoid) {
        std::optional<TilePos> found;
        for (const auto& c : surface) {
            f.chunks->withChunkLocked(c, [&](Chunk& chunk) {
                for (int z = 2; z < 14 && !found; ++z)
                    for (int x = 2; x < 14 && !found; ++x)
                        for (int y = 1; y + 1 < 16 && !found; ++y) {
                            const TilePos p{int(c.x) * 16 + x,
                                            int(c.y) * 16 + y,
                                            int(c.z) * 16 + z};
                            if (p == avoid) continue;
                            const auto& tile = chunk.tiles[z][y][x];
                            const auto& below = chunk.tiles[z][y - 1][x];
                            const auto [soil, topsoil] =
                                table.soilOfBlock(tile.block_id);
                            const auto [belowSoil, belowTopsoil] =
                                table.soilOfBlock(below.block_id);
                            if (!tile.isSolid() || !soil || !topsoil ||
                                tile.coverDensity() < 4 ||
                                !chunk.tiles[z][y + 1][x].isAir() ||
                                !below.isSolid() || !belowSoil || belowTopsoil)
                                continue;
                            found = p;
                        }
            });
            if (found) break;
        }
        return found;
    };

    // Digging away the topsoil exposes base soil, which still recolonises.
    const auto dug = findTopsoil({});
    CHECK(dug.has_value());
    const TilePos exposed{dug->x, dug->y - 1, dug->z};
    EQUAL(int(editor.removeBlock(*dug)), int(EditStatus::Applied), "dig");
    const auto tileAt = [&](TilePos p) {
        return f.chunks->tileAt(p.x, p.y, p.z);
    };
    CHECK(tileAt(*dug)->isAir());
    const auto [baseSoil, baseTopsoil] =
        table.soilOfBlock(tileAt(exposed)->block_id);
    CHECK(baseSoil && !baseTopsoil);
    settle(0.5);
    CHECK(tileAt(exposed)->cover == 0);  // nothing visible at once
    settle(0.8);
    CHECK(tileAt(exposed)->cover == 0);  // still bare before roots
    settle(1.2);
    const int early = tileAt(exposed)->coverDensity();
    CHECK(tileAt(exposed)->cover != 0 && early > 0 && early < 15);
    const auto* regrowing = edits.snapshot()->grassAt(exposed);
    CHECK(regrowing && regrowing->state == grass::State::Regrowing);
    const auto earlyPatch = grass::at(table, f.world, exposed.x, exposed.y,
                                      exposed.z, *tileAt(exposed), regrowing,
                                      1.2, f.chunks->supportQuality(exposed));
    CHECK(earlyPatch.rule && earlyPatch.height > .005f &&
          earlyPatch.height < earlyPatch.mature * .25f);
    settle(13.0);
    CHECK(tileAt(exposed)->coverDensity() >= 4);

    // Replacing soil with peat also becomes coverable after the edit.
    const auto peatTile = findTopsoil(exposed);
    CHECK(peatTile.has_value());
    EQUAL(int(editor.setBlock(*peatTile, peat)), int(EditStatus::Applied),
          "place peat");
    const auto profile = f.chunks->coverProfileAt(
        peatTile->x, peatTile->z, table.soilOfBlock(peat).first);
    EQUAL(int(profile.cover_id), int(meadow), "peat cover profile");
    CHECK(tileAt(*peatTile)->cover == 0);
    settle(13.0);
    CHECK(tileAt(*peatTile)->cover == 0);  // peat stays bare initially
    settle(14.2);
    const int peatEarly = tileAt(*peatTile)->coverDensity();
    CHECK(tileAt(*peatTile)->cover != 0 && peatEarly > 0);
    settle(26.0);
    CHECK(tileAt(*peatTile)->coverDensity() > peatEarly);
    settle(26.2);
    const auto* peatEvent = edits.snapshot()->grassAt(*peatTile);
    CHECK(peatEvent == nullptr);
}

#include "items/item_registry.hpp"
#include "world/flora/grass_action.hpp"

TEST(dense_grass_actions) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    FloraSpeciesTable table(assets);
    auto w = meadowWorld();
    w.generatorVersion = WorldMeta::GeneratorVersion;
    anym::items::ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    anym::items::ItemStore store(&registry);
    auto inventory = grass::inventory(store);
    TilePos p{15, SEA_LEVEL_Y + 24, 16};
    ShapedTile cell{};
    cell.tile.block_id =
        assets.getStorage<Block>().get(std::string("blocks.loam_topsoil")).id;
    auto cover = assets.getStorage<GroundCover>()
                     .get(std::string("ground_covers.meadow_grass"))
                     .id;
    cell.tile.setCover(cover, 15);
    TerrainEdits edits;
    auto act = [&](grass::Action action, double day) {
        return grass::apply(action, p, cell, cover, table, w, edits, day, store,
                            inventory, w.soilQualityAt(p.x, p.z));
    };
    using enum grass::Action;
    auto yield = act(Cut, 1);
    CHECK(yield && yield->count > 0 && yield->item == "core:hay");
    CHECK(!act(Cut, 1));
    CHECK(cell.tile.cover == cover);
    auto loaded = terrain_edits_codec::decode(
        terrain_edits_codec::encode(*edits.snapshot()));
    auto resolve = [&](double day) {
        return grass::at(table, w, p.x, p.y, p.z, cell.tile,
                         loaded.columns.grassAt(p), day,
                         w.soilQualityAt(p.x, p.z));
    };
    CHECK(resolve(1).growth == 0 && resolve(2).height > resolve(1).height &&
          resolve(8).growth == 1);
    CHECK(act(Uproot, 9) && !cell.tile.cover);
    CHECK(store.inventoryEntries(inventory).size() == 2);
    CHECK(act(Sow, 10) && cell.tile.cover == cover);
    CHECK(store.inventoryEntries(inventory).size() == 1);
    CHECK(!act(Sow, 10) && !act(Cut, 10));
    CHECK(act(Uproot, 10) && !act(Sow, 10) && !cell.tile.cover);
}
