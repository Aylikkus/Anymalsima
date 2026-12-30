#include <algorithm>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string_view>

#include "selector_fixture.hpp"
#include "serialization/file_io.hpp"
#include "serialization/section_container.hpp"
#include "test.hpp"
#include "world/generation/features/context.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/save/region_file.hpp"
#include "world/save/save_catalog.hpp"
#include "world/save/terrain_edits_codec.hpp"
#include "world/save/trees_codec.hpp"
#include "world/save/world_map_codec.hpp"

namespace {
template <typename F>
bool throwsSerialization(F&& fn) {
    try {
        fn();
    } catch (const SerializationError&) {
        return true;
    }
    return false;
}
bool sameTiles(const Chunk& a, const Chunk& b) {
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                const auto &l = a.tiles[z][y][x], &r = b.tiles[z][y][x];
                if (l.block_id != r.block_id || l.liquid != r.liquid ||
                    l.liquidLevel != r.liquidLevel || l.cover != r.cover ||
                    l.coverState != r.coverState)
                    return false;
            }
    return true;
}
std::filesystem::path scratch(const std::string& name) {
    auto dir = std::filesystem::path(TEST_SCRATCH_DIR) / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}
World smallWorld() {
    World world{};
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.genSettings = WorldGenSettings::fromSeed(987654321ull);
    world.genSettings.width = world.width = 3;
    world.genSettings.height = world.height = 2;
    world.min_temp_c = world.genSettings.min_temp_c;
    world.max_temp_c = world.genSettings.max_temp_c;
    world.regions.resize(6);
    for (int i = 0; i < 6; ++i) {
        auto& r = world.regions[i];
        r.coord = {unsigned(i % 3), unsigned(i / 3)};
        r.height = 0.1f * i;
        r.land_height_m = 400 + i;
        r.land_height_sea_m = i - 3;
        r.temperature = 0.5f;
        r.temperature_c = 12.5f + i;
        r.humidity = 0.25f;
        r.water_distance = i * 2;
        r.energy = 0.75f;
        r.biome = BiomeType(i % 3);
        r.land = LandType(i % 2);
        r.vegetation = VegetationType(1);
        r.river = {RiverFlowDirection::SE, 0.4f};
        r.crust = CrustType::CONTINENTAL;
    }
    world.entitiesFor(4).push_back({12, 3.5f, -1.f});
    RiverPolyline river;
    river.path = {{{1, 2}, 0.5f}, {{3, 4}, 0.75f}};
    RiverVertex v{};
    v.x = 1;
    v.flow = 2;
    river.mesh = {v};
    river.bounds = {1, 2, 3, 4};
    world.rivers.push_back(river);
    return world;
}
}  // namespace

TEST(chunk_codec_uniform) {
    Chunk chunk{};
    for (auto& plane : chunk.tiles)
        for (auto& row : plane)
            for (auto& tile : row) tile.block_id = 5;
    const auto encoded = chunk_codec::encode(chunk);
    CHECK(encoded.size() <= 8);
    Chunk decoded{};
    chunk_codec::decode(encoded, decoded);
    CHECK(sameTiles(chunk, decoded));
    EQUAL(chunk_codec::highestSolidY(decoded), 15, "solid top");
    EQUAL(chunk_codec::highestSolidY(Chunk{}), -1, "empty chunk");
}

TEST(chunk_codec_shapes) {
    Chunk chunk;
    const Tile soil{.block_id = 5, .lightLevel = {}};
    for (auto& plane : chunk.tiles)
        for (auto& row : plane)
            for (auto& tile : row) tile = soil;
    const auto ramp = TileShape::make(TileShapeProfile::Ramp, TileFacing::NegZ);
    const auto half =
        TileShape::make(TileShapeProfile::OuterHalfHigh, TileFacing::NegX);
    const auto third =
        TileShape::make(TileShapeProfile::InnerThirdLow, TileFacing::PosX);
    const auto diagonal =
        TileShape::make(TileShapeProfile::DiagonalRamp, TileFacing::NegX);
    const auto rootCell = Chunk::cell(0, 0, 0);
    chunk.setCell(rootCell, soil, ramp);
    Chunk decoded;
    const auto uniform = chunk_codec::encode(chunk);
    chunk_codec::decode(uniform, decoded);
    CHECK(decoded.shapeCount() == 1 && decoded.shapeAt(rootCell) == ramp);
    CHECK(sameTiles(chunk, decoded));

    chunk.recordRoot(rootCell, 41, soil);
    chunk.setCell(rootCell, Tile{.block_id = 7, .lightLevel = {}});
    chunk.setCell(1, soil, half);
    chunk.setCell(4095, soil, third);
    chunk.setCell(2, soil, diagonal);
    chunk_codec::decode(chunk_codec::encode(chunk), decoded);
    CHECK(decoded.rootAt(rootCell) && decoded.rootAt(rootCell)->shape == ramp);
    CHECK(decoded.shapeAt(1) == half && decoded.shapeAt(4095) == third);
    CHECK(decoded.shapeAt(2) == diagonal);
    // Obsolete chunk versions are refused before any records are read.
    for (uint8_t version : {1, 2, 3, 4, 5}) {
        auto obsolete = chunk_codec::encode(Chunk{});
        obsolete.front() = std::byte{version};
        CHECK(throwsSerialization(
            [&] { chunk_codec::decode(obsolete, decoded); }));
    }

    decoded = Chunk{};
    decoded.setCell(0, Tile{.block_id = 5, .lightLevel = {}});
    const auto malformed =
        [&](uint8_t material, uint16_t count,
            std::initializer_list<std::pair<uint16_t, uint8_t>> values) {
            BinaryWriter entries, payload;
            entries.write(count);
            for (const auto& [index, code] : values) {
                entries.write(index);
                entries.write(code);
            }
            payload.write(uint8_t(6));
            payload.write(uint16_t(0x4001));
            payload.write(material);
            payload.write(uint32_t(0));
            payload.writeBlock(entries.bytes());
            CHECK(throwsSerialization(
                [&] { chunk_codec::decode(payload.bytes(), decoded); }));
            CHECK(decoded.cellAt(0, 0, 0).tile.block_id == 5 &&
                  !decoded.hasShapes());
        };
    malformed(5, 0, {});
    malformed(5, 2, {{0, ramp.code()}});
    malformed(5, 2, {{1, ramp.code()}, {0, half.code()}});
    malformed(5, 2, {{1, ramp.code()}, {1, half.code()}});
    malformed(5, 1, {{4096, ramp.code()}});
    malformed(0, 1, {{0, ramp.code()}});
    malformed(5, 1, {{0, 0}});
    malformed(5, 1, {{0, 5}});    // slab with noncanonical facing
    malformed(5, 1, {{0, 100}});  // reserved profile
    CHECK(throwsSerialization(
        [&] { chunk_codec::decode(ByteView(uniform).first(8), decoded); }));
}

