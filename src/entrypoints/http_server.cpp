#include "entrypoints/http_server.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <jazebeh/version.hpp>
#include <ranges>
#include <set>
#include <sstream>

#include "application/service_error.hpp"

namespace jazebeh {
namespace {

std::string timestamp(const std::chrono::system_clock::time_point value) {
    if (value == std::chrono::system_clock::time_point{}) {
        return {};
    }
    const auto time = std::chrono::system_clock::to_time_t(value);
    std::tm utc{};
    gmtime_r(&time, &utc);
    std::ostringstream output;
    output << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return output.str();
}

std::string_view title_for_status(const int status) {
    switch (status) {
        case 400:
            return "Bad Request";
        case 401:
            return "Unauthorized";
        case 402:
            return "Insufficient Balance";
        case 403:
            return "Forbidden";
        case 404:
            return "Not Found";
        case 409:
            return "Conflict";
        case 413:
            return "Payload Too Large";
        case 422:
            return "Unprocessable Content";
        case 429:
            return "Too Many Requests";
        case 500:
            return "Internal Server Error";
        case 503:
            return "Service Unavailable";
        case 504:
            return "Gateway Timeout";
        default:
            return "Request Failed";
    }
}

std::string trimmed(std::string value) {
    const auto whitespace = [](const unsigned char character) {
        return std::isspace(character) != 0;
    };
    const auto begin = std::ranges::find_if_not(value, whitespace);
    const auto end = std::ranges::find_if_not(std::views::reverse(value), whitespace).base();
    if (begin >= end) {
        return {};
    }
    return std::string{begin, end};
}

bool valid_ip(const std::string& value) {
    in_addr ipv4{};
    in6_addr ipv6{};
    return inet_pton(AF_INET, value.c_str(), &ipv4) == 1 ||
           inet_pton(AF_INET6, value.c_str(), &ipv6) == 1;
}

int integer_query(const drogon::HttpRequestPtr& request, const std::string& name,
                  const int fallback) {
    const auto value = request->getParameter(name);
    if (value.empty()) {
        return fallback;
    }
    try {
        std::size_t consumed = 0;
        const auto result = std::stoi(value, &consumed);
        if (consumed != value.size()) {
            throw std::invalid_argument{"trailing characters"};
        }
        return result;
    } catch (const std::exception&) {
        throw ServiceError{400, "invalid_query_parameter",
                           "invalid integer query parameter: " + name};
    }
}

nlohmann::json report_filters(const drogon::HttpRequestPtr& request) {
    nlohmann::json filters;
    for (const auto* const name :
         {"from", "to", "provider_id", "message_type", "sender_id", "status", "client_reference",
          "cursor", "granularity", "from_number"}) {
        filters[name] = request->getParameter(name);
    }
    if (!request->getParameter("limit").empty()) {
        filters["limit"] = integer_query(request, "limit", 100);
    }
    const auto include_body = request->getParameter("include_body");
    if (!include_body.empty() && include_body != "true" && include_body != "false") {
        throw ServiceError{400, "invalid_query_parameter", "include_body must be true or false"};
    }
    filters["include_body"] = include_body == "true";
    return filters;
}

}  // namespace

HttpServer::HttpServer(config::Http config, Runtime& runtime, HealthService& health,
                       const Logger& logger, Telemetry& telemetry, IdentityService& identity,
                       FinanceService& finance, MessageService& messages,
                       ReportingService& reporting, RedisRateLimiter& rate_limiter,
                       const bool customer_api_enabled)
    : config_{std::move(config)},
      runtime_{runtime},
      health_{health},
      logger_{logger},
      telemetry_{telemetry},
      identity_{identity},
      finance_{finance},
      messages_{messages},
      reporting_{reporting},
      rate_limiter_{rate_limiter},
      customer_api_enabled_{customer_api_enabled},
      sample_service_{health, logger, telemetry} {}

OperationContext HttpServer::make_context(const drogon::HttpRequestPtr& request) const {
    const auto safe_id = [](const std::string& value) {
        return !value.empty() && value.size() <= 128 && config::redact(value) == value &&
               std::ranges::none_of(value, [](const unsigned char character) {
                   return character < 0x20U || character == 0x7fU;
               });
    };
    auto request_id = request->getHeader("x-request-id");
    if (!safe_id(request_id)) {
        request_id = generate_id();
    }
    auto correlation_id = request->getHeader("x-correlation-id");
    if (!safe_id(correlation_id)) {
        correlation_id = request_id;
    }
    return OperationContext{OperationContext::Options{
        .request_id = std::move(request_id),
        .correlation_id = std::move(correlation_id),
        .tenant_id = std::nullopt,
        .trace = TraceContext::from_traceparent(request->getHeader("traceparent")),
        .timeout = std::chrono::milliseconds{config_.request_timeout_ms},
        .stop_token = runtime_.stop_token()}};
}

std::string HttpServer::client_ip(const drogon::HttpRequestPtr& request) const {
    auto peer = request->getPeerAddr().toIp();
    std::set<std::string> trusted;
    std::stringstream proxies{config_.trusted_proxies};
    std::string proxy;
    while (std::getline(proxies, proxy, ',')) {
        proxy = trimmed(proxy);
        if (!proxy.empty()) {
            trusted.insert(proxy);
        }
    }
    if (!trusted.contains(peer)) {
        return peer;
    }
    std::vector<std::string> chain;
    std::stringstream forwarded{request->getHeader("x-forwarded-for")};
    while (std::getline(forwarded, proxy, ',')) {
        proxy = trimmed(proxy);
        if (!valid_ip(proxy)) {
            return peer;
        }
        chain.push_back(proxy);
    }
    for (const auto& address : std::views::reverse(chain)) {
        if (!trusted.contains(address)) {
            return address;
        }
    }
    return chain.empty() ? peer : chain.front();
}

drogon::HttpResponsePtr HttpServer::json_response(const nlohmann::json& document,
                                                  const drogon::HttpStatusCode status,
                                                  const OperationContext* context) const {
    auto response = drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(status);
    response->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    response->setBody(document.dump());
    if (context != nullptr) {
        response->addHeader("X-Request-Id", context->request_id());
        response->addHeader("Traceparent", "00-" + context->trace().trace_id + "-" +
                                               context->trace().span_id +
                                               (context->trace().sampled ? "-01" : "-00"));
    }
    return response;
}

drogon::HttpResponsePtr HttpServer::problem_response(const int status, const std::string& code,
                                                     const std::string& detail,
                                                     const OperationContext& context,
                                                     const std::int64_t retry_after) const {
    const nlohmann::json problem{{"type", "/problems/" + code},
                                 {"title", title_for_status(status)},
                                 {"status", status},
                                 {"detail", detail},
                                 {"instance", "/requests/" + context.request_id()},
                                 {"code", code},
                                 {"request_id", context.request_id()}};
    auto response = json_response(problem, static_cast<drogon::HttpStatusCode>(status), &context);
    response->setContentTypeString("application/problem+json");
    if (retry_after > 0) {
        response->addHeader("Retry-After", std::to_string(retry_after));
    }
    return response;
}

nlohmann::json HttpServer::health_document(const HealthSnapshot& snapshot) const {
    auto document = nlohmann::json{{"status", snapshot.ready ? "pass" : "fail"}};
    auto& dependencies = document["dependencies"];
    dependencies = nlohmann::json::array();
    for (const auto& dependency : snapshot.dependencies) {
        dependencies.push_back({{"name", dependency.name},
                                {"status", dependency.healthy ? "pass" : "fail"},
                                {"detail", dependency.detail},
                                {"checked_at", timestamp(dependency.checked_at)}});
    }
    return document;
}

void HttpServer::register_health_handlers() {
    drogon::app().registerHandler(
        "/health/live",
        [this](const drogon::HttpRequestPtr&,
               std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            callback(json_response({{"status", "pass"}}, drogon::k200OK));
        },
        {drogon::Get});
    drogon::app().registerHandler(
        "/health/ready",
        [this](const drogon::HttpRequestPtr& request,
               std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            auto context = make_context(request);
            auto snapshot = health_.snapshot();
            if (runtime_.stopping()) {
                snapshot.ready = false;
            }
            const auto status = snapshot.ready ? drogon::k200OK : drogon::k503ServiceUnavailable;
            callback(json_response(health_document(snapshot), status, &context));
        },
        {drogon::Get});
    drogon::app().registerHandler(
        "/version",
        [this](const drogon::HttpRequestPtr&,
               std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            callback(
                json_response({{"name", jazebeh::application_name}, {"version", jazebeh::version}},
                              drogon::k200OK));
        },
        {drogon::Get});
}

void HttpServer::register_sample_handler() {
    drogon::app().registerHandler(
        "/internal/runtime/sample",
        [this](const drogon::HttpRequestPtr& request,
               std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            const auto started = std::chrono::steady_clock::now();
            auto in_flight = runtime_.try_acquire();
            if (!in_flight) {
                callback(json_response({{"status", "fail"}, {"code", "admission_closed"}},
                                       drogon::k503ServiceUnavailable));
                return;
            }
            try {
                auto context = make_context(request);
                auto span = telemetry_.start_span(context, "http.runtime.sample");
                context.set_metadata("stage", "controller");
                logger_.info(context, "sample request accepted");
                auto snapshot = sample_service_.execute(context);
                auto document = health_document(snapshot);
                document["request_id"] = context.request_id();
                document["correlation_id"] = context.correlation_id();
                document["trace_id"] = context.trace().trace_id;
                callback(json_response(
                    document, snapshot.ready ? drogon::k200OK : drogon::k503ServiceUnavailable,
                    &context));
                logger_.info(context, "sample request completed");
                telemetry_.record_request("/internal/runtime/sample", snapshot.ready ? 200 : 503,
                                          std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now() - started));
            } catch (const ContextException& error) {
                callback(json_response({{"status", "fail"}, {"code", error.what()}},
                                       drogon::k504GatewayTimeout));
            } catch (const std::exception&) {
                callback(json_response({{"status", "fail"}, {"code", "internal_error"}},
                                       drogon::k500InternalServerError));
            }
        },
        {drogon::Get});
}

