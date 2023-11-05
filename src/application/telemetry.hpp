#pragma once

#include <chrono>
#include <memory>
#include <string>
#include <string_view>

#include "application/config.hpp"
#include "domain/context.hpp"
#include "domain/role.hpp"

namespace jazebeh {

class Telemetry {
   public:
    class Span {
       public:
        Span();
        ~Span();
        Span(Span&&) noexcept;
        Span& operator=(Span&&) noexcept;
        Span(const Span&) = delete;
        Span& operator=(const Span&) = delete;

        void end();
        [[nodiscard]] bool recording() const noexcept;

       private:
        struct Impl;
        explicit Span(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> impl_;
        friend class Telemetry;
    };

    Telemetry(Role role, std::string app_version, std::string host,
              const config::Observability& config);
    ~Telemetry();
    Telemetry(Telemetry&&) noexcept;
    Telemetry& operator=(Telemetry&&) noexcept;
    Telemetry(const Telemetry&) = delete;
    Telemetry& operator=(const Telemetry&) = delete;

    [[nodiscard]] Span start_span(OperationContext& context, std::string_view name) const;
    void record_request(std::string_view route, int status_code,
                        std::chrono::milliseconds duration);
    void record_job(std::string_view job_name, bool succeeded);
    void record_dependency(std::string_view dependency, bool healthy);
    void record_database(std::string_view operation, std::chrono::steady_clock::duration elapsed,
                         bool succeeded);
    void shutdown();

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jazebeh
