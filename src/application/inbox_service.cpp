#include "application/inbox_service.hpp"

#include <nlohmann/json.hpp>

#include "domain/crypto.hpp"

namespace jazebeh {

InboxService::InboxService(const Database& database, KafkaConsumer& consumer)
    : database_{database}, consumer_{consumer} {}

int InboxService::consume_once(const OperationContext& context) {
    auto message = consumer_.poll(context, std::chrono::milliseconds{100});
    if (!message) {
        return 0;
    }
    auto transaction = database_.begin(context);
    std::string valid_event_id;
    try {
        const auto event = nlohmann::json::parse(message->payload());
        const auto event_id = event.at("event_id").get<std::string>();
        if (is_uuid(event_id)) {
            valid_event_id = event_id;
        }
        const auto message_id = event.at("message_id").get<std::string>();
        if (!is_uuid(event_id) || !is_uuid(message_id)) {
            throw std::invalid_argument{"invalid event identifiers"};
        }
        const auto inserted = transaction.execute(
            context,
            "INSERT INTO integration.inbox(consumer_name, event_id) VALUES ('submit-worker', ?) "
            "ON CONFLICT DO NOTHING RETURNING event_id",
            event_id);
        if (!inserted.empty()) {
            transaction.execute(context,
                                "UPDATE messaging.messages SET status = 'queued', "
                                "next_attempt_at = clock_timestamp() "
                                "WHERE id = ? AND status = 'accepted'",
                                message_id);
        }
    } catch (const std::exception&) {
        transaction.execute(
            context,
            "INSERT INTO integration.dead_letters(event_id, topic, reason_code, payload) "
            "VALUES (NULLIF(?, '')::uuid, ?, 'invalid_event', '{}'::jsonb)",
            valid_event_id, message->topic());
    }
    transaction.commit(context);
    message->commit(context);
    return 1;
}

}  // namespace jazebeh
