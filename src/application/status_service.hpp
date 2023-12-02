#pragma once

#include "application/finance_service.hpp"
#include "ports/provider.hpp"

namespace jazebeh {

class StatusService {
   public:
    StatusService(const Database& database, FinanceService& finance,
                  IDeliveryStatusProvider* provider, config::Candoo config,
                  std::string provider_timezone);

    int poll_once(const OperationContext& context, const std::string& owner);

   private:
    const Database& database_;
    FinanceService& finance_;
    IDeliveryStatusProvider* provider_;
    config::Candoo config_;
    std::string provider_timezone_;
};

}  // namespace jazebeh
