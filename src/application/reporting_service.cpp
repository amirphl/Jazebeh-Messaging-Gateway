#include "application/reporting_service.hpp"

#include <algorithm>
#include <regex>
#include <set>

#include "application/identity_service.hpp"
#include "application/service_error.hpp"
#include "domain/crypto.hpp"
#include "domain/message.hpp"
#include "domain/money.hpp"

namespace jazebeh {
namespace {

bool valid_rfc3339(const std::string& value);

std::string optional_string(const nlohmann::json& filters, const std::string& key) {
    if (!filters.contains(key)) {
        return {};
    }
    const auto& value = filters.at(key);
    if (!value.is_string()) {
        throw ServiceError{400, "invalid_filter", "report filter must be a string: " + key};
    }
    return value.get<std::string>();
}

int page_limit(const nlohmann::json& filters, const config::Reporting& config) {
    if (!filters.contains("limit")) {
        return static_cast<int>(config.default_page_size);
    }
    const auto& value = filters.at("limit");
    if (!value.is_number_integer() || value.get<int>() < 1 ||
        value.get<int>() > config.max_page_size) {
        throw ServiceError{400, "invalid_limit", "report page limit is invalid"};
    }
    return value.get<int>();
}

std::pair<std::string, std::string> range_filter(const nlohmann::json& filters,
                                                 const config::Reporting& config,
                                                 const OperationContext& context,
                                                 const Database& database) {
    const auto from = optional_string(filters, "from");
    const auto to = optional_string(filters, "to");
    if (from.empty() || to.empty()) {
        throw ServiceError{400, "invalid_range", "from and to are required"};
    }
    if (!valid_rfc3339(from) || !valid_rfc3339(to)) {
        throw ServiceError{400, "invalid_range", "report timestamps must use RFC 3339 format"};
    }
    try {
        const auto result =
            database.execute(context,
                             "SELECT ?::timestamptz < ?::timestamptz AND ?::timestamptz <= "
                             "?::timestamptz + (?::bigint * interval '1 day') AS valid",
                             from, to, to, from, config.max_report_range_days);
        if (!result[0]["valid"].as<bool>()) {
            throw ServiceError{400, "invalid_range", "report date range is invalid or too large"};
        }
    } catch (const drogon::orm::SqlError&) {
        throw ServiceError{400, "invalid_range", "report timestamps must use RFC 3339 format"};
    }
    return {from, to};
}

std::pair<std::string, std::string> cursor(const nlohmann::json& filters,
                                           const std::string& time_field) {
    const auto encoded = optional_string(filters, "cursor");
    if (encoded.empty()) {
        return {};
    }
    try {
        const auto value = nlohmann::json::parse(base64url_decode(encoded));
        const auto id = value.at("id").get<std::string>();
        if (!is_uuid(id)) {
            throw ServiceError{400, "invalid_cursor", "report cursor is invalid"};
        }
        return {value.at(time_field).get<std::string>(), id};
    } catch (const std::exception&) {
        throw ServiceError{400, "invalid_cursor", "report cursor is invalid"};
    }
}

std::string next_cursor(const drogon::orm::Row& row, const std::string& time_column) {
    return base64url_encode(nlohmann::json{{time_column, row[time_column].as<std::string>()},
                                           {"id", row["id"].as<std::string>()}}
                                .dump());
}

void validate_type_status(const std::string& message_type, const std::string& status) {
    static const std::set<std::string> statuses{"accepted",
                                                "queued",
                                                "submitting",
                                                "submission_unknown",
                                                "provider_accepted",
                                                "provider_rejected",
                                                "delivery_pending",
                                                "delivered",
                                                "failed",
                                                "blacklisted",
                                                "manual_review"};
    if ((!message_type.empty() && !known_message_type(message_type)) ||
        (!status.empty() && !statuses.contains(status))) {
        throw ServiceError{400, "invalid_filter", "message type or status filter is invalid"};
    }
}

bool valid_rfc3339(const std::string& value) {
    if (value.empty()) {
        return true;
    }
    static const std::regex pattern{
        R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}[Tt][0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]+)?([Zz]|[+-][0-9]{2}:[0-9]{2})$)"};
    if (!std::regex_match(value, pattern)) {
        return false;
    }
    const auto number = [&value](const std::size_t offset, const std::size_t count) {
        return std::stoi(value.substr(offset, count));
    };
    const std::chrono::year_month_day date{
        std::chrono::year{number(0, 4)},
        std::chrono::month{static_cast<unsigned int>(number(5, 2))},
        std::chrono::day{static_cast<unsigned int>(number(8, 2))}};
    if (!date.ok() || number(11, 2) > 23 || number(14, 2) > 59 || number(17, 2) > 59) {
        return false;
    }
    const auto zone = value.find_last_of("+-");
    return zone == std::string::npos || zone < 19 ||
           (number(zone + 1, 2) <= 23 && number(zone + 4, 2) <= 59);
}

}  // namespace

