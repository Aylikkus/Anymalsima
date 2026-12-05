#pragma once

#include "serialization/binary_stream.hpp"
#include "world/world.hpp"

// Binary world map (world_map.dat), a SectionContainer with:
//   "GENS" v1: WorldGenSettings
//   "RGNS" v3: u32 width, u32 height, then every Region field in row order.
//              Versions 1 and 2 are still read.
//   "RIVR" v1: river polylines (path, legacy mesh field, bounds)
// The compact previewWater mask and per-visit map rasters are derived and are
// not stored; a decoded world leaves previewWater empty.
namespace world_map_codec {

Bytes encode(const World& world);
// Throws SerializationError on malformed or unsupported data.
World decode(ByteView bytes);

}  // namespace world_map_codec
