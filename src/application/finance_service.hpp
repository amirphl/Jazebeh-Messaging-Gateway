#pragma once

#include <nlohmann/json.hpp>

#include "adapters/postgresql.hpp"
#include "ports/pricing_policy.hpp"

namespace jazebeh {

class FinanceService {
   public:
    FinanceService(const Database& database, const IPricingPolicy& pricing);

    [[nodiscard]] nlohmann::json execute_admin(const OperationContext& context,
                                               const std::string& command,
                                               const nlohmann::json& input,
                                               const std::string& operator_name,
                                               const std::string& reason);
    [[nodiscard]] nlohmann::json balance(const OperationContext& context,
                                         const std::string& tenant_id) const;
    [[nodiscard]] nlohmann::json ledger(const OperationContext& context,
                                        const std::string& tenant_id, const std::string& cursor,
                                        int limit) const;
    [[nodiscard]] nlohmann::json reconcile(const OperationContext& context) const;
    [[nodiscard]] const IPricingPolicy& pricing() const noexcept;

    [[nodiscard]] std::string reserve(SqlTransaction& transaction, const OperationContext& context,
                                      const std::string& tenant_id, const std::string& reference,
                                      Toman amount, const nlohmann::json& metadata) const;
    [[nodiscard]] std::string post_message_operation(
        SqlTransaction& transaction, const OperationContext& context, const std::string& tenant_id,
        const std::string& message_id, const std::string& operation, Toman amount) const;

   private:
    const Database& database_;
    const IPricingPolicy& pricing_;
};

}  // namespace jazebeh
