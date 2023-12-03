#pragma once

#include "application/finance_service.hpp"
#include "ports/provider.hpp"

namespace jazebeh {

class HousekeepingService {
   public:
    HousekeepingService(const Database& database, FinanceService& finance,
                        IInboundProvider* inbound_provider, config::Finance config,
                        std::string provider_timezone);

    int recover_once(const OperationContext& context, const std::string& owner);
    int refund_once(const OperationContext& context, const std::string& owner);
    int reconcile_once(const OperationContext& context, const std::string& owner);
    int inbound_once(const OperationContext& context, const std::string& owner);

   private:
    const Database& database_;
    FinanceService& finance_;
    IInboundProvider* inbound_provider_;
    config::Finance config_;
    std::string provider_timezone_;
};

}  // namespace jazebeh
