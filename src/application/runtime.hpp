#pragma once

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <vector>

#include "domain/context.hpp"
#include "ports/dependency_check.hpp"

namespace jazebeh {

class Runtime {
   public:
    class InFlight {
       public:
        ~InFlight();
        InFlight(InFlight&&) noexcept;
        InFlight& operator=(InFlight&&) noexcept;
        InFlight(const InFlight&) = delete;
        InFlight& operator=(const InFlight&) = delete;

       private:
        explicit InFlight(Runtime& runtime);
        Runtime* runtime_;
        friend class Runtime;
    };

    explicit Runtime(std::size_t max_in_flight);
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    [[nodiscard]] std::unique_ptr<InFlight> try_acquire();
    void request_stop();
    [[nodiscard]] bool accepting() const noexcept;
    [[nodiscard]] bool stopping() const noexcept;
    [[nodiscard]] std::size_t in_flight() const noexcept;
    [[nodiscard]] StopToken stop_token() const;
    [[nodiscard]] bool drain(std::chrono::milliseconds timeout);

    void add_lease(std::shared_ptr<ILease> lease);
    void release_leases() noexcept;

   private:
    void release_in_flight() noexcept;

    std::size_t max_in_flight_;
    StopSource stop_source_;
    mutable std::mutex mutex_;
    std::condition_variable drained_;
    bool accepting_{true};
    std::size_t in_flight_{0};
    std::vector<std::shared_ptr<ILease>> leases_;
};

}  // namespace jazebeh
