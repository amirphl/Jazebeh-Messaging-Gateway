#include "domain/context.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <future>

#include "domain/role.hpp"

using namespace std::chrono_literals;

namespace jazebeh {
namespace {

OperationContext context_with_timeout(const std::chrono::milliseconds timeout,
                                      StopToken token = {}) {
    return OperationContext::create(timeout, std::move(token));
}

TEST(ContextTest, CreatesRequestCorrelationAndTraceIdentity) {
    const auto context = context_with_timeout(100ms);
    EXPECT_EQ(context.request_id().size(), 32);
    EXPECT_EQ(context.correlation_id(), context.request_id());
    EXPECT_EQ(context.trace().trace_id.size(), 32);
    EXPECT_EQ(context.trace().span_id.size(), 16);
    EXPECT_GT(context.remaining().count(), 0);
}

TEST(ContextTest, DeadlineExpiresAsynchronousWait) {
    const auto context = context_with_timeout(20ms);
    EXPECT_EQ(context.wait_for(100ms), WaitResult::deadline_exceeded);
    EXPECT_THROW(context.throw_if_cancelled(), ContextException);
}

TEST(ContextTest, CancellationInterruptsAsynchronousWait) {
    StopSource source;
    const auto context = context_with_timeout(5s, source.token());
    auto waiter = std::async(std::launch::async, [&context] { return context.wait_for(5s); });
    std::this_thread::sleep_for(20ms);
    source.request_stop();
    ASSERT_EQ(waiter.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(waiter.get(), WaitResult::cancelled);
    EXPECT_THROW(context.throw_if_cancelled(), ContextException);
}

TEST(ContextTest, StopTokenPropagatesBetweenExplicitContexts) {
    StopSource source;
    auto first = context_with_timeout(5s, source.token());
    auto second = context_with_timeout(5s, source.token());
    source.request_stop();
    EXPECT_THROW(first.throw_if_cancelled(), ContextException);
    EXPECT_THROW(second.throw_if_cancelled(), ContextException);
}

TEST(ContextTest, SafeMetadataRejectsSensitiveKeys) {
    auto context = context_with_timeout(100ms);
    context.set_metadata("stage", "test");
    EXPECT_EQ(context.metadata().at("stage"), "test");
    const std::array keys{"api_key", "API_KEY",  "api-key",  "ApiKey",
                          "APIKEY",  "Password", "recipient"};
    for (const auto* const key : keys) {
        EXPECT_THROW(context.set_metadata(key, "not-allowed"), std::invalid_argument) << key;
    }
}

TEST(ContextTest, MetadataCannotReplaceStructuredLogFields) {
    auto context = context_with_timeout(100ms);
    const std::array fields{"timestamp", "level",   "role",       "version",
                            "host",      "event",   "request_id", "correlation_id",
                            "trace_id",  "span_id", "tenant_id"};
    for (const auto* const field : fields) {
        EXPECT_THROW(context.set_metadata(field, "replacement"), std::invalid_argument) << field;
    }
    EXPECT_THROW(context.set_metadata("Trace_Id", "replacement"), std::invalid_argument);
}

TEST(ContextTest, JobContextDelegatesToExplicitOperation) {
    auto job = JobContext::create("submit-worker", 100ms);
    EXPECT_TRUE(job.job_id().starts_with("submit-worker-"));
    EXPECT_EQ(job.operation().request_id(), job.job_id());
}

TEST(RoleTest, ParsesEveryIndependentRole) {
    EXPECT_EQ(parse_role("api"), Role::api);
    EXPECT_EQ(parse_role("outbox-relay"), Role::outbox_relay);
    EXPECT_EQ(parse_role("submit-worker"), Role::submit_worker);
    EXPECT_EQ(parse_role("status-worker"), Role::status_worker);
    EXPECT_EQ(parse_role("inbound-sync-worker"), Role::inbound_sync_worker);
    EXPECT_EQ(parse_role("refund-worker"), Role::refund_worker);
    EXPECT_EQ(parse_role("admin"), Role::admin);
    EXPECT_THROW(parse_role("unknown"), std::invalid_argument);
}

}  // namespace
}  // namespace jazebeh
