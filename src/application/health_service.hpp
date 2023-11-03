#pragma once

#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "application/logger.hpp"
#include "application/telemetry.hpp"
#include "ports/dependency_check.hpp"

namespace jazebeh {

struct HealthSnapshot {
    bool ready{false};
    std::vector<DependencyStatus> dependencies;
};

class HealthService {
   public:
    HealthService(std::vector<std::unique_ptr<IDependencyCheck>> checks,
                  std::chrono::milliseconds interval, const Logger& logger, Telemetry& telemetry);
    ~HealthService();
    HealthService(const HealthService&) = delete;
    HealthService& operator=(const HealthService&) = delete;

    void start();
    void refresh() noexcept;
    [[nodiscard]] HealthSnapshot refresh(OperationContext& context) noexcept;
    void close() noexcept;
    [[nodiscard]] HealthSnapshot snapshot() const;

   private:
    std::vector<std::unique_ptr<IDependencyCheck>> checks_;
    std::chrono::milliseconds interval_;
    const Logger& logger_;
    Telemetry& telemetry_;
    StopSource stop_source_;
    std::jthread worker_;
    mutable std::mutex mutex_;
    HealthSnapshot snapshot_;
};

}  // namespace jazebeh
