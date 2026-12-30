#pragma once

#include "serialization/binary_stream.hpp"
#include "world/world.hpp"

// Binary world map (world_map.dat), a SectionContainer with:
//   "GENS" v1: WorldGenSettings
//   "FGEN" v1: versioned generation snapshot and dependencies
//   "FSET" v1: stable keys and region membership sets
//   "FINS" v1: canonical owners, footprints and sparse parameters
//   "RGNS" v4: dimensions, region fields and set indices in row order
//   "RIVR" v1 for unframed paths, v2 for oriented paths
// The compact previewWater mask and per-visit map rasters are derived and are
// not stored; a decoded world leaves previewWater empty.
//
// FGEN pins the shape and projection. The catalog checks them against
// world.json before hydrology replay. Supply the ordinary asset registries
// to recompile saved material bindings and verify generation dependencies.
class IAssets;
namespace world_map_codec {

Bytes encode(const World& world);
// Throws SerializationError on malformed or unsupported data.
World decode(ByteView bytes, const IAssets* assets = nullptr);

}  // namespace world_map_codec
