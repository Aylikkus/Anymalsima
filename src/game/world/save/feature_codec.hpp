#pragma once
#include <map>

#include "serialization/binary_stream.hpp"
#include "world/world.hpp"
class IAssets;

namespace feature_codec {
// The file's set IDs are assigned in row order. Runtime overflow handles
// never cross the file boundary.
struct Table {
    std::vector<features::Set> sets;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> indices;
    uint32_t intern(features::Set set);
};
Bytes snapshot(const World& world);
Bytes memberships(const World& world, const Table& table);
Table restore(World& world, ByteView snapshot, ByteView memberships,
              const IAssets* assets);
Bytes instances(const World& world);
void restoreInstances(World& world, ByteView data);
}  // namespace feature_codec
