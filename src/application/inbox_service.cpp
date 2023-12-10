#include "application/inbox_service.hpp"

#include <nlohmann/json.hpp>

#include "domain/crypto.hpp"

namespace jazebeh {

InboxService::InboxService(const Database& database, KafkaConsumer& consumer)
    : database_{database}, consumer_{consumer} {}

int InboxService::consume_once(const OperationContext& context,
                               const std::chrono::milliseconds poll_timeout) {
    if (needs_reset_) {
        consumer_.reset();
        needs_reset_ = false;
    }
    auto message = consumer_.poll(context, poll_timeout);
    if (!message) {
        return 0;
    }
    try {
        std::string event_id;
        std::string message_id;
        bool valid = false;
        try {
            const auto event = nlohmann::json::parse(message->payload());
            event_id = event.at("event_id").get<std::string>();
            message_id = event.at("message_id").get<std::string>();
            valid = is_uuid(event_id) && is_uuid(message_id);
        } catch (const nlohmann::json::exception&) {
            // Malformed payloads are handled separately from storage failures.
            valid = false;
        }
        auto transaction = database_.begin(context);
        if (valid) {
            const auto inserted =
                transaction.execute(context,
                                    "INSERT INTO integration.inbox(consumer_name, event_id) VALUES "
                                    "('submit-worker', ?) "
                                    "ON CONFLICT DO NOTHING RETURNING event_id",
                                    event_id);
            if (!inserted.empty()) {
                transaction.execute(context,
                                    "UPDATE messaging.messages SET status = 'queued', "
                                    "next_attempt_at = clock_timestamp() "
                                    "WHERE id = ? AND status = 'accepted'",
                                    message_id);
            }
        } else {
            transaction.execute(
                context,
                "INSERT INTO integration.dead_letters(event_id, topic, reason_code, payload, "
                "kafka_partition, kafka_offset) VALUES (NULLIF(?, '')::uuid, ?, 'invalid_event', "
                "'{}'::jsonb, ?, ?) ON CONFLICT (topic, kafka_partition, kafka_offset) DO NOTHING",
                is_uuid(event_id) ? event_id : "", message->topic(), message->partition(),
                message->offset());
        }
        transaction.commit(context);
        message->commit(context);
    } catch (...) {
        // Seek before polling again; rejoin if assignment or seek is unavailable.
        if (!message->seek_for_retry()) {
            message->preserve_retry_offset();
            message.reset();
            needs_reset_ = true;
        }
        throw;
    }
    return 1;
}

}  // namespace jazebeh
