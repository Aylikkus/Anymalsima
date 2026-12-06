#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace anym::sha256 {

// Minimal SHA-256 used for cache fingerprints where collision or preimage
// resistance matters (generated item icons). FNV-1a stays the shared,
// non-cryptographic choice for world seeds and short lookup keys.
inline std::array<std::uint8_t, 32> digest(std::string_view input) {
    static constexpr std::array<std::uint32_t, 64> k = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
        0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
        0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
        0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
        0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
        0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
        0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
        0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
        0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
        0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

    std::array<std::uint32_t, 8> state = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u,
                                          0xa54ff53au, 0x510e527fu, 0x9b05688cu,
                                          0x1f83d9abu, 0x5be0cd19u};

    std::array<std::uint8_t, 64> block{};
    const auto rotateRight = [](std::uint32_t value, int bits) {
        return (value >> bits) | (value << (32 - bits));
    };

    const auto compress = [&](const std::uint8_t* bytes) {
        std::array<std::uint32_t, 64> words{};
        for (int i = 0; i < 16; ++i) {
            words[static_cast<std::size_t>(i)] =
                (std::uint32_t(bytes[i * 4]) << 24) |
                (std::uint32_t(bytes[i * 4 + 1]) << 16) |
                (std::uint32_t(bytes[i * 4 + 2]) << 8) |
                std::uint32_t(bytes[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 =
                rotateRight(words[static_cast<std::size_t>(i - 15)], 7) ^
                rotateRight(words[static_cast<std::size_t>(i - 15)], 18) ^
                (words[static_cast<std::size_t>(i - 15)] >> 3);
            const std::uint32_t s1 =
                rotateRight(words[static_cast<std::size_t>(i - 2)], 17) ^
                rotateRight(words[static_cast<std::size_t>(i - 2)], 19) ^
                (words[static_cast<std::size_t>(i - 2)] >> 10);
            words[static_cast<std::size_t>(i)] =
                words[static_cast<std::size_t>(i - 16)] + s0 +
                words[static_cast<std::size_t>(i - 7)] + s1;
        }

        std::uint32_t a = state[0];
        std::uint32_t b = state[1];
        std::uint32_t c = state[2];
        std::uint32_t d = state[3];
        std::uint32_t e = state[4];
        std::uint32_t f = state[5];
        std::uint32_t g = state[6];
        std::uint32_t h = state[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t s1 =
                rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
            const std::uint32_t choose = (e & f) ^ (~e & g);
            const std::uint32_t temp1 = h + s1 + choose +
                                        k[static_cast<std::size_t>(i)] +
                                        words[static_cast<std::size_t>(i)];
            const std::uint32_t s0 =
                rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    };

    const std::uint64_t bitLength =
        static_cast<std::uint64_t>(input.size()) * 8u;
    std::size_t offset = 0;
    for (; offset + 64 <= input.size(); offset += 64)
        compress(reinterpret_cast<const std::uint8_t*>(input.data()) + offset);

    block.fill(0);
    const std::size_t remaining = input.size() - offset;
    for (std::size_t i = 0; i < remaining; ++i)
        block[i] = static_cast<std::uint8_t>(input[offset + i]);
    block[remaining] = 0x80;
    if (remaining >= 56) {
        compress(block.data());
        block.fill(0);
    }
    for (int i = 0; i < 8; ++i) {
        block[56 + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>(bitLength >> (56 - i * 8));
    }
    compress(block.data());

    std::array<std::uint8_t, 32> result{};
    for (std::size_t i = 0; i < state.size(); ++i) {
        result[i * 4] = static_cast<std::uint8_t>(state[i] >> 24);
        result[i * 4 + 1] = static_cast<std::uint8_t>(state[i] >> 16);
        result[i * 4 + 2] = static_cast<std::uint8_t>(state[i] >> 8);
        result[i * 4 + 3] = static_cast<std::uint8_t>(state[i]);
    }
    return result;
}

inline std::string hexDigest(std::string_view input) {
    static constexpr char hex[] = "0123456789abcdef";
    const auto bytes = digest(input);
    std::string result;
    result.reserve(bytes.size() * 2);
    for (std::uint8_t byte : bytes) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 0x0f]);
    }
    return result;
}

}  // namespace anym::sha256
