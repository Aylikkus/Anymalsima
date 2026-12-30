#include <atomic>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <new>
#include <set>
#include <sstream>
#include <string_view>
#include <vector>

#include "feature_baseline.hpp"
#include "feature_detail_stream.hpp"
#include "feature_owner_stream.hpp"
#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "sphere_fingerprint.hpp"
#include "world/flora/flora_generator.hpp"
#include "world/generation/feature_trace.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/generation/features/load.hpp"
#include "world/generation/layers_generator.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/world_generator.hpp"
#include "world/save/chunk_codec.hpp"

#if defined(__linux__)
namespace {
std::atomic<uint64_t> allocationCount{0};
}
void* operator new(std::size_t size) {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    return std::malloc(size ? size : 1);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    return std::malloc(size ? size : 1);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void* operator new(std::size_t size, std::align_val_t align) {
    allocationCount.fetch_add(1, std::memory_order_relaxed);
    void* p = nullptr;
    if (posix_memalign(&p, std::size_t(align), size ? size : 1) == 0) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size, std::align_val_t align) {
    return ::operator new(size, align);
}
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}
#endif

namespace {
// Fixed bit positions in fb08e70, including the two retired slots.
std::string keys(uint32_t flags) {
    const auto& names = test::baselineNames;
    std::string result;
    for (auto mask = uint32_t(flags); mask; mask &= mask - 1) {
        const auto bit = size_t(std::countr_zero(mask));
        CHECK(bit < std::size(names) && !names[bit].empty());
        if (!result.empty()) result += ',';
        result += names[bit];
    }
    return result.empty() ? "-" : result;
}

template <typename T>
T number(std::string_view arg) {
    T value{};
    const auto end = arg.data() + arg.size();
    auto [ptr, ec] = std::from_chars(arg.data(), end, value);
    CHECK(ec == std::errc{} && ptr == end && !arg.empty());
    return value;
}

auto bits(float f) { return std::bit_cast<uint32_t>(f); }
auto bits(double f) { return std::bit_cast<uint64_t>(f); }

template <typename... Args>
void row(std::ostream& out, const char* type, const Args&... fields) {
    out << type;
    ((out << ' ' << fields), ...);
    out << '\n';
}

template <typename T>
void mapping(std::ostream& out, const IAssets& assets, const char* kind) {
    const auto& data = assets.getStorage<T>();
    CHECK(!data.items.empty());
    for (const auto& item : data.items) {
        CHECK(item.id && data.get(item.name).id == item.id);
        row(out, kind, +item.id, item.name);
    }
}

// Encode only active layers. A column can borrow a neighbour's rock stack.
void layers(std::ostream& out, std::span<const RegionLayer> stack) {
    out << ' ' << stack.size();
    for (const auto& l : stack)
        out << ',' << int(l.type) << ',' << +l.block_id << ',' << +l.data_id
            << ',' << l.thickness_m << ',' << l.depth_from_surface_m << ','
            << bits(l.aquifer_saturation) << ',' << l.topsoil;
}

void soil(std::ostream& out, const SoilColumn& s) {
    CHECK(s.count >= 0 && size_t(s.count) <= s.layers.size());
    layers(out, std::span(s.layers).first(s.count));
    out << ',' << s.depth_m << ',' << +s.cover << ',' << +s.coverDensity << ','
        << s.riverSediment << ',' << s.rockExposed;
}

// A separate stream keeps the original region and tile digest intact.
std::ofstream stages;
test::FeatureOwnerStream owners, veto;
void writeRegions(std::ostream& out, const World& w, const char* stage,
                  bool published, std::span<const uint16_t> lakes) {
    EQUAL(w.regions.size(), size_t(w.width) * w.height, "stage region count");
    CHECK(lakes.empty() || lakes.size() == w.regions.size());
    for (size_t i = 0; i < w.regions.size(); ++i) {
        const auto& r = w.regions[i];
        CHECK(r.coord.x == i % w.width && r.coord.y == i / w.width);
        row(out, stage, r.coord.x, r.coord.y, keys(test::baselineBits(w, r)),
            bits(r.height), bits(r.temperature), bits(r.temperature_c),
            bits(r.humidity), bits(r.energy), r.land_height_m,
            r.land_height_sea_m, r.water_distance, r.landform_level_m,
            int(r.river.flow), bits(r.river.strength), int(r.biome),
            int(r.land), int(r.vegetation), int(r.crust), r.ravine,
            published       ? +w.previewWater.at(i)
            : lakes.empty() ? -1
                            : +lakes[i]);
    }
}

void chunk(std::ostream& out, const World& w, test::FloraAssets& assets,
           ChunkCoord pos) {
    const Vec2u region{pos.x / CHUNKS_PER_REGION, pos.z / CHUNKS_PER_REGION};
    CHECK(region.x < unsigned(w.width) && region.y < unsigned(w.height) &&
          pos.y < Y_CHUNKS);
    const auto& r = w.regions.at(region.y * w.width + region.x);
    const auto halo = TerrainNeighborhood::capture(w, region, assets);
    const TerrainSampler sampler(halo);
    const auto inputs = sampler.columns(pos.x, pos.z);
    const auto stack = LayersGenerator(w.genSettings, &assets).get(r);
    const auto& blocks = assets.getStorage<Block>();
    const auto ice =
        w.featureContext && w.featureContext->catalog->worldMaterials
            ? w.featureContext->catalog->worldMaterials->frozenWaterBlock
            : blocks.get("blocks.ice").id;
    const auto snow =
        w.featureContext && w.featureContext->catalog->worldMaterials
            ? w.featureContext->catalog->worldMaterials->snowDepositBlock
            : blocks.get("blocks.snow").id;
    Chunk result;
    LocationGenerator gen;
    gen.generateChunk(
        result, pos,
        {region.x * CHUNKS_PER_REGION, 0, region.y * CHUNKS_PER_REGION}, r,
        stack,
        SoilGenerator::select(r, assets, w.genSettings.feature_seed,
                              w.featureContext.get()),
        &inputs, ice, snow);
    CHECK(!result.hasCompounds());
    row(out, "chunk", pos.x, pos.y, pos.z,
        gen.isAirChunk(pos, inputs, snow != 0));
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const auto& c = inputs.columns[z * Chunk::SIZE_X + x];
            const auto& a = c.water;
            out << "column " << x << ' ' << z << ' ' << c.surface_y << ' '
                << c.floor_y << ' ' << c.roofUnderY << ' ' << bits(c.slope)
                << ' ' << +c.groundShape.code() << ' ' << c.generatedWet << ' '
                << c.iceDepth << ' ' << +c.snowDepth << ' ' << bits(c.snowSlope)
                << ' ' << +c.legacyIceDepth << ' ' << c.lavaTopY << ' '
                << +c.ventBlockId << ' ' << c.ventY << ' ' << c.lavaOwner << ' '
                << int(c.glacier) << ' ' << a.surfaceY << ' ' << a.body << ' '
                << a.reach << ' ' << bits(a.flow.x) << ' ' << bits(a.flow.y)
                << ' ' << a.edited << ' ' << +a.topFill << ' ' << +a.riverDepth
                << ' ' << a.gradedRiver << ' '
                << (c.rock.layers ? c.rock.ceiling : r.land_height_m);
            layers(out, c.rock.layers ? *c.rock.layers : stack);
            soil(out, c.soil);
            soil(out, c.floorSoil);
            out << '\n';
        }
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                const auto cell = result.cellAt(x, y, z);
                const auto& t = cell.tile;
                row(out, "tile", x, y, z, +t.block_id, +cell.shape.code(),
                    int(t.liquid), int(t.waterOrigin), +t.liquidLevel,
                    +t.lightLevel.sun_exposure, +t.lightLevel.artificial_light,
                    +t.cover, +t.coverState);
            }
}
void controlled(std::ostream& out, const IAssets& assets) {
    const auto context = features::bindContext(
        assets.getCatalog<features::Catalog>(), WorldShape::Torus, 0);
    std::vector<std::string> rows;
    const auto addBits = [&](std::string label, uint32_t value, bool result) {
        std::ostringstream line;
        line << label << ' ' << value << ' ' << (result ? 1 : 0);
        rows.push_back(line.str());
    };
    const auto add = [&](std::string label, float value, bool result) {
        addBits(std::move(label), std::bit_cast<uint32_t>(value), result);
    };
    const auto around = [&](const std::string& label, float value,
                            auto&& test) {
        add(label + "_below", std::nextafter(value, -INFINITY),
            test(std::nextafter(value, -INFINITY)));
        add(label + "_at", value, test(value));
        add(label + "_above", std::nextafter(value, INFINITY),
            test(std::nextafter(value, INFINITY)));
    };
    const auto& cap = features::iceProfile(context.get()).polar;
    around("ice_cutoff", cap.temperature_lt_c,
           [&](float v) { return cap.eligible(v); });
    const FloraSpeciesTable flora(assets);
    for (const auto& species : flora.species()) {
        for (size_t ruleIndex = 0; ruleIndex < species.climate.size();
             ++ruleIndex) {
            const auto& rule = species.climate[ruleIndex];
            Region region{};
            region.land = rule.allowed_land.empty() ? LandType::PLAINS
                                                    : rule.allowed_land.front();
            region.biome = rule.allowed_biomes.empty()
                               ? BiomeType::TEMPERATE
                               : rule.allowed_biomes.front();
            region.humidity =
                std::isfinite(rule.humidity_range[0]) &&
                        std::isfinite(rule.humidity_range[1])
                    ? (rule.humidity_range[0] + rule.humidity_range[1]) / 2
                    : 0.5f;
            region.temperature_c =
                std::isfinite(rule.temperature_range_c[0]) &&
                        std::isfinite(rule.temperature_range_c[1])
                    ? (rule.temperature_range_c[0] +
                       rule.temperature_range_c[1]) /
                          2
                    : 15.f;
            for (const auto feature : rule.required_features)
                for (auto ref : context->catalog->references)
                    if (ref.key == feature.key)
                        region.addOperation(ref.operation);
            const std::string prefix = "s" + std::to_string(+species.id) +
                                       "_r" + std::to_string(ruleIndex);
            around(prefix + "_tmin", rule.temperature_range_c[0], [&](float v) {
                auto r = region;
                r.temperature_c = v;
                return SoilGenerator::allowed(rule, r, false, context.get());
            });
            around(prefix + "_tmax", rule.temperature_range_c[1], [&](float v) {
                auto r = region;
                r.temperature_c = v;
                return SoilGenerator::allowed(rule, r, false, context.get());
            });
            around(prefix + "_hmin", rule.humidity_range[0], [&](float v) {
                auto r = region;
                r.humidity = v;
                return SoilGenerator::allowed(rule, r, false, context.get());
            });
            around(prefix + "_hmax", rule.humidity_range[1], [&](float v) {
                auto r = region;
                r.humidity = v;
                return SoilGenerator::allowed(rule, r, false, context.get());
            });
            add(prefix + "_underwater", 0.f,
                SoilGenerator::allowed(rule, region, true, context.get()));
        }
    }
    // Controlled compound chunk path: production piece storage, geometry
    // queries and the current chunk codec round trip.
    {
        Chunk chunk;
        const auto index = Chunk::cell(15, 8, 8);
        const auto slab = TileShape::make(TileShapeProfile::Slab);
        chunk.setCell(
            index, Tile{.block_id = 1, .lightLevel = {4, 3}, .cover = 2}, slab);
        const std::array<CellPiece, 2> pieces{
            CellPiece{{0, 1, slab}, {PieceOrigin::Terrain}},
            CellPiece{
                tile_geometry::TilePiece::layer(
                    17, 2, tile_geometry::LayerThickness::Cm50, {0, .5f, 0}),
                {PieceOrigin::Player, 42}}};
        addBits("compound_apply", 0,
                chunk.setPieces(index, pieces) == CellPieceEdit::Applied);
        const auto snapshot = chunk.solidCellAt(index);
        addBits("compound_count", uint32_t(snapshot.pieces().size()),
                chunk.hasCompounds());
        for (size_t i = 0; i < snapshot.pieces().size(); ++i) {
            const auto& piece = snapshot.pieces()[i];
            const auto& g = piece.geometry;
            addBits("compound_piece_" + std::to_string(i) + "_id", g.id, true);
            addBits("compound_piece_" + std::to_string(i) + "_block",
                    +g.blockId, true);
            addBits("compound_piece_" + std::to_string(i) + "_shape",
                    +g.shape.code(), true);
            addBits("compound_piece_" + std::to_string(i) + "_offset",
                    std::bit_cast<uint32_t>(g.offset.y), true);
            addBits("compound_piece_" + std::to_string(i) + "_fill",
                    uint32_t(g.fill), true);
            addBits("compound_piece_" + std::to_string(i) + "_owner",
                    uint32_t(piece.origin.kind), true);
        }
        const auto geometry = snapshot.geometry();
        const auto support = geometry.supportHeight({0, 0}, {1, 1});
        addBits("compound_support",
                support ? std::bit_cast<uint32_t>(*support) : 0,
                support.has_value());
        const auto ray = geometry.intersectRay({.5f, 2, .5f}, {0, -1, 0});
        addBits("compound_ray", ray ? std::bit_cast<uint32_t>(ray->hit.t) : 0,
                ray.has_value());
        const auto saved = chunk_codec::encode(chunk);
        Chunk decoded;
        chunk_codec::decode(saved, decoded);
        const auto decodedCell = decoded.solidCellAt(index);
        addBits("compound_codec_pieces", uint32_t(decodedCell.pieces().size()),
                decoded.hasCompounds());
        addBits("compound_codec_block", decodedCell.base.tile.block_id,
                decodedCell.base.shape == slab);
    }
    row(out, "controlled-v1", rows.size());
    for (const auto& line : rows) out << line << '\n';
}

}  // namespace