ReportingService::ReportingService(const Database& database, config::Reporting config)
    : database_{database}, config_{config} {}

nlohmann::json ReportingService::messages(const OperationContext& context,
                                          const std::string& tenant_id,
                                          const nlohmann::json& filters) const {
    const auto [from, to] = range_filter(filters, config_, context, database_);
    const auto provider = optional_string(filters, "provider_id");
    const auto type = optional_string(filters, "message_type");
    const auto sender = optional_string(filters, "sender_id");
    const auto status = optional_string(filters, "status");
    const auto reference = optional_string(filters, "client_reference");
    validate_type_status(type, status);
    const auto include_body = filters.value("include_body", false);
    const auto limit = page_limit(filters, config_);
    const auto [after_time, after_id] = cursor(filters, "created_at");
    if (!valid_rfc3339(after_time)) {
        throw ServiceError{400, "invalid_cursor", "report cursor timestamp is invalid"};
    }
    const auto cursor_id = after_id.empty() ? generate_uuid() : after_id;
    const auto predicates = [](const std::string& alias) {
        return alias + ".tenant_id = ? AND " + alias + ".accepted_at >= ?::timestamptz AND " +
               alias + ".accepted_at < ?::timestamptz AND (? = '' OR " + alias +
               ".provider_id = ?) AND (? = '' OR " + alias + ".message_type = ?) " +
               "AND (? = '' OR " + alias + ".sender_id = ?) AND (? = '' OR " + alias +
               ".status = ?) AND (? = '' OR " + alias + ".client_reference = ?)";
    };
    const auto hot =
        "SELECT m.id, r.client_message_id, m.client_reference, m.accepted_at, m.sender_id, "
        "m.recipient, m.body, m.message_type, m.status, m.financial_state, m.reserved_toman, "
        "m.provider_id FROM messaging.messages m "
        "JOIN messaging.message_registry r ON r.id = m.id WHERE " +
        predicates("m");
    const auto archived =
        " UNION ALL SELECT a.id, a.client_message_id, a.client_reference, a.accepted_at, "
        "a.sender_id, a.recipient, a.body, a.message_type, a.status, a.financial_state, "
        "a.reserved_toman, a.provider_id FROM archive.messages "
        "a "
        "JOIN archive.catalog c ON c.partition_name = a.partition_name "
        "WHERE c.status IN ('archived', 'pruned') "
        "AND NOT EXISTS (SELECT 1 FROM messaging.messages m WHERE m.id = a.id "
        "AND m.accepted_at = a.accepted_at) AND " +
        predicates("a");
    const auto sql =
        "WITH combined AS (" + hot + archived +
        ") SELECT combined.id, client_message_id, "
        "client_reference, integration.rfc3339(accepted_at) AS created_at, sender_id, "
        "recipient, CASE WHEN ? THEN body ELSE NULL END AS body, message_type, status, "
        "financial_state, reserved_toman, "
        "coalesce(-settlement.reserved_delta_toman, 0) AS charged_toman, "
        "coalesce(-refund.reserved_delta_toman, 0) AS refunded_toman, provider_id "
        "FROM combined LEFT JOIN finance.journals settlement "
        "ON settlement.message_id = combined.id AND settlement.operation = 'settlement' "
        "LEFT JOIN finance.journals refund ON refund.message_id = combined.id "
        "AND refund.operation = 'refund' "
        "WHERE (? = '' OR (accepted_at, combined.id) < "
        "(NULLIF(?, '')::timestamptz, ?::uuid)) "
        "ORDER BY accepted_at DESC, combined.id DESC LIMIT ?::integer";
    const auto bind = [&](auto&& call) {
        return call(tenant_id, from, to, provider, provider, type, type, sender, sender, status,
                    status, reference, reference, tenant_id, from, to, provider, provider, type,
                    type, sender, sender, status, status, reference, reference, include_body,
                    after_time, after_time, cursor_id, limit + 1);
    };
    const auto result = bind([&](auto&&... arguments) {
        return database_.execute(context, sql, std::forward<decltype(arguments)>(arguments)...);
    });
    auto items = nlohmann::json::array();
    const auto count = std::min<std::size_t>(result.size(), static_cast<std::size_t>(limit));
    for (std::size_t index = 0; index < count; ++index) {
        const auto& row = result[index];
        items.push_back(
            {{"message_id", row["id"].as<std::string>()},
             {"client_message_id", row["client_message_id"].as<std::string>()},
             {"client_reference", row["client_reference"].isNull()
                                      ? nlohmann::json{}
                                      : nlohmann::json(row["client_reference"].as<std::string>())},
             {"created_at", row["created_at"].as<std::string>()},
             {"sender_id", row["sender_id"].as<std::string>()},
             {"recipient", row["recipient"].as<std::string>()},
             {"body", row["body"].isNull() ? nlohmann::json{}
                                           : nlohmann::json(row["body"].as<std::string>())},
             {"message_type", row["message_type"].as<std::string>()},
             {"status", row["status"].as<std::string>()},
             {"financial_state", row["financial_state"].as<std::string>()},
             {"reserved_amount_toman", row["reserved_toman"].as<Toman>()},
             {"charged_amount_toman", row["charged_toman"].as<Toman>()},
             {"refunded_amount_toman", row["refunded_toman"].as<Toman>()},
             {"provider_id", row["provider_id"].as<std::string>()}});
    }
    nlohmann::json next;
    if (result.size() > static_cast<std::size_t>(limit)) {
        next = next_cursor(result[count - 1], "created_at");
    }
    return {{"items", std::move(items)}, {"next_cursor", std::move(next)}};
}

