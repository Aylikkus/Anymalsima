#pragma once

#include <cstdint>
#include <string_view>

namespace stable_hash {

// Use for persisted or shared hashes of byte strings that must agree across
// machines. FNV-1a is non-cryptographic and processes bytes serially, making
// it a good fit for occasional short inputs such as world seeds.
constexpr uint64_t fnv1a64(std::string_view bytes) {
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char byte : bytes) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return hash;
}

}  // namespace stable_hash