void feature_trace::capture(const World& world, const char* stage,
                            std::span<const uint16_t> lakes) {
    if (!stages.is_open()) return;
    const std::string_view pass(stage);
    if (pass == "salt_heights") owners.snapshot(world, "owners-v1");
    // Inspect the completed input of each exclusion pass, including retries.
    if (pass == "fallback" || pass == "cliffs" || pass == "preflight" ||
        pass == "hydrology")
        veto.snapshot(world, stage);
    writeRegions(stages, world, stage, false, lakes);
}

int main(int argc, char** argv) try {
    if (argc == 5 && std::string_view(argv[1]) == "--fingerprint") {
        auto settings = WorldGenSettings::fromSeed(number<uint64_t>(argv[2]));
        settings.width = settings.height = number<int>(argv[3]);
        settings.setShape(WorldShape::SphereOctahedral);
        const auto world =
            WorldGenerator{}.generate(settings, nullptr, [] { return false; });
        EQUAL(test::sphereRegionFingerprint(world), number<uint64_t>(argv[4]),
              "sphere fingerprint");
        return 0;
    }
    CHECK(argc >= 8 && (argc - 5) % 3 == 0);
    auto s = WorldGenSettings::fromSeed(number<uint64_t>(argv[3]));
    const std::string_view shape = argv[2];
    CHECK(shape == "sphere" || shape == "torus");
    if (shape == "sphere") s.setShape(WorldShape::SphereOctahedral);
    const std::string_view dims = argv[4];
    if (const auto split = dims.find('x'); split != std::string_view::npos) {
        s.width = number<int>(dims.substr(0, split));
        s.height = number<int>(dims.substr(split + 1));
    } else {
        s.width = s.height = number<int>(dims);
    }
    if (shape == "sphere") s.height = s.width;
    CHECK(s.width > 0 && s.width <= WorldGenSettings::MaxRegions);
    CHECK(s.height > 0 && s.height <= WorldGenSettings::MaxRegions);
    CHECK(validWorldDimensions(s.shape, s.width, s.height));
    test::FloraAssets assets;
    // Keep the shipped registration order including non-terrain blocks.
    std::ifstream file(SOIL_CONTENT_DIR "/../definitions.json");
    const auto manifest = Json::parse(file);
    for (const auto& group : manifest.at("data")) {
        const auto load = [&]<typename T>() {
            if (group.at("type") != T::TypeName) return;
            for (const auto& entry : group.at("files")) {
                auto path = entry.get<std::string>();
                CHECK(path.starts_with("assets/data/"));
                if constexpr (std::is_same_v<T, Material>) {
                    if (std::getenv("ANYM_FEATURE_ARTWORK")) {
                        auto materials = FileIO::readJson(
                            std::string(ASSET_ROOT) + "/" + path);
                        for (auto& item : materials) {
                            item["texture_albedo"] = "alternate.albedo";
                            item["texture_normal"] = "alternate.normal";
                        }
                        assets.load<Material>(materials);
                        continue;
                    }
                }
                assets.loadContent<T>(path.substr(12));
            }
        };
        load.operator()<Material>();
        load.operator()<Block>();
        load.operator()<Rock>();
        load.operator()<Soil>();
        load.operator()<GroundCover>();
        load.operator()<FoliageMaterial>();
        load.operator()<Flora>();
        load.operator()<Tree>();
    }
    features::loadCatalog(assets, manifest.at("data"), ASSET_ROOT);
    const auto catalog = assets.getCatalog<features::Catalog>();
    stages.exceptions(std::ios::failbit | std::ios::badbit);
    veto.open(std::string(argv[1]) + ".veto", assets);
    owners.open(std::string(argv[1]) + ".owners", assets);
    stages.open(std::string(argv[1]) + ".stages");
    std::ofstream full, queries, reload;
    full.exceptions(std::ios::failbit | std::ios::badbit);
    queries.exceptions(std::ios::failbit | std::ios::badbit);
    reload.exceptions(std::ios::failbit | std::ios::badbit);
    full.open(std::string(argv[1]) + ".full");
    queries.open(std::string(argv[1]) + ".queries");
    reload.open(std::string(argv[1]) + ".reload");
    std::ofstream controlledOut;
    controlledOut.exceptions(std::ios::failbit | std::ios::badbit);
    controlledOut.open(std::string(argv[1]) + ".controlled");
    controlled(controlledOut, assets);
    controlledOut.close();
    row(stages, "placement-v1", shape, s.seed, s.width, s.height,
        s.projectionVersion);
    if (std::getenv("ANYM_FEATURE_CANCEL_CHECK")) {
        int calls = 0;
        const auto cancelled = WorldGenerator{}.generate(
            s, &assets, [&] { return ++calls > 1; }, {}, catalog);
        CHECK(cancelled.regions.empty());
    }
    auto w = WorldGenerator{}.generate(
        s, &assets, [] { return false; }, {}, catalog);
    CHECK(w.featureContext && w.featureContext->catalog == catalog);
    CHECK(w.featureContext->shape == s.shape);
    CHECK(w.featureContext->seed == uint32_t(s.feature_seed));
    row(stages, "end", w.generatorVersion);
    stages.close();
    veto.finish(w, false);
    owners.snapshot(w, "published");
    owners.finish(w, true);
    std::vector<ChunkCoord> detailChunks;
    for (int i = 5; i < argc; i += 3)
        detailChunks.push_back({number<unsigned>(argv[i]),
                                number<unsigned>(argv[i + 1]),
                                number<unsigned>(argv[i + 2])});
    const int workers = std::getenv("ANYM_FEATURE_WORKERS")
                            ? std::atoi(std::getenv("ANYM_FEATURE_WORKERS"))
                            : 2;
    const bool reverse = std::getenv("ANYM_FEATURE_REVERSE") != nullptr;
    test::FeatureDetailStream details(full, queries, reload);
    details.write(w, assets, detailChunks, workers, reverse);
    full.close();
    queries.close();
    reload.close();
    EQUAL(w.regions.size(), size_t(s.width) * s.height, "region count");
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(argv[1]);
    row(out, "feature-v1", shape, s.seed, w.width, w.height, w.generatorVersion,
        w.projectionVersion, s.height_seed, s.humidity_seed, s.temperature_seed,
        s.feature_seed, bits(s.min_temp_c), bits(s.max_temp_c),
        bits(s.resourceRichness), bits(s.energyLevel), (argc - 5) / 3);
    mapping<Block>(out, assets, "block");
    mapping<Rock>(out, assets, "rock");
    mapping<Soil>(out, assets, "soil");
    mapping<GroundCover>(out, assets, "cover");
    writeRegions(out, w, "final", true, {});
    std::set<std::array<unsigned, 3>> seen;
    for (int i = 5; i < argc; i += 3) {
        ChunkCoord p{number<unsigned>(argv[i]), number<unsigned>(argv[i + 1]),
                     number<unsigned>(argv[i + 2])};
        CHECK(seen.insert({p.x, p.y, p.z}).second);
        chunk(out, w, assets, p);
    }
    row(out, "end", w.regions.size(), seen.size());
    out.close();
#if defined(__linux__)
    if (std::getenv("ANYM_FEATURE_ALLOCATIONS"))
        std::cerr << "allocations " << allocationCount.load() << '\n';
#endif
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
