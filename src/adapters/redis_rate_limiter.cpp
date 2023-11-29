#include "adapters/redis_rate_limiter.hpp"

#include <sw/redis++/redis++.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <stdexcept>

#include "application/service_error.hpp"
#include "domain/crypto.hpp"

namespace jazebeh {
namespace {

constexpr std::string_view token_bucket_script = R"lua(
local now_parts = redis.call('TIME')
local now = now_parts[1] * 1000 + math.floor(now_parts[2] / 1000)
local states = {}
local allowed = true
local maximum_retry = 0
local minimum_remaining = nil
for index, key in ipairs(KEYS) do
    local offset = (index - 1) * 4
    local rate = tonumber(ARGV[offset + 1])
    local burst = tonumber(ARGV[offset + 2])
    local cost = tonumber(ARGV[offset + 3])
    local ttl = tonumber(ARGV[offset + 4])
    local current = redis.call('HMGET', key, 'tokens', 'updated_at')
    local tokens = tonumber(current[1])
    local updated_at = tonumber(current[2])
    if tokens == nil or updated_at == nil then
        tokens = burst
        updated_at = now
    else
        tokens = math.min(burst, tokens + (now - updated_at) * rate / 1000)
    end
    local retry = 0
    if tokens >= cost then
        tokens = tokens - cost
    else
        allowed = false
        retry = math.max(1, math.ceil((cost - tokens) * 1000 / rate))
    end
    local remaining = math.floor(tokens)
    if minimum_remaining == nil or remaining < minimum_remaining then
        minimum_remaining = remaining
    end
    maximum_retry = math.max(maximum_retry, retry)
    states[index] = {tokens, now, ttl}
end
if allowed then
    for index, key in ipairs(KEYS) do
        redis.call('HSET', key, 'tokens', states[index][1], 'updated_at', states[index][2])
        redis.call('PEXPIRE', key, states[index][3])
    end
end
return {allowed and 1 or 0, minimum_remaining or 0, maximum_retry}
)lua";

constexpr std::string_view provider_window_script = R"lua(
local now_parts = redis.call('TIME')
local now = now_parts[1] * 1000 + math.floor(now_parts[2] / 1000)
for i, key in ipairs(KEYS) do
    redis.call('ZREMRANGEBYSCORE', key, '-inf', now - 1000)
    if redis.call('ZCARD', key) + tonumber(ARGV[i * 2]) > tonumber(ARGV[i * 2 - 1]) then
        return {0, 0, 1000}
    end
end
for i, key in ipairs(KEYS) do
    local count = tonumber(ARGV[i * 2])
    for j = 1, count do
        local sequence = redis.call('INCR', key .. ':sequence')
        redis.call('ZADD', key, now, tostring(sequence))
    end
    redis.call('PEXPIRE', key, 2000)
    redis.call('PEXPIRE', key .. ':sequence', 2000)
end
return {1, 0, 0}
)lua";

}  // namespace

struct RedisRateLimiter::Impl {
    explicit Impl(const config::Redis& config) {
        sw::redis::ConnectionOptions options;
        options.host = config.host;
        options.port = config.port;
        options.user = config.username;
        options.connect_timeout = std::chrono::milliseconds{config.command_timeout_ms};
        options.socket_timeout = std::chrono::milliseconds{config.command_timeout_ms};
        if (config.password.configured()) {
            options.password = config.password.value();
        }
        options.tls.enabled = config.tls;
        if (!config.ca_file.empty()) {
            options.tls.cacert = config.ca_file.string();
        }
        if (!config.client_cert_file.empty()) {
            options.tls.cert = config.client_cert_file.string();
        }
        if (!config.client_key_file.empty()) {
            options.tls.key = config.client_key_file.string();
        }
        sw::redis::ConnectionPoolOptions pool;
        pool.size = static_cast<std::size_t>(config.pool_size);
        pool.wait_timeout = std::chrono::milliseconds{config.command_timeout_ms};
        client = std::make_unique<sw::redis::Redis>(options, pool);
    }

    std::unique_ptr<sw::redis::Redis> client;
};

RedisRateLimiter::RedisRateLimiter(const config::Redis& redis_config,
                                   config::RateLimit limit_config, config::Candoo provider_config)
    : impl_{std::make_unique<Impl>(redis_config)},
      limit_config_{limit_config},
      provider_config_{std::move(provider_config)} {}

RedisRateLimiter::~RedisRateLimiter() = default;

