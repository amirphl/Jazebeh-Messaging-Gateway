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
    worker_ = std::thread{[this, callback = std::move(callback)] {
        while (running_.load()) {
            int signal = 0;
            if (sigwait(&signals_, &signal) != 0) {
                return;
            }
            if (!running_.load()) {
                return;
            }
            callback(signal);
            return;
        }
    }};
}

void SignalWaiter::close() noexcept {
    running_.store(false);
    if (worker_.joinable()) {
        // SIGTERM is blocked in this thread and consumed only by sigwait.
        // NOLINTNEXTLINE(bugprone-bad-signal-to-kill-thread,cert-pos44-c)
        static_cast<void>(pthread_kill(worker_.native_handle(), SIGTERM));
        worker_.join();
    }
}

}  // namespace jazebeh
