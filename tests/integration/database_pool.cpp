#include <gtest/gtest.h>

#include <barrier>
#include <chrono>
#include <future>
#include <limits>
#include <thread>

#include "adapters/postgresql.hpp"
#include "adapters/redis_rate_limiter.hpp"
#include "application/service_error.hpp"
#include "ports/pricing_policy.hpp"

namespace jazebeh {
namespace {

using namespace std::chrono_literals;

TEST(DatabasePool, AppliesSessionLimitsBoundsContentionAndRollsBack) {
    config::Database config;
    config.port = 15432;
    config.statement_timeout_ms = 500;
    config.lock_timeout_ms = 200;
    Database database{config, Role::admin, 1};
    auto context = OperationContext::create(10s);
    auto transaction = database.begin(context);
    const auto settings = transaction.execute(
        context,
        "SELECT current_setting('statement_timeout'), current_setting('lock_timeout'), "
        "current_setting('transaction_isolation')");
    EXPECT_EQ(settings[0][0].as<std::string>(), "500ms");
    EXPECT_EQ(settings[0][1].as<std::string>(), "200ms");
    EXPECT_EQ(settings[0][2].as<std::string>(), "read committed");
    transaction.execute(context, "CREATE TEMP TABLE gateway_pool_rollback_test(id integer)");
    const auto start = std::chrono::steady_clock::now();
    EXPECT_THROW(static_cast<void>(database.begin(context)), drogon::orm::TimeoutError);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 3s);
    transaction.rollback();
    const auto check = database.execute(
        context, "SELECT to_regclass('pg_temp.gateway_pool_rollback_test') IS NULL");
    EXPECT_TRUE(check[0][0].as<bool>());
}

TEST(DatabasePool, DeterministicPricingValidatesSegmentsAndUsesCheckedArithmetic) {
    config::Database config;
    config.port = 15432;
    Database database{config, Role::admin, 1};
    auto context = OperationContext::create(10s);
    auto transaction = database.begin(context);
    DeterministicPricingPolicy pricing{25};
    PricingInput input;
    input.segment_count = 3;
    const auto quote = pricing.quote(transaction, context, input);
    EXPECT_EQ(quote.amount_toman, 75);
    EXPECT_TRUE(quote.rule_id.empty());
    EXPECT_EQ(quote.rule_version, "test-v1");
    EXPECT_EQ(quote.breakdown["segment_count"], 3);
    input.segment_count = 0;
    EXPECT_THROW(static_cast<void>(pricing.quote(transaction, context, input)), ServiceError);
    input.segment_count = 3;
    const DeterministicPricingPolicy overflowing{std::numeric_limits<Toman>::max()};
    EXPECT_THROW(static_cast<void>(overflowing.quote(transaction, context, input)),
                 std::overflow_error);
    transaction.rollback();
}

TEST(DatabasePool, ProviderLimitsAreAtomicAcrossIndependentClients) {
    std::this_thread::sleep_for(2100ms);
    config::Redis redis;
    redis.port = 16379;
    redis.command_timeout_ms = 500;
    config::Candoo provider;
    provider.max_messages_per_second = 100;
    RedisRateLimiter first{redis, config::RateLimit{}, provider};
    RedisRateLimiter second{redis, config::RateLimit{}, provider};
    std::barrier ready{3};
    const auto consume = [&ready](RedisRateLimiter& limiter) {
        const auto context = OperationContext::create(10s);
        ready.arrive_and_wait();
        return limiter.consume_provider(context, 60).allowed;
    };
    auto left = std::async(std::launch::async, consume, std::ref(first));
    auto right = std::async(std::launch::async, consume, std::ref(second));
    ready.arrive_and_wait();
    EXPECT_NE(left.get(), right.get());

    config::Candoo requests;
    requests.max_messages_per_second = 100;
    requests.max_requests_per_second = 1;
    RedisRateLimiter request_first{redis, config::RateLimit{}, requests};
    RedisRateLimiter request_second{redis, config::RateLimit{}, requests};
    const auto consume_request = [&ready](RedisRateLimiter& limiter) {
        const auto context = OperationContext::create(10s);
        ready.arrive_and_wait();
        return limiter.consume_provider_request(context).allowed;
    };
    left = std::async(std::launch::async, consume_request, std::ref(request_first));
    right = std::async(std::launch::async, consume_request, std::ref(request_second));
    ready.arrive_and_wait();
    EXPECT_NE(left.get(), right.get());

    auto context = OperationContext::create(10s);
    EXPECT_FALSE(request_first.consume_provider(context, 40).allowed);
    RedisRateLimiter messages_only{redis, config::RateLimit{}, provider};
    EXPECT_TRUE(messages_only.consume_provider(context, 40).allowed);

    std::this_thread::sleep_for(2100ms);
    requests.max_requests_per_second = 2;
    RedisRateLimiter combined{redis, config::RateLimit{}, requests};
    ASSERT_TRUE(combined.consume_provider(context, 100).allowed);
    EXPECT_FALSE(combined.consume_provider(context, 1).allowed);
    EXPECT_TRUE(combined.consume_provider_request(context).allowed);
    EXPECT_FALSE(combined.consume_provider_request(context).allowed);
}

TEST(DatabasePool, ProviderLimitCoversTheEntireRollingSecond) {
    config::Redis redis;
    redis.port = 16379;
    config::Candoo provider;
    provider.max_messages_per_second = 2;
    RedisRateLimiter limiter{redis, config::RateLimit{}, provider};
    std::this_thread::sleep_for(2100ms);
    auto context = OperationContext::create(10s);
    ASSERT_TRUE(limiter.consume_provider(context, 2).allowed);
    std::this_thread::sleep_for(600ms);
    EXPECT_FALSE(limiter.consume_provider(context, 1).allowed);
}
}  // namespace
}  // namespace jazebeh
