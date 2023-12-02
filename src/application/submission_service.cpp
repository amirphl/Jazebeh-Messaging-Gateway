#include "application/submission_service.hpp"

#include <algorithm>
#include <map>

#include "application/service_error.hpp"
#include "application/worker_repository.hpp"
#include "domain/crypto.hpp"
#include "domain/message.hpp"

namespace jazebeh {
namespace {

struct ClaimedMessage {
    ProviderMessage provider;
    std::string tenant_id;
    Toman reserved_toman{0};
    int attempt_number{0};
};

void update_attempt(SqlTransaction& transaction, const OperationContext& context,
                    const ClaimedMessage& claimed, const ProviderSubmission& result) {
    const auto* const outcome = [&] {
        switch (result.outcome) {
            case ProviderOutcome::accepted:
                return "accepted";
            case ProviderOutcome::rejected:
                return "rejected";
            case ProviderOutcome::retryable_failure:
                return "retryable_failure";
            case ProviderOutcome::ambiguous:
                return "ambiguous";
        }
        return "ambiguous";
    }();
    transaction.execute(
        context,
        "UPDATE provider.attempts SET finished_at = clock_timestamp(), outcome = ?, "
        "http_status = ?, provider_code = ? WHERE message_id = ? AND attempt_number = ?",
        outcome, result.http_status, result.provider_code, claimed.provider.message_id,
        claimed.attempt_number);
}

}  // namespace

SubmissionService::SubmissionService(const Database& database, FinanceService& finance,
                                     ISmsSubmissionProvider* provider, config::Candoo config)
    : database_{database},
      finance_{finance},
      provider_{provider},
      config_{std::move(config)},
      retry_policy_{std::chrono::milliseconds{config_.retry_base_ms},
                    std::chrono::milliseconds{config_.retry_max_ms}} {}

int SubmissionService::submit_once(const OperationContext& context, const std::string& owner) {
    if (provider_ == nullptr || config_.max_messages_per_second == 0) {
        return 0;
    }
    const auto limit =
        std::min<std::int64_t>(config_.max_batch_size, config_.max_messages_per_second);
    auto transaction = database_.begin(context);
    const auto rows = transaction.execute(
        context,
        std::string{"WITH candidates AS (SELECT id, accepted_at FROM messaging.messages "} +
            "WHERE status = 'queued' AND next_attempt_at <= clock_timestamp() "
            "AND (lease_expires_at IS NULL OR lease_expires_at < clock_timestamp()) "
            "ORDER BY next_attempt_at, id FOR UPDATE SKIP LOCKED LIMIT " +
            std::to_string(limit) +
            ") "
            "UPDATE messaging.messages m SET status = 'submitting', lease_owner = ?, "
            "lease_expires_at = clock_timestamp() + interval '60 seconds', "
            "submit_attempts = m.submit_attempts + 1 FROM candidates "
            "WHERE m.id = candidates.id AND m.accepted_at = candidates.accepted_at "
            "RETURNING m.id, m.tenant_id, integration.rfc3339(m.accepted_at) AS accepted_at, "
            "m.provider_customer_id, (SELECT provider_number FROM identity.senders s "
            "WHERE s.id = m.sender_id) AS sender_number, m.recipient, m.body, m.message_type, "
            "m.provider_retry_count, m.validity_period_seconds, m.reserved_toman, "
            "m.submit_attempts",
        owner);
    std::vector<ClaimedMessage> claimed;
    for (const auto& row : rows) {
        claimed.push_back(ClaimedMessage{
            .provider =
                ProviderMessage{
                    .message_id = row["id"].as<std::string>(),
                    .accepted_at = row["accepted_at"].as<std::string>(),
                    .customer_id = row["provider_customer_id"].as<std::int64_t>(),
                    .sender_number = row["sender_number"].as<std::string>(),
                    .recipient = row["recipient"].as<std::string>(),
                    .body = row["body"].as<std::string>(),
                    .message_type = candoo_message_type(row["message_type"].as<std::string>()),
                    .provider_retry_count = row["provider_retry_count"].as<int>(),
                    .validity_period_seconds = row["validity_period_seconds"].as<int>()},
            .tenant_id = row["tenant_id"].as<std::string>(),
            .reserved_toman = row["reserved_toman"].as<Toman>(),
            .attempt_number = row["submit_attempts"].as<int>()});
    }
    for (const auto& message : claimed) {
        transaction.execute(context,
                            "INSERT INTO provider.attempts(message_id, message_accepted_at, "
                            "attempt_number, outcome) VALUES (?, ?::timestamptz, ?, 'started')",
                            message.provider.message_id, message.provider.accepted_at,
                            message.attempt_number);
    }
    transaction.commit(context);
    if (claimed.empty()) {
        return 0;
    }
    std::vector<ProviderMessage> request;
    request.reserve(claimed.size());
    for (const auto& message : claimed) {
        request.push_back(message.provider);
    }
    std::vector<ProviderSubmission> results;
    try {
        results = provider_->submit(context, request);
    } catch (const std::exception&) {
        for (const auto& message : claimed) {
            results.push_back(ProviderSubmission{.message_id = message.provider.message_id,
                                                 .outcome = ProviderOutcome::ambiguous,
                                                 .provider_message_id = std::nullopt,
                                                 .http_status = 0,
                                                 .provider_code = "provider_exception"});
        }
    }
    std::map<std::string, ProviderSubmission> by_id;
    for (auto& result : results) {
        by_id.insert_or_assign(result.message_id, std::move(result));
    }
    int completed = 0;
    for (const auto& message : claimed) {
        auto result = by_id.contains(message.provider.message_id)
                          ? by_id.at(message.provider.message_id)
                          : ProviderSubmission{.message_id = message.provider.message_id,
                                               .outcome = ProviderOutcome::ambiguous,
                                               .provider_message_id = std::nullopt,
                                               .http_status = 0,
                                               .provider_code = "missing_adapter_result"};
        auto update = database_.begin(context);
        const auto current = update.execute(
            context,
            "SELECT financial_state FROM messaging.messages WHERE id = ? AND lease_owner = ? "
            "FOR UPDATE",
            message.provider.message_id, owner);
        if (current.empty()) {
            continue;
        }
        update_attempt(update, context, message, result);
        switch (result.outcome) {
            case ProviderOutcome::accepted:
                if (!result.provider_message_id) {
                    throw ServiceError{503, "invalid_provider_submission",
                                       "accepted provider response lacks a message ID"};
                }
                update.execute(
                    context,
                    "UPDATE messaging.messages SET status = 'provider_accepted', "
                    "provider_message_id = ?, submitted_at = clock_timestamp(), "
                    "provider_accepted_at = clock_timestamp(), verification_state = 'provisional', "
                    "next_status_poll_at = clock_timestamp() + (?::bigint * interval '1 minute'), "
                    "verification_deadline = clock_timestamp() + (?::bigint * interval '1 "
                    "minute'), "
                    "lease_owner = NULL, lease_expires_at = NULL, last_error_code = NULL WHERE id "
                    "= ?",
                    result.provider_message_id.value(), config_.first_status_poll_minutes,
                    config_.verification_minutes, message.provider.message_id);
                insert_worker_event(update, context, "message.status.changed",
                                    message.provider.message_id, message.tenant_id,
                                    "provider_accepted", context.correlation_id());
                break;
            case ProviderOutcome::rejected: {
                if (current[0]["financial_state"].as<std::string>() == "reserved") {
                    static_cast<void>(finance_.post_message_operation(
                        update, context, message.tenant_id, message.provider.message_id, "release",
                        message.reserved_toman));
                }
                update.execute(
                    context,
                    "UPDATE finance.message_allocations SET refund_journal_id = j.id "
                    "FROM finance.journals j WHERE finance.message_allocations.message_id = "
                    "?::uuid AND "
                    "j.tenant_id = ?::uuid AND j.operation = 'release' AND j.reference = ?",
                    message.provider.message_id, message.tenant_id, message.provider.message_id);
                update.execute(context,
                               "UPDATE messaging.messages SET status = 'provider_rejected', "
                               "verification_state = 'verified', financial_state = 'released', "
                               "terminal_status_at = clock_timestamp(), lease_owner = NULL, "
                               "lease_expires_at = NULL, "
                               "last_error_code = ?, next_status_poll_at = NULL WHERE id = ?",
                               result.provider_code, message.provider.message_id);
                insert_worker_event(update, context, "message.status.changed",
                                    message.provider.message_id, message.tenant_id,
                                    "provider_rejected", context.correlation_id());
                break;
            }
            case ProviderOutcome::retryable_failure: {
                if (message.attempt_number > config_.max_http_retries) {
                    update.execute(context,
                                   "UPDATE messaging.messages SET status = 'manual_review', "
                                   "verification_state = 'manual_review', finance_review = true, "
                                   "next_status_poll_at = NULL, lease_owner = NULL, "
                                   "lease_expires_at = NULL, "
                                   "last_error_code = 'submission_retries_exhausted' WHERE id = ?",
                                   message.provider.message_id);
                    update.execute(
                        context,
                        "INSERT INTO integration.dead_letters(topic, reason_code, payload) "
                        "VALUES ('candoo.submit', 'submission_retries_exhausted', ?::jsonb) "
                        "ON CONFLICT DO NOTHING",
                        nlohmann::json{{"message_id", message.provider.message_id}}.dump());
                    insert_worker_event(update, context, "message.status.changed",
                                        message.provider.message_id, message.tenant_id,
                                        "manual_review", context.correlation_id());
                } else {
                    const auto delay = retry_policy_.delay(message.attempt_number);
                    update.execute(
                        context,
                        "UPDATE messaging.messages SET status = 'queued', "
                        "next_attempt_at = clock_timestamp() + (?::bigint * interval '1 "
                        "millisecond'), "
                        "lease_owner = NULL, lease_expires_at = NULL, last_error_code = ? "
                        "WHERE id = ?",
                        delay.count(), result.provider_code, message.provider.message_id);
                }
                break;
            }
            case ProviderOutcome::ambiguous:
                update.execute(
                    context,
                    "UPDATE messaging.messages SET status = 'submission_unknown', "
                    "next_status_poll_at = clock_timestamp() + (?::bigint * interval '1 "
                    "millisecond'), "
                    "verification_deadline = coalesce(verification_deadline, "
                    "clock_timestamp() + (?::bigint * interval '1 minute')), lease_owner = NULL, "
                    "lease_expires_at = NULL, last_error_code = ? WHERE id = ?",
                    config_.reconciliation_delay_ms, config_.verification_minutes,
                    result.provider_code, message.provider.message_id);
                insert_worker_event(update, context, "message.status.changed",
                                    message.provider.message_id, message.tenant_id,
                                    "submission_unknown", context.correlation_id());
                break;
        }
        update.commit(context);
        ++completed;
    }
    return completed;
}

}  // namespace jazebeh
