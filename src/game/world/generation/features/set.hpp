#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "world/enums.hpp"

namespace features {
// Compatibility slots for native passes. The two tombstones stay empty.
inline constexpr std::array<std::string_view, 26> NativeKeys{
    "base:lake",
    "base:delta",
    "base:oasis",
    "base:ice_sheet",
    "base:glacier",
    "base:permafrost",
    "base:sea_ice",
    "base:ravine",
    "base:cliff",
    "base:plateau",
    "base:volcano",
    "base:crater",
    "base:swamp",
    "base:marsh",
    "",
    "",
    "base:dense_forest",
    "base:clearing",
    "base:dead_zone",
    "base:burned_area",
    "base:desert_dunes",
    "base:salt_flats",
    "base:badlands",
    "base:beach",
    "base:coral_reef",
    "base:ice_grave"};

inline FeatureMask nativeFlag(std::string_view key) {
    if (!key.empty())
        for (size_t i = 0; i < NativeKeys.size(); ++i)
            if (key == NativeKeys[i]) return FeatureMask(1u << i);
    return FeatureMask::None;
}

// A compact, precomputed lookup token for asset filters. Never persisted.
// The compiler checks collisions before publishing the catalog.
using Token = uint64_t;
inline Token token(std::string_view key) {
    Token value = 14695981039346656037ull;
    for (unsigned char c : key) value = (value ^ c) * 1099511628211ull;
    return value;
}
struct Reference {
    FeatureMask flag;
    Token key = 0;
    Reference(FeatureMask f) : flag(f) {}
    explicit Reference(std::string_view name)
        : flag(nativeFlag(name)), key(token(name)) {}
};

struct Set {
    FeatureMask native = FeatureMask::None;
    uint32_t overflow = 0;
    Set() = default;
    Set(FeatureMask f) : native(f) {}
    Set(uint32_t bits) : native(FeatureMask(bits)) {}
    explicit operator uint32_t() const { return uint32_t(native); }
    bool operator==(const Set&) const = default;
    FeatureMask operator&(FeatureMask f) const { return native & f; }
    void operator|=(uint32_t bits) { native = native | FeatureMask(bits); }
    void operator&=(uint32_t bits) { native = native & FeatureMask(bits); }
};
using Members = std::vector<Token>;
struct Pool {
    std::vector<Members> sets{{}};
    bool contains(Set set, Reference ref) const {
        if (ref.flag != FeatureMask::None)
            return (set & ref.flag) != FeatureMask::None;
        return set.overflow &&
               std::ranges::binary_search(sets.at(set.overflow), ref.key);
    }
};

// Only used at a joined barrier. Handle order follows canonical traversal,
// never worker completion. Discard the reverse index after publication.
struct Builder {
    Pool pool;
    std::map<Members, uint32_t> index;
    uint32_t intern(Members& members) {
        if (members.empty()) return 0;
        std::ranges::sort(members);
        auto [it, added] =
            index.try_emplace(members, uint32_t(pool.sets.size()));
        if (added) pool.sets.push_back(members);
        return it->second;
    }
};
}  // namespace features