TEST(chunk_codec_mixed_strips_light) {
    Chunk chunk{};
    for (int z = 0; z < 16; ++z)
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                auto& tile = chunk.tiles[z][y][x];
                tile.block_id = y < 8 ? 3 : 0;
                if (y >= 8 && y < 10) {
                    tile.liquid = LiquidType::Water;
                    tile.liquidLevel = uint8_t(x * 16);
                }
                tile.lightLevel.sun_exposure = 15;
            }
    const auto encoded = chunk_codec::encode(chunk);
    CHECK(encoded.size() < 1024);
    Chunk decoded{};
    chunk_codec::decode(encoded, decoded);
    CHECK(sameTiles(chunk, decoded));
    EQUAL(int(decoded.tiles[0][15][0].lightLevel.sun_exposure), 0,
          "light is derived and not stored");
    EQUAL(chunk_codec::highestSolidY(decoded), 7, "mixed top");
}

TEST(chunk_codec_wide_palette) {
    Chunk chunk{};
    int i = 0;
    for (auto& plane : chunk.tiles)
        for (auto& row : plane)
            for (auto& tile : row) {
                tile.block_id = uint8_t(i % 256);
                tile.liquidLevel = uint8_t((i / 256) % 3);
                ++i;
            }
    Chunk decoded{};
    chunk_codec::decode(chunk_codec::encode(chunk), decoded);
    CHECK(sameTiles(chunk, decoded));
}

TEST(chunk_codec_rejects_corrupt) {
    Chunk chunk{};
    chunk.tiles[1][2][3].block_id = 9;
    auto encoded = chunk_codec::encode(chunk);
    Chunk out{};
    auto badVersion = encoded;
    badVersion[0] = std::byte{77};
    CHECK(throwsSerialization([&] { chunk_codec::decode(badVersion, out); }));
    auto truncated = encoded;
    truncated.resize(truncated.size() - 3);
    CHECK(throwsSerialization([&] { chunk_codec::decode(truncated, out); }));
    auto badLiquid = encoded;
    badLiquid[4] = std::byte{9};  // first palette entry's liquid byte
    CHECK(throwsSerialization([&] { chunk_codec::decode(badLiquid, out); }));

    BinaryWriter raw;
    raw.write(uint8_t(6));
    raw.write(uint16_t{2});
    for (auto entry : {0, 1}) {
        raw.write(uint8_t(entry));
        for (int field = 0; field < 4; ++field) raw.write(uint8_t{0});
    }
    raw.write(uint8_t{0});  // uncompressed indices
    raw.writeBlock(Bytes(Chunk::CellCount + 1));
    CHECK(throwsSerialization([&] { chunk_codec::decode(raw.bytes(), out); }));
}

TEST(region_file_roundtrip) {
    Chunk ground{};
    ground.tiles[0][4][0].block_id = 2;
    RegionSnapshot snapshot;
    const ChunkCoord coord{8 + 3, 26, 16 + 5};  // region (1, 2)
    const auto index = RegionData::localIndex(coord);
    CHECK(RegionData::worldCoord({1, 2}, index) == coord);
    snapshot.chunks.emplace_back(index, std::make_shared<const Chunk>(ground));
    auto data = region_file::merge(RegionData{}, snapshot);
    EQUAL(data.tops[RegionData::column(index)], 26 * 16 + 4, "column top");
    data.extra.put("FUTR", 4, Bytes(10, std::byte{7}));

    const auto decoded = region_file::decode(region_file::encode(data));
    EQUAL(decoded.chunks.size(), size_t(1), "chunk count");
    Chunk out{};
    chunk_codec::decode(*decoded.chunks.at(index), out);
    CHECK(sameTiles(ground, out));
    CHECK(decoded.tops == data.tops);
    CHECK(decoded.extra.find("FUTR") != nullptr);
    CHECK(decoded.extra.find("CHNK") == nullptr);

    // Merging keeps untouched chunks' original blobs.
    RegionSnapshot second;
    second.chunks.emplace_back(uint16_t(0), std::make_shared<const Chunk>());
    const auto merged = region_file::merge(decoded, second);
    EQUAL(merged.chunks.size(), size_t(2), "merged count");
    CHECK(merged.chunks.at(index) == decoded.chunks.at(index));
}

