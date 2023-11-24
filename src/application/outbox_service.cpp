#include "application/outbox_service.hpp"

#include <string>
#include <string_view>

namespace jazebeh {
namespace {

std::string_view topic_for(const std::string_view event_type) {
    if (event_type == "message.submit.requested") {
        return "jazebeh.message.submit";
    }
    if (event_type == "message.status.changed") {
        return "jazebeh.message.status.changed";
    }
    return "jazebeh.integration.dead-letter";
}

}  // namespace

OutboxService::OutboxService(const Database& database, KafkaProducer& producer)
    : database_{database}, producer_{producer} {}

int OutboxService::relay_once(const OperationContext& context, const std::string& owner) {
    auto transaction = database_.begin(context);
    const auto claimed = transaction.execute(
        context,
        "WITH candidates AS (SELECT id FROM integration.outbox "
        "WHERE published_at IS NULL AND dead_lettered_at IS NULL "
        "AND (lease_expires_at IS NULL OR lease_expires_at < clock_timestamp()) "
        "ORDER BY occurred_at, id FOR UPDATE SKIP LOCKED LIMIT 100) "
        "UPDATE integration.outbox o SET lease_owner = ?, "
        "lease_expires_at = clock_timestamp() + interval '30 seconds', attempts = o.attempts + 1 "
        "FROM candidates WHERE o.id = candidates.id "
        "RETURNING o.id, o.event_type, o.partition_key, o.payload::text, o.attempts",
        owner);
    transaction.commit(context);
    int published = 0;
    for (const auto& row : claimed) {
        context.throw_if_cancelled();
        const auto id = row["id"].as<std::string>();
        const auto event_type = row["event_type"].as<std::string>();
        const auto attempts = row["attempts"].as<int>();
        const auto succeeded = producer_.publish(context, std::string{topic_for(event_type)},
                                                 row["partition_key"].as<std::string>(),
                                                 row["payload"].as<std::string>());
        auto update = database_.begin(context);
        if (succeeded) {
            update.execute(context,
                           "UPDATE integration.outbox SET published_at = clock_timestamp(), "
                           "lease_owner = NULL, lease_expires_at = NULL, last_error_code = NULL "
                           "WHERE id = ? AND lease_owner = ?",
                           id, owner);
            ++published;
        } else {
            update.execute(
                context,
                "UPDATE integration.outbox SET last_error_code = 'kafka_delivery_failed' "
                "WHERE id = ? AND lease_owner = ?",
                id, owner);
            if (attempts >= 20) {
                update.execute(context,
                               "INSERT INTO integration.dead_letters(event_id, topic, reason_code, "
                               "payload) SELECT id, ?, 'kafka_delivery_exhausted', payload "
                               "FROM integration.outbox WHERE id = ? "
                               "ON CONFLICT DO NOTHING",
                               std::string{topic_for(event_type)}, id);
                update.execute(
                    context,
                    "UPDATE integration.outbox SET dead_lettered_at = clock_timestamp(), "
                    "lease_owner = NULL, lease_expires_at = NULL WHERE id = ?",
                    id);
            }
        }
        update.commit(context);
    }
    static_cast<void>(database_.execute(
        context,
        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
        "SELECT 'outbox-relay', ?, 'unpublished', count(*)::text FROM integration.outbox "
        "WHERE published_at IS NULL AND dead_lettered_at IS NULL "
        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
        owner));
    static_cast<void>(database_.execute(
        context,
        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
        "SELECT 'outbox-relay', ?, 'oldest_unpublished_age_seconds', "
        "coalesce(floor(extract(epoch FROM clock_timestamp() - min(occurred_at)))::bigint, "
        "0)::text "
        "FROM integration.outbox WHERE published_at IS NULL AND dead_lettered_at IS NULL "
        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
        owner));
    return published;
}

}  // namespace jazebeh
