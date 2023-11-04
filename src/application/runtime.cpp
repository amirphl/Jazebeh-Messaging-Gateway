#include "application/runtime.hpp"

namespace jazebeh {

Runtime::InFlight::InFlight(Runtime& runtime) : runtime_{&runtime} {}

Runtime::InFlight::~InFlight() {
    if (runtime_ != nullptr) {
        runtime_->release_in_flight();
    }
}

Runtime::InFlight::InFlight(InFlight&& other) noexcept : runtime_{other.runtime_} {
    other.runtime_ = nullptr;
}

Runtime::InFlight& Runtime::InFlight::operator=(InFlight&& other) noexcept {
    if (this != &other) {
        if (runtime_ != nullptr) {
            runtime_->release_in_flight();
        }
        runtime_ = other.runtime_;
        other.runtime_ = nullptr;
    }
    return *this;
}

Runtime::Runtime(const std::size_t max_in_flight) : max_in_flight_{max_in_flight} {
    if (max_in_flight_ == 0) {
        throw std::invalid_argument("max_in_flight must be positive");
    }
}

Runtime::~Runtime() {
    request_stop();
    release_leases();
}

std::unique_ptr<Runtime::InFlight> Runtime::try_acquire() {
    std::lock_guard lock{mutex_};
    if (!accepting_ || in_flight_ >= max_in_flight_) {
        return nullptr;
    }
    ++in_flight_;
    return std::unique_ptr<InFlight>{new InFlight{*this}};
}

void Runtime::request_stop() {
    {
        std::lock_guard lock{mutex_};
        if (!accepting_) {
            return;
        }
        accepting_ = false;
    }
    stop_source_.request_stop();
}

bool Runtime::accepting() const noexcept {
    std::lock_guard lock{mutex_};
    return accepting_;
}

bool Runtime::stopping() const noexcept { return stop_source_.token().stop_requested(); }

std::size_t Runtime::in_flight() const noexcept {
    std::lock_guard lock{mutex_};
    return in_flight_;
}

StopToken Runtime::stop_token() const { return stop_source_.token(); }

bool Runtime::drain(const std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex_};
    return drained_.wait_for(lock, timeout, [this] { return in_flight_ == 0; });
}

void Runtime::add_lease(std::shared_ptr<ILease> lease) {
    if (!lease) {
        throw std::invalid_argument("lease cannot be null");
    }
    std::lock_guard lock{mutex_};
    leases_.push_back(std::move(lease));
}

void Runtime::release_leases() noexcept {
    std::vector<std::shared_ptr<ILease>> leases;
    {
        std::lock_guard lock{mutex_};
        leases.swap(leases_);
    }
    for (const auto& lease : leases) {
        lease->release();
    }
}

void Runtime::release_in_flight() noexcept {
    {
        std::lock_guard lock{mutex_};
        if (in_flight_ > 0) {
            --in_flight_;
        }
    }
    drained_.notify_all();
}

}  // namespace jazebeh
