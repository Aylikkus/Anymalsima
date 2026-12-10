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
//
// GENS v1 predates the horizontal world shape. world.json is the sole shape
// and projection authority; save_catalog::readWorldMap installs both into the
// decoded World before any hydrology or terrain query. A decoded map therefore
// starts as Torus and must not be treated as a standalone save identity.
namespace world_map_codec {

Bytes encode(const World& world);
// Throws SerializationError on malformed or unsupported data.
World decode(ByteView bytes);

}  // namespace world_map_codec