RateLimitResult RedisRateLimiter::consume(const OperationContext& context,
                                          const std::vector<Bucket>& buckets) {
    context.throw_if_cancelled();
    std::vector<std::string> keys;
    std::vector<std::string> arguments;
    std::int64_t limit = 0;
    for (const auto& bucket : buckets) {
        if (bucket.rate <= 0 || bucket.burst <= 0 || bucket.cost <= 0 ||
            bucket.cost > bucket.burst) {
            throw ServiceError{503, "invalid_rate_limit",
                               "rate limit configuration cannot admit request"};
        }
        keys.push_back("jazebeh:rate:" + bucket.name);
        limit = limit == 0 ? bucket.burst : std::min<std::int64_t>(limit, bucket.burst);
        const auto ttl = std::max<std::int64_t>(
            1000,
            ((static_cast<std::int64_t>(bucket.burst) * 2000) + bucket.rate - 1) / bucket.rate);
        arguments.push_back(std::to_string(bucket.rate));
        arguments.push_back(std::to_string(bucket.burst));
        arguments.push_back(std::to_string(bucket.cost));
        arguments.push_back(std::to_string(ttl));
    }
    try {
        const auto result = impl_->client->eval<std::vector<long long>>(
            token_bucket_script, keys.begin(), keys.end(), arguments.begin(), arguments.end());
        if (result.size() != 3) {
            throw ServiceError{503, "rate_limiter_unavailable",
                               "rate limiter returned an invalid result"};
        }
        context.throw_if_cancelled();
        return RateLimitResult{
            .allowed = result[0] == 1,
            .remaining = static_cast<std::int64_t>(result[1]),
            .retry_after_seconds = (static_cast<std::int64_t>(result[2]) + 999) / 1000,
            .limit = limit};
    } catch (const ServiceError&) {
        throw;
    } catch (const std::exception&) {
        if (!limit_config_.fail_closed) {
            return RateLimitResult{.allowed = true, .remaining = 0, .retry_after_seconds = 0};
        }
        throw ServiceError{503, "rate_limiter_unavailable",
                           "Redis cannot safely enforce the required rate limit"};
    }
}

RateLimitResult RedisRateLimiter::consume_request(const OperationContext& context,
                                                  const AuthenticatedKey& key,
                                                  const std::string& client_ip, const int ip_rate,
                                                  const int ip_burst) {
    return consume(
        context,
        {{.name = "key:" + key.key_id,
          .rate = key.requests_per_second,
          .burst = key.burst,
          .cost = 1},
         {.name = "ip:" + sha256_hex(client_ip), .rate = ip_rate, .burst = ip_burst, .cost = 1}});
}

RateLimitResult RedisRateLimiter::consume_ip(const OperationContext& context,
                                             const std::string& client_ip, const int rate,
                                             const int burst) {
    return consume(
        context,
        {{.name = "ip:" + sha256_hex(client_ip), .rate = rate, .burst = burst, .cost = 1}});
}

RateLimitResult RedisRateLimiter::consume_key(const OperationContext& context,
                                              const AuthenticatedKey& key) {
    return consume(context, {{.name = "key:" + key.key_id,
                              .rate = key.requests_per_second,
                              .burst = key.burst,
                              .cost = 1}});
}

RateLimitResult RedisRateLimiter::consume_provider(const OperationContext& context,
                                                   const int message_count) {
    if (message_count <= 0 || message_count > provider_config_.max_messages_per_second) {
        throw ServiceError{422, "provider_batch_exceeds_limit",
                           "provider batch must fit the configured messages-per-second limit"};
    }
    return consume_provider_window(context, message_count,
                                   provider_config_.max_requests_per_second > 0);
}

RateLimitResult RedisRateLimiter::consume_provider_request(const OperationContext& context) {
    if (provider_config_.max_requests_per_second == 0) {
        return RateLimitResult{.allowed = true, .remaining = 0, .retry_after_seconds = 0};
    }
    return consume_provider_window(context, 0, true);
}

RateLimitResult RedisRateLimiter::consume_provider_window(const OperationContext& context,
                                                          const int message_count,
                                                          const bool request) {
    context.throw_if_cancelled();
    std::vector<std::string> keys;
    std::vector<std::string> arguments;
    if (message_count > 0) {
        keys.emplace_back("jazebeh:provider-window:messages");
        arguments.push_back(std::to_string(provider_config_.max_messages_per_second));
        arguments.push_back(std::to_string(message_count));
    }
    if (request) {
        keys.emplace_back("jazebeh:provider-window:requests");
        arguments.push_back(std::to_string(provider_config_.max_requests_per_second));
        arguments.emplace_back("1");
    }
    try {
        const auto result = impl_->client->eval<std::vector<long long>>(
            provider_window_script, keys.begin(), keys.end(), arguments.begin(), arguments.end());
        if (result.size() != 3) {
            throw ServiceError{503, "rate_limiter_unavailable",
                               "rate limiter returned an invalid result"};
        }
        context.throw_if_cancelled();
        return {.allowed = result[0] == 1,
                .remaining = 0,
                .retry_after_seconds = result[2] > 0 ? 1 : 0};
    } catch (const ServiceError&) {
        throw;
    } catch (const std::exception&) {
        throw ServiceError{503, "rate_limiter_unavailable",
                           "Redis cannot safely enforce the required provider rate limit"};
    }
}

}  // namespace jazebeh
