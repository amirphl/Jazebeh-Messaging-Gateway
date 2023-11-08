#include "domain/money.hpp"

#include <gtest/gtest.h>

#include <limits>

namespace jazebeh {
namespace {

TEST(MoneyTest, CheckedArithmeticRejectsEveryOverflowBeforeUse) {
    constexpr auto maximum = std::numeric_limits<Toman>::max();
    constexpr auto minimum = std::numeric_limits<Toman>::min();
    EXPECT_THROW(static_cast<void>(checked_add(maximum, 1)), std::overflow_error);
    EXPECT_THROW(static_cast<void>(checked_subtract(minimum, 1)), std::overflow_error);
    EXPECT_THROW(static_cast<void>(checked_multiply(maximum, 2)), std::overflow_error);
    EXPECT_THROW(static_cast<void>(checked_negate(minimum)), std::overflow_error);
    EXPECT_EQ(checked_add(100, 50), 150);
    EXPECT_EQ(checked_subtract(100, 50), 50);
    EXPECT_EQ(checked_multiply(100, 3), 300);
}

}  // namespace
}  // namespace jazebeh