void HttpServer::register_documentation_handlers() {
    drogon::app().registerHandler(
        "/openapi-v1.yaml",
        [this](const drogon::HttpRequestPtr&,
               std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            std::ifstream stream{config_.openapi_path, std::ios::binary};
            if (!stream) {
                auto response = drogon::HttpResponse::newHttpResponse();
                response->setStatusCode(drogon::k503ServiceUnavailable);
                response->setBody("OpenAPI document unavailable");
                callback(response);
                return;
            }
            std::ostringstream contents;
            contents << stream.rdbuf();
            const std::string yaml = contents.str();
            auto response = drogon::HttpResponse::newHttpResponse();
            response->setStatusCode(drogon::k200OK);
            response->setContentTypeString("application/yaml");
            response->setBody(yaml);
            callback(response);
        },
        {drogon::Get});
    drogon::app().registerHandler(
        "/docs",
        [](const drogon::HttpRequestPtr&,
           std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            auto response = drogon::HttpResponse::newHttpResponse();
            response->setStatusCode(drogon::k200OK);
            response->setContentTypeCode(drogon::CT_TEXT_HTML);
            response->setBody(R"html(<!doctype html>
<html><head><meta charset="utf-8"><title>Jazebeh API</title>
<link rel="stylesheet" href="https://unpkg.com/swagger-ui-dist@5.18.2/swagger-ui.css"></head>
<body><div id="swagger-ui"></div>
<script src="https://unpkg.com/swagger-ui-dist@5.18.2/swagger-ui-bundle.js"></script>
<script>window.onload=()=>SwaggerUIBundle({url:'/openapi-v1.yaml',dom_id:'#swagger-ui',deepLinking:true});</script>
</body></html>)html");
            callback(response);
        },
        {drogon::Get});
}

