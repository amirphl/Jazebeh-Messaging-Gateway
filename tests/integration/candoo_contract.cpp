#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "adapters/candoo_adapter.hpp"
#include "application/service_error.hpp"
#include "domain/message.hpp"

namespace jazebeh {
namespace {

std::string environment_or(const char* const name, const char* const fallback) {
    const auto* const value = std::getenv(name);
    return value == nullptr ? fallback : value;
}

std::int64_t environment_or(const char* const name, const std::int64_t fallback) {
    const auto* const value = std::getenv(name);
    return value == nullptr ? fallback : std::stoll(value);
}

std::int64_t require_provider_message_id(const ProviderSubmission& submission) {
    if (!submission.provider_message_id) {
        throw std::runtime_error{"accepted submission lacks a provider message ID"};
    }
    return *submission.provider_message_id;
}

ProviderMessage make_message(const std::int64_t customer_id, std::string body = "contract") {
    return ProviderMessage{
        .message_id = "message-" + std::to_string(customer_id),
        .accepted_at = "2026-01-01T00:00:00Z",
        .customer_id = customer_id,
        .sender_number = environment_or("JAZEBEH_TEST_CANDOO_SENDER", "982100009999"),
        .recipient = environment_or("JAZEBEH_TEST_CANDOO_RECIPIENT", "989121234567"),
        .body = std::move(body),
        .message_type = 1,
        .provider_retry_count = 2,
        .validity_period_seconds = 3600};
}

class CandooContract : public testing::Test {
   protected:
    static void SetUpTestSuite() {
        const auto* const url = std::getenv("JAZEBEH_TEST_CANDOO_BASE_URL");
        ASSERT_NE(url, nullptr);
        config = std::make_unique<config::Candoo>();
        redis = std::make_unique<config::Redis>();
        auto& settings = *config;
        settings.base_url = url;
        settings.api_key =
            config::Secret{environment_or("JAZEBEH_TEST_CANDOO_API_KEY", "contract-test-key")};
        settings.max_messages_per_second = environment_or("JAZEBEH_TEST_CANDOO_MPS", 10000);
        settings.max_requests_per_second = environment_or("JAZEBEH_TEST_CANDOO_RPS", 10000);
        settings.max_in_flight_requests = 4;
        // The local mock needs short timeouts so its artificial 2s delay is
        // observed as a timeout; real sandbox runs override both via the runner.
        settings.request_timeout_ms =
            environment_or("JAZEBEH_TEST_CANDOO_REQUEST_TIMEOUT_MS", 200);
        settings.connect_timeout_ms =
            environment_or("JAZEBEH_TEST_CANDOO_CONNECT_TIMEOUT_MS", 500);
        redis->host = "127.0.0.1";
        redis->port = 16379;
        redis->command_timeout_ms = 500;
    }

    std::unique_ptr<CandooAdapter> adapter() {
        limiter = std::make_unique<RedisRateLimiter>(*redis, config::RateLimit{}, *config);
        return std::make_unique<CandooAdapter>(*config, *limiter);
    }