TEST(world_seed_derivation) {
    const auto a = WorldGenSettings::fromSeed(42);
    const auto b = WorldGenSettings::fromSeed(42);
    const auto c = WorldGenSettings::fromSeed(43);
    EQUAL(a.height_seed, b.height_seed, "repeatable");
    EQUAL(a.feature_seed, b.feature_seed, "repeatable");
    CHECK(a.height_seed != c.height_seed);
    CHECK(a.height_seed != a.humidity_seed);
}

TEST(world_map_roundtrip) {
    auto world = smallWorld();
    test::bindSelector(world);
    world.regions[1].addOperation(TerrainOp::Basin);
    world.regions[2].addOperation(TerrainOp::Dunes | TerrainOp::Pocket);
    world.regions.front().land = LandType::DEPRESSION;
    const auto decoded =
        world_map_codec::decode(world_map_codec::encode(world));
    EQUAL(decoded.width, 3, "width");
    EQUAL(decoded.height, 2, "height");
    EQUAL(decoded.genSettings.seed, world.genSettings.seed, "seed");
    EQUAL(decoded.genSettings.feature_seed, world.genSettings.feature_seed,
          "feature seed");
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const auto &a = world.regions[i], &b = decoded.regions[i];
        CHECK(a.coord == b.coord);
        EQUAL(a.height, b.height, "height");
        EQUAL(a.land_height_m, b.land_height_m, "land height");
        EQUAL(a.land_height_sea_m, b.land_height_sea_m, "sea height");
        EQUAL(a.landform_level_m, b.landform_level_m, "landform level");
        EQUAL(a.ravine, b.ravine, "ravine selector");
        EQUAL(a.temperature_c, b.temperature_c, "temperature");
        EQUAL(a.water_distance, b.water_distance, "water distance");
        CHECK(a.biome == b.biome && a.land == b.land &&
              a.vegetation == b.vegetation && a.features == b.features &&
              a.crust == b.crust && a.river.flow == b.river.flow);
        const auto* aEntities = static_cast<const World&>(world).entitiesFor(i);
        const auto* bEntities =
            static_cast<const World&>(decoded).entitiesFor(i);
        EQUAL(aEntities ? aEntities->size() : 0,
              bEntities ? bEntities->size() : 0, "entities");
    }
    const auto* decodedEntities =
        static_cast<const World&>(decoded).entitiesFor(4);
    CHECK(decodedEntities && !decodedEntities->empty());
    EQUAL(decodedEntities->front().size, 12, "entity size");
    EQUAL(decoded.rivers.size(), size_t(1), "rivers");
    EQUAL(decoded.rivers[0].path[1].second, 0.75f, "river width");
    EQUAL(decoded.rivers[0].mesh[0].flow, 2.f, "river mesh");
    CHECK(decoded.rivers[0].bounds == world.rivers[0].bounds);

    auto bytes = world_map_codec::encode(world);
    auto container = SectionContainer::decode(bytes);
    for (int version : {1, 2, 3, 5}) {
        auto invalid = container;
        invalid.put("RGNS", version, container.find("RGNS")->data);
        CHECK(throwsSerialization(
            [&] { world_map_codec::decode(invalid.encode()); }));
    }
    auto unbound = smallWorld();
    unbound.regions.front().addOperation(TerrainOp::Basin);
    CHECK(throwsSerialization([&] { world_map_codec::encode(unbound); }));
    BinaryWriter truncatedRegions;
    truncatedRegions.write(uint32_t(WorldGenSettings::MaxRegions));
    truncatedRegions.write(uint32_t(WorldGenSettings::MaxRegions));
    container.put("RGNS", 4, truncatedRegions.take());
    CHECK(throwsSerialization(
        [&] { world_map_codec::decode(container.encode()); }));
    bytes.resize(bytes.size() / 2);
    CHECK(throwsSerialization([&] { world_map_codec::decode(bytes); }));
}

TEST(save_generator_version_gate) {
    const auto root = scratch("generator_version");
    auto world = smallWorld();
    auto current = save_catalog::create(world, {1, 1}, root);
    auto rejected = [](auto operation) {
        try {
            operation();
        } catch (const std::runtime_error&) {
            return true;
        }
        return false;
    };
    for (int version : {0, WorldMeta::GeneratorVersion - 1,
                        WorldMeta::GeneratorVersion + 1}) {
        auto invalid = current;
        world.generatorVersion = version;
        invalid.meta.generatorVersion = world.generatorVersion;
        CHECK(rejected([&] { save_catalog::create(world, {0, 0}, root); }));
        CHECK(rejected([&] { save_catalog::writeMeta(invalid); }));
        CHECK(rejected([&] { save_catalog::readWorldMap(invalid); }));
    }
    EQUAL(save_catalog::list(root).size(), 1u,
          "unsupported saves never published");
    const auto loaded = save_catalog::readWorldMap(current);
    EQUAL(loaded->generatorVersion, WorldMeta::GeneratorVersion,
          "current generator selects natural shapes");
    std::filesystem::remove_all(root);
}

