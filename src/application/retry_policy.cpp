#include "application/retry_policy.hpp"

#include <algorithm>
#include <random>
#include <stdexcept>

namespace jazebeh {

RetryPolicy::RetryPolicy(const std::chrono::milliseconds base,
                         const std::chrono::milliseconds maximum, Jitter jitter)
    : base_{base}, maximum_{maximum}, jitter_{std::move(jitter)} {
    if (base_.count() <= 0 || maximum_.count() < base_.count()) {
        throw std::invalid_argument{"retry delays are invalid"};
    }
    if (!jitter_) {
        jitter_ = [] {
            static thread_local std::random_device random;
            return std::uniform_real_distribution<double>{0.0, 1.0}(random);
        };
    }
}

std::chrono::milliseconds RetryPolicy::delay(const int attempt) const {
    if (attempt <= 0) {
        throw std::invalid_argument{"retry attempt must be positive"};
    }
    auto ceiling = base_.count();
    for (int step = 1; step < attempt && ceiling < maximum_.count(); ++step) {
        ceiling = ceiling > maximum_.count() / 2 ? maximum_.count()
                                                 : std::min(maximum_.count(), ceiling * 2);
    }
    const auto random = std::clamp(jitter_(), 0.0, 1.0);
    return std::chrono::milliseconds{
        static_cast<std::int64_t>(random * static_cast<double>(ceiling))};
}

CircuitBreaker::CircuitBreaker(const int failure_threshold,
                               const std::chrono::milliseconds open_duration)
    : failure_threshold_{failure_threshold}, open_duration_{open_duration} {
    if (failure_threshold_ <= 0 || open_duration_.count() <= 0) {
        throw std::invalid_argument{"circuit breaker settings are invalid"};
    }
}

bool CircuitBreaker::allow_request() {
    const std::lock_guard lock{mutex_};
    if (state_ == CircuitState::closed) {
        return true;
    }
    if (state_ == CircuitState::half_open ||
        std::chrono::steady_clock::now() - opened_at_ < open_duration_) {
        return false;
    }
    state_ = CircuitState::half_open;
    return true;
}

void CircuitBreaker::record_success() {
    const std::lock_guard lock{mutex_};
    failures_ = 0;
    state_ = CircuitState::closed;
}

void CircuitBreaker::record_failure() {
    const std::lock_guard lock{mutex_};
    if (state_ == CircuitState::half_open) {
        failures_ = failure_threshold_;
    } else if (failures_ < failure_threshold_) {
        ++failures_;
    }
    if (failures_ >= failure_threshold_) {
        state_ = CircuitState::open;
        opened_at_ = std::chrono::steady_clock::now();
    }
}

bool CircuitBreaker::open() const {
    const std::lock_guard lock{mutex_};
    return state_ != CircuitState::closed;
}

CircuitState CircuitBreaker::state() const {
    const std::lock_guard lock{mutex_};
    return state_;
}

}  // namespace jazebeh
