#include "application/worker_loop.hpp"

namespace jazebeh {

WorkerLoop::WorkerLoop(const Role role, const Logger& logger, Telemetry& telemetry)
    : role_{role}, logger_{logger}, telemetry_{telemetry} {}

WorkerLoop::~WorkerLoop() { close(); }

void WorkerLoop::start(StopToken stop_token) {
    worker_ = std::jthread{[this, stop_token = std::move(stop_token)] mutable {
        while (!stop_token.stop_requested() && !stop_source_.token().stop_requested()) {
            auto job =
                JobContext::create(role_name(role_), std::chrono::milliseconds{5000}, stop_token);
            auto span = telemetry_.start_span(job.operation(), "worker.heartbeat");
            logger_.info(job.operation(), "worker heartbeat");
            telemetry_.record_job(role_name(role_), true);
            const auto result = job.operation().wait_for(std::chrono::milliseconds{1000});
            if (result == WaitResult::cancelled) {
                break;
            }
        }
    }};
}

void WorkerLoop::close() noexcept {
    stop_source_.request_stop();
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
        worker_.join();
    }
}

}  // namespace jazebeh
