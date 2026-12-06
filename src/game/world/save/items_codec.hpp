#pragma once

#include "items/item_store.hpp"
#include "serialization/section_container.hpp"
#include "world/placeables/loose_drops.hpp"
#include "world/placeables/placed_item_store.hpp"

// World-scope items.dat, a SectionContainer:
//   "ITEM" v1: next item/inventory/action ids, unique item records with their
//              stable ids, locations, owners, holders and reservations,
//              inventory records with their ordered stack ids, the single
//              cargo slot per holder, and anatomy equipment slots.
//   "PLAC" v2: next placed id and revision, canonical snapped/free placed
//              records, construction sites and support/composite references.
//   "DROP" v1: next drop/operation ids and revision, free drop poses,
//              in-flight or settled state, motion and the operation that
//              produced each drop.
// Unknown sections are preserved in `extra`. All references are stable 64-bit
// IDs; no ECS, Jolt, bgfx or Luau handle can appear in this format.
namespace items_codec {

struct File {
    anym::items::ItemStoreSnapshot store;
    anym::placeables::PlacedItemSnapshot placed;
    anym::placeables::LooseDropSnapshot drops;
    SectionContainer extra;
};

Bytes encode(const anym::items::ItemStoreSnapshot& snapshot,
             const SectionContainer& extra = {});
Bytes encode(const anym::items::ItemStoreSnapshot& snapshot,
             const anym::placeables::PlacedItemSnapshot& placed,
             const SectionContainer& extra = {});
Bytes encode(const anym::items::ItemStoreSnapshot& snapshot,
             const anym::placeables::PlacedItemSnapshot& placed,
             const anym::placeables::LooseDropSnapshot& drops,
             const SectionContainer& extra = {});
// Throws SerializationError on malformed or unsupported data.
File decode(ByteView bytes);

}  // namespace items_codec
