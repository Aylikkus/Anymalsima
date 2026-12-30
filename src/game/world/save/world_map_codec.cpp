#include "world/save/world_map_codec.hpp"

#include <algorithm>

#include "serialization/section_container.hpp"

namespace world_map_codec {
namespace {

constexpr uint16_t GenVersion = 1;
constexpr uint16_t RegionsVersion = 3;
constexpr uint16_t RiversVersion = 1;
// Both encodings are current. Only oriented paths need image frames.
constexpr uint16_t FramedRiversVersion = 2;
constexpr uint32_t MaxSide = 1u << 16;
// A 6128-square v3 map uses about 2.34 GiB before entity records.
constexpr SectionContainer::LargeSectionLimit RegionSectionLimit{
    "RGNS", size_t{3} << 30};
constexpr size_t EntityBytes = 3 * sizeof(uint32_t);

constexpr size_t MinRegionBytes = 16 * sizeof(uint32_t) + sizeof(uint16_t) + 1;

template <typename E>
void writeEnum(BinaryWriter& out, E value) {
    out.write(int32_t(value));
}
template <typename E>
E readEnum(BinaryReader& in) {
    return E(in.read<int32_t>());
}

Bytes encodeSettings(const WorldGenSettings& s) {
    BinaryWriter out;
    out.write(s.seed);
    out.write(int32_t(s.width));
    out.write(int32_t(s.height));
    out.write(int32_t(s.height_seed));
    out.write(int32_t(s.humidity_seed));
    out.write(int32_t(s.temperature_seed));
    out.write(int32_t(s.feature_seed));
    out.write(s.resourceRichness);
    out.write(s.energyLevel);
    out.write(s.min_temp_c);
    out.write(s.max_temp_c);
    return out.take();
}

WorldGenSettings decodeSettings(ByteView bytes) {
    BinaryReader in(bytes);
    WorldGenSettings s;
    s.seed = in.read<uint64_t>();
    s.width = in.read<int32_t>();
    s.height = in.read<int32_t>();
    s.height_seed = in.read<int32_t>();
    s.humidity_seed = in.read<int32_t>();
    s.temperature_seed = in.read<int32_t>();
    s.feature_seed = in.read<int32_t>();
    s.resourceRichness = in.read<float>();
    s.energyLevel = in.read<float>();
    s.min_temp_c = in.read<float>();
    s.max_temp_c = in.read<float>();
    return s;
}

void writeRegion(BinaryWriter& out, const Region& r,
                 const std::vector<WorldEntity>* entities) {
    out.write(r.height);
    out.write(int32_t(r.land_height_m));
    out.write(int32_t(r.land_height_sea_m));
    out.write(r.temperature);
    out.write(r.temperature_c);
    out.write(r.humidity);
    out.write(int32_t(r.water_distance));
    out.write(r.energy);
    writeEnum(out, r.biome);
    writeEnum(out, r.land);
    writeEnum(out, r.vegetation);
    if (r.features.overflow)
        throw SerializationError("unpersisted feature set");
    writeEnum(out, r.features.native);
    writeEnum(out, r.river.flow);
    out.write(r.river.strength);
    writeEnum(out, r.crust);
    out.write(int32_t(r.landform_level_m));
    out.write(uint16_t(r.ravine));
    const size_t count = entities ? entities->size() : 0;
    out.writeVarint(count);
    if (entities)
        for (const auto& e : *entities) {
            out.write(int32_t(e.size));
            out.write(e.strength);
            out.write(e.temperatureResistance);
        }
}

void readRegion(BinaryReader& in, Region& r,
                std::vector<WorldEntity>& entities) {
    r.height = in.read<float>();
    r.land_height_m = in.read<int32_t>();
    r.land_height_sea_m = in.read<int32_t>();
    r.temperature = in.read<float>();
    r.temperature_c = in.read<float>();
    r.humidity = in.read<float>();
    r.water_distance = in.read<int32_t>();
    r.energy = in.read<float>();
    r.biome = readEnum<BiomeType>(in);
    r.land = readEnum<LandType>(in);
    r.vegetation = readEnum<VegetationType>(in);
    r.features = readEnum<FeatureMask>(in);
    if ((r.features & FeatureMask((1u << 14) | (1u << 15))) != FeatureMask{})
        throw SerializationError("retired region flags");
    r.river.flow = readEnum<RiverFlowDirection>(in);
    r.river.strength = in.read<float>();
    r.crust = readEnum<CrustType>(in);
    r.landform_level_m = in.read<int32_t>();
    r.ravine = in.read<uint16_t>();
    const auto count = in.readVarint();
    if (count > in.remaining() / EntityBytes)
        throw SerializationError("bad entities");
    entities.resize(size_t(count));
    for (auto& e : entities) {
        e.size = in.read<int32_t>();
        e.strength = in.read<float>();
        e.temperatureResistance = in.read<float>();
    }
}

Bytes encodeRivers(const std::vector<RiverPolyline>& rivers, bool framed) {
    BinaryWriter out;
    out.writeVarint(rivers.size());
    for (const auto& river : rivers) {
        out.writeVarint(river.path.size());
        for (const auto& [point, width] : river.path) {
            out.write(point.x);
            out.write(point.y);
            out.write(width);
        }
        if (framed) {
            out.writeVarint(river.path.size());
            for (size_t i = 0; i < river.path.size(); ++i)
                out.write<uint8_t>(i < river.frames.size() ? river.frames[i]
                                                           : uint8_t(0));
        }
        out.writeVarint(river.mesh.size());
        for (const auto& v : river.mesh) {
            for (float f : {v.x, v.y, v.z, v.u, v.v, v.placeholder, v.flow,
                            v.side, v.height})
                out.write(f);
        }
        for (float f : {river.bounds.x, river.bounds.y, river.bounds.width,
                        river.bounds.height})
            out.write(f);
    }
    return out.take();
}

std::vector<RiverPolyline> decodeRivers(ByteView bytes, uint16_t version) {
    BinaryReader in(bytes);
    std::vector<RiverPolyline> rivers;
    const auto count = in.readVarint();
    if (count > in.remaining()) throw SerializationError("bad river count");
    rivers.resize(size_t(count));
    for (auto& river : rivers) {
        const auto points = in.readVarint();
        if (points > in.remaining()) throw SerializationError("bad river");
        river.path.resize(size_t(points));
        for (auto& [point, width] : river.path) {
            point.x = in.read<float>();
            point.y = in.read<float>();
            width = in.read<float>();
        }
        if (version >= FramedRiversVersion) {
            const auto frames = in.readVarint();
            if (frames != points)
                throw SerializationError("bad river frame count");
            river.frames.resize(size_t(frames));
            for (auto& frame : river.frames) frame = in.read<uint8_t>();
        }
        const auto vertices = in.readVarint();
        if (vertices > in.remaining()) throw SerializationError("bad river");
        river.mesh.resize(size_t(vertices));
        for (auto& v : river.mesh)
            for (float* f : {&v.x, &v.y, &v.z, &v.u, &v.v, &v.placeholder,
                             &v.flow, &v.side, &v.height})
                *f = in.read<float>();
        river.bounds.x = in.read<float>();
        river.bounds.y = in.read<float>();
        river.bounds.width = in.read<float>();
        river.bounds.height = in.read<float>();
    }
    return rivers;
}

const Section& require(const SectionContainer& c, std::string_view tag,
                       uint16_t version) {
    const auto* section = c.find(tag);
    if (!section)
        throw SerializationError("world map is missing " + std::string(tag));
    if (section->version != version)
        throw SerializationError("unsupported " + std::string(tag) +
                                 " version");
    return *section;
}

}  // namespace

Bytes encode(const World& world) {
    SectionContainer container;
    container.put("GENS", GenVersion, encodeSettings(world.genSettings));

    BinaryWriter regions;
    regions.write(uint32_t(world.width));
    regions.write(uint32_t(world.height));
    if (world.regions.size() >
        (RegionSectionLimit.maxSize - regions.size()) / MinRegionBytes)
        throw SerializationError(
            "region data exceeds the world map size limit");
    for (size_t i = 0; i < world.regions.size(); ++i)
        writeRegion(regions, world.regions[i], world.entitiesFor(i));
    if (regions.size() > RegionSectionLimit.maxSize)
        throw SerializationError(
            "region data exceeds the world map size limit");
    container.put("RGNS", RegionsVersion, regions.take());

    const bool framed = std::any_of(
        world.rivers.begin(), world.rivers.end(),
        [](const RiverPolyline& river) { return !river.frames.empty(); });
    container.put("RIVR", framed ? FramedRiversVersion : RiversVersion,
                  encodeRivers(world.rivers, framed));
    return container.encode();
}

World decode(ByteView bytes) {
    const auto container = SectionContainer::decode(bytes, RegionSectionLimit);
    World world;
    world.genSettings =
        decodeSettings(require(container, "GENS", GenVersion).data);

    BinaryReader in(require(container, "RGNS", RegionsVersion).data);
    const auto width = in.read<uint32_t>();
    const auto height = in.read<uint32_t>();
    if (width == 0 || height == 0 || width > MaxSide || height > MaxSide)
        throw SerializationError("bad world dimensions");
    world.width = int(width);
    world.height = int(height);
    world.min_temp_c = world.genSettings.min_temp_c;
    world.max_temp_c = world.genSettings.max_temp_c;
    const uint64_t count = uint64_t(width) * height;
    if (count > in.remaining() / MinRegionBytes)
        throw SerializationError("truncated region data");
    world.regions.resize(size_t(count));
    std::vector<WorldEntity> entities;
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
            const size_t index = size_t(y) * width + x;
            auto& region = world.regions[index];
            region.coord = {x, y};
            entities.clear();
            readRegion(in, region, entities);
            if (!entities.empty())
                world.regionEntities.emplace(index, entities);
        }
    if (!in.atEnd()) throw SerializationError("trailing region data");

    if (const auto* rivers = container.find("RIVR")) {
        if (rivers->version < RiversVersion ||
            rivers->version > FramedRiversVersion)
            throw SerializationError("unsupported RIVR version");
        world.rivers = decodeRivers(rivers->data, rivers->version);
    }
    return world;
}

}  // namespace world_map_codec
