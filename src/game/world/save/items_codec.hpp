#pragma once

#include "items/item_store.hpp"
#include "serialization/section_container.hpp"

// World-scope items.dat, a SectionContainer:
//   "ITEM" v1: next item/inventory/action ids, unique item records with their
//              stable ids, locations, owners, holders and reservations,
//              inventory records with their ordered stack ids, the single
//              cargo slot per holder, and anatomy equipment slots.
// Unknown sections are preserved in `extra`. All references are stable 64-bit
// IDs; no ECS, Jolt, bgfx or Luau handle can appear in this format.
namespace items_codec {

struct File {
    anym::items::ItemStoreSnapshot store;
    SectionContainer extra;
};

Bytes encode(const anym::items::ItemStoreSnapshot& snapshot,
             const SectionContainer& extra = {});
// Throws SerializationError on malformed or unsupported data.
File decode(ByteView bytes);

}  // namespace items_codec
