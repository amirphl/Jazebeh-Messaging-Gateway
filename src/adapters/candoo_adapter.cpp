#include "adapters/candoo_adapter.hpp"

#include <curl/curl.h>
#include <drogon/drogon.h>

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <set>

#include "application/service_error.hpp"

namespace jazebeh {
namespace {

struct HttpResult {
    bool transport_ok{false};
    int status{0};
    std::string body;
};

std::size_t append_response(char* data, std::size_t size, std::size_t count, void* destination) {
    const auto bytes = size * count;
    static_cast<std::string*>(destination)->append(data, bytes);
    return bytes;
}

std::int64_t integer_value(const nlohmann::json& value, const std::string_view field,
                           const bool required = true) {
    if (!value.contains(field)) {
        if (!required) {
            return 0;
        }
        throw std::invalid_argument{"missing provider integer field"};
    }
    const auto& item = value[field];
    if (!item.is_number_integer() && !item.is_number_unsigned()) {
        throw std::invalid_argument{"invalid provider integer field"};
    }
    if (item.is_number_unsigned() &&
        item.get<std::uint64_t>() >
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        throw std::invalid_argument{"provider integer out of range"};
    }
    return item.get<std::int64_t>();
}

int integer_value_int(const nlohmann::json& value, const std::string_view field,
                      const bool required = true) {
    const auto number = integer_value(value, field, required);
    if (number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max()) {
        throw std::invalid_argument{"provider integer out of range"};
    }
    return static_cast<int>(number);
}

nlohmann::json response_array(const std::string& body) {
    auto document = nlohmann::json::parse(body);
    if (document.is_array()) {
        return document;
    }
    if (document.is_object() && document.contains("data") && document["data"].is_array()) {
        return document["data"];
    }
    throw std::invalid_argument{"provider response is not an array"};
}

std::vector<ProviderStatus> parse_statuses(const std::string& body) {
    std::vector<ProviderStatus> result;
    for (const auto& item : response_array(body)) {
        if (!item.is_object()) {
            throw std::invalid_argument{"invalid provider status item"};
        }
        ProviderStatus status;
        status.customer_id = integer_value(item, "customerId");
        if (item.contains("messageId") && !item["messageId"].is_null()) {
            status.provider_message_id = integer_value(item, "messageId");
        }
        if (!item.contains("status") || !item["status"].is_string()) {
            throw std::invalid_argument{"missing provider status"};
        }
        status.raw_status = item["status"].get<std::string>();
        status.raw_code =
            item.contains("statusCode") ? integer_value_int(item, "statusCode") : -999;
        if (item.contains("receivedDate") && item["receivedDate"].is_string()) {
            status.provider_observed_at = item["receivedDate"].get<std::string>();
        }
        result.push_back(std::move(status));
    }
    return result;
}

void validate_archive_date(const std::optional<std::string>& date) {
    if (!date) {
        return;
    }
    if (date->size() != 10 || (*date)[4] != '-' || (*date)[7] != '-') {
        throw ServiceError{400, "invalid_archive_date", "archive date must use YYYY-MM-DD"};
    }
    for (std::size_t index = 0; index < date->size(); ++index) {
        if (index == 4 || index == 7) {
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>((*date)[index])) == 0) {
            throw ServiceError{400, "invalid_archive_date", "archive date must use YYYY-MM-DD"};
        }
    }
}

}  // namespace

struct CandooAdapter::Impl {
    Impl(config::Candoo candoo_config, RedisRateLimiter& limiter)
        : config{std::move(candoo_config)},
          rate_limiter{limiter},
          circuit{5, std::chrono::seconds{30}} {
        static const auto global_result = curl_global_init(CURL_GLOBAL_DEFAULT);
        if (global_result != CURLE_OK) {
            throw std::runtime_error{"cannot initialize libcurl"};
        }
        clients.reserve(static_cast<std::size_t>(config.max_in_flight_requests));
    }

    ~Impl() {
        for (auto* const available_client : clients) {
            curl_easy_cleanup(available_client);
        }
    }

    class Permit {
       public:
        explicit Permit(Impl& owner) : owner_{owner} { ++owner_.in_flight; }
        ~Permit() {
            const std::lock_guard lock{owner_.mutex};
            --owner_.in_flight;
            owner_.changed.notify_all();
        }

       private:
        Impl& owner_;
    };

    Permit acquire(const OperationContext& context) {
        std::unique_lock lock{mutex};
        while (in_flight >= config.max_in_flight_requests) {
            if (changed.wait_for(lock, std::chrono::milliseconds{50}) == std::cv_status::timeout) {
                context.throw_if_cancelled();
            }
        }
        context.throw_if_cancelled();
        return Permit{*this};
    }

