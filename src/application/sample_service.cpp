#include "application/sample_service.hpp"

namespace jazebeh {

SampleService::SampleService(HealthService& health, const Logger& logger, Telemetry& telemetry)
    : health_{health}, logger_{logger}, telemetry_{telemetry} {}

HealthSnapshot SampleService::execute(OperationContext& context) const {
    auto span = telemetry_.start_span(context, "application.sample");
    context.set_metadata("stage", "application");
    logger_.info(context, "sample application operation started");
    context.throw_if_cancelled();
    auto snapshot = health_.refresh(context);
    logger_.info(context, "sample application operation completed");
    return snapshot;
}

}  // namespace jazebeh
