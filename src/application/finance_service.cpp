#include "application/finance_service.hpp"

#include <algorithm>
#include <utility>

#include "application/identity_service.hpp"
#include "application/service_error.hpp"
#include "domain/crypto.hpp"
#include "domain/timestamp.hpp"

namespace jazebeh {
namespace {

std::string text_field(const nlohmann::json& input, const std::string& field,
                       const bool required = true) {
    if (!input.contains(field)) {
        if (!required) {
            return {};
        }
        throw ServiceError{400, "invalid_input", "missing field: " + field};
    }
    if (!input[field].is_string() || (required && input[field].get<std::string>().empty())) {
        throw ServiceError{400, "invalid_input", "invalid string field: " + field};
    }
    return input[field].get<std::string>();
}

Toman amount_field(const nlohmann::json& input) {
    if (!input.contains("amount_toman") || !input["amount_toman"].is_number_integer()) {
        throw ServiceError{400, "invalid_input", "amount_toman must be an integer"};
    }
    const auto amount = input["amount_toman"].get<Toman>();
    if (amount <= 0) {
        throw ServiceError{400, "invalid_input", "amount_toman must be positive"};
    }
    return amount;
}

}  // namespace

FinanceService::FinanceService(const Database& database, const IPricingPolicy& pricing)
    : database_{database}, pricing_{pricing} {}

const IPricingPolicy& FinanceService::pricing() const noexcept { return pricing_; }

nlohmann::json FinanceService::balance(const OperationContext& context,
                                       const std::string& tenant_id) const {
    const auto result = database_.execute(
        context,
        "SELECT t.id, coalesce(w.available_toman, 0) AS available, "
        "coalesce(w.reserved_toman, 0) AS reserved, integration.rfc3339(clock_timestamp()) AS "
        "as_of "
        "FROM identity.tenants t LEFT JOIN finance.wallets w ON w.tenant_id = t.id WHERE t.id = ?",
        tenant_id);
    if (result.empty()) {
        throw ServiceError{404, "tenant_not_found", "tenant does not exist"};
    }
    const auto available = result[0]["available"].as<Toman>();
    const auto reserved = result[0]["reserved"].as<Toman>();
    return {{"currency", "TOMAN"},
            {"available_amount_toman", available},
            {"reserved_amount_toman", reserved},
            {"total_amount_toman", checked_add(available, reserved)},
            {"as_of", result[0]["as_of"].as<std::string>()}};
}

nlohmann::json FinanceService::ledger(const OperationContext& context, const std::string& tenant_id,
                                      const std::string& cursor, const int limit) const {
    if (limit < 1 || limit > 1000) {
        throw ServiceError{400, "invalid_limit", "ledger limit must be between 1 and 1000"};
    }
    std::string after_time;
    std::string after_id;
    if (!cursor.empty()) {
        try {
            const auto decoded = nlohmann::json::parse(base64url_decode(cursor));
            after_time = decoded.at("created_at").get<std::string>();
            after_id = decoded.at("entry_id").get<std::string>();
            if (after_time.empty() || !valid_rfc3339(after_time) || !is_uuid(after_id)) {
                throw ServiceError{400, "invalid_cursor", "ledger cursor is invalid"};
            }
        } catch (const std::exception&) {
            throw ServiceError{400, "invalid_cursor", "ledger cursor is invalid"};
        }
    }
    const auto result = database_.execute(
        context,
        "SELECT e.id, e.journal_id, j.operation, j.reference, integration.rfc3339(j.created_at) AS "
        "created_at, "
        "a.kind, CASE WHEN e.debit_toman > 0 THEN e.debit_toman ELSE -e.credit_toman END AS amount "
        "FROM finance.entries e JOIN finance.journals j ON j.id = e.journal_id "
        "JOIN finance.accounts a ON a.id = e.account_id "
        "WHERE j.tenant_id = ? AND a.kind IN ('available', 'reserved') "
        "AND (? = '' OR (j.created_at, e.id) < (NULLIF(?, '')::timestamptz, NULLIF(?, '')::uuid)) "
        "ORDER BY j.created_at DESC, e.id DESC LIMIT ?::integer",
        tenant_id, after_time, after_time, after_id, limit + 1);
    auto items = nlohmann::json::array();
    const auto count = std::min<std::size_t>(result.size(), static_cast<std::size_t>(limit));
    for (std::size_t index = 0; index < count; ++index) {
        const auto& row = result[index];
        items.push_back({{"entry_id", row["id"].as<std::string>()},
                         {"journal_id", row["journal_id"].as<std::string>()},
                         {"operation", row["operation"].as<std::string>()},
                         {"reference", row["reference"].as<std::string>()},
                         {"account", row["kind"].as<std::string>()},
                         {"amount_toman", row["amount"].as<Toman>()},
                         {"currency", "TOMAN"},
                         {"created_at", row["created_at"].as<std::string>()}});
    }
    nlohmann::json next_cursor;
    if (result.size() > static_cast<std::size_t>(limit)) {
        const auto& row = result[count - 1];
        next_cursor = base64url_encode(nlohmann::json{
            {"created_at", row["created_at"].as<std::string>()},
            {"entry_id",
             row["id"].as<std::string>()}}.dump());
    }
    return {{"items", std::move(items)}, {"next_cursor", std::move(next_cursor)}};
}

std::string FinanceService::reserve(SqlTransaction& transaction, const OperationContext& context,
                                    const std::string& tenant_id, const std::string& reference,
                                    const Toman amount, const nlohmann::json& metadata) const {
    if (amount <= 0) {
        throw ServiceError{422, "invalid_reservation", "reservation amount must be positive"};
    }
    const auto result = transaction.execute(
        context, "SELECT finance.post_journal(?, 'reservation', ?, ?, ?, ?::jsonb, NULL)",
        tenant_id, reference, checked_negate(amount), amount, metadata.dump());
    return result[0][0].as<std::string>();
}

std::string FinanceService::post_message_operation(
    SqlTransaction& transaction, const OperationContext& context, const std::string& tenant_id,
    const std::string& message_id, const std::string& operation, const Toman amount) const {
    if (amount <= 0) {
        throw ServiceError{422, "invalid_financial_operation", "message amount must be positive"};
    }
    Toman available_delta = 0;
    Toman reserved_delta = 0;
    if (operation == "settlement") {
        reserved_delta = checked_negate(amount);
    } else if (operation == "release" || operation == "refund") {
        available_delta = amount;
        reserved_delta = checked_negate(amount);
    } else {
        throw ServiceError{400, "invalid_financial_operation", "unsupported message operation"};
    }
    const auto result = transaction.execute(
        context, "SELECT finance.post_journal(?, ?, ?, ?, ?, '{}'::jsonb, ?::uuid)", tenant_id,
        operation, message_id, available_delta, reserved_delta, message_id);
    return result[0][0].as<std::string>();
}

nlohmann::json FinanceService::reconcile(const OperationContext& context) const {
    auto transaction = database_.begin(context);
    transaction.execute(context, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ READ ONLY");
    const auto wallets = transaction.execute(
        context,
        "WITH derived AS (SELECT a.tenant_id, a.kind, "
        "sum(e.debit_toman - e.credit_toman)::numeric AS balance "
        "FROM finance.accounts a JOIN finance.entries e ON e.account_id = a.id GROUP BY "
        "a.tenant_id, a.kind) "
        "SELECT w.tenant_id, w.available_toman, w.reserved_toman, "
        "coalesce(sum(CASE WHEN d.kind = 'available' THEN d.balance END), 0) AS derived_available, "
        "coalesce(sum(CASE WHEN d.kind = 'reserved' THEN d.balance END), 0) AS derived_reserved "
        "FROM finance.wallets w LEFT JOIN derived d ON d.tenant_id = w.tenant_id "
        "GROUP BY w.tenant_id, w.available_toman, w.reserved_toman");
    auto discrepancies = nlohmann::json::array();
    for (const auto& row : wallets) {
        if (row["available_toman"].as<std::string>() !=
                row["derived_available"].as<std::string>() ||
            row["reserved_toman"].as<std::string>() != row["derived_reserved"].as<std::string>()) {
            discrepancies.push_back(
                {{"type", "wallet_projection"}, {"tenant_id", row["tenant_id"].as<std::string>()}});
        }
    }
    const auto missing_wallets = transaction.execute(
        context,
        "SELECT DISTINCT a.tenant_id FROM finance.accounts a "
        "JOIN finance.entries e ON e.account_id = a.id "
        "LEFT JOIN finance.wallets w ON w.tenant_id = a.tenant_id WHERE w.tenant_id IS NULL");
    for (const auto& row : missing_wallets) {
        discrepancies.push_back(
            {{"type", "missing_wallet"}, {"tenant_id", row["tenant_id"].as<std::string>()}});
    }
    const auto journals = transaction.execute(
        context,
        "SELECT j.id FROM finance.journals j LEFT JOIN finance.entries e ON e.journal_id = j.id "
        "GROUP BY j.id HAVING count(e.id) = 0 OR sum(e.debit_toman) <> sum(e.credit_toman)");
    for (const auto& row : journals) {
        discrepancies.push_back(
            {{"type", "unbalanced_journal"}, {"journal_id", row["id"].as<std::string>()}});
    }
    const auto messages = transaction.execute(
        context,
        "WITH message_reserved AS (SELECT tenant_id, sum(reserved_toman)::numeric AS reserved "
        "FROM messaging.messages WHERE financial_state = 'reserved' GROUP BY tenant_id), "
        "tenants AS (SELECT tenant_id FROM finance.wallets UNION SELECT tenant_id FROM "
        "message_reserved) "
        "SELECT t.tenant_id FROM tenants t LEFT JOIN finance.wallets w ON w.tenant_id = "
        "t.tenant_id "
        "LEFT JOIN message_reserved m ON m.tenant_id = t.tenant_id "
        "WHERE w.tenant_id IS NULL OR w.reserved_toman::numeric <> coalesce(m.reserved, 0)");
    for (const auto& row : messages) {
        discrepancies.push_back(
            {{"type", "message_reservation"}, {"tenant_id", row["tenant_id"].as<std::string>()}});
    }
    const auto allocations = transaction.execute(
        context,
        "SELECT m.id FROM messaging.messages m "
        "LEFT JOIN finance.message_allocations a ON a.message_id = m.id "
        "LEFT JOIN finance.journals r ON r.id = a.reservation_journal_id "
        "WHERE a.message_id IS NULL OR a.amount_toman <> m.reserved_toman "
        "OR r.tenant_id IS DISTINCT FROM m.tenant_id OR r.operation IS DISTINCT FROM 'reservation' "
        "OR m.charged_toman > m.reserved_toman OR m.refunded_toman > m.reserved_toman "
        "OR (m.financial_state = 'charged' AND m.charged_toman <> m.reserved_toman) "
        "OR (m.financial_state = 'refunded' AND m.refunded_toman <> m.reserved_toman) "
        "OR (m.financial_state IN ('reserved', 'released') AND "
        "(m.charged_toman <> 0 OR m.refunded_toman <> 0)) "
        "OR (m.financial_state IN ('charged','released','refunded') AND NOT EXISTS ("
        "SELECT 1 FROM finance.journals j WHERE j.message_id = m.id AND j.tenant_id = m.tenant_id "
        "AND j.reserved_delta_toman::numeric = -m.reserved_toman::numeric AND j.operation = "
        "CASE m.financial_state WHEN 'charged' THEN 'settlement' WHEN 'released' THEN 'release' "
        "ELSE 'refund' END)) "
        "OR (m.financial_state = 'charged' AND (a.settlement_journal_id IS NULL OR NOT EXISTS ("
        "SELECT 1 FROM finance.journals j WHERE j.id = a.settlement_journal_id "
        "AND j.operation = 'settlement' AND j.message_id = m.id))) "
        "OR (m.financial_state IN ('released', 'refunded') AND (a.refund_journal_id IS NULL OR "
        "NOT EXISTS (SELECT 1 FROM finance.journals j WHERE j.id = a.refund_journal_id "
        "AND j.operation = CASE m.financial_state WHEN 'released' THEN 'release' ELSE 'refund' END "
        "AND j.message_id = m.id))) "
        "OR (m.financial_state = 'review' AND NOT EXISTS (SELECT 1 FROM finance.journals j "
        "WHERE j.message_id = m.id AND j.operation IN ('settlement','release','refund'))) "
        "OR (m.financial_state = 'reserved' AND EXISTS (SELECT 1 FROM finance.journals j "
        "WHERE j.message_id = m.id AND j.operation IN ('settlement','release','refund'))) ");
    for (const auto& row : allocations) {
        discrepancies.push_back(
            {{"type", "message_allocation"}, {"message_id", row["id"].as<std::string>()}});
    }
    const auto reservations = transaction.execute(
        context,
        "SELECT j.id FROM finance.journals j LEFT JOIN finance.message_allocations a "
        "ON a.reservation_journal_id = j.id WHERE j.operation = 'reservation' "
        "GROUP BY j.id, j.reserved_delta_toman "
        "HAVING coalesce(sum(a.amount_toman::numeric), 0) <> j.reserved_delta_toman");
    for (const auto& row : reservations) {
        discrepancies.push_back(
            {{"type", "reservation_allocation"}, {"journal_id", row["id"].as<std::string>()}});
    }
    transaction.commit(context);
    return {{"healthy", discrepancies.empty()},
            {"checked_at", "database_clock"},
            {"discrepancies", std::move(discrepancies)}};
}

nlohmann::json FinanceService::execute_admin(const OperationContext& context,
                                             const std::string& command,
                                             const nlohmann::json& input,
                                             const std::string& operator_name,
                                             const std::string& reason) {
    validate_admin_identity(operator_name, reason);
    if (command == "wallet-top-up") {
        const auto tenant_id = text_field(input, "tenant_id");
        const auto amount = amount_field(input);
        const auto reference = text_field(input, "external_reference");
        if (!input.value("confirm", false)) {
            throw ServiceError{400, "confirmation_required", "top-up requires confirm=true"};
        }
        auto transaction = database_.begin(context);
        const auto existing = transaction.execute(
            context,
            "SELECT id, available_delta_toman FROM finance.journals WHERE tenant_id = ? "
            "AND operation = 'top_up' AND reference = ?",
            tenant_id, reference);
        std::string journal_id;
        if (!existing.empty()) {
            if (existing[0]["available_delta_toman"].as<Toman>() != amount) {
                throw ServiceError{409, "idempotency_conflict",
                                   "top-up reference was used with a different amount"};
            }
            journal_id = existing[0]["id"].as<std::string>();
        } else {
            const auto metadata = nlohmann::json{
                {"operator", operator_name}, {"reason", reason}, {"external_reference", reference}};
            const auto result = transaction.execute(
                context, "SELECT finance.post_journal(?, 'top_up', ?, ?, 0, ?::jsonb, NULL)",
                tenant_id, reference, amount, metadata.dump());
            journal_id = result[0][0].as<std::string>();
            insert_audit(transaction, context, operator_name, reason, command, "wallet", tenant_id,
                         tenant_id, {{"amount_toman", amount}, {"external_reference", reference}});
        }
        transaction.commit(context);
        auto output = balance(context, tenant_id);
        output["journal_id"] = journal_id;
        output["idempotent_replay"] = !existing.empty();
        return output;
    }
    if (command == "pricing-rule-create") {
        const auto tenant_id = text_field(input, "tenant_id");
        const auto provider_id = text_field(input, "provider_id");
        const auto message_type = text_field(input, "message_type", false);
        const auto sender_id = text_field(input, "sender_id", false);
        const auto encoding = text_field(input, "encoding");
        const auto amount = amount_field(input);
        const auto rule_version = text_field(input, "rule_version");
        const auto effective_from = text_field(input, "effective_from");
        const auto effective_to = text_field(input, "effective_to", false);
        const auto breakdown = input.value("breakdown", nlohmann::json::object());
        auto transaction = database_.begin(context);
        transaction.execute(context, "SELECT pg_advisory_xact_lock(hashtextextended(?, 0))",
                            tenant_id + "\x1f" + provider_id);
        const auto overlap = transaction.execute(
            context,
            "SELECT id FROM finance.pricing_rules WHERE tenant_id = ? AND provider_id = ? "
            "AND channel = 'sms' AND (message_type IS NULL OR NULLIF(?, '') IS NULL OR "
            "message_type = ?) "
            "AND (sender_id IS NULL OR NULLIF(?, '') IS NULL OR sender_id = ?) "
            "AND (encoding = 'any' OR ? = 'any' OR encoding = ?) "
            "AND ((message_type IS NOT NULL)::int + (sender_id IS NOT NULL)::int + "
            "(encoding <> 'any')::int) = ((NULLIF(?, '') IS NOT NULL)::int + "
            "(NULLIF(?, '') IS NOT NULL)::int + (? <> 'any')::int) "
            "AND effective_from < coalesce(NULLIF(?, '')::timestamptz, 'infinity'::timestamptz) "
            "AND coalesce(effective_to, 'infinity'::timestamptz) > ?::timestamptz FOR UPDATE",
            tenant_id, provider_id, message_type, message_type, sender_id, sender_id, encoding,
            encoding, message_type, sender_id, encoding, effective_to, effective_from);
        if (!overlap.empty()) {
            throw ServiceError{409, "pricing_rule_overlap", "an overlapping pricing rule exists"};
        }
        const auto result = transaction.execute(
            context,
            "INSERT INTO finance.pricing_rules(tenant_id, provider_id, channel, message_type, "
            "sender_id, encoding, amount_per_segment_toman, rule_version, breakdown, "
            "effective_from, effective_to) VALUES (?, ?, 'sms', NULLIF(?, ''), NULLIF(?, ''), "
            "?, ?, ?, ?::jsonb, ?::timestamptz, NULLIF(?, '')::timestamptz) RETURNING id",
            tenant_id, provider_id, message_type, sender_id, encoding, amount, rule_version,
            breakdown.dump(), effective_from, effective_to);
        const auto id = result[0]["id"].as<std::string>();
        insert_audit(transaction, context, operator_name, reason, command, "pricing_rule", id,
                     tenant_id, {{"rule_version", rule_version}, {"amount_toman", amount}});
        transaction.commit(context);
        return {{"pricing_rule_id", id}, {"rule_version", rule_version}};
    }
    if (command == "finance-reconcile") {
        return reconcile(context);
    }
    throw ServiceError{400, "unknown_admin_command", "unsupported finance admin command"};
}

}  // namespace jazebeh
