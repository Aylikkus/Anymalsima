#pragma once

#include "serialization/section_container.hpp"
#include "world/editing/terrain_edits.hpp"

// World-level terrain edit index (terrain_edits.dat), a SectionContainer:
//   "EDIT" v4: u32 count, then per edited chunk column
//              {u32 chunkX, u32 chunkZ, 256 x i16 groundY,
//               256 x u8 groundBlock, 256 canonical u8 groundShape,
//               256 x i16 waterY, 256 x i16 reservoirCeiling,
//               u16 slabCount, {u16 slabY, u32 size, chunk_codec blob}...,
//               u16 removalSlabCount,
//               {u16 slabY, u16 voxelCount, u16 voxelIndex...}...}.
//              Voxel indices use structure_voxels::cellIndex. Structure
//              additions and sparse terrain pieces carry their exact geometry
//              and provenance in chunk_codec blobs.
//   "SOIL" v1: u32 column count, then {u64 column key, u32 count,
//              {u32 full-height cell index, u8 quality 0..100}...}.
//              Authoritative for placed or modified soil, even if the
//              material matches the generated one.
// EDIT mirrors edits stored in region files so distant terrain can show them
// for regions that are not loaded. Unknown sections are kept in `extra`.
namespace terrain_edits_codec {

struct File {
    EditMap columns;
    SectionContainer extra;
};

Bytes encode(const EditMap& columns, const SectionContainer& extra = {});
// Throws SerializationError on malformed or unsupported data.
File decode(ByteView bytes);

}  // namespace terrain_edits_codec
