#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace jazebeh {

class CancellationState {
   public:
    void request_stop();
    [[nodiscard]] bool stop_requested() const noexcept;
    void wait_until(std::chrono::steady_clock::time_point deadline) const;

   private:
    mutable std::mutex mutex_;
    mutable std::condition_variable changed_;
    bool stopped_{false};
};

class StopToken {
   public:
    StopToken();

    [[nodiscard]] bool stop_requested() const noexcept;
    void wait_until(std::chrono::steady_clock::time_point deadline) const;

   private:
    explicit StopToken(std::shared_ptr<CancellationState> state);

    std::shared_ptr<CancellationState> state_;
    friend class StopSource;
};

class StopSource {
   public:
    StopSource();

    void request_stop();
    [[nodiscard]] StopToken token() const;

   private:
    std::shared_ptr<CancellationState> state_;
};

struct TraceContext {
    std::string trace_id;
    std::string span_id;
    bool sampled{true};

    static TraceContext generate(bool sampled = true);
    static TraceContext from_traceparent(std::string_view header);
};

enum class ContextError {
    cancelled,
    deadline_exceeded,
};

class ContextException final : public std::runtime_error {
   public:
    explicit ContextException(ContextError error);

    [[nodiscard]] ContextError error() const noexcept;

   private:
    ContextError error_;
};

enum class WaitResult {
    completed,
    cancelled,
    deadline_exceeded,
};

class OperationContext {
   public:
    struct Options {
        std::string request_id;
        std::string correlation_id;
        std::optional<std::string> tenant_id;
        TraceContext trace;
        std::chrono::milliseconds timeout{10000};
        StopToken stop_token;
    };

    explicit OperationContext(Options options);

    static OperationContext create(
        std::chrono::milliseconds timeout = std::chrono::milliseconds{10000},
        StopToken stop_token = {});

    [[nodiscard]] const std::string& request_id() const noexcept;
    [[nodiscard]] const std::string& correlation_id() const noexcept;
    [[nodiscard]] const std::optional<std::string>& tenant_id() const noexcept;
    [[nodiscard]] const TraceContext& trace() const noexcept;
    [[nodiscard]] TraceContext& trace() noexcept;
    [[nodiscard]] std::chrono::steady_clock::time_point deadline() const noexcept;
    [[nodiscard]] std::chrono::milliseconds remaining() const noexcept;
    [[nodiscard]] StopToken stop_token() const;
    [[nodiscard]] const std::map<std::string, std::string>& metadata() const noexcept;

    void set_metadata(std::string key, std::string value);
    void set_tenant_identity(std::string tenant_id);
    void throw_if_cancelled() const;
    [[nodiscard]] WaitResult wait_for(std::chrono::milliseconds duration) const;

   private:
    std::string request_id_;
    std::string correlation_id_;
    std::optional<std::string> tenant_id_;
    TraceContext trace_;
    std::chrono::steady_clock::time_point deadline_;
    StopToken stop_token_;
    std::map<std::string, std::string> metadata_;
};

class JobContext {
   public:
    struct Options {
        std::string job_id;
        std::string correlation_id;
        std::optional<std::string> tenant_id;
        TraceContext trace;
        std::chrono::milliseconds timeout{30000};
        StopToken stop_token;
    };

    explicit JobContext(Options options);

    static JobContext create(std::string_view job_name,
                             std::chrono::milliseconds timeout = std::chrono::milliseconds{30000},
                             StopToken stop_token = {});

    [[nodiscard]] const std::string& job_id() const noexcept;
    [[nodiscard]] const OperationContext& operation() const noexcept;
    [[nodiscard]] OperationContext& operation() noexcept;

   private:
    OperationContext operation_;
};

[[nodiscard]] std::string generate_id();

}  // namespace jazebeh
