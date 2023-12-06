#include "application/retry_policy.hpp"

#include <gtest/gtest.h>

#include <thread>

namespace jazebeh {
namespace {

TEST(RetryPolicyTest, AppliesBoundedExponentialFullJitter) {
    RetryPolicy zero{std::chrono::milliseconds{100}, std::chrono::milliseconds{500},
                     [] { return 0.0; }};
    EXPECT_EQ(zero.delay(1).count(), 0);
    EXPECT_EQ(zero.delay(4).count(), 0);
    RetryPolicy maximum{std::chrono::milliseconds{100}, std::chrono::milliseconds{500},
                        [] { return 1.0; }};
    EXPECT_EQ(maximum.delay(1).count(), 100);
    EXPECT_EQ(maximum.delay(2).count(), 200);
    EXPECT_EQ(maximum.delay(3).count(), 400);
    EXPECT_EQ(maximum.delay(4).count(), 500);
    EXPECT_EQ(maximum.delay(20).count(), 500);
    EXPECT_THROW(static_cast<void>(zero.delay(0)), std::invalid_argument);
}

TEST(CircuitBreakerTest, OpensAndRecoversAfterSingleHalfOpenProbe) {
    CircuitBreaker circuit{2, std::chrono::milliseconds{1}};
    circuit.record_failure();
    EXPECT_TRUE(circuit.allow_request());
    circuit.record_failure();
    EXPECT_TRUE(circuit.open());
    EXPECT_EQ(circuit.state(), CircuitState::open);
    EXPECT_FALSE(circuit.allow_request());
    std::this_thread::sleep_for(std::chrono::milliseconds{2});
    EXPECT_TRUE(circuit.allow_request());
    EXPECT_EQ(circuit.state(), CircuitState::half_open);
    EXPECT_FALSE(circuit.allow_request());
    circuit.record_failure();
    EXPECT_EQ(circuit.state(), CircuitState::open);
    EXPECT_FALSE(circuit.allow_request());
    std::this_thread::sleep_for(std::chrono::milliseconds{2});
    EXPECT_TRUE(circuit.allow_request());
    circuit.record_success();
    EXPECT_FALSE(circuit.open());
    EXPECT_EQ(circuit.state(), CircuitState::closed);
}

}  // namespace
}  // namespace jazebeh
