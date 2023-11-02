#pragma once

#include <chrono>
#include <string>

#include "domain/context.hpp"

namespace jazebeh {

struct DependencyStatus {
    std::string name;
    bool healthy{false};
    std::string detail{"not checked"};
    std::chrono::system_clock::time_point checked_at{};
};

class IDependencyCheck {
   public:
    virtual ~IDependencyCheck() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    [[nodiscard]] virtual DependencyStatus check(const OperationContext& context) noexcept = 0;
};

class ILease {
   public:
    virtual ~ILease() = default;
    virtual void release() noexcept = 0;
};

}  // namespace jazebeh
