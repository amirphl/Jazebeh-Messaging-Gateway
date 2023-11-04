#pragma once

#include <spdlog/sinks/sink.h>
#include <spdlog/spdlog.h>

#include <memory>
#include <string>

#include "domain/context.hpp"
#include "domain/role.hpp"

namespace jazebeh {

class Logger {
   public:
    Logger(Role role, std::string app_version, const std::string& level,
           std::shared_ptr<spdlog::sinks::sink> sink = {});

    void info(std::string_view event) const;
    void info(const OperationContext& context, std::string_view event) const;
    void warn(const OperationContext& context, std::string_view event) const;
    void error(const OperationContext& context, std::string_view event) const;

    [[nodiscard]] const std::string& host() const noexcept;

   private:
    void log(spdlog::level::level_enum level, const OperationContext* context,
             std::string_view event) const;

    std::string role_;
    std::string version_;
    std::string host_;
    std::shared_ptr<spdlog::logger> logger_;
};

[[nodiscard]] std::string host_name();

}  // namespace jazebeh
