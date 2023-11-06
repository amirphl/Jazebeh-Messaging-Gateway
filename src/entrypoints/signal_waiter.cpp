#include "entrypoints/signal_waiter.hpp"

#include <stdexcept>

namespace jazebeh {

SignalWaiter::SignalWaiter() {
    sigemptyset(&signals_);
    sigaddset(&signals_, SIGINT);
    sigaddset(&signals_, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &signals_, nullptr) != 0) {
        throw std::runtime_error{"cannot configure process signal mask"};
    }
}

SignalWaiter::~SignalWaiter() {
    close();
    sigprocmask(SIG_UNBLOCK, &signals_, nullptr);
}

void SignalWaiter::start(std::function<void(int)> callback) {
    worker_ = std::jthread{[this, callback = std::move(callback)] {
        while (running_.load()) {
            timespec timeout{.tv_sec = 0, .tv_nsec = 100000000};
            siginfo_t information{};
            const auto result = sigtimedwait(&signals_, &information, &timeout);
            if (result > 0) {
                callback(result);
                return;
            }
            if (result < 0 && errno != EAGAIN && errno != EINTR) {
                return;
            }
        }
    }};
}

void SignalWaiter::close() noexcept {
    running_.store(false);
    if (worker_.joinable()) {
        worker_.join();
    }
}

}  // namespace jazebeh
