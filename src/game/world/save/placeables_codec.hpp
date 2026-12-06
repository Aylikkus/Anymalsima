#pragma once

#include <string_view>

#include "serialization/binary_stream.hpp"
#include "world/placeables/placed_item_store.hpp"

// Payload codec for the world-scope "PLAC" section of items.dat. The section
// version lives in the SectionContainer, like "ITEM"; this module only
// encodes the snapshot itself.
namespace placeables_codec {

inline constexpr uint16_t Version = 2;
inline constexpr std::string_view Tag = "PLAC";

Bytes encode(const anym::placeables::PlacedItemSnapshot& snapshot);
// Throws SerializationError on malformed or unsupported data.
anym::placeables::PlacedItemSnapshot decode(ByteView bytes,
                                            uint16_t version = Version);

}  // namespace placeables_codec
