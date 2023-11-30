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
                                         std::string provider_timezone)
    : database_{database},
      finance_{finance},
      inbound_provider_{inbound_provider},
      config_{std::move(config)},
      provider_timezone_{std::move(provider_timezone)} {}

int HousekeepingService::recover_once(const OperationContext& context, const std::string& owner) {
    auto transaction = database_.begin(context);
    transaction.execute(context,
                        "UPDATE integration.outbox SET lease_owner = NULL, lease_expires_at = NULL "
                        "WHERE published_at IS NULL AND lease_expires_at < clock_timestamp()");
    transaction.execute(
        context,
        "UPDATE messaging.messages SET lease_owner = NULL, lease_expires_at = NULL "
        "WHERE status IN ('queued', 'provider_accepted', 'delivery_pending', "
        "'submission_unknown', 'delivered') AND lease_expires_at < clock_timestamp()");
    const auto ambiguous = transaction.execute(
        context,
        "UPDATE messaging.messages SET status = 'submission_unknown', "
        "next_status_poll_at = clock_timestamp(), verification_deadline = "
        "coalesce(verification_deadline, clock_timestamp() + interval '1 hour'), "
        "last_error_code = 'worker_lease_expired', lease_owner = NULL, lease_expires_at = NULL "
        "WHERE status = 'submitting' AND lease_expires_at < clock_timestamp() "
        "RETURNING id, tenant_id");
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
    const auto rows = transaction.execute(
        context,
        "WITH tenant_choice AS (SELECT tenant_id FROM messaging.messages "
        "WHERE status IN ('failed', 'blacklisted', 'provider_rejected') "
        "AND verification_state = 'verified' AND financial_state = 'reserved' "
        "AND accepted_at <= clock_timestamp() - (?::bigint * interval '1 hour') "
        "ORDER BY tenant_id LIMIT 1), candidates AS (SELECT m.id, m.accepted_at "
        "FROM messaging.messages m JOIN tenant_choice c ON c.tenant_id = m.tenant_id "
        "WHERE m.status IN ('failed', 'blacklisted', 'provider_rejected') "
        "AND m.verification_state = 'verified' AND m.financial_state = 'reserved' "
        "AND m.accepted_at <= clock_timestamp() - (?::bigint * interval '1 hour') "
        "ORDER BY m.accepted_at, m.id FOR UPDATE SKIP LOCKED LIMIT 100) "
        "UPDATE messaging.messages m SET lease_owner = ?, "
        "lease_expires_at = clock_timestamp() + interval '60 seconds' FROM candidates "
        "WHERE m.id = candidates.id AND m.accepted_at = candidates.accepted_at "
        "RETURNING m.id, m.tenant_id, m.reserved_toman, m.status",
        config_.refund_min_age_hours, config_.refund_min_age_hours, owner);
    transaction.commit(context);
    if (rows.empty()) {
        release_singleton(database_, context, "refund-worker", owner);
        return 0;
    }
    int refunded = 0;
    for (const auto& row : rows) {
        const auto id = row["id"].as<std::string>();
        const auto tenant_id = row["tenant_id"].as<std::string>();
        auto update = database_.begin(context);
        if (!lock_singleton(update, context, "refund-worker", owner)) {
            return -1;
        }
        const auto current = update.execute(
            context,
            "SELECT financial_state FROM messaging.messages WHERE id = ? AND lease_owner = ? "
            "AND financial_state = 'reserved' FOR UPDATE",
            id, owner);
        if (current.empty()) {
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
        insert_worker_event(update, context, "message.status.changed", id, tenant_id,
                            row["status"].as<std::string>(), context.correlation_id());
        update.commit(context);
        ++refunded;
    }
    return refunded;
}

int HousekeepingService::inbound_once(const OperationContext& context, const std::string& owner) {
    if (inbound_provider_ == nullptr ||
        !acquire_singleton(database_, context, "inbound-sync-worker", owner)) {
        return 0;
    }
    const auto cursor =
        database_.execute(context,
                          "SELECT coalesce(max(last_provider_message_id), 0) AS last_id "
                          "FROM integration.inbound_cursors WHERE provider_id = 'candoo'");
    auto last_id = cursor[0]["last_id"].as<std::int64_t>();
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
                "VALUES (?, ?, 'candoo', ?, ?, ?, (?::timestamp AT TIME ZONE ?)) "
                "ON CONFLICT (provider_id, provider_message_id) DO NOTHING RETURNING id",
                assignment[0]["tenant_id"].as<std::string>(),
                assignment[0]["sender_id"].as<std::string>(), item.provider_message_id,
                item.from_number, item.body, item.received_at, provider_timezone_);
            if (!inserted.empty()) {
                ++stored;
            }
        }
        transaction.execute(context,
                            "INSERT INTO integration.inbound_cursors(provider_id, "
                            "last_provider_message_id) VALUES ('candoo', ?) "
                            "ON CONFLICT (provider_id) DO UPDATE SET last_provider_message_id = "
                            "GREATEST(integration.inbound_cursors.last_provider_message_id, "
                            "EXCLUDED.last_provider_message_id), updated_at = clock_timestamp()",
                            last_id);
        transaction.commit(context);
        if (page + 1 >= result.total_pages) {
            break;
        }
    }
    return stored;
}

}  // namespace jazebeh
