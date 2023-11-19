#include "application/worker_loop.hpp"

#include <drogon/orm/Exception.h>

#include "application/config.hpp"
#include "application/service_error.hpp"

namespace jazebeh {

WorkerLoop::WorkerLoop(const Role role, const Logger& logger, Telemetry& telemetry)
    : role_{role}, logger_{logger}, telemetry_{telemetry} {}

WorkerLoop::~WorkerLoop() { close(); }

void WorkerLoop::start(StopToken stop_token, std::function<void(JobContext&)> handler) {
    worker_ = std::jthread{[this, stop_token = std::move(stop_token),
                            handler = std::move(handler)]() mutable {
        while (!stop_token.stop_requested() && !stop_source_.token().stop_requested()) {
            auto job = JobContext::create(role_name(role_), std::chrono::seconds{30}, stop_token);
            auto span = telemetry_.start_span(job.operation(), "worker.run");
            try {
                if (handler) {
                    handler(job);
                }
                telemetry_.record_job(role_name(role_), true);
            } catch (const drogon::orm::SqlError& error) {
                job.operation().set_metadata("error_code", "SQLSTATE " + error.sqlState());
                job.operation().set_metadata("database_error",
                                             config::redact(error.what()).substr(0, 500));
                job.operation().set_metadata("database_query",
                                             config::redact(error.query()).substr(0, 500));
                logger_.error(job.operation(), "worker iteration failed");
                telemetry_.record_job(role_name(role_), false);
            } catch (const ServiceError& error) {
                job.operation().set_metadata("error_code", error.code());
                logger_.error(job.operation(), "worker iteration failed");
                telemetry_.record_job(role_name(role_), false);
            } catch (const std::exception& error) {
                job.operation().set_metadata("error_code",
                                             config::redact(error.what()).substr(0, 500));
                logger_.error(job.operation(), "worker iteration failed");
                telemetry_.record_job(role_name(role_), false);
            } catch (const drogon::orm::DrogonDbException&) {
                logger_.error(job.operation(), "worker database iteration failed");
                telemetry_.record_job(role_name(role_), false);
            }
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
