#include "domain/crypto.hpp"

#include <gtest/gtest.h>

#include <string>

namespace jazebeh {
namespace {

TEST(CryptoTest, GeneratesUuidAndHighEntropyKeys) {
    const auto id = generate_uuid();
    ASSERT_EQ(id.size(), 36);
    EXPECT_EQ(id[14], '4');
    EXPECT_NE(generate_uuid(), id);
    const auto first = generate_api_key();
    const auto second = generate_api_key();
    EXPECT_EQ(first.size(), 68);
    EXPECT_NE(first, second);
    EXPECT_EQ(first.substr(0, 4), "jzb_");
}

TEST(CryptoTest, ApiKeyHashIsSaltedAndConstantTimeComparable) {
    const auto key = generate_api_key();
    const auto salt = api_key_salt();
    const auto first = hash_api_key(key, salt);
    const auto second = hash_api_key(key, salt);
    EXPECT_TRUE(constant_time_equal(first.data(), second.data(), first.size()));
    const auto other = hash_api_key(key, api_key_salt());
    EXPECT_FALSE(constant_time_equal(first.data(), other.data(), first.size()));
    EXPECT_EQ(hex_decode(hex_encode(salt.data(), salt.size())).size(), salt.size());
}

TEST(CryptoTest, HashesAndEncodesCanonicalValues) {
    EXPECT_EQ(sha256_hex("abc"),
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    for (const std::string& value : {std::string{}, std::string{"f"}, std::string{"fo"},
                                     std::string{"foo"}, std::string{"cursor-with-uuid"}}) {
        EXPECT_EQ(base64url_decode(base64url_encode(value)), value);
    }
    EXPECT_THROW(static_cast<void>(base64url_decode("not+urlsafe")), std::invalid_argument);
}

}  // namespace
}  // namespace jazebeh
