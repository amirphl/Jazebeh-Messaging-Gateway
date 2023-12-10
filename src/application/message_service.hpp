#pragma once

#include <nlohmann/json.hpp>

#include "application/finance_service.hpp"

namespace jazebeh {

class MessageService {
   public:
    MessageService(const Database& database, FinanceService& finance,
                   config::Messaging messaging_config);

    [[nodiscard]] nlohmann::json accept(const OperationContext& context,
                                        const std::string& tenant_id,
                                        const std::string& idempotency_key,
                                        const nlohmann::json& payload, bool batch,
                                        const std::string& admission_block_reason = {});
    [[nodiscard]] nlohmann::json detail(const OperationContext& context,
                                        const std::string& tenant_id,
                                        const std::string& message_id) const;
    [[nodiscard]] nlohmann::json lookup(const OperationContext& context,
                                        const std::string& tenant_id,
                                        const nlohmann::json& payload) const;

   private:
    [[nodiscard]] nlohmann::json accept_transaction(const OperationContext& context,
                                                    const std::string& tenant_id,
                                                    const std::string& idempotency_key,
                                                    const nlohmann::json& payload, bool batch,
                                                    const std::string& admission_block_reason);

    const Database& database_;
    FinanceService& finance_;
    config::Messaging messaging_config_;
};

}  // namespace jazebeh
