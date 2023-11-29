#pragma once

#include <memory>
#include <string>
#include <vector>

#include "application/config.hpp"
#include "application/identity_service.hpp"
#include "domain/context.hpp"

namespace jazebeh {

struct RateLimitResult {
    bool allowed{false};
    std::int64_t remaining{0};
    std::int64_t retry_after_seconds{0};
    std::int64_t limit{0};
};

class RedisRateLimiter {
   public:
    RedisRateLimiter(const config::Redis& redis_config, config::RateLimit limit_config,
                     config::Candoo provider_config);
    ~RedisRateLimiter();
    RedisRateLimiter(const RedisRateLimiter&) = delete;
    RedisRateLimiter& operator=(const RedisRateLimiter&) = delete;

    [[nodiscard]] RateLimitResult consume_request(const OperationContext& context,
                                                  const AuthenticatedKey& key,
                                                  const std::string& client_ip, int ip_rate,
                                                  int ip_burst);
    [[nodiscard]] RateLimitResult consume_ip(const OperationContext& context,
                                             const std::string& client_ip, int rate, int burst);
    [[nodiscard]] RateLimitResult consume_key(const OperationContext& context,
                                              const AuthenticatedKey& key);
    [[nodiscard]] RateLimitResult consume_provider(const OperationContext& context,
                                                   int message_count);
    [[nodiscard]] RateLimitResult consume_provider_request(const OperationContext& context);

   private:
    struct Bucket {
        std::string name;
        int rate;
        int burst;
        int cost;
    };
    [[nodiscard]] RateLimitResult consume(const OperationContext& context,
                                          const std::vector<Bucket>& buckets);
    [[nodiscard]] RateLimitResult consume_provider_window(const OperationContext& context,
                                                          int message_count, bool request);

    struct Impl;
    std::unique_ptr<Impl> impl_;
    config::RateLimit limit_config_;
    config::Candoo provider_config_;
};

}  // namespace jazebeh
