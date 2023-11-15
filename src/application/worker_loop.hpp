#pragma once

#include <functional>
#include <thread>

#include "application/logger.hpp"
#include "application/telemetry.hpp"
#include "domain/role.hpp"

namespace jazebeh {

class WorkerLoop {
   public:
    WorkerLoop(Role role, const Logger& logger, Telemetry& telemetry);
    ~WorkerLoop();
    void start(StopToken stop_token, std::function<void(JobContext&)> handler = {});
    void close() noexcept;

   private:
    Role role_;
    const Logger& logger_;
    Telemetry& telemetry_;
    StopSource stop_source_;
    std::jthread worker_;
};

}  // namespace jazebeh