std::string HttpServer::admission_block_reason() const {
    for (const auto& dependency : health_.snapshot().dependencies) {
        if (dependency.name == "admission") {
            return dependency.healthy ? std::string{} : dependency.detail;
        }
    }
    return "unavailable";
}

nlohmann::json HttpServer::parse_json(const drogon::HttpRequestPtr& request) const {
    try {
        return nlohmann::json::parse(request->getBody());
    } catch (const nlohmann::json::parse_error&) {
        throw ServiceError{400, "invalid_json", "request body must be valid JSON"};
    }
}

void HttpServer::register_protected(const std::string& path, const drogon::HttpMethod method,
                                    const std::string& scope, ProtectedHandler handler) {
    drogon::app().registerHandler(
        path,
        // Drogon invokes this callback across its own exception boundary.
        // NOLINTNEXTLINE(bugprone-exception-escape)
        [this, path, scope, handler = std::move(handler)](
            const drogon::HttpRequestPtr& request,
            std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            const auto started = std::chrono::steady_clock::now();
            auto in_flight = runtime_.try_acquire();
            auto context = make_context(request);
            if (!in_flight) {
                callback(problem_response(503, "admission_closed",
                                          "server is draining or at capacity", context, 1));
                return;
            }
            drogon::HttpResponsePtr response;
            try {
                auto [ip_rate, ip_burst] = identity_.default_ip_rate_limit(context);
                if (ip_rate == 0) {
                    ip_rate = static_cast<int>(config_.default_ip_requests_per_second);
                    ip_burst = static_cast<int>(config_.default_ip_burst);
                }
                const auto ip_limit =
                    rate_limiter_.consume_ip(context, client_ip(request), ip_rate, ip_burst);
                if (!ip_limit.allowed) {
                    response =
                        problem_response(429, "rate_limit_exceeded", "request rate limit exceeded",
                                         context, ip_limit.retry_after_seconds);
                    response->addHeader("X-RateLimit-Limit", std::to_string(ip_limit.limit));
                    response->addHeader("X-RateLimit-Remaining",
                                        std::to_string(ip_limit.remaining));
                } else {
                    auto identity =
                        identity_.authenticate(context, request->getHeader("x-api-key"));
                    if (!identity) {
                        response = problem_response(401, "invalid_api_key",
                                                    "API key is missing or invalid", context);
                    } else if (!identity->has_scope(scope)) {
                        response = problem_response(403, "missing_scope",
                                                    "API key lacks the required scope", context);
                    } else {
                        context.set_tenant_identity(identity->tenant_id);
                        auto limit = rate_limiter_.consume_key(context, *identity);
                        limit.limit = std::min(limit.limit, ip_limit.limit);
                        limit.remaining = std::min(limit.remaining, ip_limit.remaining);
                        if (!limit.allowed) {
                            response = problem_response(429, "rate_limit_exceeded",
                                                        "request rate limit exceeded", context,
                                                        limit.retry_after_seconds);
                            response->addHeader("X-RateLimit-Limit", std::to_string(limit.limit));
                            response->addHeader("X-RateLimit-Remaining",
                                                std::to_string(limit.remaining));
                        } else {
                            auto span = telemetry_.start_span(context, "http." + path);
                            auto result = handler(context, request);
                            response = json_response(result.body, result.status, &context);
                            response->addHeader("X-RateLimit-Limit", std::to_string(limit.limit));
                            response->addHeader("X-RateLimit-Remaining",
                                                std::to_string(limit.remaining));
                        }
                    }
                }
            } catch (const ServiceError& error) {
                response = problem_response(error.http_status(), error.code(), error.what(),
                                            context, error.http_status() == 503 ? 1 : 0);
            } catch (const ContextException&) {
                response = problem_response(504, "deadline_exceeded", "request deadline exceeded",
                                            context);
            } catch (const drogon::orm::DrogonDbException&) {
                logger_.error(context, "database operation failed");
                response = problem_response(503, "database_unavailable",
                                            "database operation failed", context, 1);
            } catch (const std::exception&) {
                logger_.error(context, "request failed");
                response =
                    problem_response(500, "internal_error", "internal server error", context);
            }
            const auto status = static_cast<int>(response->statusCode());
            telemetry_.record_request(path, status,
                                      std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now() - started));
            callback(response);
        },
        {method});
}