TEST(feature_context_reload) {
    auto root = scratch("feature_context_reload");
    auto world = smallWorld();
    // Retain the saved sub-seed exactly, including the high bit.
    world.genSettings.feature_seed = -1234;
    auto before = world_map_codec::encode(world);
    world.featureContext = features::bindContext(
        features::compile({}), world.shape, world.genSettings.feature_seed);
    CHECK(before == world_map_codec::encode(world));
    auto slot = save_catalog::create(world, {1, 1}, root);
    auto catalog = features::compile({});
    auto loaded = save_catalog::readWorldMap(slot);
    CHECK(loaded->featureContext &&
          loaded->featureContext->catalog->keys == catalog->keys);
    CHECK(loaded->featureContext->shape == WorldShape::Torus);
    CHECK(loaded->featureContext != world.featureContext);
    EQUAL(loaded->featureContext->seed, uint32_t(-1234),
          "saved Torus feature seed");
    CHECK(loaded->hydrology);
    CHECK(FileIO::readBytes(slot.directory / "world_map.dat") == before);
    std::filesystem::remove_all(root);
}

TEST(save_catalog_slots) {
    const auto root = scratch("catalog");
    const auto world = smallWorld();
    const auto first = save_catalog::create(world, {1, 1}, root);
    const auto second = save_catalog::create(world, {2, 0}, root);
    CHECK(first.directory != second.directory);  // same seed and second
    CHECK(first.directory.filename().string().starts_with("987654321_"));
    CHECK(std::filesystem::is_directory(first.directory / "regions"));

    auto meta = second.meta;
    meta.lastPlayed = "2999-01-01T00:00:00";
    meta.camera = WorldMeta::CameraState{{10, 20, 30}, 1, -1, 25};
    meta.extra["futureKey"] = "kept";
    save_catalog::writeMeta({second.directory, meta});
    std::filesystem::create_directories(root / "broken");
    FileIO::writeJson((root / "broken" / "world.json").string(),
                      Json{{"formatVersion", 99}});

    const auto slots = save_catalog::list(root);
    EQUAL(slots.size(), size_t(2), "broken folder skipped");
    CHECK(slots[0].directory == second.directory);  // most recently played
    EQUAL(slots[0].meta.seed, uint64_t(987654321ull), "seed");
    CHECK(slots[0].meta.camera.has_value());
    EQUAL(slots[0].meta.camera->position.y, 20.f, "camera");
    EQUAL(slots[0].meta.camera->distance, 25.f, "camera distance");
    EQUAL(slots[0].meta.extra.value("futureKey", ""), std::string("kept"),
          "unknown keys preserved");
    EQUAL(slots[1].meta.startRegion.x, 1u, "start region");

    const auto loaded = save_catalog::readWorldMap(slots[1]);
    EQUAL(loaded->regions.size(), size_t(6), "world map regions");
    std::filesystem::remove_all(root);
}

TEST(save_catalog_liquid_format_boundary) {
    const auto root = scratch("liquid_format");
    const auto current = save_catalog::create(smallWorld(), {1, 1}, root);
    const TilePos cell{3, 401, 2};
    Reservoirs water(nullptr);
    EQUAL(water.creditLocal(cell, 64, ReservoirExchange::Input), 64,
          "explicit input saved");
    save_catalog::writeReservoirs(current, water);
    const auto currentSlots = save_catalog::list(root);
    EQUAL(currentSlots.size(), size_t(1), "new world listed");
    const auto& slot = currentSlots.front();
    CHECK(slot.meta.supportsWorldLoad());
    CHECK(save_catalog::readWorldMap(slot)->regions.size() == 6);
    Reservoirs loaded(nullptr);
    save_catalog::readReservoirs(slot, loaded);
    EQUAL(loaded.snapshot()->cells.at(cell), 64, "liquid round trip");
    EQUAL(loaded.exchanged(ReservoirExchange::Input), 64,
          "external input round trip");

    const auto retired = root / "previous_format";
    std::filesystem::create_directory(retired);
    auto previousMeta = current.meta.serialize();
    previousMeta["formatVersion"] = 3;
    const auto metadata = retired / "world.json";
    const auto map = retired / "world_map.dat";
    const auto ledger = retired / "water.dat";
    FileIO::writeJsonAtomic(metadata, previousMeta);
    const Bytes sentinel{std::byte{0x42}};
    FileIO::writeBytesAtomic(map, sentinel);
    FileIO::writeBytesAtomic(ledger, sentinel);
    const auto oldMetadata = FileIO::readBytes(metadata);
    const auto slots = save_catalog::list(root);
    EQUAL(slots.size(), size_t(2), "previous format remains visible");
    const auto old = std::find_if(
        slots.begin(), slots.end(),
        [&](const auto& candidate) { return candidate.directory == retired; });
    CHECK(old != slots.end());
    CHECK(!old->meta.supportsWorldLoad());

    const auto rejectedByFormat = [](auto load) {
        try {
            load();
        } catch (const std::runtime_error& error) {
            return std::string_view(error.what()) ==
                   "Unsupported world format version 3";
        }
        return false;
    };
    CHECK(rejectedByFormat([&] { save_catalog::readWorldMap(*old); }));
    CHECK(
        rejectedByFormat([&] { save_catalog::readReservoirs(*old, loaded); }));
    EQUAL(loaded.snapshot()->cells.at(cell), 64, "ledger untouched");
    CHECK(FileIO::readBytes(metadata) == oldMetadata);
    CHECK(FileIO::readBytes(map) == sentinel);
    CHECK(FileIO::readBytes(ledger) == sentinel);
    std::filesystem::remove_all(root);
}

