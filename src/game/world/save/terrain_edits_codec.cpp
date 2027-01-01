#include "world/save/terrain_edits_codec.hpp"

#include <algorithm>
#include <cmath>

#include "world/consts.hpp"
#include "world/save/chunk_codec.hpp"

namespace terrain_edits_codec {
namespace {
constexpr uint16_t EditSectionVersion = 4;
// Current format: includes grass::State::Regrowing (species 0 for natural
// regrowth).
constexpr uint16_t GrassSectionVersion = 2;
constexpr uint16_t TilesPerSlab = Chunk::SIZE_X * Chunk::SIZE_Y * Chunk::SIZE_Z;
constexpr uint32_t MaxColumns = 1u << 24;
}  // namespace

Bytes encode(const EditMap& columns, const SectionContainer& extra) {
    std::vector<uint64_t> keys;
    keys.reserve(columns.size());
    for (const auto& [key, edit] : columns) keys.push_back(key);
    std::sort(keys.begin(), keys.end());  // stable, diff-friendly output

    BinaryWriter out;
    out.write(uint32_t(keys.size()));
    for (const auto key : keys) {
        const auto& edit = *columns.at(key);
        out.write(uint32_t(key >> 32));
        out.write(uint32_t(key));
        for (const auto y : edit.groundY) out.write(y);
        for (const auto block : edit.groundBlock) out.write(block);
        for (const auto shape : edit.groundShape) out.write(shape.code());
        for (const auto y : edit.waterY) out.write(y);
        for (const auto y : edit.reservoirCeiling) out.write(y);
        out.write(uint16_t(edit.structure.size()));
        for (const auto& [slabY, blob] : edit.structure) {
            out.write(slabY);
            out.writeBlock(*blob);
        }
        out.write(uint16_t(edit.removed.size()));
        for (const auto& [slabY, cells] : edit.removed) {
            out.write(slabY);
            out.write(uint16_t(cells.size()));
            for (const auto cell : cells) out.write(cell);
        }
    }
    SectionContainer container = extra;
    container.put("EDIT", EditSectionVersion, out.take());
    if (!columns.soils.empty()) {
        BinaryWriter data;
        data.write(uint32_t(columns.soils.size()));
        for (const auto& [key, cells] : columns.soils) {
            data.write(key);
            data.write(uint32_t(cells->size()));
            for (const auto& [index, quality] : *cells) {
                data.write(index);
                data.write(quality);
            }
        }
        container.put("SOIL", 1, data.take());
    }
    if (!columns.fields.empty()) {
        BinaryWriter grassData;
        grassData.write(uint32_t(columns.fields.size()));
        for (const auto& [key, cells] : columns.fields) {
            grassData.write(key);
            grassData.write(uint32_t(cells->size()));
            for (auto& [index, e] : *cells) {
                grassData.write(index);
                grassData.write(e.state);
                grassData.write(e.species);
                grassData.write(e.block);
                grassData.write(e.cover);
                grassData.write(e.density);
                grassData.write(e.day);
            }
        }
        container.put("GRAS", GrassSectionVersion, grassData.take());
    }
    return container.encode();
}

File decode(ByteView bytes) {
    File file;
    file.extra = SectionContainer::decode(bytes);
    if (const auto* section = file.extra.find("EDIT")) {
        if (section->version != EditSectionVersion)
            throw SerializationError("unsupported EDIT version");
        BinaryReader in(section->data);
        const auto count = in.read<uint32_t>();
        if (count > MaxColumns)
            throw SerializationError("too many edited columns");
        for (uint32_t i = 0; i < count; ++i) {
            const auto chunkX = in.read<uint32_t>();
            const auto chunkZ = in.read<uint32_t>();
            auto edit = std::make_shared<ColumnEdit>();
            for (auto& y : edit->groundY) {
                y = in.read<int16_t>();
                if (y < -1 || y >= WORLD_HEIGHT_Y)
                    throw SerializationError("ground height out of range");
            }
            for (auto& block : edit->groundBlock) block = in.read<uint8_t>();
            for (int i = 0; i < ColumnEdit::Tiles; ++i) {
                const auto shape =
                    TileShape::fromCanonicalCode(in.read<uint8_t>());
                if (!shape || (shape->code() &&
                               (!edit->groundBlock[i] || edit->groundY[i] < 0)))
                    throw SerializationError("bad edited ground shape");
                edit->groundShape[i] = *shape;
            }
            for (auto& y : edit->waterY) {
                y = in.read<int16_t>();
                if (y < ColumnEdit::GeneratedWater || y > WORLD_HEIGHT_Y)
                    throw SerializationError("water height out of range");
            }
            for (auto& y : edit->reservoirCeiling) {
                y = in.read<int16_t>();
                if (y < -1 || y > WORLD_HEIGHT_Y)
                    throw SerializationError("reservoir ceiling out of range");
            }
            const auto slabs = in.read<uint16_t>();
            if (slabs > Y_CHUNKS)
                throw SerializationError("too many structure slabs");
            for (uint16_t s = 0; s < slabs; ++s) {
                const auto slabY = in.read<uint16_t>();
                if (slabY >= Y_CHUNKS)
                    throw SerializationError("structure slab out of range");
                const auto blob = in.readBlock(chunk_codec::MaxBlobSize);
                edit->structure.emplace_back(
                    slabY,
                    std::make_shared<const Bytes>(blob.begin(), blob.end()));
            }

            const auto removedSlabs = in.read<uint16_t>();
            if (removedSlabs > Y_CHUNKS)
                throw SerializationError("too many removal slabs");
            for (uint16_t s = 0; s < removedSlabs; ++s) {
                const auto y = in.read<uint16_t>();
                const auto count = in.read<uint16_t>();
                if (y >= Y_CHUNKS || !count || count > TilesPerSlab ||
                    (!edit->removed.empty() && y <= edit->removed.back().first))
                    throw SerializationError("invalid removal slab");
                auto& cells =
                    edit->removed.emplace_back(y, std::vector<uint16_t>{})
                        .second;
                cells.reserve(count);
                for (uint16_t c = 0; c < count; ++c) {
                    const auto cell = in.read<uint16_t>();
                    if (cell >= TilesPerSlab ||
                        (!cells.empty() && cell <= cells.back()))
                        throw SerializationError("invalid removed voxel");
                    cells.push_back(cell);
                }
            }

            // Decodes every blob, so corrupt payloads are rejected here.
            edit->finish();
            if (std::ranges::adjacent_find(edit->structure, {},
                                           [](const auto& slab) {
                                               return slab.first;
                                           }) != edit->structure.end())
                throw SerializationError("duplicate structure slab");
            if (!file.columns.emplace(editKey(chunkX, chunkZ), std::move(edit))
                     .second)
                throw SerializationError("duplicate edited column");
        }
        if (!in.atEnd()) throw SerializationError("trailing EDIT data");
    }
    if (const auto* section = file.extra.find("GRAS")) {
        if (section->version != GrassSectionVersion)
            throw SerializationError("unsupported GRAS version");
        BinaryReader in(section->data);
        auto count = in.read<uint32_t>();
        if (count > MaxColumns)
            throw SerializationError("too many GRAS columns");
        while (count--) {
            auto key = in.read<uint64_t>();
            auto n = in.read<uint32_t>();
            auto cells = std::make_shared<grass::Column>();
            if (!n || n > WORLD_HEIGHT_Y * 256 ||
                uint32_t(key) > INT32_MAX / 16 ||
                (key >> 32) > INT32_MAX / 16 ||
                !file.columns.fields.emplace(key, cells).second)
                throw SerializationError("invalid GRAS column");
            while (n--) {
                auto i = in.read<uint32_t>();
                grass::Event e{in.read<grass::State>(), in.read<uint8_t>(),
                               in.read<uint8_t>(),      in.read<uint8_t>(),
                               in.read<uint8_t>(),      in.read<double>()};
                const bool natural =
                    e.state == grass::State::Regrowing && !e.species;
                if (i >= WORLD_HEIGHT_Y * 256 ||
                    e.state > grass::State::Regrowing ||
                    (!e.species && !natural) || !e.block || !e.cover ||
                    !e.density || e.density > 15 || !std::isfinite(e.day) ||
                    e.day < 0 || e.day > 1e9 || !cells->emplace(i, e).second)
                    throw SerializationError("invalid GRAS event");
            }
        }
        if (!in.atEnd()) throw SerializationError("trailing GRAS data");
        file.extra.remove("GRAS");
    }
    if (const auto* section = file.extra.find("SOIL")) {
        if (section->version != 1)
            throw SerializationError("unsupported SOIL version");
        BinaryReader in(section->data);
        auto count = in.read<uint32_t>();
        if (count > MaxColumns)
            throw SerializationError("too many SOIL columns");
        while (count--) {
            const auto key = in.read<uint64_t>();
            auto n = in.read<uint32_t>();
            auto cells = std::make_shared<SoilCells>();
            if (!n || n > WORLD_HEIGHT_Y * 256 ||
                uint32_t(key) > INT32_MAX / 16 ||
                (key >> 32) > INT32_MAX / 16 ||
                !file.columns.soils.emplace(key, cells).second)
                throw SerializationError("invalid SOIL column");
            while (n--) {
                const auto i = in.read<uint32_t>();
                const auto q = in.read<uint8_t>();
                if (i >= WORLD_HEIGHT_Y * 256 || q > 100 ||
                    !cells->emplace(i, q).second)
                    throw SerializationError("invalid SOIL cell");
            }
        }
        if (!in.atEnd()) throw SerializationError("trailing SOIL data");
        file.extra.remove("SOIL");
    }
    // Known sections are rebuilt from fields on encode.
    file.extra.remove("EDIT");
    return file;
}

}  // namespace terrain_edits_codec
