#include <gtest/gtest.h>

#include <chrono>

#include "adapters/postgresql.hpp"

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
}  // namespace
}  // namespace jazebeh
