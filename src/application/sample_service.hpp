#pragma once

#include "application/health_service.hpp"

namespace jazebeh {

class SampleService {
   public:
    SampleService(HealthService& health, const Logger& logger, Telemetry& telemetry);

    [[nodiscard]] HealthSnapshot execute(OperationContext& context) const;

   private:
    HealthService& health_;
    const Logger& logger_;
    Telemetry& telemetry_;
};

}  // namespace jazebeh
