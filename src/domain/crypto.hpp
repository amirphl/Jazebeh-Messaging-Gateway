#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace jazebeh {

[[nodiscard]] std::vector<std::byte> random_bytes(std::size_t count);
[[nodiscard]] std::string random_hex(std::size_t byte_count);
[[nodiscard]] std::string generate_uuid();
[[nodiscard]] bool is_uuid(std::string_view value);
[[nodiscard]] std::string sha256_hex(std::string_view value);
[[nodiscard]] std::string generate_api_key();
[[nodiscard]] std::array<std::byte, 16> api_key_salt();
[[nodiscard]] std::array<std::byte, 32> hash_api_key(std::string_view api_key,
                                                     const std::array<std::byte, 16>& salt);
[[nodiscard]] bool constant_time_equal(const std::byte* left, const std::byte* right,
                                       std::size_t size) noexcept;
[[nodiscard]] std::string hex_encode(const std::byte* data, std::size_t size);
[[nodiscard]] std::vector<std::byte> hex_decode(std::string_view value);
[[nodiscard]] std::string base64url_encode(std::string_view value);
[[nodiscard]] std::string base64url_decode(std::string_view value);

}  // namespace jazebeh
