#include "application/runtime.hpp"

#include <gtest/gtest.h>

#include <chrono>

#include "application/health_service.hpp"

using namespace std::chrono_literals;

namespace jazebeh {
namespace {

class TestLease final : public ILease {
   public:
    void release() noexcept override { ++released; }
    int released{0};
};

TEST(RuntimeTest, BoundsInFlightWork) {
    Runtime runtime{1};
    auto first = runtime.try_acquire();
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(runtime.try_acquire(), nullptr);
    first.reset();
    EXPECT_NE(runtime.try_acquire(), nullptr);
}

TEST(RuntimeTest, StopRejectsWorkAndDrainCompletes) {
    Runtime runtime{2};
    auto in_flight = runtime.try_acquire();
    runtime.request_stop();
    EXPECT_EQ(runtime.try_acquire(), nullptr);
    EXPECT_TRUE(runtime.stopping());
    in_flight.reset();
    EXPECT_TRUE(runtime.drain(100ms));
}

TEST(RuntimeTest, DrainTimesOutWhenWorkDoesNotFinish) {
    Runtime runtime{1};
    auto in_flight = runtime.try_acquire();
    EXPECT_FALSE(runtime.drain(10ms));
    in_flight.reset();
    EXPECT_TRUE(runtime.drain(10ms));
}

TEST(RuntimeTest, HealthServiceCloseInterruptsPollingInterval) {
    Logger logger{Role::api, "test", "off"};
    config::Observability options;
    options.enabled = false;
    Telemetry telemetry{Role::api, "test", logger.host(), options};
    HealthService health{{}, 5s, logger, telemetry};
    health.start();
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!health.snapshot().ready && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
    }
    ASSERT_TRUE(health.snapshot().ready);
    const auto start = std::chrono::steady_clock::now();
    health.close();
    EXPECT_LT(std::chrono::steady_clock::now() - start, 1s);
}

TEST(RuntimeTest, ReleasesRegisteredLeases) {
    Runtime runtime{1};
    auto lease = std::make_shared<TestLease>();
    runtime.add_lease(lease);
    runtime.release_leases();
    runtime.release_leases();
    EXPECT_EQ(lease->released, 1);
}

}  // namespace
}  // namespace jazebeh
