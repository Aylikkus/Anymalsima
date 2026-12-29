#pragma once

#include "serialization/section_container.hpp"
#include "world/trees/tree_overrides.hpp"

// World-level tree overrides (structures.dat), a SectionContainer:
//   "TREE" v4: u32 count, then per record (sorted by key):
//              u64 key, u8 species, u32 seed, i32 anchorX, i32 anchorY,
//              i32 anchorZ, i32 birthDay, f32 headroom, u8 flags,
//              u16 cutCount, {i32 segment, f32 t, f32 age, f32 normal[3]}...
// Unlike terrain_edits.dat and light_sources.dat this is truth, not derived
// data: cuts and planted trees exist nowhere else. Unknown sections are
// kept in `extra`.
namespace trees_codec {

struct File {
    TreeOverrideMap trees;
    SectionContainer extra;
};

Bytes encode(const TreeOverrideMap& trees, const SectionContainer& extra = {});
// Throws SerializationError on malformed or unsupported data.
File decode(ByteView bytes);

}  // namespace trees_codec
