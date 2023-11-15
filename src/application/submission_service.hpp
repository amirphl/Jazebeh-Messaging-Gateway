#pragma once

#include "application/finance_service.hpp"
#include "application/retry_policy.hpp"
#include "ports/provider.hpp"

namespace jazebeh {

class SubmissionService {
   public:
    SubmissionService(const Database& database, FinanceService& finance,
                      ISmsSubmissionProvider* provider, config::Candoo config);

    int submit_once(const OperationContext& context, const std::string& owner);

   private:
    const Database& database_;
    FinanceService& finance_;
    ISmsSubmissionProvider* provider_;
    config::Candoo config_;
    RetryPolicy retry_policy_;
};

}  // namespace jazebeh
