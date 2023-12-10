#pragma once

#include <drogon/drogon.h>

#include <nlohmann/json.hpp>

#include "adapters/redis_rate_limiter.hpp"
#include "application/config.hpp"
#include "application/finance_service.hpp"
#include "application/health_service.hpp"
#include "application/identity_service.hpp"
#include "application/message_service.hpp"
#include "application/reporting_service.hpp"
#include "application/runtime.hpp"
#include "application/sample_service.hpp"

namespace jazebeh {

class HttpServer {
   public:
    HttpServer(config::Http config, Runtime& runtime, HealthService& health, const Logger& logger,
               Telemetry& telemetry, IdentityService& identity, FinanceService& finance,
               MessageService& messages, ReportingService& reporting,
               RedisRateLimiter& rate_limiter, bool customer_api_enabled);

    void run();
    void stop();

   private:
    struct ApiResult {
        drogon::HttpStatusCode status{drogon::k200OK};
        nlohmann::json body;
    };
    using ProtectedHandler =
        std::function<ApiResult(const OperationContext&, const drogon::HttpRequestPtr&)>;

    [[nodiscard]] OperationContext make_context(const drogon::HttpRequestPtr& request) const;
    [[nodiscard]] std::string client_ip(const drogon::HttpRequestPtr& request) const;
    drogon::HttpResponsePtr json_response(const nlohmann::json& document,
                                          drogon::HttpStatusCode status,
                                          const OperationContext* context = nullptr) const;
    [[nodiscard]] drogon::HttpResponsePtr problem_response(int status, const std::string& code,
                                                           const std::string& detail,
                                                           const OperationContext& context,
                                                           std::int64_t retry_after = 0) const;
    [[nodiscard]] nlohmann::json health_document(const HealthSnapshot& snapshot) const;
    std::string admission_block_reason() const;
    void register_health_handlers();
    void register_sample_handler();
    void register_documentation_handlers();
    void register_customer_handlers();
    void register_protected(const std::string& path, drogon::HttpMethod method,
                            const std::string& scope, ProtectedHandler handler);
    [[nodiscard]] nlohmann::json parse_json(const drogon::HttpRequestPtr& request) const;

    config::Http config_;
    Runtime& runtime_;
    HealthService& health_;
    const Logger& logger_;
    Telemetry& telemetry_;
    IdentityService& identity_;
    FinanceService& finance_;
    MessageService& messages_;
    ReportingService& reporting_;
    RedisRateLimiter& rate_limiter_;
    bool customer_api_enabled_;
    SampleService sample_service_;
};

}  // namespace jazebeh
