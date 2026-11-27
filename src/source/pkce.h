#pragma once

// PKCE (RFC 7636) иhelpers: SHA-256 и base64url. Чистая логика без платформы,
// поэтому код-челлендж можно проверить на тестовых векторах офлайн. Секрет
// клиента и токены здесь не живут — только преобразование verifier -> challenge.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace slmm {
namespace source {
namespace detail {

inline std::uint32_t rotr32(std::uint32_t value, int bits) {
    return (value >> bits) | (value << (32 - bits));
}

// Поворот вправо и константы SHA-256 по FIPS 180-4.
inline std::array<std::uint32_t, 64> sha256Constants() {
    return {{
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    }};
}

}  // namespace detail

inline std::array<unsigned char, 32> sha256(std::string_view input) {
    static const auto k = detail::sha256Constants();
    std::uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                          0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

    std::string msg(input);
    const std::uint64_t bitLength = static_cast<std::uint64_t>(msg.size()) * 8u;
    msg.push_back(static_cast<char>(0x80));
    while (msg.size() % 64 != 56) msg.push_back(static_cast<char>(0));
    for (int byte = 7; byte >= 0; --byte) {
        msg.push_back(static_cast<char>((bitLength >> (byte * 8)) & 0xffu));
    }

    for (std::size_t offset = 0; offset < msg.size(); offset += 64) {
        std::uint32_t w[64] = {};
        for (int i = 0; i < 16; ++i) {
            const std::size_t at = offset + static_cast<std::size_t>(i) * 4;
            w[i] = (static_cast<std::uint32_t>(static_cast<unsigned char>(msg[at])) << 24) |
                   (static_cast<std::uint32_t>(static_cast<unsigned char>(msg[at + 1])) << 16) |
                   (static_cast<std::uint32_t>(static_cast<unsigned char>(msg[at + 2])) << 8) |
                   (static_cast<std::uint32_t>(static_cast<unsigned char>(msg[at + 3])));
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 =
                detail::rotr32(w[i - 15], 7) ^ detail::rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = detail::rotr32(w[i - 2], 17) ^ detail::rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        std::uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t s1 = detail::rotr32(e, 6) ^ detail::rotr32(e, 11) ^ detail::rotr32(e, 25);
            const std::uint32_t choose = (e & f) ^ (~e & g);
            const std::uint32_t temp1 = hh + s1 + choose + k[i] + w[i];
            const std::uint32_t s0 = detail::rotr32(a, 2) ^ detail::rotr32(a, 13) ^ detail::rotr32(a, 22);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + majority;
            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }

    std::array<unsigned char, 32> digest{};
    for (int i = 0; i < 8; ++i) {
        for (int byte = 0; byte < 4; ++byte) {
            digest[static_cast<std::size_t>(i) * 4 + static_cast<std::size_t>(byte)] =
                static_cast<unsigned char>((h[i] >> (24 - byte * 8)) & 0xffu);
        }
    }
    return digest;
}

// base64url без падления (RFC 7636 требует именно его).
inline std::string base64UrlEncode(const unsigned char* data, std::size_t size) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve((size * 4) / 3 + 4);
    for (std::size_t i = 0; i < size; i += 3) {
        std::uint32_t value = static_cast<std::uint32_t>(data[i]) << 16;
        if (i + 1 < size) value |= static_cast<std::uint32_t>(data[i + 1]) << 8;
        if (i + 2 < size) value |= static_cast<std::uint32_t>(data[i + 2]);
        out.push_back(alphabet[(value >> 18) & 63u]);
        out.push_back(alphabet[(value >> 12) & 63u]);
        if (i + 1 < size) out.push_back(alphabet[(value >> 6) & 63u]);
        if (i + 2 < size) out.push_back(alphabet[value & 63u]);
    }
    return out;
}

inline std::string pkceChallenge(std::string_view verifier) {
    const auto digest = sha256(verifier);
    return base64UrlEncode(digest.data(), digest.size());
}

// verifier из произвольных байт: переводим в алфавит unreserved (RFC 3986).
inline std::string pkceVerifierFromBytes(const unsigned char* data, std::size_t size) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
    std::string out;
    out.reserve(size);
    for (std::size_t i = 0; i < size; ++i) out.push_back(alphabet[data[i] % (sizeof(alphabet) - 1)]);
    return out;
}

}  // namespace source
}  // namespace slmm
