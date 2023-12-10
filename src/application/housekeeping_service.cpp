#include "application/housekeeping_service.hpp"

#include <algorithm>

#include "application/worker_repository.hpp"

namespace jazebeh {
namespace {

bool lock_singleton(SqlTransaction& transaction, const OperationContext& context,
                    const std::string& role, const std::string& owner) {
    return !transaction
                .execute(context,
                         "SELECT role FROM integration.process_leases WHERE role = ? AND owner = ? "
                         "AND expires_at > clock_timestamp() FOR UPDATE",
                         role, owner)
                .empty();
}

}  // namespace

HousekeepingService::HousekeepingService(const Database& database, FinanceService& finance,
                                         IInboundProvider* inbound_provider, config::Finance config,
                                         std::string provider_timezone,
                                         const std::int64_t verification_minutes)
    : database_{database},
      finance_{finance},
      inbound_provider_{inbound_provider},
      config_{std::move(config)},
      provider_timezone_{std::move(provider_timezone)},
      verification_minutes_{verification_minutes} {}

int HousekeepingService::recover_once(const OperationContext& context, const std::string& owner) {
    auto transaction = database_.begin(context);
    transaction.execute(context,
                        "UPDATE integration.outbox SET lease_owner = NULL, lease_expires_at = NULL "
                        "WHERE published_at IS NULL AND lease_expires_at < clock_timestamp()");
    transaction.execute(
        context,
        "UPDATE messaging.messages SET lease_owner = NULL, lease_expires_at = NULL "
        "WHERE status IN ('queued', 'provider_accepted', 'delivery_pending', "
        "'submission_unknown', 'delivered', 'failed', 'blacklisted', 'provider_rejected') "
        "AND lease_expires_at < clock_timestamp()");
    const auto ambiguous = transaction.execute(
        context,
        "UPDATE messaging.messages SET status = 'submission_unknown', "
        "next_status_poll_at = clock_timestamp(), verification_deadline = "
        "coalesce(verification_deadline, clock_timestamp() + (?::bigint * interval '1 minute')), "
        "last_error_code = 'worker_lease_expired', lease_owner = NULL, lease_expires_at = NULL "
        "WHERE status = 'submitting' AND lease_expires_at < clock_timestamp() "
        "RETURNING id, tenant_id",
        verification_minutes_);
    for (const auto& row : ambiguous) {
        insert_worker_event(transaction, context, "message.status.changed",
                            row["id"].as<std::string>(), row["tenant_id"].as<std::string>(),
                            "submission_unknown", context.correlation_id());
    }
    for (const auto* const parent : {"messages", "attempts", "status_observations"}) {
        for (int offset = 0; offset < 3; ++offset) {
            transaction.execute(context,
                                "SELECT messaging.ensure_monthly_partition(?, "
                                "(date_trunc('month', current_date) + interval '" +
                                    std::to_string(offset) + " month')::date)",
                                parent);
        }
    }
    transaction.execute(context,
                        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
                        "SELECT 'recovery', ?, 'queued', count(*)::text FROM messaging.messages "
                        "WHERE status IN ('accepted', 'queued', 'submitting') "
                        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
                        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
                        owner);
    transaction.execute(
        context,
        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
        "SELECT 'recovery', ?, 'oldest_queued_age_seconds', "
        "coalesce(floor(extract(epoch FROM clock_timestamp() - min(accepted_at)))::bigint, "
        "0)::text "
        "FROM messaging.messages WHERE status IN ('accepted', 'queued', 'submitting') "
        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
        owner);
    transaction.commit(context);
    return static_cast<int>(ambiguous.size());
}

int HousekeepingService::refund_once(const OperationContext& context, const std::string& owner) {
    if (!acquire_singleton(database_, context, "refund-worker", owner)) {
        return -1;
    }
    auto transaction = database_.begin(context);
    if (!lock_singleton(transaction, context, "refund-worker", owner)) {
        return -1;
    }
    const std::string eligible =
        "m.status IN ('failed', 'blacklisted', 'provider_rejected') "
        "AND m.verification_state = 'verified' AND m.financial_state = 'reserved' "
        "AND coalesce(m.terminal_status_at, m.last_status_at, m.accepted_at) <= "
        "clock_timestamp() - (?::bigint * interval '1 hour') "
        "AND (m.lease_expires_at IS NULL OR m.lease_expires_at < clock_timestamp())";
    const auto rows = transaction.execute(
        context,
        "WITH tenant_choice AS (SELECT m.tenant_id FROM messaging.messages m WHERE " + eligible +
            "ORDER BY m.tenant_id LIMIT 1), candidates AS (SELECT m.id, m.accepted_at "
            "FROM messaging.messages m JOIN tenant_choice c ON c.tenant_id = m.tenant_id WHERE " +
            eligible +
            "ORDER BY m.accepted_at, m.id FOR UPDATE SKIP LOCKED LIMIT 100) "
            "UPDATE messaging.messages m SET lease_owner = ?, "
            "lease_expires_at = clock_timestamp() + interval '60 seconds' FROM candidates "
            "WHERE m.id = candidates.id AND m.accepted_at = candidates.accepted_at "
            "RETURNING m.id, m.tenant_id, m.reserved_toman",
        config_.refund_min_age_hours, config_.refund_min_age_hours, owner);
    transaction.commit(context);
    if (rows.empty()) {
        release_singleton(database_, context, "refund-worker", owner);
        return 0;
    }

    auto update = database_.begin(context);
    if (!lock_singleton(update, context, "refund-worker", owner)) {
        return -1;
    }
    int refunded = 0;
    for (const auto& row : rows) {
        const auto id = row["id"].as<std::string>();
        const auto tenant_id = row["tenant_id"].as<std::string>();
        const auto current =
            update.execute(context,
                           "SELECT status FROM messaging.messages WHERE id = ? AND lease_owner = ? "
                           "AND status IN ('failed', 'blacklisted', 'provider_rejected') "
                           "AND verification_state = 'verified' AND financial_state = 'reserved' "
                           "AND coalesce(terminal_status_at, last_status_at, accepted_at) <= "
                           "clock_timestamp() - (?::bigint * interval '1 hour') FOR UPDATE",
                           id, owner, config_.refund_min_age_hours);
        if (current.empty()) {
            update.execute(context,
                           "UPDATE messaging.messages SET lease_owner = NULL, lease_expires_at = "
                           "NULL WHERE id = ? AND lease_owner = ?",
                           id, owner);
            continue;
        }
        const auto journal = finance_.post_message_operation(
            update, context, tenant_id, id, "refund", row["reserved_toman"].as<Toman>());
        update.execute(context,
                       "UPDATE finance.message_allocations SET refund_journal_id = ? "
                       "WHERE message_id = ?::uuid",
                       journal, id);
        update.execute(
            context,
            "UPDATE messaging.messages SET financial_state = 'refunded', "
            "refunded_toman = reserved_toman, lease_owner = NULL, lease_expires_at = NULL "
            "WHERE id = ?",
            id);
        ++refunded;
    }
    update.commit(context);
    return refunded;
}

int HousekeepingService::reconcile_once(const OperationContext& context, const std::string& owner) {
    if (!acquire_singleton(database_, context, "refund-worker", owner)) {
        return -1;
    }
    auto transaction = database_.begin(context);
    if (!lock_singleton(transaction, context, "refund-worker", owner)) {
        return -1;
    }
    const auto due = transaction.execute(
        context,
        "SELECT coalesce((SELECT value_text FROM integration.worker_metrics "
        "WHERE role = 'refund-worker' AND metric = 'last_daily_reconciliation'), '') <> "
        "to_char(clock_timestamp() AT TIME ZONE ?, 'YYYY-MM-DD') AS due",
        config_.refund_timezone);
    if (!due[0]["due"].as<bool>()) {
        return 0;
    }
    const auto report = finance_.reconcile(context);
    transaction.execute(context,
                        "SELECT reporting.refresh_rollups(clock_timestamp() - interval '3 months', "
                        "clock_timestamp() + interval '1 month')");
    const auto run_date = transaction.execute(
        context, "SELECT to_char(clock_timestamp() AT TIME ZONE ?, 'YYYY-MM-DD') AS run_date",
        config_.refund_timezone);
    transaction.execute(context,
                        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
                        "VALUES ('refund-worker', ?, 'last_daily_reconciliation', ?) "
                        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
                        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
                        owner, run_date[0]["run_date"].as<std::string>());
    transaction.execute(context,
                        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
                        "VALUES ('refund-worker', ?, 'daily_reconciliation_healthy', ?) "
                        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
                        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
                        owner, report["healthy"].get<bool>() ? "true" : "false");
    transaction.execute(context,
                        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
                        "VALUES ('refund-worker', ?, 'daily_reconciliation_discrepancies', ?) "
                        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
                        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
                        owner, std::to_string(report["discrepancies"].size()));
    transaction.execute(context,
                        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
                        "VALUES ('refund-worker', ?, 'last_rollup_refresh', ?) "
                        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
                        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
                        owner, run_date[0]["run_date"].as<std::string>());
    transaction.commit(context);
    return 1;
}

int HousekeepingService::inbound_once(const OperationContext& context, const std::string& owner) {
    if (inbound_provider_ == nullptr ||
        !acquire_singleton(database_, context, "inbound-sync-worker", owner)) {
        return 0;
    }
    const auto cursor =
        database_.execute(context,
                          "SELECT coalesce(max(last_provider_message_id), 0) AS last_id, "
                          "integration.rfc3339(max(last_received_at)) AS last_received_at "
                          "FROM integration.inbound_cursors WHERE provider_id = 'candoo'");
    auto last_id = cursor[0]["last_id"].as<std::int64_t>();
    auto last_received_at = cursor[0]["last_received_at"].isNull()
                                ? std::string{}
                                : cursor[0]["last_received_at"].as<std::string>();
    int stored = 0;
    for (int page = 0; page < 1000; ++page) {
        context.throw_if_cancelled();
        const auto result = inbound_provider_->inbound(context, page, 100, last_id);
        if (result.items.empty()) {
            break;
        }
        auto transaction = database_.begin(context);
        if (!lock_singleton(transaction, context, "inbound-sync-worker", owner)) {
            return stored;
        }
        for (const auto& item : result.items) {
            last_id = std::max(last_id, item.provider_message_id);
            const auto assignment = transaction.execute(
                context,
                "SELECT a.tenant_id, a.sender_id FROM identity.tenant_senders a "
                "JOIN identity.senders s ON s.id = a.sender_id "
                "WHERE s.provider_number = ? AND a.revoked_at IS NULL",
                item.service_number);
            if (assignment.empty()) {
                continue;
            }
            const auto inserted = transaction.execute(
                context,
                "INSERT INTO messaging.inbound_messages(tenant_id, sender_id, provider_id, "
                "provider_message_id, from_number, body, received_at) "
                "VALUES (?, ?, 'candoo', ?, ?, ?, integration.provider_timestamp(?, ?)) "
                "ON CONFLICT (provider_id, provider_message_id) DO NOTHING "
                "RETURNING id, integration.rfc3339(received_at) AS received_at",
                assignment[0]["tenant_id"].as<std::string>(),
                assignment[0]["sender_id"].as<std::string>(), item.provider_message_id,
                item.from_number, item.body, item.received_at, provider_timezone_);
            if (!inserted.empty()) {
                ++stored;
                if (const auto received = inserted[0]["received_at"].as<std::string>();
                    last_received_at.empty() || received > last_received_at) {
                    last_received_at = received;
                }
            }
        }
        transaction.execute(
            context,
            "INSERT INTO integration.inbound_cursors(provider_id, last_provider_message_id, "
            "last_received_at) VALUES ('candoo', ?, NULLIF(?, '')::timestamptz) "
            "ON CONFLICT (provider_id) DO UPDATE SET last_provider_message_id = "
            "GREATEST(integration.inbound_cursors.last_provider_message_id, "
            "EXCLUDED.last_provider_message_id), last_received_at = "
            "GREATEST(integration.inbound_cursors.last_received_at, EXCLUDED.last_received_at), "
            "updated_at = clock_timestamp()",
            last_id, last_received_at);
        transaction.commit(context);
        if (page + 1 >= result.total_pages) {
            break;
        }
    }
    return stored;
}

}  // namespace jazebeh
