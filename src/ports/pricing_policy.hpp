#pragma once

#include <nlohmann/json.hpp>
#include <string>

#include "adapters/postgresql.hpp"
#include "domain/context.hpp"
#include "domain/money.hpp"

namespace jazebeh {

struct PricingInput {
    std::string tenant_id;
    std::string provider_id;
    std::string channel{"sms"};
    std::string message_type;
    std::string sender_id;
    int segment_count{0};
    std::string encoding;
    std::string effective_time;
};

struct PriceQuote {
    Toman amount_toman{0};
    std::string rule_id;
    std::string rule_version;
    nlohmann::json breakdown;
};

class IPricingPolicy {
   public:
    virtual ~IPricingPolicy() = default;
    [[nodiscard]] virtual PriceQuote quote(SqlTransaction& transaction,
                                           const OperationContext& context,
                                           const PricingInput& input) const = 0;
};

class DatabasePricingPolicy final : public IPricingPolicy {
   public:
    [[nodiscard]] PriceQuote quote(SqlTransaction& transaction, const OperationContext& context,
                                   const PricingInput& input) const override;
};

class DeterministicPricingPolicy final : public IPricingPolicy {
   public:
    explicit DeterministicPricingPolicy(Toman amount_per_segment);
    [[nodiscard]] PriceQuote quote(SqlTransaction& transaction, const OperationContext& context,
                                   const PricingInput& input) const override;

   private:
    Toman amount_per_segment_;
};

}  // namespace jazebeh
