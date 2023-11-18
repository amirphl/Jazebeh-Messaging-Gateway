#include "application/worker_repository.hpp"

#include <nlohmann/json.hpp>

#include "domain/crypto.hpp"

namespace jazebeh {

bool acquire_singleton(const Database& database, const OperationContext& context,
                       const std::string& role, const std::string& owner) {
    const auto result =
        database.execute(context,
                         "INSERT INTO integration.process_leases(role, owner, expires_at) "
                         "VALUES (?, ?, clock_timestamp() + interval '5 minutes') "
                         "ON CONFLICT (role) DO UPDATE SET owner = EXCLUDED.owner, "
                         "expires_at = EXCLUDED.expires_at, updated_at = clock_timestamp() "
                         "WHERE integration.process_leases.expires_at < clock_timestamp() "
                         "OR integration.process_leases.owner = EXCLUDED.owner RETURNING role",
                         role, owner);
    return !result.empty();
}

void release_singleton(const Database& database, const OperationContext& context,
                       const std::string& role, const std::string& owner) {
    static_cast<void>(
        database.execute(context,
                         "UPDATE integration.process_leases SET expires_at = clock_timestamp() "
                         "WHERE role = ? AND owner = ?",
                         role, owner));
}

void insert_worker_event(SqlTransaction& transaction, const OperationContext& context,
                         const std::string& event_type, const std::string& message_id,
                         const std::string& tenant_id, const std::string& status,
                         const std::string& correlation_id) {
    const auto event_id = generate_uuid();
    const auto payload = nlohmann::json{{"event_id", event_id},
                                        {"message_id", message_id},
                                        {"tenant_id", tenant_id},
                                        {"status", status},
                                        {"correlation_id", correlation_id}};
    transaction.execute(
        context,
        "INSERT INTO integration.outbox(id, event_type, aggregate_id, partition_key, "
        "payload) VALUES (?, ?, ?, ?, ?::jsonb)",
        event_id, event_type, message_id, message_id, payload.dump());
}

}  // namespace jazebeh