    static std::unique_ptr<config::Candoo> config;
    static std::unique_ptr<config::Redis> redis;
    std::unique_ptr<RedisRateLimiter> limiter;
};

std::unique_ptr<config::Candoo> CandooContract::config;
std::unique_ptr<config::Redis> CandooContract::redis;

TEST_F(CandooContract, ValidResponseIsCorrelatedByCustomerIdWhenReversed) {
    auto provider = adapter();
    const auto context = OperationContext::create(std::chrono::seconds{5});
    const auto result = provider->submit(context, {make_message(101), make_message(102)});
    ASSERT_EQ(result.size(), 2);
    EXPECT_EQ(result[0].message_id, "message-101");
    EXPECT_EQ(result[1].message_id, "message-102");
    EXPECT_EQ(result[0].outcome, ProviderOutcome::accepted);
    EXPECT_EQ(result[1].outcome, ProviderOutcome::accepted);
    EXPECT_NE(result[0].provider_message_id, result[1].provider_message_id);
}

TEST_F(CandooContract, ConcurrentCallsUseBoundedIndependentConnections) {
    auto provider = adapter();
    std::vector<std::future<std::vector<ProviderSubmission>>> calls;
    calls.reserve(8);
    for (int index = 0; index < 8; ++index) {
        calls.push_back(std::async(std::launch::async, [&provider, index] {
            const auto context = OperationContext::create(std::chrono::seconds{5});
            return provider->submit(context, {make_message(500 + index)});
        }));
    }
    for (auto& call : calls) {
        const auto result = call.get();
        ASSERT_EQ(result.size(), 1);
        EXPECT_EQ(result[0].outcome, ProviderOutcome::accepted);
    }
}

TEST_F(CandooContract, AcceptsOneHundredItemsWithoutTreatingAcceptedAsDelivered) {
    auto provider = adapter();
    std::vector<ProviderMessage> messages;
    messages.reserve(100);
    for (int index = 0; index < 100; ++index) {
        messages.push_back(make_message(1000 + index));
    }
    const auto context = OperationContext::create(std::chrono::seconds{5});
    const auto result = provider->submit(context, messages);
    ASSERT_EQ(result.size(), 100);
    for (const auto& item : result) {
        EXPECT_EQ(item.outcome, ProviderOutcome::accepted);
        EXPECT_NE(item.outcome, ProviderOutcome::ambiguous);
    }
    EXPECT_THROW(static_cast<void>(
                     provider->submit(context, std::vector<ProviderMessage>(101, make_message(1)))),
                 ServiceError);
}

TEST_F(CandooContract, DistinguishesRejectionHttpErrorsAndRetryableLimits) {
    auto provider = adapter();
    const auto context = OperationContext::create(std::chrono::seconds{5});
    auto rejected = make_message(201, "MOCK_REJECT");
    EXPECT_EQ(provider->submit(context, {rejected})[0].outcome, ProviderOutcome::rejected);
    auto unauthorized = make_message(202);
    unauthorized.recipient = "989000000401";
    const auto unauthorized_result = provider->submit(context, {unauthorized});
    EXPECT_EQ(unauthorized_result[0].outcome, ProviderOutcome::retryable_failure);
    EXPECT_EQ(unauthorized_result[0].http_status, 401);
    auto credit = make_message(203);
    credit.recipient = "989000000400";
    const auto credit_result = provider->submit(context, {credit});
    EXPECT_EQ(credit_result[0].outcome, ProviderOutcome::rejected);
    EXPECT_EQ(credit_result[0].provider_code, "insufficient_credit");
    auto limited = make_message(204);
    limited.recipient = "989000000429";
    EXPECT_EQ(provider->submit(context, {limited})[0].outcome, ProviderOutcome::retryable_failure);
    auto not_found = make_message(210);
    not_found.recipient = "989000000404";
    const auto not_found_result = provider->submit(context, {not_found});
    EXPECT_EQ(not_found_result[0].outcome, ProviderOutcome::ambiguous);
    EXPECT_EQ(not_found_result[0].http_status, 404);
}

TEST_F(CandooContract, RejectsUnauthorizedCredentials) {
    auto invalid = *config;
    invalid.api_key = config::Secret{"invalid-contract-credential"};
    limiter = std::make_unique<RedisRateLimiter>(*redis, config::RateLimit{}, invalid);
    CandooAdapter provider{invalid, *limiter};
    const auto context = OperationContext::create(std::chrono::seconds{5});
    auto message = make_message(211);
    message.recipient = "989000000401";
    const auto result = provider.submit(context, {message});
    ASSERT_EQ(result.size(), 1);
    EXPECT_EQ(result[0].outcome, ProviderOutcome::retryable_failure);
    EXPECT_EQ(result[0].http_status, 401);
}

TEST_F(CandooContract, RejectsDuplicateCustomerCorrelationBeforeTransmission) {
    auto provider = adapter();
    const auto context = OperationContext::create(std::chrono::seconds{5});
    auto first = make_message(212);
    auto second = make_message(212);
    second.message_id = "message-212-duplicate";
    EXPECT_THROW(static_cast<void>(provider->submit(context, {first, second})), ServiceError);
    first = make_message(213);
    first.provider_retry_count = 11;
    EXPECT_THROW(static_cast<void>(provider->submit(context, {first})), ServiceError);
}

TEST_F(CandooContract, ConnectionFailureAndExpiredDeadlineBeforeTransmissionAreRetryable) {
    auto unavailable = *config;
    unavailable.base_url = "http://127.0.0.1:1";
    unavailable.connect_timeout_ms = 50;
    unavailable.request_timeout_ms = 100;
    limiter = std::make_unique<RedisRateLimiter>(*redis, config::RateLimit{}, unavailable);
    CandooAdapter provider{unavailable, *limiter};
    const auto context = OperationContext::create(std::chrono::seconds{5});
    const auto result = provider.submit(context, {make_message(214)});
    ASSERT_EQ(result.size(), 1);
    EXPECT_EQ(result[0].outcome, ProviderOutcome::retryable_failure);
    EXPECT_EQ(result[0].provider_code, "provider_not_transmitted");

    auto working = adapter();
    const auto expired = OperationContext::create(std::chrono::milliseconds{1});
    std::this_thread::sleep_for(std::chrono::milliseconds{2});
    const auto deadline_result = working->submit(expired, {make_message(215)});
    ASSERT_EQ(deadline_result.size(), 1);
    EXPECT_EQ(deadline_result[0].outcome, ProviderOutcome::retryable_failure);
    EXPECT_EQ(deadline_result[0].provider_code, "deadline_exceeded");
}

TEST_F(CandooContract, RedisFailureBeforeSubmissionIsRetryable) {
    auto unavailable = *redis;
    unavailable.port = 1;
    RedisRateLimiter unavailable_limiter{unavailable, config::RateLimit{}, *config};
    CandooAdapter provider{*config, unavailable_limiter};
    const auto context = OperationContext::create(std::chrono::seconds{5});
    const auto result = provider.submit(context, {make_message(205)});
    ASSERT_EQ(result.size(), 1);
    EXPECT_EQ(result[0].outcome, ProviderOutcome::retryable_failure);
    EXPECT_EQ(result[0].provider_code, "rate_limiter_unavailable");
}

TEST_F(CandooContract, ServerErrorAfterSubmissionIsAmbiguous) {
    auto provider = adapter();
    const auto context = OperationContext::create(std::chrono::seconds{5});
    auto message = make_message(206);
    message.recipient = "989000000500";
    const auto result = provider->submit(context, {message});
    ASSERT_EQ(result.size(), 1);
    EXPECT_EQ(result[0].outcome, ProviderOutcome::ambiguous);
    EXPECT_EQ(result[0].http_status, 500);
}

TEST_F(CandooContract, OversizedStatusCodeIsRejected) {
    auto provider = adapter();
    const auto context = OperationContext::create(std::chrono::seconds{5});
    ASSERT_EQ(provider->submit(context, {make_message(207, "MOCK_STATUS_OVERFLOW")})[0].outcome,
              ProviderOutcome::accepted);
    EXPECT_THROW(static_cast<void>(provider->status_by_customer(context, {207}, std::nullopt)),
                 ServiceError);
}

TEST_F(CandooContract, StatusLookupByCustomerAndMessage) {
    auto provider = adapter();
    const auto context = OperationContext::create(std::chrono::seconds{5});
    const auto submitted = provider->submit(context, {make_message(208)});
    ASSERT_EQ(submitted.size(), 1);
    const auto provider_message_id = require_provider_message_id(submitted[0]);
    const auto customer = provider->status_by_customer(context, {208}, std::nullopt);
    ASSERT_EQ(customer.size(), 1);
    EXPECT_EQ(customer[0].customer_id, 208);
    EXPECT_EQ(customer[0].provider_message_id, submitted[0].provider_message_id);
    if (std::getenv("JAZEBEH_TEST_CANDOO_SANDBOX") == nullptr) {
        EXPECT_EQ(customer[0].provider_observed_at, "2026-01-01T00:02:00");
    }
    const auto message = provider->status_by_message(context, {provider_message_id}, std::nullopt);
    ASSERT_EQ(message.size(), 1);
    EXPECT_EQ(message[0].provider_message_id, submitted[0].provider_message_id);
    EXPECT_FALSE(message[0].raw_status.empty());
}

TEST_F(CandooContract, ArchivedStatusLookupUsesDocumentedPathsAndCalendarDates) {
    auto provider = adapter();
    const auto context = OperationContext::create(std::chrono::seconds{5});
    const auto* const sandbox_date = std::getenv("JAZEBEH_TEST_CANDOO_ARCHIVE_DATE");
    const auto* const sandbox_customer = std::getenv("JAZEBEH_TEST_CANDOO_ARCHIVE_CUSTOMER_ID");
    const auto* const sandbox_message = std::getenv("JAZEBEH_TEST_CANDOO_ARCHIVE_MESSAGE_ID");
    auto customer_id = std::int64_t{209};
    auto provider_message_id = std::int64_t{0};
    std::string archive_date = "2026-01-01";
    if (sandbox_date != nullptr && sandbox_customer != nullptr && sandbox_message != nullptr) {
        archive_date = sandbox_date;
        customer_id = std::stoll(sandbox_customer);
        provider_message_id = std::stoll(sandbox_message);
    } else {
        const auto submitted = provider->submit(context, {make_message(customer_id)});
        ASSERT_EQ(submitted.size(), 1);
        provider_message_id = require_provider_message_id(submitted[0]);
    }
    const auto customer = provider->status_by_customer(context, {customer_id}, archive_date);
    ASSERT_EQ(customer.size(), 1);
    EXPECT_EQ(customer[0].customer_id, customer_id);
    EXPECT_TRUE(
        normalize_provider_status(customer[0].raw_status, customer[0].raw_code).has_value());
    const auto message = provider->status_by_message(context, {provider_message_id}, archive_date);
    ASSERT_EQ(message.size(), 1);
    EXPECT_EQ(message[0].provider_message_id, provider_message_id);
    EXPECT_TRUE(normalize_provider_status(message[0].raw_status, message[0].raw_code).has_value());
    EXPECT_THROW(
        static_cast<void>(provider->status_by_customer(context, {customer_id}, "2026-02-30")),
        ServiceError);
}

TEST_F(CandooContract, MixedBatchOutcomesRemainCorrelatedAndPartialItemsStayAmbiguous) {
    auto provider = adapter();
    const auto context = OperationContext::create(std::chrono::seconds{5});
    const auto mixed = provider->submit(
        context, {make_message(301, "MOCK_REJECT"), make_message(302), make_message(303)});
    ASSERT_EQ(mixed.size(), 3);
    EXPECT_EQ(mixed[0].outcome, ProviderOutcome::rejected);
    EXPECT_EQ(mixed[1].outcome, ProviderOutcome::accepted);
    EXPECT_EQ(mixed[2].outcome, ProviderOutcome::accepted);
    EXPECT_NE(mixed[1].provider_message_id, mixed[2].provider_message_id);

    const auto partial =
        provider->submit(context, {make_message(304, "MOCK_MISSING"), make_message(305)});
    ASSERT_EQ(partial.size(), 2);
    EXPECT_EQ(partial[0].outcome, ProviderOutcome::ambiguous);
    EXPECT_EQ(partial[0].provider_code, "missing_response_item");
    EXPECT_EQ(partial[1].outcome, ProviderOutcome::accepted);

    const auto duplicate_provider_ids = provider->submit(
        context, {make_message(306), make_message(307, "MOCK_DUPLICATE_PROVIDER_ID")});
    ASSERT_EQ(duplicate_provider_ids.size(), 2);
    EXPECT_EQ(duplicate_provider_ids[0].outcome, ProviderOutcome::ambiguous);
    EXPECT_EQ(duplicate_provider_ids[1].outcome, ProviderOutcome::ambiguous);
}

TEST_F(CandooContract, PartialMalformedTimeoutAndLostResponsesAreAmbiguous) {
    auto provider = adapter();
    for (const auto& body : {"MOCK_MISSING", "MOCK_MALFORMED", "MOCK_BAD_ID", "MOCK_EXTRA",
                             "MOCK_WRONG_ID", "MOCK_DUPLICATE_CUSTOMER", "MOCK_HTTP_201",
                             "MOCK_UNPARSEABLE", "MOCK_TIMEOUT", "MOCK_LOSS"}) {
        const auto context = OperationContext::create(std::chrono::seconds{5});
        const auto result = provider->submit(context, {make_message(300, body)});
        ASSERT_EQ(result.size(), 1) << body;
        EXPECT_EQ(result[0].outcome, ProviderOutcome::ambiguous) << body;
        EXPECT_EQ(result[0].provider_code == "ACCEPTED", false) << body;
    }
}

}  // namespace
}  // namespace jazebeh
