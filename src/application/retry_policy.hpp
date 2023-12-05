#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>

namespace jazebeh {

class RetryPolicy {
   public:
    using Jitter = std::function<double()>;

    RetryPolicy(std::chrono::milliseconds base, std::chrono::milliseconds maximum,
                Jitter jitter = {});
    [[nodiscard]] std::chrono::milliseconds delay(int attempt) const;

   private:
    std::chrono::milliseconds base_;
    std::chrono::milliseconds maximum_;
    Jitter jitter_;
};

enum class CircuitState {
    closed,
    open,
    half_open,
};

class CircuitBreaker {
   public:
    CircuitBreaker(int failure_threshold, std::chrono::milliseconds open_duration);

    [[nodiscard]] bool allow_request();
    void record_success();
    void record_failure();
    [[nodiscard]] bool open() const;
    [[nodiscard]] CircuitState state() const;

   private:
    int failure_threshold_;
    std::chrono::milliseconds open_duration_;
    mutable std::mutex mutex_;
    int failures_{0};
    CircuitState state_{CircuitState::closed};
    std::chrono::steady_clock::time_point opened_at_;
};

}  // namespace jazebeh
