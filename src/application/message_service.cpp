#include "application/message_service.hpp"

#include <drogon/orm/Exception.h>

#include <algorithm>
#include <set>
#include <utility>
#include <vector>

#include "application/identity_service.hpp"
#include "application/service_error.hpp"
#include "domain/crypto.hpp"
#include "domain/message.hpp"

namespace jazebeh {
namespace {

struct ValidatedMessage {
    std::string client_message_id;
    std::string sender_id;
    std::string recipient;
    std::string body;
    std::string message_type;
    std::string client_reference;
    int provider_retry_count{0};
    int validity_period_seconds{0};
    BodyAnalysis analysis;
    nlohmann::json canonical;
};

void require_object(const nlohmann::json& value, const std::string_view name) {
    if (!value.is_object()) {
        throw ServiceError{400, "invalid_json", std::string{name} + " must be a JSON object"};
    }
}

void reject_unknown_fields(const nlohmann::json& value, const std::set<std::string>& allowed) {
    for (const auto& [key, ignored] : value.items()) {
        static_cast<void>(ignored);
        if (!allowed.contains(key)) {
            throw ServiceError{400, "unknown_field", "unknown request field: " + key};
        }
    }
}

std::string string_field(const nlohmann::json& value, const std::string& field,
                         const std::size_t maximum, const bool required = true,
                         const std::string& fallback = {}, const bool body = false) {
    if (!value.contains(field)) {
        if (required) {
            throw ServiceError{400, "missing_field", "missing required field: " + field};
        }
        return fallback;
    }
    if (!value[field].is_string()) {
        throw ServiceError{400, "invalid_field", "field must be a string: " + field};
    }
    auto result = value[field].get<std::string>();
    const auto length = static_cast<std::size_t>(std::ranges::count_if(
        result, [](const unsigned char character) { return (character & 0xc0U) != 0x80U; }));
    if (result.empty() || length > maximum ||
        (!body && std::ranges::any_of(result, [](const unsigned char character) {
            return character < 0x20U || character == 0x7fU;
        }))) {
        throw ServiceError{422, "invalid_field",
                           "field has invalid length or characters: " + field};
    }
    return result;
}

int integer_field(const nlohmann::json& value, const std::string& field, const int fallback,
                  const int minimum, const int maximum) {
    if (!value.contains(field)) {
        return fallback;
    }
    if (!value[field].is_number_integer()) {
        throw ServiceError{400, "invalid_field", "field must be an integer: " + field};
    }
    const auto& number = value[field];
    if ((number.is_number_unsigned() &&
         number.get<std::uint64_t>() > static_cast<std::uint64_t>(maximum)) ||
        (!number.is_number_unsigned() &&
         (number.get<std::int64_t>() < minimum || number.get<std::int64_t>() > maximum))) {
        throw ServiceError{422, "invalid_field", "field is out of range: " + field};
    }
    return number.get<int>();
}

ValidatedMessage validate_message(const nlohmann::json& input) {
    require_object(input, "message");
    reject_unknown_fields(input, {"client_message_id", "sender_id", "recipient", "body",
                                  "message_type", "client_reference", "delivery_options"});
    ValidatedMessage result;
    result.client_message_id = string_field(input, "client_message_id", 128);
    result.sender_id = string_field(input, "sender_id", 64);
    result.recipient = normalize_iranian_recipient(string_field(input, "recipient", 16));
    result.body = string_field(input, "body", 3600, true, {}, true);
    result.message_type = string_field(input, "message_type", 32, false, "standard");
    static_cast<void>(candoo_message_type(result.message_type));
    result.client_reference = string_field(input, "client_reference", 128, false);
    result.analysis = analyze_sms_body(result.body);
    if (input.contains("delivery_options")) {
        const auto& options = input["delivery_options"];
        require_object(options, "delivery_options");
        reject_unknown_fields(options, {"retry_count", "validity_period_seconds"});
        result.provider_retry_count = integer_field(options, "retry_count", 0, 0, 10);
        result.validity_period_seconds =
            integer_field(options, "validity_period_seconds", 0, 0, 172800);
    }
    result.canonical = {{"client_message_id", result.client_message_id},
                        {"sender_id", result.sender_id},
                        {"recipient", result.recipient},
                        {"body", result.body},
                        {"message_type", result.message_type},
                        {"client_reference", result.client_reference.empty()
                                                 ? nlohmann::json{}
                                                 : nlohmann::json{result.client_reference}},
                        {"delivery_options",
                         {{"retry_count", result.provider_retry_count},
                          {"validity_period_seconds", result.validity_period_seconds}}}};
    return result;
}

std::vector<ValidatedMessage> validate_request(const nlohmann::json& payload, const bool batch,
                                               const std::int64_t maximum_batch) {
    nlohmann::json items;
    if (batch) {
        require_object(payload, "request");
        reject_unknown_fields(payload, {"messages"});
        if (!payload.contains("messages") || !payload["messages"].is_array()) {
            throw ServiceError{400, "invalid_batch", "messages must be an array"};
        }
        items = payload["messages"];
    } else {
        items = nlohmann::json::array({payload});
    }
    if (items.empty() || items.size() > static_cast<std::size_t>(maximum_batch)) {
        throw ServiceError{422, "invalid_batch_size", "batch size exceeds the configured limit"};
    }
    std::vector<ValidatedMessage> result;
    std::set<std::string> client_ids;
    for (const auto& item : items) {
        auto validated = validate_message(item);
        if (!client_ids.insert(validated.client_message_id).second) {
            throw ServiceError{409, "duplicate_client_message_id",
                               "client_message_id values must be unique within a batch"};
        }
        result.push_back(std::move(validated));
    }
    return result;
}

nlohmann::json nullable_timestamp(const drogon::orm::Row& row, const std::string& column) {
    if (row[column].isNull()) {
        return nullptr;
    }
    return row[column].as<std::string>();
}

nlohmann::json detail_from_row(const drogon::orm::Row& row) {
    return {{"message_id", row["id"].as<std::string>()},
            {"client_message_id", row["client_message_id"].as<std::string>()},
            {"client_reference", row["client_reference"].isNull()
                                     ? nlohmann::json{}
                                     : nlohmann::json{row["client_reference"].as<std::string>()}},
            {"sender_id", row["sender_id"].as<std::string>()},
            {"recipient", row["recipient"].as<std::string>()},
            {"message_type", row["message_type"].as<std::string>()},
            {"status", row["status"].as<std::string>()},
            {"verification_state", row["verification_state"].as<std::string>()},
            {"financial_state", row["financial_state"].as<std::string>()},
            {"reserved_amount_toman", row["reserved_toman"].as<Toman>()},
            {"charged_amount_toman", row["charged_toman"].as<Toman>()},
            {"refunded_amount_toman", row["refunded_toman"].as<Toman>()},
            {"created_at", row["created_at"].as<std::string>()},
            {"submitted_at", nullable_timestamp(row, "submitted_at")},
            {"provider_accepted_at", nullable_timestamp(row, "provider_accepted_at")},
            {"last_status_at", nullable_timestamp(row, "last_status_at")},
            {"delivered_at", nullable_timestamp(row, "delivered_at")}};
}

constexpr std::string_view detail_select =
    "SELECT m.id, r.client_message_id, m.client_reference, m.sender_id, m.recipient, "
    "m.message_type, m.status, m.verification_state, m.financial_state, m.reserved_toman, "
    "m.charged_toman, m.refunded_toman, integration.rfc3339(m.accepted_at) AS created_at, "
    "integration.rfc3339(m.submitted_at) AS submitted_at, "
    "integration.rfc3339(m.provider_accepted_at) AS provider_accepted_at, "
    "integration.rfc3339(m.last_status_at) AS last_status_at, "
    "integration.rfc3339(m.delivered_at) AS delivered_at "
    "FROM messaging.messages m JOIN messaging.message_registry r ON r.id = m.id ";

}  // namespace

MessageService::MessageService(const Database& database, FinanceService& finance,
                               config::Messaging messaging_config)
    : database_{database}, finance_{finance}, messaging_config_{messaging_config} {}

nlohmann::json MessageService::accept(const OperationContext& context, const std::string& tenant_id,
                                      const std::string& idempotency_key,
                                      const nlohmann::json& payload, const bool batch,
                                      const std::string& admission_block_reason) {
    try {
        return accept_transaction(context, tenant_id, idempotency_key, payload, batch,
                                  admission_block_reason);
    } catch (const drogon::orm::SqlError& error) {
        const auto& state = error.sqlState();
        if (state == "P0002") {
            throw ServiceError{402, "insufficient_balance",
                               "available wallet balance cannot fund this batch"};
        }
        if (state == "22003") {
            throw ServiceError{422, "arithmetic_overflow", "message pricing arithmetic overflowed"};
        }
        if (state == "23505") {
            throw ServiceError{409, "client_message_id_exists",
                               "client_message_id already exists for this tenant"};
        }
        if (state == "23503") {
            throw ServiceError{422, "invalid_reference", "a referenced resource is invalid"};
        }
        throw ServiceError{503, "acceptance_unavailable", "durable message acceptance failed"};
    } catch (const std::overflow_error&) {
        throw ServiceError{422, "arithmetic_overflow", "message pricing arithmetic overflowed"};
    }
}

nlohmann::json MessageService::accept_transaction(const OperationContext& context,
                                                  const std::string& tenant_id,
                                                  const std::string& idempotency_key,
                                                  const nlohmann::json& payload, const bool batch,
                                                  const std::string& admission_block_reason) {
    if (idempotency_key.size() < 16 || idempotency_key.size() > 128 ||
        std::ranges::any_of(idempotency_key, [](const unsigned char character) {
            return character < 0x21U || character > 0x7eU;
        })) {
        throw ServiceError{400, "invalid_idempotency_key",
                           "Idempotency-Key must contain 16 to 128 visible ASCII characters"};
    }
    const auto messages = validate_request(payload, batch, messaging_config_.max_public_batch_size);
    auto canonical_items = nlohmann::json::array();
    for (const auto& message : messages) {
        canonical_items.push_back(message.canonical);
    }
    const auto canonical = nlohmann::json{{"operation", batch ? "batch" : "single"},
                                          {"messages", std::move(canonical_items)}};
    const auto request_hash = sha256_hex(canonical.dump());

    auto transaction = database_.begin(context);
    transaction.execute(context, "SELECT pg_advisory_xact_lock(hashtextextended(?, 0))",
                        tenant_id + ":" + idempotency_key);
    const auto existing = transaction.execute(
        context,
        "SELECT request_hash, response::text FROM messaging.idempotency_requests "
        "WHERE tenant_id = ? AND key = ? FOR UPDATE",
        tenant_id, idempotency_key);
    if (!existing.empty()) {
        if (existing[0]["request_hash"].as<std::string>() != request_hash) {
            throw ServiceError{409, "idempotency_conflict",
                               "Idempotency-Key was used with a different payload"};
        }
        if (existing[0]["response"].isNull()) {
            throw ServiceError{409, "acceptance_incomplete", "original acceptance is incomplete"};
        }
        auto response = nlohmann::json::parse(existing[0]["response"].as<std::string>());
        transaction.commit(context);
        return response;
    }
    if (!admission_block_reason.empty()) {
        throw ServiceError{503, "admission_closed",
                           "message admission is closed: " + admission_block_reason};
    }
    transaction.execute(context,
                        "INSERT INTO messaging.idempotency_requests(tenant_id, key, request_hash) "
                        "VALUES (?, ?, ?)",
                        tenant_id, idempotency_key, request_hash);
    const auto tenant = transaction.execute(
        context, "SELECT status FROM identity.tenants WHERE id = ? FOR SHARE", tenant_id);
    if (tenant.empty() || tenant[0]["status"].as<std::string>() != "active") {
        throw ServiceError{403, "tenant_inactive", "tenant is not active"};
    }
    const auto accepted_at =
        transaction
            .execute(context, "SELECT integration.rfc3339(clock_timestamp()) AS now")[0]["now"]
            .as<std::string>();

    struct PreparedMessage {
        const ValidatedMessage* input;
        PriceQuote quote;
        std::string provider_id;
    };
    std::vector<PreparedMessage> prepared;
    Toman total = 0;
    for (const auto& message : messages) {
        const auto binding = transaction.execute(
            context,
            "SELECT b.provider_id FROM identity.tenant_senders a "
            "JOIN identity.senders s ON s.id = a.sender_id AND s.status = 'active' "
            "JOIN identity.provider_bindings b ON b.tenant_id = a.tenant_id AND b.channel = 'sms' "
            "WHERE a.tenant_id = ? AND a.sender_id = ? AND a.revoked_at IS NULL",
            tenant_id, message.sender_id);
        if (binding.empty()) {
            throw ServiceError{403, "sender_not_assigned",
                               "sender is not actively assigned to this tenant"};
        }
        const auto duplicate = transaction.execute(context,
                                                   "SELECT id FROM messaging.message_registry "
                                                   "WHERE tenant_id = ? AND client_message_id = ?",
                                                   tenant_id, message.client_message_id);
        if (!duplicate.empty()) {
            throw ServiceError{409, "client_message_id_exists",
                               "client_message_id already exists for this tenant"};
        }
        const auto provider_id = binding[0]["provider_id"].as<std::string>();
        auto quote =
            finance_.pricing().quote(transaction, context,
                                     PricingInput{.tenant_id = tenant_id,
                                                  .provider_id = provider_id,
                                                  .channel = "sms",
                                                  .message_type = message.message_type,
                                                  .sender_id = message.sender_id,
                                                  .segment_count = message.analysis.segment_count,
                                                  .encoding = message.analysis.encoding,
                                                  .effective_time = accepted_at});
        if (quote.amount_toman <= 0 || quote.rule_version.empty() || !quote.breakdown.is_object()) {
            throw ServiceError{422, "invalid_price", "pricing policy returned an invalid quote"};
        }
        total = checked_add(total, quote.amount_toman);
        prepared.push_back(PreparedMessage{
            .input = &message, .quote = std::move(quote), .provider_id = provider_id});
    }
    const auto reservation =
        finance_.reserve(transaction, context, tenant_id, idempotency_key, total,
                         {{"request_hash", request_hash}, {"message_count", messages.size()}});

    auto accepted_messages = nlohmann::json::array();
    const auto audit_entity = generate_uuid();
    for (const auto& item : prepared) {
        const auto& message = *item.input;
        const auto id = generate_uuid();
        const auto event_id = generate_uuid();
        transaction.execute(
            context,
            "INSERT INTO messaging.message_registry(id, tenant_id, client_message_id, "
            "accepted_at) VALUES (?, ?, ?, ?::timestamptz)",
            id, tenant_id, message.client_message_id, accepted_at);
        transaction.execute(
            context,
            "INSERT INTO messaging.messages(id, tenant_id, accepted_at, client_reference, "
            "sender_id, "
            "recipient, body, message_type, encoding, segment_count, status, provider_id, "
            "pricing_rule_id, pricing_rule_version, pricing_breakdown, reserved_toman, "
            "provider_retry_count, validity_period_seconds) VALUES (?, ?, ?::timestamptz, "
            "NULLIF(?, ''), ?, ?, ?, ?, ?, ?, 'accepted', ?, NULLIF(?, '')::uuid, ?, ?::jsonb, ?, "
            "?, ?)",
            id, tenant_id, accepted_at, message.client_reference, message.sender_id,
            message.recipient, message.body, message.message_type, message.analysis.encoding,
            message.analysis.segment_count, item.provider_id, item.quote.rule_id,
            item.quote.rule_version, item.quote.breakdown.dump(), item.quote.amount_toman,
            message.provider_retry_count, message.validity_period_seconds);
        transaction.execute(
            context,
            "INSERT INTO finance.message_allocations(message_id, reservation_journal_id, "
            "amount_toman) VALUES (?, ?, ?)",
            id, reservation, item.quote.amount_toman);
        const auto event = nlohmann::json{{"event_id", event_id},
                                          {"message_id", id},
                                          {"tenant_id", tenant_id},
                                          {"accepted_at", accepted_at},
                                          {"correlation_id", context.correlation_id()},
                                          {"trace_id", context.trace().trace_id}};
        transaction.execute(
            context,
            "INSERT INTO integration.outbox(id, event_type, aggregate_id, partition_key, "
            "payload) VALUES (?, 'message.submit.requested', ?, ?, ?::jsonb)",
            event_id, id, id, event.dump());
        accepted_messages.push_back({{"message_id", id},
                                     {"client_message_id", message.client_message_id},
                                     {"status", "accepted"},
                                     {"status_url", "/v1/messages/" + id}});
    }
    nlohmann::json response;
    if (batch) {
        response = {{"request_id", context.request_id()},
                    {"accepted_at", accepted_at},
                    {"accepted_count", accepted_messages.size()},
                    {"messages", std::move(accepted_messages)}};
    } else {
        response = {{"request_id", context.request_id()},
                    {"accepted_at", accepted_at},
                    {"message", std::move(accepted_messages[0])}};
    }
    insert_audit(transaction, context, "tenant:" + tenant_id, "customer message acceptance",
                 batch ? "message.batch.accept" : "message.accept", "message_batch", audit_entity,
                 tenant_id,
                 {{"request_hash", request_hash},
                  {"message_count", messages.size()},
                  {"reservation_journal_id", reservation}});
    transaction.execute(context,
                        "UPDATE messaging.idempotency_requests SET response = ?::jsonb, "
                        "completed_at = clock_timestamp() WHERE tenant_id = ? AND key = ?",
                        response.dump(), tenant_id, idempotency_key);
    transaction.commit(context);
    return response;
}

nlohmann::json MessageService::detail(const OperationContext& context, const std::string& tenant_id,
                                      const std::string& message_id) const {
    if (!is_uuid(message_id)) {
        throw ServiceError{400, "invalid_message_id", "message_id must be a UUID"};
    }
    const auto result = database_.execute(
        context, std::string{detail_select} + "WHERE m.id = ? AND m.tenant_id = ?", message_id,
        tenant_id);
    if (result.empty()) {
        throw ServiceError{404, "message_not_found", "message does not exist in this tenant"};
    }
    return detail_from_row(result[0]);
}

nlohmann::json MessageService::lookup(const OperationContext& context, const std::string& tenant_id,
                                      const nlohmann::json& payload) const {
    require_object(payload, "request");
    reject_unknown_fields(payload, {"message_ids", "client_message_ids"});
    auto message_ids = payload.value("message_ids", nlohmann::json::array());
    auto client_ids = payload.value("client_message_ids", nlohmann::json::array());
    if (!message_ids.is_array() || !client_ids.is_array() ||
        message_ids.size() + client_ids.size() == 0 ||
        message_ids.size() + client_ids.size() > 1000) {
        throw ServiceError{400, "invalid_lookup", "lookup requires between 1 and 1000 identifiers"};
    }
    for (const auto& id : message_ids) {
        if (!id.is_string() || !is_uuid(id.get<std::string>())) {
            throw ServiceError{400, "invalid_message_id", "message_ids must contain UUIDs"};
        }
    }
    for (const auto& id : client_ids) {
        if (!id.is_string() || id.get<std::string>().empty() ||
            id.get<std::string>().size() > 128) {
            throw ServiceError{400, "invalid_client_message_id",
                               "invalid client message identifier"};
        }
    }
    const auto result = database_.execute(
        context,
        std::string{detail_select} +
            "WHERE m.tenant_id = ? AND (m.id IN (SELECT value::uuid FROM "
            "jsonb_array_elements_text(?::jsonb)) OR r.client_message_id IN "
            "(SELECT value FROM jsonb_array_elements_text(?::jsonb))) ORDER BY m.accepted_at DESC",
        tenant_id, message_ids.dump(), client_ids.dump());
    auto items = nlohmann::json::array();
    for (const auto& row : result) {
        items.push_back(detail_from_row(row));
    }
    return {{"items", std::move(items)}};
}

}  // namespace jazebeh
