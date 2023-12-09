#include "adapters/dependency_checks.hpp"

#include <librdkafka/rdkafka.h>
#include <sw/redis++/redis++.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "adapters/postgresql.hpp"

namespace jazebeh {
namespace {

int timeout_ms(const OperationContext& context, const std::int64_t configured) {
    const auto remaining = std::min<std::int64_t>(context.remaining().count(), configured);
    return static_cast<int>(std::clamp<std::int64_t>(remaining, 1, 30000));
}

DependencyStatus unavailable(std::string name) {
    return DependencyStatus{.name = std::move(name),
                            .healthy = false,
                            .detail = "connection failed",
                            .checked_at = std::chrono::system_clock::now()};
}

DependencyStatus available(std::string name, std::string detail) {
    return DependencyStatus{.name = std::move(name),
                            .healthy = true,
                            .detail = std::move(detail),
                            .checked_at = std::chrono::system_clock::now()};
}

DependencyStatus status(std::string name, const bool healthy, std::string detail) {
    return DependencyStatus{.name = std::move(name),
                            .healthy = healthy,
                            .detail = std::move(detail),
                            .checked_at = std::chrono::system_clock::now()};
}

void kafka_set(rd_kafka_conf_t* config, const char* key, const std::string& value) {
    char error[256]{};
    if (rd_kafka_conf_set(config, key, value.c_str(), error, sizeof(error)) != RD_KAFKA_CONF_OK) {
        throw std::runtime_error{"invalid Kafka client configuration"};
    }
}

void ignore_kafka_log(const rd_kafka_t*, int, const char*, const char*) {}

}  // namespace

PostgreSQLCheck::PostgreSQLCheck(const Database& database) : database_{database} {}

std::string_view PostgreSQLCheck::name() const noexcept { return "postgresql"; }

DependencyStatus PostgreSQLCheck::check(const OperationContext& context) noexcept {
    try {
        context.throw_if_cancelled();
        if (!database_.available()) {
            return unavailable(std::string{name()});
        }
        static_cast<void>(database_.execute(context, "SELECT 1"));
        context.throw_if_cancelled();
        return available(std::string{name()}, "connected");
    } catch (const std::exception&) {
        return unavailable(std::string{name()});
    }
}

KafkaCheck::KafkaCheck(config::Kafka config) : config_{std::move(config)} {}

std::string_view KafkaCheck::name() const noexcept { return "kafka"; }

DependencyStatus KafkaCheck::check(const OperationContext& context) noexcept {
    try {
        context.throw_if_cancelled();
        using ConfigPtr = std::unique_ptr<rd_kafka_conf_t, decltype(&rd_kafka_conf_destroy)>;
        ConfigPtr config{rd_kafka_conf_new(), &rd_kafka_conf_destroy};
        if (!config) {
            return unavailable(std::string{name()});
        }
        kafka_set(config.get(), "bootstrap.servers", config_.brokers);
        kafka_set(config.get(), "security.protocol", config_.security_protocol);
        kafka_set(config.get(), "socket.timeout.ms",
                  std::to_string(timeout_ms(context, config_.connect_timeout_ms)));
        kafka_set(config.get(), "log_level", "0");
        kafka_set(config.get(), "allow.auto.create.topics", "false");
        rd_kafka_conf_set_log_cb(config.get(), ignore_kafka_log);
        if (!config_.username.empty()) {
            kafka_set(config.get(), "sasl.mechanism", config_.sasl_mechanism);
            kafka_set(config.get(), "sasl.username", config_.username);
        }
        if (config_.password.configured()) {
            kafka_set(config.get(), "sasl.password", config_.password.value());
        }
        if (!config_.ca_file.empty()) {
            kafka_set(config.get(), "ssl.ca.location", config_.ca_file.string());
        }

        char error[256]{};
        using ClientPtr = std::unique_ptr<rd_kafka_t, decltype(&rd_kafka_destroy)>;
        ClientPtr client{rd_kafka_new(RD_KAFKA_PRODUCER, config.get(), error, sizeof(error)),
                         &rd_kafka_destroy};
        if (!client) {
            return unavailable(std::string{name()});
        }
        auto* transferred_config = config.release();
        static_cast<void>(transferred_config);

        const rd_kafka_metadata_t* metadata = nullptr;
        const auto result = rd_kafka_metadata(client.get(), 1, nullptr, &metadata,
                                              timeout_ms(context, config_.connect_timeout_ms));
        if (result != RD_KAFKA_RESP_ERR_NO_ERROR || metadata == nullptr ||
            metadata->broker_cnt <= 0) {
            if (metadata != nullptr) {
                rd_kafka_metadata_destroy(metadata);
            }
            return unavailable(std::string{name()});
        }
        std::set<std::string> required{"jazebeh.message.submit", "jazebeh.message.status.changed",
                                       "jazebeh.integration.dead-letter"};
        for (int index = 0; index < metadata->topic_cnt; ++index) {
            const auto& topic = metadata->topics[index];
            if (topic.err == RD_KAFKA_RESP_ERR_NO_ERROR && topic.partition_cnt > 0) {
                required.erase(topic.topic);
            }
        }
        rd_kafka_metadata_destroy(metadata);
        if (!required.empty()) {
            return unavailable(std::string{name()});
        }
        context.throw_if_cancelled();
        return available(std::string{name()}, "metadata available");
    } catch (const std::exception&) {
        return unavailable(std::string{name()});
    }
}

RedisCheck::RedisCheck(config::Redis config) : config_{std::move(config)} {}

std::string_view RedisCheck::name() const noexcept { return "redis"; }

DependencyStatus RedisCheck::check(const OperationContext& context) noexcept {
    try {
        context.throw_if_cancelled();
        sw::redis::ConnectionOptions options;
        options.host = config_.host;
        options.port = config_.port;
        options.user = config_.username;
        options.connect_timeout = std::chrono::milliseconds{timeout_ms(context, 3000)};
        options.socket_timeout =
            std::chrono::milliseconds{timeout_ms(context, config_.command_timeout_ms)};
        if (config_.password.configured()) {
            options.password = config_.password.value();
        }
        options.tls.enabled = config_.tls;
        if (!config_.ca_file.empty()) {
            options.tls.cacert = config_.ca_file.string();
        }
        if (!config_.client_cert_file.empty()) {
            options.tls.cert = config_.client_cert_file.string();
        }
        if (!config_.client_key_file.empty()) {
            options.tls.key = config_.client_key_file.string();
        }
        sw::redis::Redis redis{options};
        const auto response = redis.ping();
        if (response != "PONG") {
            return unavailable(std::string{name()});
        }
        context.throw_if_cancelled();
        return available(std::string{name()}, "PONG");
    } catch (const std::exception&) {
        return unavailable(std::string{name()});
    }
}

AdmissionCheck::AdmissionCheck(const Database& database, config::Admission config)
    : database_{database}, config_{std::move(config)} {}

std::string_view AdmissionCheck::name() const noexcept { return "admission"; }

DependencyStatus AdmissionCheck::check(const OperationContext& context) noexcept {
    try {
        context.throw_if_cancelled();
        const auto pending = database_.execute(
            context,
            "SELECT count(*)::bigint AS count, coalesce(floor(extract(epoch FROM "
            "clock_timestamp() - min(accepted_at)))::bigint, 0) AS oldest_age_seconds "
            "FROM messaging.messages WHERE status IN ('accepted','queued','submitting')");
        if (pending[0]["count"].as<std::int64_t>() >= config_.max_pending_messages) {
            return status("admission", false, "max_pending_messages");
        }
        if (pending[0]["oldest_age_seconds"].as<std::int64_t>() >=
            config_.max_pending_age_seconds) {
            return status("admission", false, "max_pending_age_seconds");
        }
        const auto backlog = database_.execute(
            context, "SELECT count(*)::bigint FROM integration.outbox WHERE published_at IS NULL");
        if (backlog[0][0].as<std::int64_t>() >= config_.max_outbox_backlog) {
            return status("admission", false, "max_outbox_backlog");
        }
        context.throw_if_cancelled();
        return status("admission", true, "accepting");
    } catch (const std::exception&) {
        return status("admission", false, "unavailable");
    }
}

std::vector<std::unique_ptr<IDependencyCheck>> make_dependency_checks(const config::Config& config,
                                                                      const Database& database) {
    std::vector<std::unique_ptr<IDependencyCheck>> checks;
    checks.push_back(std::make_unique<PostgreSQLCheck>(database));
    checks.push_back(std::make_unique<KafkaCheck>(config.kafka));
    checks.push_back(std::make_unique<RedisCheck>(config.redis));
    checks.push_back(std::make_unique<AdmissionCheck>(database, config.admission));
    return checks;
}

}  // namespace jazebeh
