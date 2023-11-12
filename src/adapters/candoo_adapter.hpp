#pragma once

#include <memory>

#include "adapters/redis_rate_limiter.hpp"
#include "application/retry_policy.hpp"
#include "ports/provider.hpp"

namespace jazebeh {

class CandooAdapter final : public ISmsSubmissionProvider,
                            public IDeliveryStatusProvider,
                            public IInboundProvider,
                            public IProviderBalance {
   public:
    CandooAdapter(config::Candoo config, RedisRateLimiter& rate_limiter);
    ~CandooAdapter() override;
    CandooAdapter(const CandooAdapter&) = delete;
    CandooAdapter& operator=(const CandooAdapter&) = delete;

    [[nodiscard]] std::vector<ProviderSubmission> submit(
        const OperationContext& context, const std::vector<ProviderMessage>& messages) override;
    [[nodiscard]] std::vector<ProviderStatus> status_by_customer(
        const OperationContext& context, const std::vector<std::int64_t>& customer_ids,
        const std::optional<std::string>& archive_date = std::nullopt) override;
    [[nodiscard]] std::vector<ProviderStatus> status_by_message(
        const OperationContext& context, const std::vector<std::int64_t>& message_ids,
        const std::optional<std::string>& archive_date = std::nullopt) override;
    [[nodiscard]] InboundPage inbound(const OperationContext& context, int page, int size,
                                      std::int64_t from_id) override;
    [[nodiscard]] std::string balance(const OperationContext& context) override;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jazebeh
