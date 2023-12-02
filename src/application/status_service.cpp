#include "application/status_service.hpp"

#include <map>
#include <utility>

#include "application/service_error.hpp"
#include "application/worker_repository.hpp"
#include "domain/message.hpp"

namespace jazebeh {
namespace {

struct StatusClaim {
    std::string id;
    std::string tenant_id;
    std::int64_t customer_id{0};
    std::optional<std::int64_t> provider_message_id;
    std::string archive_date;
};

struct CurrentMessage {
    std::string status;
    std::string financial_state;
    Toman reserved{0};
};

}  // namespace

StatusService::StatusService(const Database& database, FinanceService& finance,
                             IDeliveryStatusProvider* provider, config::Candoo config,
                             std::string provider_timezone)
    : database_{database},
      finance_{finance},
      provider_{provider},
      config_{std::move(config)},
      provider_timezone_{std::move(provider_timezone)} {}

int StatusService::poll_once(const OperationContext& context, const std::string& owner) {
    if (provider_ == nullptr) {
        return 0;
    }
    auto transaction = database_.begin(context);
    const auto expired = transaction.execute(
        context,
        "WITH candidates AS (SELECT m.id, m.accepted_at FROM messaging.messages m "
        "WHERE m.status = 'submission_unknown' AND m.financial_state = 'reserved' "
        "AND (m.lease_expires_at IS NULL OR m.lease_expires_at < clock_timestamp()) "
        "AND coalesce((SELECT max(a.started_at) FROM provider.attempts a WHERE a.message_id = "
        "m.id), "
        "m.accepted_at) <= clock_timestamp() - (?::bigint * interval '1 hour') "
        "ORDER BY m.accepted_at, m.id FOR UPDATE SKIP LOCKED LIMIT 100) "
        "UPDATE messaging.messages m SET status = 'manual_review', verification_state = "
        "'manual_review', "
        "finance_review = true, next_status_poll_at = NULL, last_error_code = "
        "'reconciliation_expired', "
        "lease_owner = NULL, lease_expires_at = NULL FROM candidates c "
        "WHERE m.id = c.id AND m.accepted_at = c.accepted_at RETURNING m.id, m.tenant_id",
        config_.reconciliation_max_age_hours);
    for (const auto& row : expired) {
        insert_worker_event(transaction, context, "message.status.changed",
                            row["id"].as<std::string>(), row["tenant_id"].as<std::string>(),
                            "manual_review", context.correlation_id());
    }
    const auto rows = transaction.execute(
        context,
        std::string{"WITH candidates AS (SELECT id, accepted_at FROM messaging.messages "} +
            "WHERE status IN ('provider_accepted', 'delivery_pending', 'submission_unknown', "
            "'delivered', 'failed', 'blacklisted', 'provider_rejected') "
            "AND next_status_poll_at IS NOT NULL AND next_status_poll_at <= clock_timestamp() "
            "AND (lease_expires_at IS NULL OR lease_expires_at < clock_timestamp()) "
            "ORDER BY next_status_poll_at, id FOR UPDATE SKIP LOCKED LIMIT " +
            std::to_string(config_.status_batch_size) +
            ") "
            "UPDATE messaging.messages m SET lease_owner = ?, "
            "lease_expires_at = clock_timestamp() + interval '60 seconds' FROM candidates "
            "WHERE m.id = candidates.id AND m.accepted_at = candidates.accepted_at "
            "RETURNING m.id, m.tenant_id, m.provider_customer_id, m.provider_message_id, "
            "CASE WHEN coalesce(m.provider_accepted_at, m.accepted_at) < "
            "clock_timestamp() - interval '48 hours' THEN to_char("
            "coalesce(m.provider_accepted_at, m.accepted_at) AT TIME ZONE ?, 'YYYY-MM-DD') "
            "ELSE '' END AS archive_date",
        owner, provider_timezone_);
    transaction.commit(context);
    std::vector<StatusClaim> claims;
    for (const auto& row : rows) {
        claims.push_back(StatusClaim{
            .id = row["id"].as<std::string>(),
            .tenant_id = row["tenant_id"].as<std::string>(),
            .customer_id = row["provider_customer_id"].as<std::int64_t>(),
            .provider_message_id =
                row["provider_message_id"].isNull()
                    ? std::nullopt
                    : std::optional<std::int64_t>{row["provider_message_id"].as<std::int64_t>()},
            .archive_date = row["archive_date"].as<std::string>()});
    }
    using BatchKey = std::pair<bool, std::string>;
    std::map<BatchKey, std::vector<std::int64_t>> batches;
    for (const auto& claim : claims) {
        batches[{claim.provider_message_id.has_value(), claim.archive_date}].push_back(
            claim.provider_message_id.value_or(claim.customer_id));
    }
    std::map<std::int64_t, ProviderStatus> by_customer;
    std::map<std::int64_t, ProviderStatus> by_message;
    for (const auto& [key, ids] : batches) {
        const auto& [by_message_id, archive_date] = key;
        const auto archived =
            archive_date.empty() ? std::nullopt : std::optional<std::string>{archive_date};
        const auto result = by_message_id ? provider_->status_by_message(context, ids, archived)
                                          : provider_->status_by_customer(context, ids, archived);
        for (const auto& item : result) {
            if (by_message_id) {
                if (!item.provider_message_id) {
                    throw ServiceError{503, "invalid_provider_status",
                                       "Candoo status response lacks a message ID"};
                }
                by_message.insert_or_assign(item.provider_message_id.value(), item);
            } else {
                by_customer.insert_or_assign(item.customer_id, item);
            }
        }
    }
    int completed = 0;
    for (const auto& claim : claims) {
        auto update = database_.begin(context);
        const auto current_result = update.execute(
            context,
            "SELECT status, financial_state, reserved_toman, verification_state, "
            "(verification_deadline IS NOT NULL AND verification_deadline <= clock_timestamp()) "
            "AS window_complete FROM messaging.messages WHERE id = ? AND lease_owner = ? FOR "
            "UPDATE",
            claim.id, owner);
        if (current_result.empty()) {
            continue;
        }
        const CurrentMessage current{
            .status = current_result[0]["status"].as<std::string>(),
            .financial_state = current_result[0]["financial_state"].as<std::string>(),
            .reserved = current_result[0]["reserved_toman"].as<Toman>()};
        const auto& observations = claim.provider_message_id ? by_message : by_customer;
        const auto lookup_id = claim.provider_message_id.value_or(claim.customer_id);
        const auto found = observations.find(lookup_id);
        const auto observation =
            found == observations.end()
                ? ProviderStatus{.customer_id = claim.customer_id,
                                 .provider_message_id = claim.provider_message_id,
                                 .raw_status = "MISSING RESPONSE",
                                 .raw_code = -999,
                                 .provider_observed_at = {}}
                : found->second;
        const auto normalized =
            normalize_provider_status(observation.raw_status, observation.raw_code);
        const auto* source = "customer_id";
        if (claim.provider_message_id) {
            source = claim.archive_date.empty() ? "message_id" : "archive_message_id";
        } else if (!claim.archive_date.empty()) {
            source = "archive_customer_id";
        }
        update.execute(context,
                       "INSERT INTO provider.status_observations(message_id, message_accepted_at, "
                       "raw_status, raw_code, normalized_status, source, provider_observed_at) "
                       "SELECT id, accepted_at, ?, ?, ?, ?, integration.provider_timestamp(?, ?) "
                       "FROM messaging.messages WHERE id = ?",
                       observation.raw_status, observation.raw_code, normalized.value_or("unknown"),
                       source, observation.provider_observed_at, provider_timezone_, claim.id);
        if (!normalized) {
            update.execute(
                context,
                "UPDATE messaging.messages SET next_status_poll_at = clock_timestamp() + "
                "(?::bigint * interval '1 second'), lease_owner = NULL, lease_expires_at = NULL, "
                "last_status_at = clock_timestamp(), last_error_code = ? WHERE id = ?",
                config_.status_poll_interval_seconds, observation.raw_status, claim.id);
            update.commit(context);
            continue;
        }
        const auto& new_status = *normalized;
        const bool late_correction =
            current.financial_state != "reserved" && current.status != new_status;
        if (late_correction) {
            update.execute(
                context,
                "UPDATE messaging.messages SET status = 'manual_review', "
                "verification_state = 'manual_review', financial_state = 'review', "
                "finance_review = true, last_status_at = clock_timestamp(), "
                "lease_owner = NULL, lease_expires_at = NULL, next_status_poll_at = NULL, "
                "last_error_code = 'late_status_correction' WHERE id = ?",
                claim.id);
            insert_worker_event(update, context, "message.status.changed", claim.id,
                                claim.tenant_id, "manual_review", context.correlation_id());
        } else if (new_status == "delivered") {
            const bool window_complete = current_result[0]["window_complete"].as<bool>();
            const bool settle = window_complete && current.financial_state == "reserved";
            if (settle) {
                const auto journal = finance_.post_message_operation(
                    update, context, claim.tenant_id, claim.id, "settlement", current.reserved);
                update.execute(context,
                               "UPDATE finance.message_allocations SET settlement_journal_id = ? "
                               "WHERE message_id = ?::uuid",
                               journal, claim.id);
            }
            update.execute(
                context,
                "UPDATE messaging.messages SET status = 'delivered', "
                "verification_state = CASE WHEN ? THEN 'verified' ELSE 'provisional' END, "
                "financial_state = CASE WHEN ? THEN 'charged' ELSE financial_state END, "
                "charged_toman = CASE WHEN ? THEN reserved_toman ELSE charged_toman END, "
                "provider_message_id = coalesce(?, provider_message_id), "
                "last_status_at = clock_timestamp(), delivered_at = coalesce(delivered_at, "
                "clock_timestamp()), "
                "next_status_poll_at = clock_timestamp() + (?::bigint * interval '1 second'), "
                "lease_owner = NULL, lease_expires_at = NULL, last_error_code = NULL WHERE id = ?",
                window_complete, settle, settle, observation.provider_message_id,
                config_.status_poll_interval_seconds, claim.id);
            if (current.status != "delivered") {
                insert_worker_event(update, context, "message.status.changed", claim.id,
                                    claim.tenant_id, "delivered", context.correlation_id());
            }
        } else if (refundable_terminal_status(new_status)) {
            update.execute(
                context,
                "UPDATE messaging.messages SET status = ?, verification_state = 'verified', "
                "provider_message_id = coalesce(?, provider_message_id), "
                "last_status_at = clock_timestamp(), terminal_status_at = CASE WHEN ? THEN "
                "clock_timestamp() ELSE terminal_status_at END, next_status_poll_at = "
                "clock_timestamp() + (?::bigint * interval '1 second'), "
                "lease_owner = NULL, lease_expires_at = NULL, last_error_code = NULL WHERE id = ?",
                new_status, observation.provider_message_id, current.status != new_status,
                config_.status_poll_interval_seconds, claim.id);
            if (current.status != new_status) {
                insert_worker_event(update, context, "message.status.changed", claim.id,
                                    claim.tenant_id, new_status, context.correlation_id());
            }
        } else {
            const auto* const next_status =
                current.status == "submission_unknown" && !observation.provider_message_id
                    ? "submission_unknown"
                    : "delivery_pending";
            update.execute(
                context,
                "UPDATE messaging.messages SET status = ?, "
                "provider_message_id = coalesce(?, provider_message_id), "
                "last_status_at = clock_timestamp(), next_status_poll_at = "
                "clock_timestamp() + (?::bigint * interval '1 second'), lease_owner = NULL, "
                "lease_expires_at = NULL, last_error_code = ? WHERE id = ?",
                next_status, observation.provider_message_id, config_.status_poll_interval_seconds,
                observation.raw_status, claim.id);
            if (current.status != next_status) {
                insert_worker_event(update, context, "message.status.changed", claim.id,
                                    claim.tenant_id, next_status, context.correlation_id());
            }
        }
        update.commit(context);
        ++completed;
    }
    return completed;
}

}  // namespace jazebeh
