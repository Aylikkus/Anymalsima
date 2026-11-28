#pragma once

#include "serialization/section_container.hpp"
#include "world/structures/structure_overrides.hpp"
#include "world/trees/tree_overrides.hpp"

namespace structures_codec {

// structures.dat holds TREE, VOXL, and any kind-specific sections the
// current build does not interpret. All are authoritative world state.
// VOXL v3 adds a bounded list of positioned pieces after each voxel.
// VOXL v2 adds a canonical shape byte after each voxel's block ID.
// v1 records have cube geometry.
struct File {
    TreeOverrideMap trees;
    structure_voxels::Overrides voxels;
    SectionContainer extra;
    bool migratedTrees = false;  // set only by save_catalog's legacy reader
};

Bytes encode(const TreeOverrideMap& trees,
             const structure_voxels::Overrides& voxels,
             const SectionContainer& extra = {});
File decode(ByteView bytes);

}  // namespace structures_codec
