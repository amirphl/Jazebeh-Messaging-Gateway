#include "domain/crypto.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace jazebeh {
namespace {

constexpr int scrypt_n = 32768;
constexpr int scrypt_r = 8;
constexpr int scrypt_p = 1;
constexpr std::uint64_t scrypt_max_memory = std::uint64_t{64} * 1024U * 1024U;
constexpr char base64url_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

unsigned int from_hex(const char character) {
    if (character >= '0' && character <= '9') {
        return static_cast<unsigned int>(character - '0');
    }
    if (character >= 'a' && character <= 'f') {
        return static_cast<unsigned int>(character - 'a') + 10U;
    }
    if (character >= 'A' && character <= 'F') {
        return static_cast<unsigned int>(character - 'A') + 10U;
    }
    throw std::invalid_argument{"invalid hexadecimal value"};
}

}  // namespace

std::vector<std::byte> random_bytes(const std::size_t count) {
    if (count == 0 || count > 1024) {
        throw std::invalid_argument{"random byte count must be between 1 and 1024"};
    }
    std::vector<std::byte> result(count);
    if (RAND_bytes(reinterpret_cast<unsigned char*>(result.data()), static_cast<int>(count)) != 1) {
        throw std::runtime_error{"secure random generator failed"};
    }
    return result;
}

std::string hex_encode(const std::byte* data, const std::size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (std::size_t index = 0; index < size; ++index) {
        const auto value = std::to_integer<unsigned int>(data[index]);
        result.push_back(digits[value >> 4U]);
        result.push_back(digits[value & 0x0fU]);
    }
    return result;
}

std::vector<std::byte> hex_decode(const std::string_view value) {
    if (value.empty() || value.size() % 2 != 0) {
        throw std::invalid_argument{"invalid hexadecimal value length"};
    }
    std::vector<std::byte> result(value.size() / 2);
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto high = from_hex(value[index * 2]);
        const auto low = from_hex(value[(index * 2) + 1]);
        result[index] = static_cast<std::byte>((high << 4U) | low);
    }
    return result;
}

std::string random_hex(const std::size_t byte_count) {
    const auto bytes = random_bytes(byte_count);
    return hex_encode(bytes.data(), bytes.size());
}

std::string generate_uuid() {
    auto bytes = random_bytes(16);
    bytes[6] = (bytes[6] & std::byte{0x0f}) | std::byte{0x40};
    bytes[8] = (bytes[8] & std::byte{0x3f}) | std::byte{0x80};
    const auto hex = hex_encode(bytes.data(), bytes.size());
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" +
           hex.substr(16, 4) + "-" + hex.substr(20);
}

bool is_uuid(const std::string_view value) {
    if (value.size() != 36 || value[8] != '-' || value[13] != '-' || value[18] != '-' ||
        value[23] != '-') {
        return false;
    }
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            continue;
        }
        if (std::isxdigit(static_cast<unsigned char>(value[index])) == 0) {
            return false;
        }
    }
    return true;
}

std::string sha256_hex(const std::string_view value) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest.data());
    return hex_encode(reinterpret_cast<const std::byte*>(digest.data()), digest.size());
}

std::string generate_api_key() { return "jzb_" + random_hex(32); }

std::array<std::byte, 16> api_key_salt() {
    const auto bytes = random_bytes(16);
    std::array<std::byte, 16> result{};
    std::ranges::copy(bytes, result.begin());
    return result;
}

std::array<std::byte, 32> hash_api_key(const std::string_view api_key,
                                       const std::array<std::byte, 16>& salt) {
    std::array<std::byte, 32> result{};
    if (EVP_PBE_scrypt(api_key.data(), api_key.size(),
                       reinterpret_cast<const unsigned char*>(salt.data()), salt.size(), scrypt_n,
                       scrypt_r, scrypt_p, scrypt_max_memory,
                       reinterpret_cast<unsigned char*>(result.data()), result.size()) != 1) {
        throw std::runtime_error{"API key derivation failed"};
    }
    return result;
}

bool constant_time_equal(const std::byte* left, const std::byte* right,
                         const std::size_t size) noexcept {
    return CRYPTO_memcmp(left, right, size) == 0;
}

std::string base64url_encode(const std::string_view value) {
    std::string result;
    result.reserve(((value.size() * 4) + 2) / 3);
    std::uint32_t buffer = 0;
    unsigned int bits = 0;
    for (const char raw_character : value) {
        const auto character = static_cast<unsigned char>(raw_character);
        buffer = (buffer << 8U) | character;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            result.push_back(base64url_alphabet[(buffer >> bits) & 0x3fU]);
        }
    }
    if (bits > 0) {
        result.push_back(base64url_alphabet[(buffer << (6 - bits)) & 0x3fU]);
    }
    return result;
}

std::string base64url_decode(const std::string_view value) {
    std::array<int, 256> reverse{};
    reverse.fill(-1);
    for (std::size_t index = 0; index < 64; ++index) {
        reverse[static_cast<unsigned char>(base64url_alphabet[index])] = static_cast<int>(index);
    }
    std::string result;
    std::uint32_t buffer = 0;
    unsigned int bits = 0;
    for (const char raw_character : value) {
        const auto character = static_cast<unsigned char>(raw_character);
        if (reverse[character] < 0) {
            throw std::invalid_argument{"invalid base64url cursor"};
        }
        buffer = (buffer << 6U) | static_cast<unsigned int>(reverse[character]);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            result.push_back(static_cast<char>((buffer >> bits) & 0xffU));
        }
    }
    if (bits >= 6 || ((buffer & ((1U << bits) - 1U)) != 0)) {
        throw std::invalid_argument{"invalid base64url cursor padding"};
    }
    return result;
}

}  // namespace jazebeh
