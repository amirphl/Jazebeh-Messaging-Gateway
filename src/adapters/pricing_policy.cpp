#include "ports/pricing_policy.hpp"

#include "application/service_error.hpp"

namespace jazebeh {

PriceQuote DatabasePricingPolicy::quote(SqlTransaction& transaction,
                                        const OperationContext& context,
                                        const PricingInput& input) const {
    if (input.segment_count <= 0 || input.effective_time.empty()) {
        throw ServiceError{422, "invalid_pricing_input",
                           "segment count and effective time are required for pricing"};
    }
    const auto result = transaction.execute(
        context,
        "SELECT id, amount_per_segment_toman, rule_version, breakdown::text, "
        "((message_type IS NOT NULL)::integer + (sender_id IS NOT NULL)::integer + "
        "(encoding <> 'any')::integer) AS specificity "
        "FROM finance.pricing_rules WHERE tenant_id = ? AND provider_id = ? AND channel = ? "
        "AND (message_type = ? OR message_type IS NULL) "
        "AND (sender_id = ? OR sender_id IS NULL) "
        "AND (encoding = ? OR encoding = 'any') "
        "AND effective_from <= ?::timestamptz "
        "AND (effective_to IS NULL OR effective_to > ?::timestamptz) "
        "ORDER BY ((message_type IS NOT NULL)::integer + (sender_id IS NOT NULL)::integer + "
        "(encoding <> 'any')::integer) DESC, effective_from DESC, created_at DESC LIMIT 2",
        input.tenant_id, input.provider_id, input.channel, input.message_type, input.sender_id,
        input.encoding, input.effective_time, input.effective_time);
    if (result.empty()) {
        throw ServiceError{422, "pricing_rule_missing",
                           "no effective pricing rule matches this message"};
    }
    if (result.size() > 1 &&
        result[0]["specificity"].as<int>() == result[1]["specificity"].as<int>()) {
        throw ServiceError{422, "ambiguous_pricing_rule",
                           "multiple equally specific pricing rules match this message"};
    }
    const auto& row = result[0];
    const auto per_segment = row["amount_per_segment_toman"].as<Toman>();
    const auto total = checked_multiply(per_segment, static_cast<Toman>(input.segment_count));
    if (total <= 0) {
        throw ServiceError{422, "invalid_price", "pricing rule produced an invalid amount"};
    }
    return PriceQuote{.amount_toman = total,
                      .rule_id = row["id"].as<std::string>(),
                      .rule_version = row["rule_version"].as<std::string>(),
                      .breakdown = nlohmann::json::parse(row["breakdown"].as<std::string>())};
}

DeterministicPricingPolicy::DeterministicPricingPolicy(const Toman amount_per_segment)
    : amount_per_segment_{amount_per_segment} {
    if (amount_per_segment_ <= 0) {
        throw std::invalid_argument{"test price must be positive"};
    }
}

PriceQuote DeterministicPricingPolicy::quote(SqlTransaction& transaction,
                                             const OperationContext& context,
                                             const PricingInput& input) const {
    static_cast<void>(transaction);
    static_cast<void>(context);
    if (input.segment_count <= 0) {
        throw ServiceError{422, "invalid_pricing_input", "segment count must be positive"};
    }
    return PriceQuote{.amount_toman = checked_multiply(amount_per_segment_,
                                                       static_cast<Toman>(input.segment_count)),
                      .rule_id = {},
                      .rule_version = "test-v1",
                      .breakdown = {{"amount_per_segment_toman", amount_per_segment_},
                                    {"segment_count", input.segment_count}}};
}

}  // namespace jazebeh