TEST(region_index_covers_world_height) {
    // u16 local indices must address every slab of the tallest column.
    static_assert(RegionData::ChunkCount <= 65536);
    const Vec2u region{3, 5};
    const ChunkCoord top{region.x * CHUNKS_PER_REGION + 7, Y_CHUNKS - 1,
                         region.y * CHUNKS_PER_REGION + 7};
    const auto index = RegionData::localIndex(top);
    CHECK(index == RegionData::ChunkCount - 1);
    CHECK(RegionData::worldCoord(region, index) == top);
}

TEST(structure_save_roundtrip) {
    using namespace structure_voxels;
    const SaveSlot slot{scratch("structures"), {}};
    CHECK(save_catalog::readStructures(slot).trees.empty());
    auto file = save_catalog::readStructures(slot);
    file.extra.put("KEEP", 5, Bytes{std::byte{9}});
    file.trees[11].key = 11;
    file.trees[11].removed = true;
    file.voxels["castle"][20] = {OverrideMode::Patch,
                                 2,
                                 20,
                                 24,
                                 true,
                                 {{{20, 431, 24}, 0}, {{21, 432, 24}, 1}}};
    file.voxels["castle"][21] = {OverrideMode::Removed, 3, 0, 0, false, {}};
    const auto wall =
        TileShape::make(TileShapeProfile::Wall10, TileFacing::PosX);
    file.voxels["settlement"][22] = {OverrideMode::Replace,      1, 15, 2, true,
                                     {{{-1, 500, 2}, {1, wall}}}};
    save_catalog::writeStructures(slot, file.trees, file.voxels, file.extra);
    const auto saved = save_catalog::readStructures(slot);
    CHECK(saved.trees == file.trees);
    CHECK(saved.voxels == file.voxels);
    CHECK(saved.extra.find("KEEP") && saved.extra.find("KEEP")->version == 5);
    Column column(15, 0);
    for (const auto& kind : applyOverrides({}, saved.voxels))
        kind.addTo(column, WorldWrap{256});
    const auto planted = column.rasterize(500 / Side);
    CHECK(planted && planted->tileAt(cellIndex(15, 500 % Side, 2)) == 1);
    CHECK(planted->shapeAt(cellIndex(15, 500 % Side, 2)) == wall);
    // A later save may deliberately remove the final tree record. The old
    // copy must never resurrect it.
    save_catalog::writeStructures(slot, {}, saved.voxels, saved.extra);
    CHECK(save_catalog::readStructures(slot).trees.empty());
    auto invalid = saved.voxels;
    invalid.at("castle").at(20).voxels[{0, WORLD_HEIGHT_Y, 0}] = 1;
    CHECK(throwsSerialization([&] { structures_codec::encode({}, invalid); }));
    SectionContainer unsupported;
    unsupported.put("VOXL", 99, {});
    FileIO::writeBytesAtomic(slot.directory / "structures.dat",
                             unsupported.encode());
    CHECK(throwsSerialization([&] { save_catalog::readStructures(slot); }));
    std::filesystem::remove_all(slot.directory);
}

