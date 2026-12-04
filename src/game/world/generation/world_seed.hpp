#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "utils/stable_hash.hpp"

namespace world_seed {
inline bool space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

inline std::optional<uint64_t> parse(std::string_view text) {
    size_t first = 0;
    while (first < text.size() && space(text[first])) ++first;
    size_t last = text.size();
    while (last > first && space(text[last - 1])) --last;
    if (first == last) return std::nullopt;

    uint64_t base = 10;
    if (last - first > 2 && text[first] == '0' &&
        (text[first + 1] == 'x' || text[first + 1] == 'X')) {
        base = 16;
        first += 2;
    }

    uint64_t value = 0;
    for (size_t i = first; i < last; ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        uint64_t digit;
        if (c >= '0' && c <= '9')
            digit = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f')
            digit = c - 'a' + 10;
        else if (base == 16 && c >= 'A' && c <= 'F')
            digit = c - 'A' + 10;
        else
            return std::nullopt;
        if (value > (UINT64_MAX - digit) / base) return std::nullopt;
        value = value * base + digit;
    }
    return value;
}

// Empty input leaves seed selection to the caller. Preserve numeric seeds
// and hash other nonempty input as the original UTF-8 bytes.
inline std::optional<uint64_t> fromText(std::string_view text) {
    if (text.empty()) return std::nullopt;
    if (auto number = parse(text)) return number;
    return stable_hash::fnv1a64(text);
}

inline std::string format(uint64_t seed) { return std::to_string(seed); }
}  // namespace world_seed
