// Standalone CPU microbenchmark. See docs/handoff/feature-sets.md.
#include <array>
#include <chrono>
#include <cstdio>
#include <string>
#include <type_traits>

#include "world/generation/features/set.hpp"

namespace {
constexpr int Side = 2048;
constexpr int Count = Side * Side;
using features::Set;
struct Fixture {
    features::Pool pool;
    std::array<Set, 512> combinations;
    features::Reference probe{"bench:f94"};

    explicit Fixture(bool dense) {
        features::Builder builder;
        features::Members members;
        // 256 region profiles. Each has a cached transition for adding a lake.
        // Dense profiles share 88 features and vary eight more independently.
        for (unsigned profile = 0; profile < 256; ++profile) {
            if (dense) {
                members.clear();
                for (unsigned bit = 0; bit < 96; ++bit)
                    if (bit < 88 || (profile & (1u << (bit - 88))))
                        members.push_back(
                            features::token("bench:f" + std::to_string(bit)));
            }
            auto handle = builder.intern(members);
            for (unsigned lake = 0; lake <= 1; ++lake) {
                unsigned i = 2 * profile + lake;
                if (lake) combinations[i].operations.add(TerrainOp::Basin);
                if (i & 8u) combinations[i].operations.add(TerrainOp::Sheet);
                combinations[i].overflow = handle;
            }
        }
        pool = std::move(builder.pool);
    }
    size_t payload() const {
        size_t bytes = pool.sets.capacity() * sizeof(features::Members);
        for (const auto& set : pool.sets)
            bytes += set.capacity() * sizeof(features::Token);
        return bytes;
    }
};

template <class T>
uint64_t run(const Fixture& fixture) {
    constexpr bool hybrid = std::is_same_v<T, Set>;
    std::vector<T> cells(Count);
    for (unsigned i = 0; i < Count; ++i) {
        unsigned key = ((i * 2654435761u) >> 24) * 2;
        if constexpr (hybrid)
            cells[i] = fixture.combinations[key];
        else
            cells[i] = key;
    }
    using Clock = std::chrono::steady_clock;
    auto start = Clock::now();
    auto elapsed = [&] {
        auto now = Clock::now();
        double ms =
            std::chrono::duration<double, std::milli>(now - start).count();
        start = now;
        return ms;
    };
    for (auto& cell : cells) {
        if constexpr (hybrid)
            cell.operations.add(TerrainOp::Basin);
        else
            cell |= 1u;
    }
    auto edit = elapsed();
    auto query = [&](T cell) {
        Set set;
        if constexpr (hybrid)
            set = cell;
        else
            set = fixture.combinations[cell];
        return (set.operations.any(TerrainOp::Basin) +
                8u * set.operations.any(TerrainOp::Sheet)) +
               fixture.pool.contains(set, fixture.probe);
    };
    uint64_t sum = 0;
    for (auto c : cells) sum += query(c);
    auto lookup = elapsed();
    for (int z = 2; z < Side - 2; z += 4)
        for (int x = 2; x < Side - 2; x += 4) {
            std::array<T, 25> halo;
            unsigned n = 0;
            for (int dz = -2; dz <= 2; ++dz)
                for (int dx = -2; dx <= 2; ++dx)
                    halo[n++] = cells[(z + dz) * Side + x + dx];
            for (auto c : halo) sum += query(c);
        }
    auto capture = elapsed();
    size_t bytes = cells.capacity() * sizeof(T) + fixture.payload() +
                   (hybrid ? 0 : sizeof(fixture.combinations));
    std::printf("%s %s bytes=%zu edit=%.2f query=%.2f halo=%.2f ms sum=%llu\n",
                hybrid ? "hybrid" : "interned",
                fixture.pool.sets.size() > 1 ? "dense" : "base", bytes, edit,
                lookup, capture, (unsigned long long)sum);
    return sum;
}
}  // namespace
int main() {
    for (bool dense : {false, true}) {
        Fixture fixture(dense);
        auto interned = run<uint32_t>(fixture);
        if (interned != run<Set>(fixture)) return 1;
    }
}