nlohmann::json ReportingService::summary(const OperationContext& context,
                                         const std::string& tenant_id,
                                         const nlohmann::json& filters) const {
    const auto [from, to] = range_filter(filters, config_, context, database_);
    const auto granularity = optional_string(filters, "granularity");
    if (granularity != "day" && granularity != "week" && granularity != "month" &&
        granularity != "total") {
        throw ServiceError{400, "invalid_granularity",
                           "granularity must be day, week, month or total"};
    }
    const auto provider = optional_string(filters, "provider_id");
    const auto type = optional_string(filters, "message_type");
    const auto sender = optional_string(filters, "sender_id");
    const auto status = optional_string(filters, "status");
    const auto reference = optional_string(filters, "client_reference");
    validate_type_status(type, status);
    const auto predicates = [](const std::string& alias) {
        return alias + ".tenant_id = ? AND " + alias + ".accepted_at >= ?::timestamptz AND " +
               alias + ".accepted_at < ?::timestamptz AND (? = '' OR " + alias +
               ".provider_id = ?) AND (? = '' OR " + alias + ".message_type = ?) " +
               "AND (? = '' OR " + alias + ".sender_id = ?) AND (? = '' OR " + alias +
               ".status = ?) AND (? = '' OR " + alias + ".client_reference = ?)";
    };
    const auto hot =
        "SELECT id, accepted_at, status, provider_id, message_type, sender_id, client_reference "
        "FROM messaging.messages m WHERE " +
        predicates("m");
    const auto archived =
        " UNION ALL SELECT a.id, a.accepted_at, a.status, a.provider_id, a.message_type, "
        "a.sender_id, a.client_reference FROM archive.messages a "
        "JOIN archive.catalog c ON c.partition_name = a.partition_name "
        "WHERE c.status IN ('archived', 'pruned') "
        "AND NOT EXISTS (SELECT 1 FROM messaging.messages m WHERE m.id = a.id "
        "AND m.accepted_at = a.accepted_at) AND " +
        predicates("a");
    const auto bucket =
        granularity == "total" ? "'epoch'" : "date_trunc('" + granularity + "', accepted_at)";
    const auto sql =
        "WITH combined AS (" + hot + archived + ") SELECT " + bucket +
        " AS bucket, integration.rfc3339(" + bucket +
        ") AS period_start, count(*) AS total, "
        "count(*) FILTER (WHERE status = 'delivered') AS delivered, "
        "count(*) FILTER (WHERE status = 'failed') AS failed, "
        "count(*) FILTER (WHERE status = 'blacklisted') AS blacklisted, "
        "count(*) FILTER (WHERE status = 'provider_rejected') AS rejected, "
        "count(*) FILTER (WHERE status NOT IN ('delivered', 'failed', 'blacklisted', "
        "'provider_rejected')) AS pending, "
        "coalesce(sum(-settlement.reserved_delta_toman), 0) AS charged, "
        "coalesce(sum(-refund.reserved_delta_toman), 0) AS refunded "
        "FROM combined LEFT JOIN finance.journals settlement "
        "ON settlement.message_id = combined.id AND settlement.operation = 'settlement' "
        "LEFT JOIN finance.journals refund ON refund.message_id = combined.id "
        "AND refund.operation = 'refund' GROUP BY bucket ORDER BY bucket";
    const auto result = database_.execute(
        context, sql, tenant_id, from, to, provider, provider, type, type, sender, sender, status,
        status, reference, reference, tenant_id, from, to, provider, provider, type, type, sender,
        sender, status, status, reference, reference);
    auto buckets = nlohmann::json::array();
    for (const auto& row : result) {
        const auto total = row["total"].as<std::int64_t>();
        const auto delivered = row["delivered"].as<std::int64_t>();
        const auto failed = row["failed"].as<std::int64_t>();
        const auto blacklisted = row["blacklisted"].as<std::int64_t>();
        const auto rejected = row["rejected"].as<std::int64_t>();
        buckets.push_back(
            {{"period_start", row["period_start"].as<std::string>()},
             {"total_messages", total},
             {"delivered", delivered},
             {"failed", failed},
             {"blacklisted", blacklisted},
             {"rejected", rejected},
             {"pending", total - delivered - failed - blacklisted - rejected},
             {"charged_amount_toman", row["charged"].isNull() ? 0 : row["charged"].as<Toman>()},
             {"refunded_amount_toman",
              row["refunded"].isNull() ? 0 : row["refunded"].as<Toman>()}});
    }
    return {{"granularity", granularity}, {"currency", "TOMAN"}, {"buckets", std::move(buckets)}};
}

