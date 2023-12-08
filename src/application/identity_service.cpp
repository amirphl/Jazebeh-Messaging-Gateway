#include "application/identity_service.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <utility>
#include <vector>

#include "application/service_error.hpp"
#include "domain/crypto.hpp"

namespace jazebeh {
namespace {

std::string required_string(const nlohmann::json& input, const std::string_view field) {
    if (!input.contains(field) || !input[field].is_string() ||
        input[field].get<std::string>().empty()) {
        throw ServiceError{400, "invalid_input",
                           "missing or invalid string field: " + std::string{field}};
    }
    return input[field].get<std::string>();
}

std::string optional_string(const nlohmann::json& input, const std::string_view field,
                            std::string fallback = {}) {
    if (!input.contains(field) || input[field].is_null()) {
        return fallback;
    }
    if (!input[field].is_string()) {
        throw ServiceError{400, "invalid_input", "field must be a string: " + std::string{field}};
    }
    return input[field].get<std::string>();
}

int integer_field(const nlohmann::json& input, const std::string_view field, const int fallback,
                  const int minimum, const int maximum) {
    if (!input.contains(field)) {
        return fallback;
    }
    if (!input[field].is_number_integer()) {
        throw ServiceError{400, "invalid_input", "field must be an integer: " + std::string{field}};
    }
    const auto value = input[field].get<int>();
    if (value < minimum || value > maximum) {
        throw ServiceError{400, "invalid_input",
                           "integer field is out of range: " + std::string{field}};
    }
    return value;
}

bool valid_uuid(const std::string& value) {
    if (value.size() != 36 || value[8] != '-' || value[13] != '-' || value[18] != '-' ||
        value[23] != '-') {
        return false;
    }
    return std::ranges::all_of(value, [index = 0](const unsigned char character) mutable {
        const auto current = index++;
        return current == 8 || current == 13 || current == 18 || current == 23 ||
               std::isxdigit(character) != 0;
    });
}

std::string uuid_field(const nlohmann::json& input, const std::string_view field) {
    auto value = required_string(input, field);
    if (!valid_uuid(value)) {
        throw ServiceError{400, "invalid_input", "field must be a UUID: " + std::string{field}};
    }
    return value;
}

std::vector<std::string> scopes_field(const nlohmann::json& input) {
    static const std::set<std::string> supported{"messages:send", "messages:read", "senders:read",
                                                 "account:read",  "reports:read",  "inbound:read"};
    if (!input.contains("scopes") || !input["scopes"].is_array() || input["scopes"].empty()) {
        throw ServiceError{400, "invalid_input", "scopes must be a non-empty array"};
    }
    std::vector<std::string> scopes;
    for (const auto& scope : input["scopes"]) {
        if (!scope.is_string() || !supported.contains(scope.get<std::string>())) {
            throw ServiceError{400, "invalid_input", "unsupported API key scope"};
        }
        scopes.push_back(scope.get<std::string>());
    }
    std::ranges::sort(scopes);
    scopes.erase(std::ranges::unique(scopes).begin(), scopes.end());
    return scopes;
}

std::string row_string(const drogon::orm::Row& row, const std::string_view column) {
    return row[std::string{column}].as<std::string>();
}

}  // namespace

bool AuthenticatedKey::has_scope(const std::string_view scope) const {
    return scopes.contains(std::string{scope});
}

void validate_admin_identity(const std::string& operator_name, const std::string& reason) {
    if (operator_name.empty() || operator_name.size() > 128 || reason.empty() ||
        reason.size() > 1000) {
        throw ServiceError{400, "admin_identity_required",
                           "every admin mutation requires an operator and reason"};
    }
}

void insert_audit(SqlTransaction& transaction, const OperationContext& context,
                  const std::string& operator_name, const std::string& reason,
                  const std::string& action, const std::string& entity_type,
                  const std::string& entity_id, const std::optional<std::string>& tenant_id,
                  const nlohmann::json& details) {
    validate_admin_identity(operator_name, reason);
    transaction.execute(
        context,
        "INSERT INTO audit.records(operator, reason, action, entity_type, entity_id, "
        "tenant_id, details) VALUES (?, ?, ?, ?, ?, NULLIF(?, '')::uuid, ?::jsonb)",
        operator_name, reason, action, entity_type, entity_id, tenant_id.value_or(""),
        details.dump());
}

IdentityService::IdentityService(const Database& database) : database_{database} {}

std::optional<AuthenticatedKey> IdentityService::authenticate(const OperationContext& context,
                                                              const std::string& api_key) {
    if (api_key.size() < 32 || api_key.size() > 128) {
        return std::nullopt;
    }
    const auto prefix = api_key.substr(0, 16);
    const auto result = database_.execute(
        context,
        "SELECT k.id, k.tenant_id, encode(k.salt, 'hex') AS salt, "
        "encode(k.key_hash, 'hex') AS hash, k.requests_per_second, k.burst, "
        "(k.expires_at IS NULL OR k.expires_at > clock_timestamp()) AS unexpired, "
        "(k.revoked_at IS NULL) AS active, t.status "
        "FROM identity.api_keys k JOIN identity.tenants t ON t.id = k.tenant_id "
        "WHERE k.prefix = ?",
        prefix);
    AuthenticatedKey identity;
    bool valid = !result.empty();
    std::array<std::byte, 16> salt{};
    std::array<std::byte, 32> expected{};
    if (valid) {
        const auto& row = result[0];
        const auto salt_bytes = hex_decode(row["salt"].as<std::string>());
        const auto hash_bytes = hex_decode(row["hash"].as<std::string>());
        std::ranges::copy(salt_bytes, salt.begin());
        std::ranges::copy(hash_bytes, expected.begin());
        identity.key_id = row_string(row, "id");
        identity.tenant_id = row_string(row, "tenant_id");
        identity.requests_per_second = row["requests_per_second"].as<int>();
        identity.burst = row["burst"].as<int>();
        valid = row["unexpired"].as<bool>() && row["active"].as<bool>() &&
                row["status"].as<std::string>() == "active";
    }
    const auto actual = hash_api_key(api_key, salt);
    if (!constant_time_equal(actual.data(), expected.data(), expected.size())) {
        valid = false;
    }
    if (!valid) {
        return std::nullopt;
    }
    const auto scopes = database_.execute(
        context, "SELECT scope FROM identity.api_key_scopes WHERE api_key_id = ?", identity.key_id);
    for (const auto& scope : scopes) {
        identity.scopes.insert(scope["scope"].as<std::string>());
    }
    static_cast<void>(
        database_.execute(context,
                          "UPDATE identity.api_keys SET last_used_at = clock_timestamp() "
                          "WHERE id = ? AND (last_used_at IS NULL OR last_used_at < "
                          "clock_timestamp() - interval '1 minute')",
                          identity.key_id));
    return identity;
}

nlohmann::json IdentityService::list_senders(const OperationContext& context,
                                             const std::string& tenant_id) const {
    const auto result =
        database_.execute(context,
                          "SELECT s.id, s.label, s.status FROM identity.senders s "
                          "JOIN identity.tenant_senders a ON a.sender_id = s.id "
                          "WHERE a.tenant_id = ? AND a.revoked_at IS NULL ORDER BY s.id",
                          tenant_id);
    auto items = nlohmann::json::array();
    for (const auto& row : result) {
        items.push_back({{"sender_id", row_string(row, "id")},
                         {"channel", "sms"},
                         {"label", row_string(row, "label")},
                         {"status", row_string(row, "status")}});
    }
    return {{"items", std::move(items)}};
}

nlohmann::json IdentityService::tenant_status(const OperationContext& context,
                                              const std::string& tenant_id) const {
    const auto result = database_.execute(
        context, "SELECT id, name, status FROM identity.tenants WHERE id = ?", tenant_id);
    if (result.empty()) {
        throw ServiceError{404, "tenant_not_found", "tenant does not exist"};
    }
    return {{"tenant_id", row_string(result[0], "id")},
            {"name", row_string(result[0], "name")},
            {"status", row_string(result[0], "status")}};
}

std::pair<int, int> IdentityService::default_ip_rate_limit(const OperationContext& context) const {
    const auto result = database_.execute(
        context,
        "SELECT requests_per_second, burst FROM identity.ip_rate_limits WHERE name = 'default'");
    if (result.empty()) {
        return {0, 0};
    }
    return {result[0]["requests_per_second"].as<int>(), result[0]["burst"].as<int>()};
}

nlohmann::json IdentityService::execute_admin(const OperationContext& context,
                                              const std::string& command,
                                              const nlohmann::json& input,
                                              const std::string& operator_name,
                                              const std::string& reason) {
    validate_admin_identity(operator_name, reason);
    if (command == "tenant-create") {
        auto transaction = database_.begin(context);
        const auto name = required_string(input, "name");
        const auto result = transaction.execute(
            context, "INSERT INTO identity.tenants(name) VALUES (?) RETURNING id", name);
        const auto id = row_string(result[0], "id");
        insert_audit(transaction, context, operator_name, reason, command, "tenant", id, id,
                     {{"name", name}});
        transaction.commit(context);
        return {{"tenant_id", id}, {"name", name}, {"status", "active"}};
    }
    if (command == "tenant-get") {
        return tenant_status(context, uuid_field(input, "tenant_id"));
    }
    if (command == "tenant-update" || command == "tenant-disable") {
        const auto tenant_id = uuid_field(input, "tenant_id");
        auto transaction = database_.begin(context);
        drogon::orm::Result result =
            command == "tenant-disable"
                ? transaction.execute(context,
                                      "UPDATE identity.tenants SET status = 'disabled', "
                                      "updated_at = clock_timestamp() WHERE id = ? "
                                      "RETURNING id",
                                      tenant_id)
                : transaction.execute(context,
                                      "UPDATE identity.tenants SET name = ?, "
                                      "updated_at = clock_timestamp() WHERE id = ? "
                                      "RETURNING id",
                                      required_string(input, "name"), tenant_id);
        if (result.empty()) {
            throw ServiceError{404, "tenant_not_found", "tenant does not exist"};
        }
        insert_audit(
            transaction, context, operator_name, reason, command, "tenant", tenant_id, tenant_id,
            command == "tenant-update" ? nlohmann::json{{"name", required_string(input, "name")}}
                                       : nlohmann::json::object());
        transaction.commit(context);
        return tenant_status(context, tenant_id);
    }
    if (command == "api-key-create") {
        const auto tenant_id = uuid_field(input, "tenant_id");
        const auto name = required_string(input, "name");
        const auto scopes = scopes_field(input);
        const auto rate = integer_field(input, "requests_per_second", 100, 1, 1000000);
        const auto burst = integer_field(input, "burst", rate, 1, 1000000);
        const auto expires_at = optional_string(input, "expires_at");
        const auto plaintext = generate_api_key();
        const auto salt = api_key_salt();
        const auto hash = hash_api_key(plaintext, salt);
        auto transaction = database_.begin(context);
        const auto tenant = transaction.execute(
            context, "SELECT status FROM identity.tenants WHERE id = ? FOR UPDATE", tenant_id);
        if (tenant.empty() || tenant[0]["status"].as<std::string>() != "active") {
            throw ServiceError{409, "tenant_inactive", "an active tenant is required"};
        }
        auto result = transaction.execute(
            context,
            "INSERT INTO identity.api_keys(tenant_id, name, prefix, salt, key_hash, "
            "requests_per_second, burst, expires_at) VALUES (?, ?, ?, decode(?, 'hex'), "
            "decode(?, 'hex'), ?, ?, NULLIF(?, '')::timestamptz) RETURNING id",
            tenant_id, name, plaintext.substr(0, 16), hex_encode(salt.data(), salt.size()),
            hex_encode(hash.data(), hash.size()), rate, burst, expires_at);
        const auto key_id = row_string(result[0], "id");
        for (const auto& scope : scopes) {
            transaction.execute(
                context, "INSERT INTO identity.api_key_scopes(api_key_id, scope) VALUES (?, ?)",
                key_id, scope);
        }
        insert_audit(transaction, context, operator_name, reason, command, "api_key", key_id,
                     tenant_id, {{"name", name}, {"scopes", scopes}});
        transaction.commit(context);
        return {{"api_key_id", key_id}, {"api_key", plaintext}, {"tenant_id", tenant_id}};
    }
    if (command == "api-key-rotate") {
        const auto key_id = uuid_field(input, "api_key_id");
        const auto prefix = required_string(input, "prefix");
        const auto plaintext = generate_api_key();
        const auto salt = api_key_salt();
        const auto hash = hash_api_key(plaintext, salt);
        auto transaction = database_.begin(context);
        const auto result = transaction.execute(
            context,
            "UPDATE identity.api_keys k SET prefix = ?, salt = decode(?, 'hex'), "
            "key_hash = decode(?, 'hex') FROM identity.tenants t WHERE k.tenant_id = t.id "
            "AND t.status = 'active' AND k.id = ? AND k.prefix = ? AND k.revoked_at IS NULL "
            "AND (k.expires_at IS NULL OR k.expires_at > clock_timestamp()) RETURNING k.tenant_id",
            plaintext.substr(0, 16), hex_encode(salt.data(), salt.size()),
            hex_encode(hash.data(), hash.size()), key_id, prefix);
        if (result.empty()) {
            throw ServiceError{409, "key_rotation_conflict",
                               "key is inactive or its prefix changed"};
        }
        const auto tenant_id = row_string(result[0], "tenant_id");
        insert_audit(transaction, context, operator_name, reason, command, "api_key", key_id,
                     tenant_id);
        transaction.commit(context);
        return {{"api_key_id", key_id}, {"api_key", plaintext}, {"tenant_id", tenant_id}};
    }
    if (command == "api-key-list") {
        const auto tenant_id = uuid_field(input, "tenant_id");
        const auto result = database_.execute(
            context,
            "SELECT k.id, k.name, k.prefix, k.created_at::text, k.expires_at::text, "
            "k.revoked_at::text, k.last_used_at::text, k.requests_per_second, k.burst "
            "FROM identity.api_keys k WHERE k.tenant_id = ? ORDER BY k.created_at DESC",
            tenant_id);
        auto items = nlohmann::json::array();
        for (const auto& row : result) {
            const auto key_id = row_string(row, "id");
            const auto granted_scopes = database_.execute(
                context,
                "SELECT scope FROM identity.api_key_scopes WHERE api_key_id = ? ORDER BY scope",
                key_id);
            auto scopes = nlohmann::json::array();
            for (const auto& scope : granted_scopes) {
                scopes.push_back(row_string(scope, "scope"));
            }
            items.push_back(
                {{"api_key_id", key_id},
                 {"name", row_string(row, "name")},
                 {"prefix", row_string(row, "prefix")},
                 {"created_at", row_string(row, "created_at")},
                 {"expires_at", row["expires_at"].isNull()
                                    ? nlohmann::json{}
                                    : nlohmann::json(row_string(row, "expires_at"))},
                 {"revoked_at", row["revoked_at"].isNull()
                                    ? nlohmann::json{}
                                    : nlohmann::json(row_string(row, "revoked_at"))},
                 {"last_used_at", row["last_used_at"].isNull()
                                      ? nlohmann::json{}
                                      : nlohmann::json(row_string(row, "last_used_at"))},
                 {"requests_per_second", row["requests_per_second"].as<int>()},
                 {"burst", row["burst"].as<int>()},
                 {"scopes", std::move(scopes)}});
        }
        return {{"items", std::move(items)}};
    }
    if (command == "api-key-revoke") {
        const auto key_id = uuid_field(input, "api_key_id");
        auto transaction = database_.begin(context);
        const auto result =
            transaction.execute(context,
                                "UPDATE identity.api_keys SET revoked_at = clock_timestamp() "
                                "WHERE id = ? AND revoked_at IS NULL RETURNING tenant_id",
                                key_id);
        if (result.empty()) {
            throw ServiceError{404, "api_key_not_found", "active API key does not exist"};
        }
        const auto tenant_id = row_string(result[0], "tenant_id");
        insert_audit(transaction, context, operator_name, reason, command, "api_key", key_id,
                     tenant_id);
        transaction.commit(context);
        return {{"api_key_id", key_id}, {"revoked", true}};
    }
    if (command == "sender-upsert") {
        const auto sender_id = optional_string(input, "sender_id", "snd_" + generate_uuid());
        const auto number = required_string(input, "provider_number");
        const auto label = required_string(input, "label");
        auto transaction = database_.begin(context);
        transaction.execute(
            context,
            "INSERT INTO identity.senders(id, provider_number, label) VALUES (?, ?, ?) "
            "ON CONFLICT (id) DO UPDATE SET provider_number = EXCLUDED.provider_number, "
            "label = EXCLUDED.label",
            sender_id, number, label);
        insert_audit(transaction, context, operator_name, reason, command, "sender", sender_id,
                     std::nullopt, {{"label", label}});
        transaction.commit(context);
        return {{"sender_id", sender_id}, {"label", label}, {"status", "active"}};
    }
    if (command == "sender-assign" || command == "sender-revoke") {
        const auto tenant_id = uuid_field(input, "tenant_id");
        const auto sender_id = required_string(input, "sender_id");
        auto transaction = database_.begin(context);
        if (command == "sender-assign") {
            const auto sender = transaction.execute(
                context, "SELECT status FROM identity.senders WHERE id = ?", sender_id);
            if (sender.empty() || sender[0]["status"].as<std::string>() != "active") {
                throw ServiceError{409, "sender_inactive", "an active sender is required"};
            }
            transaction.execute(
                context,
                "INSERT INTO identity.tenant_senders(tenant_id, sender_id) VALUES (?, ?) "
                "ON CONFLICT (tenant_id, sender_id) DO UPDATE SET revoked_at = NULL",
                tenant_id, sender_id);
        } else {
            const auto revoked = transaction.execute(
                context,
                "UPDATE identity.tenant_senders SET revoked_at = clock_timestamp() "
                "WHERE tenant_id = ? AND sender_id = ? RETURNING tenant_id",
                tenant_id, sender_id);
            if (revoked.empty()) {
                throw ServiceError{404, "sender_assignment_not_found",
                                   "sender assignment does not exist for this tenant"};
            }
        }
        insert_audit(transaction, context, operator_name, reason, command, "sender_assignment",
                     sender_id, tenant_id);
        transaction.commit(context);
        return {{"tenant_id", tenant_id},
                {"sender_id", sender_id},
                {"assigned", command == "sender-assign"}};
    }
    if (command == "provider-bind") {
        const auto tenant_id = uuid_field(input, "tenant_id");
        const auto provider = required_string(input, "provider_id");
        if (provider != "candoo") {
            throw ServiceError{400, "unsupported_provider", "v1 supports only candoo"};
        }
        auto transaction = database_.begin(context);
        transaction.execute(
            context,
            "INSERT INTO identity.provider_bindings(tenant_id, channel, provider_id) "
            "VALUES (?, 'sms', ?) ON CONFLICT (tenant_id, channel) DO UPDATE SET "
            "provider_id = EXCLUDED.provider_id, updated_at = clock_timestamp()",
            tenant_id, provider);
        insert_audit(transaction, context, operator_name, reason, command, "provider_binding",
                     tenant_id, tenant_id, {{"provider_id", provider}, {"channel", "sms"}});
        transaction.commit(context);
        return {{"tenant_id", tenant_id}, {"channel", "sms"}, {"provider_id", provider}};
    }
    if (command == "rate-limit-configure") {
        const auto rate = integer_field(input, "requests_per_second", 0, 1, 1000000);
        const auto burst = integer_field(input, "burst", 0, 1, 1000000);
        const auto key_id = optional_string(input, "api_key_id");
        if (rate == 0 || burst == 0 || (!key_id.empty() && !is_uuid(key_id))) {
            throw ServiceError{400, "invalid_input",
                               "valid rate, burst and optional API key ID required"};
        }
        std::optional<std::string> tenant_id;
        auto transaction = database_.begin(context);
        if (key_id.empty()) {
            transaction.execute(
                context,
                "INSERT INTO identity.ip_rate_limits(name, requests_per_second, burst) "
                "VALUES ('default', ?, ?) ON CONFLICT (name) DO UPDATE SET "
                "requests_per_second = EXCLUDED.requests_per_second, "
                "burst = EXCLUDED.burst",
                rate, burst);
        } else {
            const auto updated = transaction.execute(
                context,
                "UPDATE identity.api_keys SET requests_per_second = ?, burst = ? "
                "WHERE id = ? RETURNING tenant_id",
                rate, burst, key_id);
            if (updated.empty()) {
                throw ServiceError{404, "api_key_not_found", "API key does not exist"};
            }
            tenant_id = row_string(updated[0], "tenant_id");
        }
        insert_audit(transaction, context, operator_name, reason, command, "rate_limit",
                     key_id.empty() ? "default-ip" : key_id, tenant_id,
                     {{"requests_per_second", rate}, {"burst", burst}});
        transaction.commit(context);
        return {{"api_key_id", key_id.empty() ? nlohmann::json{} : nlohmann::json(key_id)},
                {"requests_per_second", rate},
                {"burst", burst}};
    }
    if (command == "audit-query") {
        const auto tenant_id = optional_string(input, "tenant_id");
        const auto limit = integer_field(input, "limit", 100, 1, 1000);
        const auto result = database_.execute(
            context,
            "SELECT id, occurred_at::text, operator, reason, action, entity_type, entity_id, "
            "tenant_id::text, details::text FROM audit.records "
            "WHERE (? = '' OR tenant_id = NULLIF(?, '')::uuid) ORDER BY occurred_at DESC, id DESC "
            "LIMIT ?::integer",
            tenant_id, tenant_id, limit);
        auto items = nlohmann::json::array();
        for (const auto& row : result) {
            items.push_back({{"audit_id", row_string(row, "id")},
                             {"occurred_at", row_string(row, "occurred_at")},
                             {"operator", row_string(row, "operator")},
                             {"reason", row_string(row, "reason")},
                             {"action", row_string(row, "action")},
                             {"entity_type", row_string(row, "entity_type")},
                             {"entity_id", row_string(row, "entity_id")},
                             {"tenant_id", row["tenant_id"].isNull()
                                               ? nlohmann::json{}
                                               : nlohmann::json(row_string(row, "tenant_id"))},
                             {"details", nlohmann::json::parse(row_string(row, "details"))}});
        }
        return {{"items", std::move(items)}};
    }
    throw ServiceError{400, "unknown_admin_command", "unsupported identity admin command"};
}

}  // namespace jazebeh
