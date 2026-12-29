#pragma once

#include "serialization/binary_stream.hpp"
#include "world/chunk/chunk.hpp"

// Compact per-chunk encoding for save files.
//
// v7: length-prefixed sparse piece table after root terrain. A u16 cell
//     count precedes sorted {u16 cell, u8 count, pieces...} entries. Then a
//     u32 removal count and sorted {u16 cell, u64 owner, u32 piece ID} keys.
//     Chunks without either table keep the v6 encoding.
// v6: u8 version, u16 paletteCount, palette {block_id, liquid, liquidLevel,
//     cover, coverState}. The high bit marks slabs eligible for reservoir
//     projection; derived water is omitted from the palette and rebuilt from
//     the reservoir ledger on load. Bit 14 marks a shape section following
//     the palette and any indices: u32 byte length, u16 count, then sorted
//     {u16 cell, u8 canonical noncube code} entries. Bit 13 marks a root
//     tail: u8 reserved flags (zero), u16 rootCount, then per root {u16 cell,
//     u64 owner, u8 block, u8 cover, u8 coverState, u8 canonical shape};
//     then u16 editCount and u16 per edited cell.
//     paletteCount == 1 → uniform palette, no index stream.
//     Otherwise: u8 codec, u32 storedSize, indices (u8 when the palette fits
//     in 256 entries, else u16 LE) in [z][y][x] order, zstd when codec == 1.
// Lighting is derived (SunLightPropagator recomputes it), so it is not stored
// and decoded tiles have zeroed light.
namespace chunk_codec {

inline constexpr uint8_t PlainVersion = 6;
inline constexpr uint8_t Version = 7;
inline constexpr size_t MaxBlobSize = 8u << 20;

Bytes encode(const Chunk& chunk);
// Throws SerializationError on malformed input.
void decode(ByteView data, Chunk& chunk);
// Highest local Y that holds a non-air tile, or -1 for an empty chunk.
int highestSolidY(const Chunk& chunk);

}  // namespace chunk_codec
