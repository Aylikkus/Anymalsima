#pragma once
#include <algorithm>
#include <bit>
#include <compare>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "world/enums.hpp"

// These are native algorithms and consumer roles, never feature identities.
// Only the catalog knows which key (if any) supplies each operation.
enum class TerrainOp : uint8_t {
    Basin,
    Bench,
    Bowl,
    Cone,
    Distributary,
    Dome,
    Dunes,
    ForestCanopy,
    FrozenGround,
    IceMass,
    MosaicCore,
    MosaicFringe,
    Pan,
    Pocket,
    PolarCap,
    Reef,
    Ridge,
    SandyCoast,
    Sheet,
    Strip,
    ThinIce,
    None
};

// Keep per-region edits local during parallel generation. This storage is
// private to the runtime and independent of the catalog's feature count.
class TerrainOps {
    uint32_t bits = 0;
    static_assert(unsigned(TerrainOp::None) <= 32);

   public:
    constexpr TerrainOps() = default;
    constexpr TerrainOps(TerrainOp op)
        : bits(op == TerrainOp::None ? 0 : 1u << unsigned(op)) {}
    auto operator<=>(const TerrainOps&) const = default;
    bool any(TerrainOps selection) const { return bits & selection.bits; }
    int count(TerrainOps selection) const {
        return std::popcount(bits & selection.bits);
    }
    void add(TerrainOps other) { bits |= other.bits; }
    void remove(TerrainOps other) { bits &= ~other.bits; }
    friend constexpr TerrainOps operator|(TerrainOps a, TerrainOps b) {
        a.bits |= b.bits;
        return a;
    }
};
inline constexpr TerrainOps operator|(TerrainOp a, TerrainOp b) {
    return TerrainOps(a) | TerrainOps(b);
}

namespace features {
// A compact, precomputed lookup token for asset filters. Never persisted.
// The compiler checks collisions before publishing the catalog.
using Token = uint64_t;
inline Token token(std::string_view key) {
    Token value = 14695981039346656037ull;
    for (unsigned char c : key) value = (value ^ c) * 1099511628211ull;
    return value;
}
struct Reference {
    TerrainOp operation = TerrainOp::None;
    // Catalog entries are resolved once. Standalone habitat filters resolve
    // against the world being sampled, which can use a saved catalog.
    bool resolved = false;
    Token key = 0;
    Reference(TerrainOp op) : operation(op), resolved(true) {}
    explicit Reference(std::string_view name) : key(token(name)) {}
};

struct Set {
    TerrainOps operations;
    uint32_t overflow = 0;
    Set() = default;
    Set(TerrainOp op) : operations(op) {}
    Set(TerrainOps ops) : operations(ops) {}
    auto operator<=>(const Set&) const = default;
};
using Members = std::vector<Token>;
struct Pool {
    std::vector<Members> sets{{}};
    bool contains(Set set, Reference ref) const {
        if (ref.operation != TerrainOp::None)
            return set.operations.any(ref.operation);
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
