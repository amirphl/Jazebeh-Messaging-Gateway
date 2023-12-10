#include "application/health_service.hpp"

#include <algorithm>

namespace jazebeh {

HealthService::HealthService(std::vector<std::unique_ptr<IDependencyCheck>> checks,
                             const std::chrono::milliseconds interval, const Logger& logger,
                             Telemetry& telemetry)
    : checks_{std::move(checks)}, interval_{interval}, logger_{logger}, telemetry_{telemetry} {
    if (interval_.count() <= 0) {
        throw std::invalid_argument("health check interval must be positive");
    }
}

HealthService::~HealthService() { close(); }

void HealthService::start() {
    if (worker_.joinable()) {
        throw std::logic_error("health service already started");
    }
    worker_ = std::thread{[this, stop_token = stop_source_.token()] {
        while (!stop_token.stop_requested()) {
            refresh();
            stop_token.wait_until(std::chrono::steady_clock::now() + interval_);
        }
    }};
}

void HealthService::refresh() noexcept {
    auto job = JobContext::create("dependency-health", std::chrono::milliseconds{10000},
                                  stop_source_.token());
    try {
        static_cast<void>(refresh(job.operation()));
    } catch (const std::exception&) {
        std::lock_guard lock{mutex_};
        snapshot_.ready = false;
    }
}

HealthSnapshot HealthService::refresh(OperationContext& context) {
    auto span = telemetry_.start_span(context, "dependency.health");
    std::vector<DependencyStatus> statuses;
    statuses.reserve(checks_.size());
    for (const auto& check : checks_) {
        auto status = check->check(context);
        telemetry_.record_dependency(status.name, status.healthy);
        statuses.push_back(std::move(status));
    }

    HealthSnapshot next{
        .ready = std::ranges::all_of(statuses,
                                     [](const DependencyStatus& status) {
                                         return status.name == "admission" || status.healthy;
                                     }),
        .dependencies = std::move(statuses)};
    {
        std::lock_guard lock{mutex_};
        const bool changed =
            next.ready != snapshot_.ready ||
            next.dependencies.size() != snapshot_.dependencies.size() ||
            !std::equal(next.dependencies.begin(), next.dependencies.end(),
                        snapshot_.dependencies.begin(), [](const auto& left, const auto& right) {
                            return left.name == right.name && left.healthy == right.healthy;
                        });
        snapshot_ = std::move(next);
        if (changed) {
            if (snapshot_.ready) {
                logger_.info(context, "dependencies ready");
            } else {
                logger_.warn(context, "dependencies unavailable");
            }
        }
    }
    return snapshot();
}

void HealthService::close() noexcept {
    stop_source_.request_stop();
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
        worker_.join();
    }
}

HealthSnapshot HealthService::snapshot() const {
    std::lock_guard lock{mutex_};
    return snapshot_;
}

}  // namespace jazebeh
