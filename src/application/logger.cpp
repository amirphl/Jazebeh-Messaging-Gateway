#include "application/logger.hpp"

#include <spdlog/sinks/stdout_sinks.h>
#include <unistd.h>

#include <chrono>
#include <ctime>
#include <iomanip>
#include <nlohmann/json.hpp>
#include <sstream>

#include "application/config.hpp"

namespace jazebeh {
namespace {

std::string timestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    gmtime_r(&time, &utc);
    std::ostringstream output;
    output << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return output.str();
}

}  // namespace

Logger::Logger(const Role role, std::string app_version, const std::string& level,
               std::shared_ptr<spdlog::sinks::sink> sink)
    : role_{role_name(role)}, version_{std::move(app_version)}, host_{host_name()} {
    if (!sink) {
        sink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
    }
    logger_ = std::make_shared<spdlog::logger>("jazebeh", std::move(sink));
    logger_->set_pattern("%v");
    logger_->set_level(spdlog::level::from_str(level));
}

void Logger::info(const std::string_view event) const { log(spdlog::level::info, nullptr, event); }

void Logger::info(const OperationContext& context, const std::string_view event) const {
    log(spdlog::level::info, &context, event);
}

void Logger::warn(const OperationContext& context, const std::string_view event) const {
    log(spdlog::level::warn, &context, event);
}

void Logger::error(const OperationContext& context, const std::string_view event) const {
    log(spdlog::level::err, &context, event);
}

const std::string& Logger::host() const noexcept { return host_; }

void Logger::log(const spdlog::level::level_enum level, const OperationContext* context,
                 const std::string_view event) const {
    const auto level_name = spdlog::level::to_string_view(level);
    nlohmann::json document{{"timestamp", timestamp()},
                            {"level", std::string{level_name.data(), level_name.size()}},
                            {"role", role_},
                            {"version", version_},
                            {"host", host_},
                            {"event", config::redact(event)}};
    if (context != nullptr) {
        document["request_id"] = context->request_id();
        document["correlation_id"] = context->correlation_id();
        document["trace_id"] = context->trace().trace_id;
        document["span_id"] = context->trace().span_id;
        const auto& tenant_id = context->tenant_id();
        if (tenant_id.has_value()) {
            document["tenant_id"] = tenant_id.value();
        }
        for (const auto& [key, value] : context->metadata()) {
            document[key] = config::redact(value);
        }
    }
    logger_->log(level, document.dump());
}

std::string host_name() {
    char buffer[256]{};
    if (gethostname(buffer, sizeof(buffer) - 1) != 0) {
        return "unknown";
    }
    return std::string{buffer};
}

}  // namespace jazebeh
