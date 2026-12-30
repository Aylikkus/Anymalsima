#pragma once

#include <cstdint>
#include <vector>

// A small fixed-capacity, open-addressed memo table. The backing storage is
// allocated once by its owner; repeated lookups and insertions never allocate
// until the table reaches its threshold, where it grows geometrically (or
// clears at the configured ceiling). Entries are pure memoized values, so
// eviction order cannot affect results.
template <typename V>
class FlatCache {
   public:
    explicit FlatCache(size_t initialCapacity = 16,
                       size_t maximumCapacity = 1u << 16)
        : initial(initialCapacity), maximum(maximumCapacity) {}

    V* find(uint64_t key) {
        if (slots.empty()) return nullptr;
        const size_t mask = slots.size() - 1;
        size_t index = hash(key) & mask;
        for (;;) {
            Slot& slot = slots[index];
            if (!slot.used) return nullptr;
            if (slot.key == key) return &slot.value;
            index = (index + 1) & mask;
        }
    }

    const V* find(uint64_t key) const {
        if (slots.empty()) return nullptr;
        const size_t mask = slots.size() - 1;
        size_t index = hash(key) & mask;
        for (;;) {
            const Slot& slot = slots[index];
            if (!slot.used) return nullptr;
            if (slot.key == key) return &slot.value;
            index = (index + 1) & mask;
        }
    }

    V& insert(uint64_t key, const V& value) {
        if (slots.empty()) {
            size_t capacity = 2;
            while (capacity < initial) capacity <<= 1;
            if (capacity > maximum) capacity = maximum;
            slots.resize(capacity);
        }
        if ((count + 1) * 4 >= slots.size() * 3) {
            if (slots.size() < maximum)
                rehash(slots.size() * 2);
            else
                clear();
        }
        const size_t mask = slots.size() - 1;
        size_t index = hash(key) & mask;
        for (;;) {
            Slot& slot = slots[index];
            if (!slot.used) {
                slot.used = true;
                slot.key = key;
                slot.value = value;
                ++count;
                return slot.value;
            }
            if (slot.key == key) return slot.value;
            index = (index + 1) & mask;
        }
    }

    void reserve(size_t desired) {
        if (desired <= slots.size() || slots.size() == maximum) return;
        size_t capacity = slots.empty() ? 2 : slots.size();
        while (capacity < desired && capacity < maximum) capacity <<= 1;
        if (capacity > maximum) capacity = maximum;
        if (desired > maximum) capacity = maximum;
        if (capacity <= slots.size()) return;
        if (slots.empty())
            slots.resize(capacity);
        else
            rehash(capacity);
    }

    void clear() {
        for (auto& slot : slots) slot.used = false;
        count = 0;
    }

    size_t size() const { return count; }

   private:
    struct Slot {
        uint64_t key = 0;
        V value{};
        bool used = false;
    };

    static uint64_t hash(uint64_t value) {
        value += 0x9e3779b97f4a7c15ULL;
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31);
    }

    void rehash(size_t capacity) {
        if (capacity > maximum) capacity = maximum;
        std::vector<Slot> next(capacity);
        const size_t mask = capacity - 1;
        for (const auto& slot : slots) {
            if (!slot.used) continue;
            size_t index = hash(slot.key) & mask;
            while (next[index].used) index = (index + 1) & mask;
            next[index] = slot;
        }
        slots = std::move(next);
    }

    std::vector<Slot> slots;
    size_t count = 0;
    size_t initial = 16;
    size_t maximum = 1u << 16;
};