TEST(terrain_edits_roundtrip) {
    auto edit = std::make_shared<ColumnEdit>();
    for (int i = 0; i < ColumnEdit::Tiles; ++i) {
        edit->groundY[i] = int16_t(400 - i % 7);
        edit->groundBlock[i] = uint8_t(1 + i % 3);
        edit->waterY[i] = i % 5 ? -1 : int16_t(385);
    }
    Chunk lower, upper;
    lower.tiles[3][15][4].block_id = 2;
    upper.tiles[3][0][4].block_id = 2;  // one pillar crossing the slab seam
    upper.tiles[3][9][5].block_id = 1;
    edit->structure = {
        {26, std::make_shared<const Bytes>(chunk_codec::encode(upper))},
        {25, std::make_shared<const Bytes>(chunk_codec::encode(lower))}};
    edit->removed = {{26, {1, 4095}}, {27, {2}}};
    edit->finish();
    EQUAL(edit->structureTopY(), 26 * 16 + 9, "structure top");
    CHECK(edit->structure.front().first == 25);  // sorted
    EditMap columns{{editKey(40, 7), edit}, {editKey(41, 7), edit}};
    SectionContainer extra;
    extra.put("FUTR", 3, Bytes{std::byte{7}});

    const auto file = terrain_edits_codec::decode(
        terrain_edits_codec::encode(columns, extra));
    EQUAL(file.columns.size(), size_t(2), "columns");
    const auto& back = *file.columns.at(editKey(41, 7));
    CHECK(back.groundY == edit->groundY);
    CHECK(back.groundBlock == edit->groundBlock);
    CHECK(back.waterY == edit->waterY);
    CHECK(back.removed == edit->removed);
    EQUAL(back.structureTopY(), edit->structureTopY(), "decoded top");
    Chunk decoded;
    chunk_codec::decode(**back.slab(26), decoded);
    CHECK(sameTiles(decoded, upper));
    CHECK(back.slab(24) == nullptr);
    CHECK(file.extra.find("FUTR") != nullptr);  // unknown section kept

    BinaryWriter old;
    old.write(uint32_t(1));
    old.write(uint32_t(41));
    old.write(uint32_t(7));
    for (const auto y : edit->groundY) old.write(y);
    for (const auto block : edit->groundBlock) old.write(block);
    for (const auto y : edit->waterY) old.write(y);
    old.write(uint16_t(1));
    old.write(uint16_t(26));
    old.writeBlock(chunk_codec::encode(upper));
    SectionContainer legacy;
    legacy.put("EDIT", 1, old.take());
    CHECK(throwsSerialization(
        [&] { terrain_edits_codec::decode(legacy.encode()); }));
}

TEST(terrain_edits_rejects_corrupt) {
    auto edit = std::make_shared<ColumnEdit>();
    edit->groundY.fill(10);
    Chunk chunk;
    chunk.tiles[0][0][0].block_id = 1;
    edit->structure = {
        {30, std::make_shared<const Bytes>(chunk_codec::encode(chunk))}};
    edit->finish();
    const auto bytes = terrain_edits_codec::encode({{editKey(1, 2), edit}});
    CHECK(throwsSerialization([&] {
        terrain_edits_codec::decode(ByteView(bytes).first(bytes.size() - 9));
    }));
    // Out-of-range ground height inside an otherwise valid container.
    BinaryWriter out;
    out.write(uint32_t(1));
    out.write(uint32_t(0));
    out.write(uint32_t(0));
    for (int i = 0; i < ColumnEdit::Tiles; ++i) out.write(int16_t(30000));
    SectionContainer container;
    container.put("EDIT", 1, out.take());
    const auto invalid = container.encode();
    CHECK(throwsSerialization([&] { terrain_edits_codec::decode(invalid); }));
    // A missing file is an empty index.
    const auto root = scratch("edits");
    std::filesystem::create_directories(root);
    CHECK(save_catalog::readTerrainEdits({root, {}}).columns.empty());
    save_catalog::writeTerrainEdits({root, {}}, {{editKey(1, 2), edit}});
    EQUAL(save_catalog::readTerrainEdits({root, {}}).columns.size(), size_t(1),
          "written file");
    std::filesystem::remove_all(root);
}

TEST(light_sources_roundtrip) {
    using light_sources_codec::Record;
    const std::vector<Record> lights{{{300, 900, 12}, 6}, {{5, 400, 70000}, 9}};
    SectionContainer extra;
    extra.put("FUTR", 3, Bytes{std::byte{1}, std::byte{2}});
    const auto file =
        light_sources_codec::decode(light_sources_codec::encode(lights, extra));
    EQUAL(file.lights.size(), size_t(2), "lights");
    // Sorted by x, then z, then y.
    CHECK(file.lights[0] == lights[1]);
    CHECK(file.lights[1] == lights[0]);
    CHECK(file.extra.find("FUTR") != nullptr);
    CHECK(file.extra.find("LITE") == nullptr);
    // A missing file is an empty index.
    const auto root = scratch("lights");
    std::filesystem::create_directories(root);
    CHECK(save_catalog::readLightSources({root, {}}).lights.empty());
    save_catalog::writeLightSources({root, {}}, lights);
    EQUAL(save_catalog::readLightSources({root, {}}).lights.size(), size_t(2),
          "written file");
    std::filesystem::remove_all(root);
}

TEST(light_sources_rejects_corrupt) {
    const auto bytes =
        light_sources_codec::encode({{{1, 2, 3}, 6}, {{4, 5, 6}, 6}});
    CHECK(throwsSerialization([&] {
        light_sources_codec::decode(ByteView(bytes).first(bytes.size() - 3));
    }));
    auto section = [](auto&& fill) {
        BinaryWriter out;
        fill(out);
        SectionContainer container;
        container.put("LITE", 2, out.take());
        return container.encode();
    };
    auto record = [](BinaryWriter& out, uint32_t x, uint16_t y, uint8_t b) {
        out.write(x);
        out.write(y);
        out.write(uint32_t(0));
        out.write(b);
        out.write(uint8_t(0x3f));
    };
    const auto duplicate = section([&](BinaryWriter& out) {
        out.write(uint32_t(2));
        record(out, 1, 1, 6);
        record(out, 1, 1, 6);
    });
    CHECK(throwsSerialization([&] { light_sources_codec::decode(duplicate); }));
    const auto high = section([&](BinaryWriter& out) {
        out.write(uint32_t(1));
        record(out, 1, uint16_t(WORLD_HEIGHT_Y), 6);
    });
    CHECK(throwsSerialization([&] { light_sources_codec::decode(high); }));
    const auto trailing = section([&](BinaryWriter& out) {
        out.write(uint32_t(1));
        record(out, 1, 1, 6);
        out.write(uint8_t(0));
    });
    CHECK(throwsSerialization([&] { light_sources_codec::decode(trailing); }));
    const auto noBlock = section([&](BinaryWriter& out) {
        out.write(uint32_t(1));
        record(out, 1, 1, 0);
    });
    CHECK(throwsSerialization([&] { light_sources_codec::decode(noBlock); }));
}

