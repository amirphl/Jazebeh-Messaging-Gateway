#include "domain/context.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <iomanip>
#include <sstream>

#include "domain/crypto.hpp"

namespace jazebeh {
namespace {

std::string validated_id(std::string value, const std::string_view field) {
    if (value.empty()) {
        throw std::invalid_argument(std::string{field} + " cannot be empty");
    }
    if (value.size() > 128) {
        throw std::invalid_argument(std::string{field} + " exceeds 128 characters");
    }
    const auto has_control = std::ranges::any_of(value, [](const unsigned char character) {
        return character < 0x20U || character == 0x7fU;
    });
    if (has_control) {
        throw std::invalid_argument(std::string{field} + " contains control characters");
    }
    return value;
}

}  // namespace

void CancellationState::request_stop() {
    {
        std::lock_guard lock{mutex_};
        if (stopped_) {
            return;
        }
        stopped_ = true;
    }
    changed_.notify_all();
}

bool CancellationState::stop_requested() const noexcept {
    std::lock_guard lock{mutex_};
    return stopped_;
}

void CancellationState::wait_until(const std::chrono::steady_clock::time_point deadline) const {
    std::unique_lock lock{mutex_};
    changed_.wait_until(lock, deadline, [this] { return stopped_; });
}

StopToken::StopToken() : state_{std::make_shared<CancellationState>()} {}

StopToken::StopToken(std::shared_ptr<CancellationState> state) : state_{std::move(state)} {}

bool StopToken::stop_requested() const noexcept { return state_->stop_requested(); }

void StopToken::wait_until(const std::chrono::steady_clock::time_point deadline) const {
    state_->wait_until(deadline);
}

StopSource::StopSource() : state_{std::make_shared<CancellationState>()} {}

void StopSource::request_stop() { state_->request_stop(); }

StopToken StopSource::token() const { return StopToken{state_}; }

TraceContext TraceContext::generate(const bool sampled) {
    return TraceContext{.trace_id = random_hex(16), .span_id = random_hex(8), .sampled = sampled};
}

TraceContext TraceContext::from_traceparent(const std::string_view header) {
    if (header.size() != 55 || !header.starts_with("00-") || header[35] != '-' ||
        header[52] != '-') {
        return generate();
    }
    const auto trace = header.substr(3, 32);
    const auto span = header.substr(36, 16);
    const auto flags = header.substr(53);
    const auto hex = [](const std::string_view value) {
        return value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
    };
    if (!hex(trace) || !hex(span) || !hex(flags) ||
        trace.find_first_not_of('0') == std::string_view::npos ||
        span.find_first_not_of('0') == std::string_view::npos) {
        return generate();
    }
    return {std::string{trace}, std::string{span},
            std::string_view{"13579bdf"}.contains(flags.back())};
}

ContextException::ContextException(const ContextError error)
    : std::runtime_error{error == ContextError::cancelled ? "operation cancelled"
                                                          : "operation deadline exceeded"},
      error_{error} {}

ContextError ContextException::error() const noexcept { return error_; }

OperationContext::OperationContext(Options options)
    : request_id_{validated_id(std::move(options.request_id), "request_id")},
      correlation_id_{validated_id(std::move(options.correlation_id), "correlation_id")},
      tenant_id_{std::move(options.tenant_id)},
      trace_{std::move(options.trace)},
      deadline_{std::chrono::steady_clock::now() + options.timeout},
      stop_token_{std::move(options.stop_token)} {
    if (options.timeout.count() <= 0) {
        throw std::invalid_argument("operation timeout must be positive");
    }
    if (trace_.trace_id.size() != 32 || trace_.span_id.size() != 16) {
        throw std::invalid_argument("trace context has invalid ID lengths");
    }
    if (tenant_id_ && tenant_id_->empty()) {
        throw std::invalid_argument("tenant_id cannot be empty when provided");
    }
}

OperationContext OperationContext::create(const std::chrono::milliseconds timeout,
                                          StopToken stop_token) {
    auto request_id = generate_id();
    return OperationContext{Options{.request_id = request_id,
                                    .correlation_id = std::move(request_id),
                                    .tenant_id = std::nullopt,
                                    .trace = TraceContext::generate(),
                                    .timeout = timeout,
                                    .stop_token = std::move(stop_token)}};
}

const std::string& OperationContext::request_id() const noexcept { return request_id_; }

const std::string& OperationContext::correlation_id() const noexcept { return correlation_id_; }

const std::optional<std::string>& OperationContext::tenant_id() const noexcept {
    return tenant_id_;
}

const TraceContext& OperationContext::trace() const noexcept { return trace_; }

TraceContext& OperationContext::trace() noexcept { return trace_; }

std::chrono::steady_clock::time_point OperationContext::deadline() const noexcept {
    return deadline_;
}

std::chrono::milliseconds OperationContext::remaining() const noexcept {
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline_ - std::chrono::steady_clock::now());
    return std::max(remaining, std::chrono::milliseconds{0});
}