nlohmann::json ReportingService::inbound(const OperationContext& context,
                                         const std::string& tenant_id,
                                         const nlohmann::json& filters) const {
    const auto from = optional_string(filters, "from");
    const auto to = optional_string(filters, "to");
    const auto sender = optional_string(filters, "sender_id");
    const auto from_number = optional_string(filters, "from_number");
    std::string normalized;
    try {
        normalized = from_number.empty() ? "" : normalize_iranian_recipient(from_number);
    } catch (const ServiceError&) {
        throw ServiceError{400, "invalid_filter", "from_number must be an Iranian mobile number"};
    }
    const auto limit = page_limit(filters, config_);
    const auto [after_time, after_id] = cursor(filters, "received_at");
    if (!valid_rfc3339(from) || !valid_rfc3339(to) || !valid_rfc3339(after_time)) {
        throw ServiceError{400, "invalid_filter", "inbound timestamps must use RFC 3339 format"};
    }
    try {
        const auto valid = database_.execute(
            context,
            "SELECT (NULLIF(?,'')::timestamptz IS NULL OR NULLIF(?,'')::timestamptz IS NULL OR "
            "NULLIF(?,'')::timestamptz < NULLIF(?,'')::timestamptz) AS valid_range, "
            "NULLIF(?,'')::timestamptz AS valid_cursor",
            from, to, from, to, after_time);
        if (!valid[0]["valid_range"].as<bool>()) {
            throw ServiceError{400, "invalid_range", "from must be earlier than to"};
        }
    } catch (const drogon::orm::SqlError&) {
        throw ServiceError{400, "invalid_filter", "inbound timestamps must use RFC 3339 format"};
    }
    const auto cursor_id = after_id.empty() ? generate_uuid() : after_id;
    const std::string predicates =
        "tenant_id = ? AND (? = '' OR received_at >= NULLIF(?, '')::timestamptz) "
        "AND (? = '' OR received_at < NULLIF(?, '')::timestamptz) AND (? = '' OR sender_id = ?) "
        "AND (? = '' OR from_number = ?)";
    const auto hot =
        "SELECT id, sender_id, from_number, body, received_at FROM "
        "messaging.inbound_messages WHERE " +
        predicates;
    const auto archived =
        " UNION ALL SELECT a.id, a.sender_id, a.from_number, a.body, a.received_at FROM "
        "archive.inbound_messages a JOIN archive.catalog c ON c.partition_name = a.partition_name "
        "WHERE c.status IN ('archived', 'pruned') "
        "AND NOT EXISTS (SELECT 1 FROM messaging.inbound_messages m WHERE m.id = a.id) AND " +
        predicates;
    const auto sql = "WITH combined AS (" + hot + archived +
                     ") SELECT id, sender_id, from_number, "
                     "body, integration.rfc3339(received_at) AS received_at FROM combined "
                     "WHERE (? = '' OR (received_at, id) < (NULLIF(?, '')::timestamptz, ?::uuid)) "
                     "ORDER BY received_at DESC, id DESC LIMIT ?::integer";
    const auto result =
        database_.execute(context, sql, tenant_id, from, from, to, to, sender, sender, normalized,
                          normalized, tenant_id, from, from, to, to, sender, sender, normalized,
                          normalized, after_time, after_time, cursor_id, limit + 1);
    auto items = nlohmann::json::array();
    const auto count = std::min<std::size_t>(result.size(), static_cast<std::size_t>(limit));
    for (std::size_t index = 0; index < count; ++index) {
        items.push_back({{"inbound_message_id", result[index]["id"].as<std::string>()},
                         {"sender_id", result[index]["sender_id"].as<std::string>()},
                         {"from_number", result[index]["from_number"].as<std::string>()},
                         {"message", result[index]["body"].as<std::string>()},
                         {"received_at", result[index]["received_at"].as<std::string>()}});
    }
    nlohmann::json next;
    if (result.size() > static_cast<std::size_t>(limit)) {
        next = next_cursor(result[count - 1], "received_at");
    }
    return {{"items", std::move(items)}, {"next_cursor", std::move(next)}};
}

void ReportingService::refresh_rollups(const OperationContext& context,
                                       const std::string& operator_name,
                                       const std::string& reason) const {
    auto transaction = database_.begin(context);
    static_cast<void>(transaction.execute(
        context,
        "SELECT reporting.refresh_rollups(clock_timestamp() - interval '3 months', "
        "clock_timestamp() + interval '1 month')"));
    insert_audit(transaction, context, operator_name, reason, "reporting-refresh", "rollups",
                 "daily-monthly", std::nullopt);
    transaction.commit(context);
}

}  // namespace jazebeh
