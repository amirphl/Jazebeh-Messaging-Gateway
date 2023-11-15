#pragma once

#include <memory>

#include "adapters/candoo_adapter.hpp"
#include "application/finance_service.hpp"
#include "application/housekeeping_service.hpp"
#include "application/inbox_service.hpp"
#include "application/outbox_service.hpp"
#include "application/status_service.hpp"
#include "application/submission_service.hpp"
#include "domain/role.hpp"

namespace jazebeh {

class WorkerService {
   public:
    WorkerService(Role role, const config::Config& config, const Database& database,
                  FinanceService& finance, RedisRateLimiter& rate_limiter);
    ~WorkerService();
    WorkerService(const WorkerService&) = delete;
    WorkerService& operator=(const WorkerService&) = delete;

    void run_once(JobContext& context);
    void close(const OperationContext& context);

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jazebeh
