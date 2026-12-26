#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <tuple>
#include <vector>

#include "serialization/binary_stream.hpp"
#include "world/tile_pos.hpp"

// All amounts are in 1/255 cubic metres, as in the water ledger.
class LavaFlow {
   public:
    using PosKey = std::tuple<int, int, int>;
    static constexpr int Full = 255;
    static constexpr int UnitsPerSecond = 8;
    static constexpr int CraterUnitsPerSecond = 16;

    struct Crater {
        // Generated wet cells grouped by elevation. The vent is small and
        // shallow, so the storage curve needs only these few bands.
        std::map<int, int> area;
        int remaining = 0;
        std::set<PosKey> excluded;
        uint64_t outflowStep = 0;
        unsigned outflowUsed = 0;
        int head() const;
        uint8_t fill(TilePos pos) const;
        // fill() with a head already computed for the whole column.
        uint8_t fillAt(TilePos pos, int head) const;
        void exclude(TilePos pos);
    };

    struct Deposit {
        uint8_t volume = 0;
        uint64_t coolAt = 0;
        // Rendering hint only. Restored deposits start still.
        std::optional<TilePos> feeder{};
    };

    struct Spill {
        int bottom = 0, y = 0;
        uint8_t volume = 0;
        std::optional<TilePos> feeder{};
        bool operator==(const Spill&) const = default;
    };

    // Immutable input for surface workers. Omit simulation queues, clocks
    // and buried deposits under a higher deposit in the same column.
    struct Surface {
        uint64_t revision = 0;
        std::map<uint64_t, Crater> craters;
        std::map<std::pair<int, int>, Spill> tops;
    };
    Surface surface() const;

    struct Passage {
        int sill = 0;  // local height, in units above the source cell floor
        int area = 0;
    };

    struct Access {
        std::function<TilePos(TilePos)> canonical;
        // Missing geometry pauses delivery until residency publishes it.
        std::function<std::optional<int>(TilePos)> capacity;
        std::function<bool(TilePos)> water;
        std::function<bool(TilePos)> craterCell;
        std::function<Passage(TilePos, TilePos)> opening;
        std::function<bool(TilePos, uint8_t)> solidify;
        std::function<void(TilePos, bool)> changed;
        std::function<void(uint64_t)> craterChanged;
        std::function<void(TilePos, TilePos, uint8_t)> transferred;
    };

    const Crater* crater(uint64_t id) const;
    void define(uint64_t id, std::map<int, int> area);
    uint8_t local(TilePos pos) const;
    // Tracked positions (mobile deposits and mouths) inside one 16-tile
    // slab, or null. Projection uses it instead of probing every slab cell.
    const std::set<PosKey>* trackedInSlab(const PosKey& slab) const {
        const auto it = tracked.find(slab);
        return it == tracked.end() ? nullptr : &it->second;
    }
    void wakeBox(TilePos lo, TilePos hi, uint64_t now);
    bool touchesSlab(TilePos base) const;
    bool excludeCrater(uint64_t id, TilePos pos);
    void connect(uint64_t id, TilePos source, TilePos target, uint64_t now);
    void wake(TilePos pos, uint64_t now);
    // Returns the number of due events the budget allowed it to process.
    size_t advance(uint64_t now, size_t budget, const Access& access);

    Bytes encode() const;
    void restore(ByteView bytes);
    uint64_t revision() const { return revision_; }
    uint64_t cooledVolume() const { return cooled; }

    static PosKey key(TilePos pos) { return {pos.x, pos.y, pos.z}; }
    static TilePos position(PosKey key) {
        const auto [x, y, z] = key;
        return {x, y, z};
    }
    static constexpr std::array<TilePos, 6> Neighbors{
        {{0, -1, 0}, {-1, 0, 0}, {1, 0, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}}};

   private:
    struct Mouth {
        uint64_t owner;
        TilePos source;
    };

    void schedule(PosKey pos, bool mouth, uint64_t due);
    void track(PosKey pos);
    void eraseDeposit(PosKey pos);
    void receive(TilePos pos, int amount, uint64_t step, const Access& access);
    void stepMouth(PosKey key, uint64_t step, int seconds,
                   const Access& access);
    void stepDeposit(PosKey key, uint64_t step, int seconds,
                     const Access& access);

    std::map<uint64_t, Crater> craters;
    std::map<PosKey, Deposit> deposits;
    std::multimap<PosKey, Mouth> mouths;
    std::map<uint64_t, size_t> mouthCounts;
    std::map<PosKey, std::set<PosKey>> tracked;
    std::map<std::pair<PosKey, bool>, uint64_t> deadlines;
    std::set<std::tuple<uint64_t, PosKey, bool>> events;
    uint64_t cooled = 0;
    uint64_t buried = 0;
    uint64_t revision_ = 0;
};