TEST(light_sources_versions) {
    using light_sources_codec::Record;
    // v2 keeps the open faces.
    const auto v2 = light_sources_codec::decode(
        light_sources_codec::encode({{{7, 8, 9}, 6, 0x05}}));
    EQUAL(int(v2.lights.at(0).openFaces), 5, "v2 faces");
    // v1 files (far lights only, no faces) are unsupported.
    BinaryWriter out;
    out.write(uint32_t(1));
    out.write(uint32_t(7));
    out.write(uint16_t(8));
    out.write(uint32_t(9));
    out.write(uint8_t(6));
    SectionContainer container;
    container.put("LITE", 1, out.take());
    CHECK(throwsSerialization(
        [&] { light_sources_codec::decode(container.encode()); }));
}

TEST(thermal_sources_roundtrip) {
    using thermal_sources_codec::Record;
    const std::vector<Record> records{
        {{12.5, 40.5, -3.5}, "items.heater", 7, false},
        {{-1.5, 8.25, 300.5}, "items.cooler", 11, true},
    };
    SectionContainer extra;
    extra.put("FUTR", 3, Bytes{std::byte{1}, std::byte{2}});
    const auto file = thermal_sources_codec::decode(
        thermal_sources_codec::encode(records, extra));
    EQUAL(file.records.size(), size_t(2), "records");
    // Sorted by key, then position.
    CHECK(file.records[0] == records[0]);
    CHECK(file.records[1] == records[1]);
    CHECK(file.extra.find("FUTR") != nullptr);
    CHECK(file.extra.find("HEAT") == nullptr);

    const auto root = scratch("thermal_sources_codec");
    std::filesystem::create_directories(root);
    CHECK(save_catalog::readThermalSources({root, {}}).records.empty());
    save_catalog::writeThermalSources({root, {}}, records);
    EQUAL(save_catalog::readThermalSources({root, {}}).records.size(),
          size_t(2), "written file");
    std::filesystem::remove_all(root);
}

TEST(thermal_sources_rejects_corrupt) {
    const auto bytes = thermal_sources_codec::encode(
        {{{1.5, 2.5, 3.5}, "items.heater", 4, true}});
    CHECK(throwsSerialization([&] {
        thermal_sources_codec::decode(ByteView(bytes).first(bytes.size() - 3));
    }));
    auto section = [](auto&& fill) {
        BinaryWriter out;
        fill(out);
        SectionContainer container;
        container.put("HEAT", 1, out.take());
        return container.encode();
    };
    auto record = [](BinaryWriter& out, std::string item, uint8_t carried) {
        out.write(1.5);
        out.write(2.5);
        out.write(3.5);
        out.writeString(item);
        out.write(uint64_t(4));
        out.write(carried);
    };
    const auto emptyItem = section([&](BinaryWriter& out) {
        out.write(uint32_t(1));
        record(out, "", 0);
    });
    CHECK(
        throwsSerialization([&] { thermal_sources_codec::decode(emptyItem); }));
    const auto badFlag = section([&](BinaryWriter& out) {
        out.write(uint32_t(1));
        record(out, "items.heater", 2);
    });
    CHECK(throwsSerialization([&] { thermal_sources_codec::decode(badFlag); }));
    const auto trailing = section([&](BinaryWriter& out) {
        out.write(uint32_t(1));
        record(out, "items.heater", 0);
        out.write(uint8_t(0));
    });
    CHECK(
        throwsSerialization([&] { thermal_sources_codec::decode(trailing); }));
    // A non-finite position is rejected.
    const auto nonFinite = section([&](BinaryWriter& out) {
        out.write(uint32_t(1));
        out.write(std::numeric_limits<double>::infinity());
        out.write(2.5);
        out.write(3.5);
        out.writeString("items.heater");
        out.write(uint64_t(4));
        out.write(uint8_t(0));
    });
    CHECK(
        throwsSerialization([&] { thermal_sources_codec::decode(nonFinite); }));
}