void HttpServer::register_customer_handlers() {
    register_protected(
        "/v1/messages", drogon::Post, "messages:send",
        [this](const OperationContext& context, const drogon::HttpRequestPtr& request) {
            return ApiResult{.status = drogon::k202Accepted,
                             .body = messages_.accept(context, *context.tenant_id(),
                                                      request->getHeader("idempotency-key"),
                                                      parse_json(request), false,
                                                      admission_block_reason())};
        });
    register_protected(
        "/v1/messages/batch", drogon::Post, "messages:send",
        [this](const OperationContext& context, const drogon::HttpRequestPtr& request) {
            return ApiResult{.status = drogon::k202Accepted,
                             .body = messages_.accept(context, *context.tenant_id(),
                                                      request->getHeader("idempotency-key"),
                                                      parse_json(request), true,
                                                      admission_block_reason())};
        });
    register_protected(
        "/v1/messages/lookup", drogon::Post, "messages:read",
        [this](const OperationContext& context, const drogon::HttpRequestPtr& request) {
            return ApiResult{
                .status = drogon::k200OK,
                .body = messages_.lookup(context, *context.tenant_id(), parse_json(request))};
        });
    register_protected(
        "/v1/messages/{message_id}", drogon::Get, "messages:read",
        [this](const OperationContext& context, const drogon::HttpRequestPtr& request) {
            return ApiResult{.status = drogon::k200OK,
                             .body = messages_.detail(context, *context.tenant_id(),
                                                      request->path().substr(13))};
        });
    register_protected("/v1/senders", drogon::Get, "senders:read",
                       [this](const OperationContext& context, const drogon::HttpRequestPtr&) {
                           return ApiResult{
                               .status = drogon::k200OK,
                               .body = identity_.list_senders(context, *context.tenant_id())};
                       });
    register_protected("/v1/account/balance", drogon::Get, "account:read",
                       [this](const OperationContext& context, const drogon::HttpRequestPtr&) {
                           return ApiResult{
                               .status = drogon::k200OK,
                               .body = finance_.balance(context, *context.tenant_id())};
                       });
    register_protected(
        "/v1/account/ledger", drogon::Get, "account:read",
        [this](const OperationContext& context, const drogon::HttpRequestPtr& request) {
            return ApiResult{.status = drogon::k200OK,
                             .body = finance_.ledger(context, *context.tenant_id(),
                                                     request->getParameter("cursor"),
                                                     integer_query(request, "limit", 100))};
        });
    register_protected(
        "/v1/reports/messages", drogon::Get, "reports:read",
        [this](const OperationContext& context, const drogon::HttpRequestPtr& request) {
            return ApiResult{.status = drogon::k200OK,
                             .body = reporting_.messages(context, *context.tenant_id(),
                                                         report_filters(request))};
        });
    register_protected(
        "/v1/reports/summary", drogon::Get, "reports:read",
        [this](const OperationContext& context, const drogon::HttpRequestPtr& request) {
            return ApiResult{
                .status = drogon::k200OK,
                .body = reporting_.summary(context, *context.tenant_id(), report_filters(request))};
        });
    register_protected(
        "/v1/inbound-messages", drogon::Get, "inbound:read",
        [this](const OperationContext& context, const drogon::HttpRequestPtr& request) {
            return ApiResult{
                .status = drogon::k200OK,
                .body = reporting_.inbound(context, *context.tenant_id(), report_filters(request))};
        });
}

void HttpServer::run() {
    if (runtime_.stopping()) {
        return;
    }
    drogon::app().setCustomErrorHandler([this](const drogon::HttpStatusCode status) {
        auto context = OperationContext::create(
            std::chrono::milliseconds{config_.request_timeout_ms}, runtime_.stop_token());
        const auto numeric = static_cast<int>(status);
        const auto* const code = [numeric] {
            switch (numeric) {
                case 413:
                    return "payload_too_large";
                case 404:
                    return "not_found";
                case 405:
                    return "method_not_allowed";
                default:
                    return "http_error";
            }
        }();
        return problem_response(numeric, code, std::string{title_for_status(numeric)}, context);
    });
    register_health_handlers();
    register_sample_handler();
    if (customer_api_enabled_) {
        register_documentation_handlers();
        register_customer_handlers();
    }
    drogon::app()
        .addListener(config_.bind_address, config_.port)
        .setClientMaxBodySize(static_cast<std::size_t>(config_.max_body_bytes))
        .setThreadNum(2)
        .setLogLevel(trantor::Logger::kNumberOfLogLevels)
        .run();
}

void HttpServer::stop() { drogon::app().quit(); }

}  // namespace jazebeh
