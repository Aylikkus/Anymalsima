#pragma once

#include <string_view>

#include "serialization/binary_stream.hpp"
#include "world/placeables/loose_drops.hpp"

// Payload codec for the world-scope "DROP" section of items.dat. The section
// version lives in the SectionContainer like "ITEM" and "PLAC".
namespace loose_drops_codec {

inline constexpr uint16_t Version = 1;
inline constexpr std::string_view Tag = "DROP";

Bytes encode(const anym::placeables::LooseDropSnapshot& snapshot);
// Throws SerializationError on malformed or unsupported data.
anym::placeables::LooseDropSnapshot decode(ByteView bytes);

}  // namespace loose_drops_codec