TEST(chunk_codec_pieces) {
    using namespace tile_geometry;
    constexpr auto cell = Chunk::cell(15, 1, 15);
    const std::array pieces{
        CellPiece{TilePiece::layer(4, 5, LayerThickness::Cm25),
                  {PieceOrigin::Structure, 42}},
        CellPiece{TilePiece::layer(9, 7, LayerThickness::Cm25, {0, .5f, 0}),
                  {PieceOrigin::Player}},
    };
    Chunk original;
    CHECK(original.setPieces(cell, pieces) == CellPieceEdit::Applied);
    const std::array removals{Chunk::PieceRemoval{cell, 42, 6}};
    original.addPieceRemovals(removals);
    const auto encoded = chunk_codec::encode(original);
    Chunk decoded;
    chunk_codec::decode(encoded, decoded);
    const auto snapshot = decoded.solidCellAt(cell);
    CHECK(std::ranges::equal(snapshot.pieces(), pieces));
    CHECK(decoded.removedStructurePieces() ==
          original.removedStructurePieces());
    CHECK(chunk_codec::encode(decoded) == encoded);

    // A v6 chunk upgrades to v7 only when a sparse record is needed.
    Chunk legacy{};
    legacy.setCell(cell, Tile{.block_id = 5, .lightLevel = {}},
                   TileShape::make(TileShapeProfile::Slab));
    const auto v6 = chunk_codec::encode(legacy);
    CHECK(v6.front() == std::byte{6});
    Chunk migrated;
    chunk_codec::decode(v6, migrated);
    CHECK(chunk_codec::encode(migrated) == v6);
    const auto implicit = migrated.solidCellAt(cell);
    CHECK(implicit.pieces().size() == 1);
    CHECK(implicit.pieces().front().geometry.blockId == 5);

    // Locate the sparse tail and corrupt its counts before decoding.
    constexpr size_t TailSize = 4 + 2 + 3 + 2 * 32 + 4 + 14;
    const auto tail = encoded.size() - TailSize;
    const auto reject = [&](size_t offset, std::byte value) {
        auto malformed = encoded;
        malformed[tail + offset] = value;
        CHECK(throwsSerialization(
            [&] { chunk_codec::decode(malformed, decoded); }));
        CHECK(chunk_codec::encode(decoded) == encoded);
    };
    reject(5, std::byte{255});           // too many cells
    reject(8, std::byte{33});            // too many pieces in one cell
    reject(9 + 32, std::byte{4});        // duplicate piece identity
    reject(9 + 2 * 32, std::byte{255});  // removal count exceeds payload
}

TEST(structure_override_codec_versions) {
    const auto ramp = TileShape::make(TileShapeProfile::Ramp, TileFacing::NegZ);
    const auto payload = [&](uint16_t version) {
        BinaryWriter out;
        out.write(uint32_t(1));  // kinds
        out.writeString("castle");
        out.write(uint32_t(1));  // records
        out.write(uint64_t(5));  // source key
        out.write(uint64_t(4));  // revision
        out.write(uint8_t(structure_voxels::OverrideMode::Replace));
        out.write(int32_t(0));
        out.write(int32_t(0));
        out.write(uint8_t(0));   // landmark
        out.write(uint32_t(1));  // cells
        out.write(int32_t(0));
        out.write(int32_t(480));
        out.write(int32_t(0));
        out.write(uint8_t(7));
        if (version >= 2) out.write(ramp.code());
        if (version >= 3) out.write(uint8_t(255));
        SectionContainer container;
        container.put("VOXL", version, out.take());
        return container.encode();
    };
    for (const uint16_t version : {1, 2}) {
        CHECK(throwsSerialization(
            [&] { structures_codec::decode(payload(version)); }));
    }
    CHECK(throwsSerialization([&] { structures_codec::decode(payload(3)); }));
}

TEST(feature_map_validation) {
    auto world = smallWorld();
    test::bindSelector(world);
    for (int i : {1, 4}) {
        auto& r = world.regions[i];
        r.land = LandType::DEPRESSION;
        r.addOperation(TerrainOp::Pan);
        r.landform_level_m = 300 + i;
    }
    const auto bytes = world_map_codec::encode(world);
    auto restored = world_map_codec::decode(bytes);
    CHECK(restored.regions[1].landform_level_m == 301);
    CHECK(restored.regions[4].landform_level_m == 304);
    auto original = SectionContainer::decode(bytes);
    auto rejects = [](const SectionContainer& bad) {
        CHECK(throwsSerialization(
            [&] { world_map_codec::decode(bad.encode()); }));
    };
    for (auto tag : {"FGEN", "FINS", "FSET", "RGNS", "GENS", "RIVR"}) {
        auto bad = original;
        bad.remove(tag);
        rejects(bad);
        bad = original;
        bad.sections.push_back(*original.find(tag));
        rejects(bad);
        bad = original;
        auto section = *original.find(tag);
        section.data.pop_back();
        bad.put(tag, section.version, section.data);
        rejects(bad);
        bad.put(tag, 99, original.find(tag)->data);
        rejects(bad);
    }
    auto corrupt = [&](std::string tag, size_t offset) {
        auto bad = original;
        auto section = *original.find(tag);
        section.data.at(offset) = std::byte{255};
        bad.put(tag, section.version, section.data);
        rejects(bad);
    };
    corrupt("FGEN", 0);
    corrupt("RGNS", 8 + 11 * 4);
    corrupt("FSET", 4);
    auto& instances = original.find("FINS")->data;
    BinaryReader in(instances);
    CHECK(in.read<uint32_t>() == 2);
    CHECK(in.readString() == "base:salt_flats");
    corrupt("FINS", in.position());
    corrupt("FINS", in.position() + 8);
    corrupt("FINS", in.position() + 12);
}
