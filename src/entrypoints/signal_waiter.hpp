#pragma once

#include <atomic>
#include <csignal>
#include <functional>
#include <thread>

namespace jazebeh {

class SignalWaiter {
   public:
    SignalWaiter();
    ~SignalWaiter();
    SignalWaiter(const SignalWaiter&) = delete;
    SignalWaiter& operator=(const SignalWaiter&) = delete;

    void start(std::function<void(int)> callback);
    void close() noexcept;

   private:
    sigset_t signals_;
    std::atomic<bool> running_{true};
    std::jthread worker_;
};

}  // namespace jazebeh
