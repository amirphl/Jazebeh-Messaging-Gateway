#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "domain/context.hpp"

namespace jazebeh {

struct ProviderMessage {
    std::string message_id;
    std::string accepted_at;
    std::int64_t customer_id{0};
    std::string sender_number;
    std::string recipient;
    std::string body;
    int message_type{0};
    int provider_retry_count{0};
    int validity_period_seconds{0};
};

enum class ProviderOutcome {
    accepted,
    rejected,
    retryable_failure,
    ambiguous,
};

struct ProviderSubmission {
    std::string message_id;
    ProviderOutcome outcome{ProviderOutcome::ambiguous};
    std::optional<std::int64_t> provider_message_id;
    int http_status{0};
    std::string provider_code;
};

struct ProviderStatus {
    std::int64_t customer_id{0};
    std::optional<std::int64_t> provider_message_id;
    std::string raw_status;
    int raw_code{-999};
    std::string provider_observed_at;
};

struct InboundMessage {
    std::int64_t provider_message_id{0};
    std::string service_number;
    std::string from_number;
    std::string body;
    std::string received_at;
};

struct InboundPage {
    std::vector<InboundMessage> items;
    int current_page{0};
    int total_pages{0};
};

class ISmsSubmissionProvider {
   public:
    virtual ~ISmsSubmissionProvider() = default;
    [[nodiscard]] virtual std::vector<ProviderSubmission> submit(
        const OperationContext& context, const std::vector<ProviderMessage>& messages) = 0;
};

class IDeliveryStatusProvider {
   public:
    virtual ~IDeliveryStatusProvider() = default;
    [[nodiscard]] virtual std::vector<ProviderStatus> status_by_customer(
        const OperationContext& context, const std::vector<std::int64_t>& customer_ids,
        const std::optional<std::string>& archive_date = std::nullopt) = 0;
    [[nodiscard]] virtual std::vector<ProviderStatus> status_by_message(
        const OperationContext& context, const std::vector<std::int64_t>& message_ids,
        const std::optional<std::string>& archive_date = std::nullopt) = 0;
};

class IInboundProvider {
   public:
    virtual ~IInboundProvider() = default;
    [[nodiscard]] virtual InboundPage inbound(const OperationContext& context, int page, int size,
                                              std::int64_t from_id) = 0;
};

class IProviderBalance {
   public:
    virtual ~IProviderBalance() = default;
    [[nodiscard]] virtual std::string balance(const OperationContext& context) = 0;
};

}  // namespace jazebeh
