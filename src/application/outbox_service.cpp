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
        "WITH candidates AS (SELECT o.id FROM integration.outbox o "
        "WHERE o.published_at IS NULL AND o.dead_lettered_at IS NULL "
        "AND (o.lease_expires_at IS NULL OR o.lease_expires_at < clock_timestamp()) "
        "AND NOT EXISTS (SELECT 1 FROM integration.outbox prior "
        "WHERE prior.partition_key = o.partition_key AND prior.event_type = o.event_type "
        "AND prior.published_at IS NULL AND prior.dead_lettered_at IS NULL "
        "AND (prior.occurred_at, prior.id) < (o.occurred_at, o.id)) "
        "ORDER BY o.occurred_at, o.id FOR UPDATE OF o SKIP LOCKED LIMIT 100) "
        "UPDATE integration.outbox o SET lease_owner = ?, "
        "lease_expires_at = clock_timestamp() + interval '60 seconds' "
        "FROM candidates WHERE o.id = candidates.id "
        "RETURNING o.id, o.event_type, o.partition_key, o.payload::text",
        owner);
    transaction.commit(context);
    int published = 0;
    for (const auto& row : claimed) {
        context.throw_if_cancelled();
        const auto id = row["id"].as<std::string>();
        const auto event_type = row["event_type"].as<std::string>();
        const auto started =
            database_.execute(context,
                              "UPDATE integration.outbox SET attempts = attempts + 1 "
                              "WHERE id = ? AND lease_owner = ? AND published_at IS NULL "
                              "AND lease_expires_at > clock_timestamp() RETURNING id",
                              id, owner);
        if (started.empty()) {
            continue;
        }
        const auto succeeded = producer_.publish(context, std::string{topic_for(event_type)},
                                                 row["partition_key"].as<std::string>(),
                                                 row["payload"].as<std::string>());
        auto update = database_.begin(context);
        if (succeeded) {
            update.execute(context,
                           "UPDATE integration.outbox SET published_at = clock_timestamp(), "
                           "lease_owner = NULL, lease_expires_at = NULL, last_error_code = NULL "
                           "WHERE id = ? AND lease_owner = ? AND published_at IS NULL",
                           id, owner);
            ++published;
        } else {
            update.execute(
                context,
                "UPDATE integration.outbox SET last_error_code = 'kafka_delivery_failed', "
                "lease_owner = NULL, lease_expires_at = clock_timestamp() + interval '5 seconds' "
                "WHERE id = ? AND lease_owner = ? AND published_at IS NULL",
                id, owner);
        }
        update.commit(context);
    }
    static_cast<void>(database_.execute(
        context,
        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
        "SELECT 'outbox-relay', ?, 'unpublished', count(*)::text FROM integration.outbox "
        "WHERE published_at IS NULL "
        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
        owner));
    static_cast<void>(database_.execute(
        context,
        "INSERT INTO integration.worker_metrics(role, owner, metric, value_text) "
        "SELECT 'outbox-relay', ?, 'oldest_unpublished_age_seconds', "
        "coalesce(floor(extract(epoch FROM clock_timestamp() - min(occurred_at)))::bigint, "
        "0)::text "
        "FROM integration.outbox WHERE published_at IS NULL "
        "ON CONFLICT (role, metric) DO UPDATE SET owner = EXCLUDED.owner, "
        "value_text = EXCLUDED.value_text, observed_at = clock_timestamp()",
        owner));
    return published;
}

}  // namespace jazebeh