StopToken OperationContext::stop_token() const { return stop_token_; }

const std::map<std::string, std::string>& OperationContext::metadata() const noexcept {
    return metadata_;
}

void OperationContext::set_metadata(std::string key, std::string value) {
    auto normalized = key;
    std::ranges::transform(normalized, normalized.begin(), [](const unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    static constexpr std::array<std::string_view, 11> reserved_keys{
        "timestamp",  "level",          "role",     "version", "host",     "event",
        "request_id", "correlation_id", "trace_id", "span_id", "tenant_id"};
    const auto reserved = std::ranges::contains(reserved_keys, normalized);
    std::erase_if(normalized,
                  [](const char character) { return character == '_' || character == '-'; });
    static constexpr std::array<std::string_view, 7> sensitive_keys{
        "password", "secret", "token", "apikey", "authorization", "body", "recipient"};
    const auto sensitive = std::ranges::any_of(
        sensitive_keys,
        [&normalized](const std::string_view fragment) { return normalized.contains(fragment); });
    if (sensitive || reserved) {
        throw std::invalid_argument("unsafe metadata key '" + key + "'");
    }
    metadata_.insert_or_assign(std::move(key), std::move(value));
}

void OperationContext::set_tenant_identity(std::string tenant_id) {
    if (tenant_id.empty() || tenant_id.size() > 128) {
        throw std::invalid_argument{"tenant identity is invalid"};
    }
    if (tenant_id_ && *tenant_id_ != tenant_id) {
        throw std::invalid_argument{"tenant identity cannot be changed"};
    }
    tenant_id_ = std::move(tenant_id);
}

void OperationContext::throw_if_cancelled() const {
    if (stop_token_.stop_requested()) {
        throw ContextException{ContextError::cancelled};
    }
    if (remaining().count() == 0) {
        throw ContextException{ContextError::deadline_exceeded};
    }
}

WaitResult OperationContext::wait_for(const std::chrono::milliseconds duration) const {
    if (stop_token_.stop_requested()) {
        return WaitResult::cancelled;
    }
    if (remaining().count() == 0) {
        return WaitResult::deadline_exceeded;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto wait_deadline = std::min(now + duration, deadline_);
    stop_token_.wait_until(wait_deadline);
    if (stop_token_.stop_requested()) {
        return WaitResult::cancelled;
    }
    if (std::chrono::steady_clock::now() >= deadline_) {
        return WaitResult::deadline_exceeded;
    }
    return WaitResult::completed;
}

JobContext::JobContext(Options options)
    : operation_{OperationContext::Options{.request_id = std::move(options.job_id),
                                           .correlation_id = std::move(options.correlation_id),
                                           .tenant_id = std::move(options.tenant_id),
                                           .trace = std::move(options.trace),
                                           .timeout = options.timeout,
                                           .stop_token = std::move(options.stop_token)}} {}

JobContext JobContext::create(const std::string_view job_name,
                              const std::chrono::milliseconds timeout, StopToken stop_token) {
    auto job_id = std::string{job_name} + "-" + generate_id();
    return JobContext{Options{.job_id = job_id,
                              .correlation_id = job_id,
                              .tenant_id = std::nullopt,
                              .trace = TraceContext::generate(),
                              .timeout = timeout,
                              .stop_token = std::move(stop_token)}};
}

const std::string& JobContext::job_id() const noexcept { return operation_.request_id(); }

const OperationContext& JobContext::operation() const noexcept { return operation_; }

OperationContext& JobContext::operation() noexcept { return operation_; }

std::string generate_id() { return random_hex(16); }

}  // namespace jazebeh