    CURL* acquire_client() {
        {
            const std::lock_guard lock{mutex};
            if (!clients.empty()) {
                auto* const available = clients.back();
                clients.pop_back();
                return available;
            }
        }
        auto* const created = curl_easy_init();
        if (created == nullptr) {
            throw std::runtime_error{"cannot initialize Candoo HTTP client"};
        }
        return created;
    }

    void release_client(CURL* const available) noexcept {
        const std::lock_guard lock{mutex};
        try {
            clients.push_back(available);
        } catch (const std::exception&) {
            curl_easy_cleanup(available);
        }
    }

    HttpResult request(const OperationContext& context, drogon::HttpMethod method,
                       const std::string& path, const std::string& body, const int message_count) {
        if (!circuit.allow_request()) {
            throw ServiceError{503, "provider_circuit_open", "Candoo circuit breaker is open"};
        }
        auto permit = acquire(context);
        std::unique_ptr<CURL, std::function<void(CURL*)>> client_owner{
            acquire_client(), [this](CURL* const available) { release_client(available); }};
        auto* const client = client_owner.get();
        curl_easy_reset(client);
        curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");
        const auto credential = "x-api-key: " + config.api_key.value();
        headers = curl_slist_append(headers, credential.c_str());
        if (headers == nullptr) {
            throw std::runtime_error{"cannot allocate Candoo HTTP headers"};
        }
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> header_owner{
            headers, &curl_slist_free_all};
        const auto url = config.base_url + path;
        std::string response_body;
        curl_easy_setopt(client, CURLOPT_URL, url.c_str());
        curl_easy_setopt(client, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(client, CURLOPT_WRITEFUNCTION, append_response);
        curl_easy_setopt(client, CURLOPT_WRITEDATA, &response_body);
        curl_easy_setopt(client, CURLOPT_CONNECTTIMEOUT_MS,
                         static_cast<long>(config.connect_timeout_ms));
        curl_easy_setopt(client, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(client, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(client, CURLOPT_SSL_VERIFYHOST, 2L);
        curl_easy_setopt(client, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(client, CURLOPT_USERAGENT, "jazebeh-gateway/1.0");
        if (method == drogon::Post) {
            curl_easy_setopt(client, CURLOPT_POST, 1L);
            curl_easy_setopt(client, CURLOPT_POSTFIELDS, body.data());
            curl_easy_setopt(client, CURLOPT_POSTFIELDSIZE_LARGE,
                             static_cast<curl_off_t>(body.size()));
        } else {
            curl_easy_setopt(client, CURLOPT_HTTPGET, 1L);
        }
        const auto limit = message_count > 0 ? rate_limiter.consume_provider(context, message_count)
                                             : rate_limiter.consume_provider_request(context);
        if (!limit.allowed) {
            throw ServiceError{503, "provider_rate_limited", "Candoo request limit is exhausted"};
        }
        context.throw_if_cancelled();
        const auto timeout_ms =
            std::min<std::int64_t>(context.remaining().count(), config.request_timeout_ms);
        if (timeout_ms <= 0) {
            context.throw_if_cancelled();
            throw ServiceError{503, "provider_not_transmitted",
                               "Candoo deadline expired before transmission"};
        }
        curl_easy_setopt(client, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout_ms));
        const auto result = curl_easy_perform(client);
        if (result != CURLE_OK) {
            circuit.record_failure();
            return HttpResult{
                .transport_ok = false, .status = 0, .body = curl_easy_strerror(result)};
        }
        long http_status = 0;
        curl_easy_getinfo(client, CURLINFO_RESPONSE_CODE, &http_status);
        if (http_status == 429 || http_status >= 500) {
            circuit.record_failure();
        } else {
            circuit.record_success();
        }
        return HttpResult{.transport_ok = true,
                          .status = static_cast<int>(http_status),
                          .body = std::move(response_body)};
    }

    config::Candoo config;
    RedisRateLimiter& rate_limiter;
    std::vector<CURL*> clients;
    CircuitBreaker circuit;
    std::mutex mutex;
    std::condition_variable changed;
    std::int64_t in_flight{0};
};

CandooAdapter::CandooAdapter(config::Candoo config, RedisRateLimiter& rate_limiter)
    : impl_{std::make_unique<Impl>(std::move(config), rate_limiter)} {}
CandooAdapter::~CandooAdapter() = default;

std::vector<ProviderSubmission> CandooAdapter::submit(
    const OperationContext& context, const std::vector<ProviderMessage>& messages) {
    if (messages.empty() || messages.size() > 100 ||
        messages.size() > static_cast<std::size_t>(impl_->config.max_batch_size)) {
        throw ServiceError{422, "invalid_provider_batch",
                           "Candoo batch must contain 1 to 100 messages"};
    }
    const auto failure = [&](const ProviderOutcome outcome, const std::string& code,
                             const int http_status = 0) {
        std::vector<ProviderSubmission> result;
        result.reserve(messages.size());
        for (const auto& message : messages) {
            result.push_back(ProviderSubmission{.message_id = message.message_id,
                                                .outcome = outcome,
                                                .provider_message_id = std::nullopt,
                                                .http_status = http_status,
                                                .provider_code = code});
        }
        return result;
    };
    auto request = nlohmann::json::array();
    for (const auto& message : messages) {
        request.push_back({{"srcNum", message.sender_number},
                           {"recipient", message.recipient},
                           {"body", message.body},
                           {"customerId", message.customer_id},
                           {"type", message.message_type},
                           {"retryCount", message.provider_retry_count},
                           {"validityPeriod", message.validity_period_seconds}});
    }
    HttpResult response;
    try {
        response = impl_->request(context, drogon::Post, "/api/v3.0.1/send", request.dump(),
                                  static_cast<int>(messages.size()));
    } catch (const ServiceError& error) {
        if (error.code() == "provider_circuit_open" || error.code() == "rate_limiter_unavailable" ||
            error.code() == "provider_rate_limited" || error.code() == "invalid_rate_limit") {
            return failure(ProviderOutcome::retryable_failure, error.code());
        }
        throw;
    }
    if (!response.transport_ok) {
        return failure(ProviderOutcome::ambiguous, "response_lost");
    }
    if (response.status == 408 || response.status >= 500) {
        return failure(ProviderOutcome::ambiguous, "http_" + std::to_string(response.status),
                       response.status);
    }
    if (response.status == 401 || response.status == 403 || response.status == 429) {
        return failure(ProviderOutcome::retryable_failure,
                       "http_" + std::to_string(response.status), response.status);
    }
    if (response.status != 200) {
        const auto code = response.body.contains("insufficient credit")
                              ? "insufficient_credit"
                              : "http_" + std::to_string(response.status);
        return failure(ProviderOutcome::rejected, code, response.status);
    }
    try {
        const auto items = response_array(response.body);
        std::map<std::int64_t, nlohmann::json> by_customer;
        for (const auto& item : items) {
            const auto customer_id = integer_value(item, "customerId");
            if (!by_customer.emplace(customer_id, item).second) {
                throw std::invalid_argument{"duplicate provider customerId"};
            }
        }
        std::vector<ProviderSubmission> result;
        for (const auto& message : messages) {
            const auto found = by_customer.find(message.customer_id);
            if (found == by_customer.end()) {
                result.push_back(ProviderSubmission{.message_id = message.message_id,
                                                    .outcome = ProviderOutcome::ambiguous,
                                                    .provider_message_id = std::nullopt,
                                                    .http_status = response.status,
                                                    .provider_code = "missing_response_item"});
                continue;
            }
            const auto& item = found->second;
            const auto status = item.value("status", std::string{});
            const auto status_code = integer_value_int(item, "statusCode", false);
            if (status == "ACCEPTED" && status_code == 200) {
                const auto provider_id = integer_value(item, "messageId");
                if (provider_id <= 0) {
                    throw std::invalid_argument{"invalid provider message ID"};
                }
                result.push_back(ProviderSubmission{.message_id = message.message_id,
                                                    .outcome = ProviderOutcome::accepted,
                                                    .provider_message_id = provider_id,
                                                    .http_status = response.status,
                                                    .provider_code = "ACCEPTED"});
            } else if (status == "REJECTED") {
                result.push_back(ProviderSubmission{.message_id = message.message_id,
                                                    .outcome = ProviderOutcome::rejected,
                                                    .provider_message_id = std::nullopt,
                                                    .http_status = response.status,
                                                    .provider_code = std::to_string(status_code)});
            } else {
                result.push_back(ProviderSubmission{.message_id = message.message_id,
                                                    .outcome = ProviderOutcome::ambiguous,
                                                    .provider_message_id = std::nullopt,
                                                    .http_status = response.status,
                                                    .provider_code = "unrecognized_response_item"});
            }
        }
        return result;
    } catch (const std::exception&) {
        return failure(ProviderOutcome::ambiguous, "unparseable_response", response.status);
    }
}

std::vector<ProviderStatus> CandooAdapter::status_by_customer(
    const OperationContext& context, const std::vector<std::int64_t>& customer_ids,
    const std::optional<std::string>& archive_date) {
    validate_archive_date(archive_date);
    if (customer_ids.empty() || customer_ids.size() > 100) {
        throw ServiceError{422, "invalid_status_batch", "status batch must contain 1 to 100 IDs"};
    }
    const auto path = std::string{"/api/v3.0.1/get-status-customer-id"} +
                      (archive_date ? "/" + *archive_date : "");
    const auto response =
        impl_->request(context, drogon::Post, path, nlohmann::json(customer_ids).dump(), 0);
    if (!response.transport_ok) {
        throw ServiceError{503, "provider_transport_" + response.body,
                           "Candoo status transport failed"};
    }
    if (response.status != 200) {
        throw ServiceError{503, "provider_status_http_" + std::to_string(response.status),
                           "Candoo status lookup returned an error"};
    }
    try {
        return parse_statuses(response.body);
    } catch (const std::exception&) {
        throw ServiceError{503, "invalid_provider_status", "Candoo status response is invalid"};
    }
}

std::vector<ProviderStatus> CandooAdapter::status_by_message(
    const OperationContext& context, const std::vector<std::int64_t>& message_ids,
    const std::optional<std::string>& archive_date) {
    validate_archive_date(archive_date);
    if (message_ids.empty() || message_ids.size() > 100) {
        throw ServiceError{422, "invalid_status_batch", "status batch must contain 1 to 100 IDs"};
    }
    const auto path = std::string{archive_date ? "/api/v3.0.1/get-status-archive/" + *archive_date
                                               : "/api/v3.0.1/get-status"};
    const auto response =
        impl_->request(context, drogon::Post, path, nlohmann::json(message_ids).dump(), 0);
    if (!response.transport_ok) {
        throw ServiceError{503, "provider_transport_" + response.body,
                           "Candoo status transport failed"};
    }
    if (response.status != 200) {
        throw ServiceError{503, "provider_status_http_" + std::to_string(response.status),
                           "Candoo status lookup returned an error"};
    }
    try {
        return parse_statuses(response.body);
    } catch (const std::exception&) {
        throw ServiceError{503, "invalid_provider_status", "Candoo status response is invalid"};
    }
}

InboundPage CandooAdapter::inbound(const OperationContext& context, const int page, const int size,
                                   const std::int64_t from_id) {
    if (page < 0 || size < 1 || size > 100 || from_id < 0) {
        throw ServiceError{400, "invalid_inbound_query", "invalid inbound polling parameters"};
    }
    const auto path = "/api/v3.0.1/inbound-messages?page=" + std::to_string(page) +
                      "&size=" + std::to_string(size) + "&fromId=" + std::to_string(from_id);
    const auto response = impl_->request(context, drogon::Get, path, {}, 0);
    if (!response.transport_ok || response.status != 200) {
        throw ServiceError{503, "provider_inbound_unavailable", "Candoo inbound lookup failed"};
    }
    try {
        const auto document = nlohmann::json::parse(response.body);
        InboundPage result;
        result.current_page = integer_value_int(document, "currentPage");
        result.total_pages = integer_value_int(document, "totalPages");
        if (!document.contains("inboundMessages") || !document["inboundMessages"].is_array()) {
            throw std::invalid_argument{"missing inbound messages"};
        }
        for (const auto& item : document["inboundMessages"]) {
            result.items.push_back(
                InboundMessage{.provider_message_id = integer_value(item, "messageId"),
                               .service_number = item.at("serviceNumber").get<std::string>(),
                               .from_number = item.at("mobileNumber").get<std::string>(),
                               .body = item.at("message").get<std::string>(),
                               .received_at = item.at("receivedDate").get<std::string>()});
        }
        return result;
    } catch (const std::exception&) {
        throw ServiceError{503, "invalid_provider_inbound", "Candoo inbound response is invalid"};
    }
}

std::string CandooAdapter::balance(const OperationContext& context) {
    const auto response = impl_->request(context, drogon::Get, "/api/v3.0.1/balance", {}, 0);
    if (!response.transport_ok || response.status != 200) {
        throw ServiceError{503, "provider_balance_unavailable", "Candoo balance lookup failed"};
    }
    try {
        const auto document = nlohmann::json::parse(response.body);
        if (document.is_number_integer()) {
            return document.dump();
        }
        if (document.is_string() &&
            std::ranges::all_of(document.get<std::string>(), [](const unsigned char character) {
                return std::isdigit(character) != 0;
            })) {
            return document.get<std::string>();
        }
    } catch (const nlohmann::json::parse_error&) {
        throw ServiceError{503, "invalid_provider_balance", "Candoo balance response is invalid"};
    }
    throw ServiceError{503, "invalid_provider_balance", "Candoo balance response is invalid"};
}

}  // namespace jazebeh
