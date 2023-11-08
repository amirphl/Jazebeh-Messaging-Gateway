#include <gtest/gtest.h>

#include <jazebeh/version.hpp>
#include <string_view>

TEST(VersionTest, HasExpectedApplicationName) {
    EXPECT_EQ(jazebeh::application_name, "jazebeh-gateway");
}

TEST(VersionTest, VersionIsNotEmpty) { EXPECT_FALSE(jazebeh::version.empty()); }
