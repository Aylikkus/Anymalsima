// Standalone CPU microbenchmark. See docs/handoff/feature-sets.md.
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
struct Hybrid {
    uint32_t bits, overflow;
};
using Bits = std::array<uint32_t, 4>;
constexpr int Side = 2048;
constexpr int Count = Side * Side;
template <class T>
void run(bool dense) {
    constexpr bool hybrid = sizeof(T) == 8;
    // Pre-intern 256 combinations with and without the editable flag.
    // Both prototypes get the best case of cached transitions.
    std::vector<Bits> pool;
    std::vector<T> cells(Count);
    for (unsigned i = 0; i < 512; ++i)
        pool.push_back(
            {i, dense ? ~0u : 0u, dense ? ~0u : 0u, dense ? ~(i >> 1) : 0u});
    for (unsigned i = 0; i < Count; ++i) {
        unsigned key = ((i * 2654435761u) >> 24) * 2;
        if constexpr (hybrid)
            cells[i] = {key, dense ? key : 0};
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
    for (auto &c : cells) {
        if constexpr (hybrid)
            c.bits |= 1;
        else
            c |= 1;
    }
    auto edit = elapsed();
    auto query = [&](T c) {
        unsigned low, high;
        if constexpr (hybrid) {
            low = c.bits;
            high = c.overflow;
        } else {
            low = pool[c][0];
            high = c;
        }
        return (low & 9) + (dense ? (pool[high][3] & 4) : 0u);
    };
    uint64_t checksum = 0;
    for (auto c : cells) checksum += query(c);
    auto lookup = elapsed();
    for (int z = 2; z < Side - 2; z += 4)
        for (int x = 2; x < Side - 2; x += 4) {
            std::array<T, 25> halo;
            unsigned n = 0;
            for (int dz = -2; dz <= 2; ++dz)
                for (int dx = -2; dx <= 2; ++dx)
                    halo[n++] = cells[(z + dz) * Side + x + dx];
            for (auto c : halo) checksum += query(c);
        }
    std::printf("%s %s bytes=%zu edit=%.2f query=%.2f halo=%.2f ms sum=%llu\n",
                hybrid ? "hybrid" : "interned", dense ? "dense" : "base",
                cells.size() * sizeof(T) +
                    (hybrid && !dense ? 0 : pool.size() * sizeof(Bits)),
                edit, lookup, elapsed(), (unsigned long long)checksum);
}
}  // namespace
int main() {
    for (bool dense : {false, true}) {
        run<uint32_t>(dense);
        run<Hybrid>(dense);
    }
}
