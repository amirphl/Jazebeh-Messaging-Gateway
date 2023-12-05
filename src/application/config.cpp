#include "application/config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <nlohmann/json.hpp>
#include <regex>
#include <set>
#include <sstream>
#include <string_view>
#include <toml++/toml.hpp>
#include <vector>

namespace jazebeh::config {
namespace {

constexpr std::string_view override_prefix{"JAZEBEH__"};

void read_string(const toml::table& table, const std::string_view key, std::string& destination) {
    const auto node = table[key];
    if (!node) {
        return;
    }
    if (const auto value = node.value<std::string>()) {
        destination = *value;
        return;
    }
    throw Error{"configuration key '" + std::string{key} + "' must be a string"};
}

void read_path(const toml::table& table, const std::string_view key,
               std::filesystem::path& destination) {
    std::string value = destination.string();
    read_string(table, key, value);
    destination = value;
}

void read_bool(const toml::table& table, const std::string_view key, bool& destination) {
    const auto node = table[key];
    if (!node) {
        return;
    }
    if (const auto value = node.value<bool>()) {
        destination = *value;
        return;
    }
    throw Error{"configuration key '" + std::string{key} + "' must be a boolean"};
}

void read_integer(const toml::table& table, const std::string_view key, std::int64_t& destination) {
    const auto node = table[key];
    if (!node) {
        return;
    }
    if (const auto value = node.value<std::int64_t>()) {
        destination = *value;
        return;
    }
    throw Error{"configuration key '" + std::string{key} + "' must be an integer"};
}

void read_port(const toml::table& table, const std::string_view key, std::uint16_t& destination) {
    std::int64_t value = destination;
    read_integer(table, key, value);
    if (value < 1 || value > 65535) {
        throw Error{"configuration key '" + std::string{key} + "' must be between 1 and 65535"};
    }
    destination = static_cast<std::uint16_t>(value);
}

void read_double(const toml::table& table, const std::string_view key, double& destination) {
    const auto node = table[key];
    if (!node) {
        return;
    }
    if (const auto value = node.value<double>()) {
        destination = *value;
        return;
    }
    if (const auto value = node.value<std::int64_t>()) {
        destination = static_cast<double>(*value);
        return;
    }
    throw Error{"configuration key '" + std::string{key} + "' must be numeric"};
}

std::int64_t parse_integer(const std::string& key, const std::string& value) {
    std::int64_t result{};
    const auto* begin = value.data();
    const auto* end = begin + value.size();
    const auto [position, error] = std::from_chars(begin, end, result);
    if (error != std::errc{} || position != end) {
        throw Error{"environment override '" + key + "' must be an integer"};
    }
    return result;
}

bool parse_bool(const std::string& key, const std::string& value) {
    if (value == "true") {
        return true;
    }
    if (value == "false") {
        return false;
    }
    throw Error{"environment override '" + key + "' must be true or false"};
}

std::string lowercase(std::string value) {
    std::ranges::transform(value, value.begin(), [](const unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

std::vector<std::string> split_path(const std::string& value) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start < value.size()) {
        const auto end = value.find("__", start);
        parts.push_back(lowercase(value.substr(start, end - start)));
        if (end == std::string::npos) {
            break;
        }
        start = end + 2;
    }
    if (std::ranges::any_of(parts, [](const std::string& part) { return part.empty(); })) {
        throw Error{"invalid environment override path '" + value + "'"};
    }
    return parts;
}

void apply_override(toml::table& root, const std::string& name, const std::string& value) {
    const auto parts = split_path(name.substr(override_prefix.size()));
    if (parts.size() < 2) {
        throw Error{"unsupported environment override '" + name + "'"};
    }

    toml::table* table = &root;
    for (std::size_t index = 0; index + 1 < parts.size(); ++index) {
        const auto iterator = table->find(parts[index]);
        if (iterator == table->end() || !iterator->second.is_table()) {
            throw Error{"unknown environment override '" + name + "'"};
        }
        table = iterator->second.as_table();
    }

    const auto& key = parts.back();
    const auto iterator = table->find(key);
    if (iterator == table->end()) {
        throw Error{"unknown environment override '" + name + "'"};
    }

    if (iterator->second.is_string()) {
        table->insert_or_assign(key, toml::value<std::string>{value});
    } else if (iterator->second.is_integer()) {
        table->insert_or_assign(key, toml::value<std::int64_t>{parse_integer(name, value)});
    } else if (iterator->second.is_boolean()) {
        table->insert_or_assign(key, toml::value<bool>{parse_bool(name, value)});
    } else if (iterator->second.is_floating_point()) {
        std::size_t consumed = 0;
        double parsed{};
        try {
            parsed = std::stod(value, &consumed);
        } catch (const std::exception&) {
            throw Error{"environment override '" + name + "' must be numeric"};
        }
        if (consumed != value.size()) {
            throw Error{"environment override '" + name + "' must be numeric"};
        }
        table->insert_or_assign(key, toml::value<double>{parsed});
    } else {
        throw Error{"environment override '" + name + "' must target a scalar value"};
    }
}

void validate_known_keys(const toml::table& root) {
    static const std::map<std::string_view, std::set<std::string_view>> allowed{
        {"app", {"name", "environment", "public_base_url", "timezone", "log_level"}},
        {"http",
         {"bind_address", "port", "max_body_bytes", "request_timeout_ms", "shutdown_grace_ms",
          "max_in_flight", "health_check_interval_ms", "trusted_proxies",
          "default_ip_requests_per_second", "default_ip_burst", "openapi_path"}},
        {"database",
         {"host", "port", "database", "username", "password_file", "sslmode", "root_ca_file",
          "client_cert_file", "client_key_file", "total_pool_budget", "deployment_slots",
          "api_pool_size", "worker_pool_size", "connect_timeout_ms", "statement_timeout_ms",
          "lock_timeout_ms", "migrations_path"}},
        {"kafka",
         {"brokers", "security_protocol", "sasl_mechanism", "username_file", "password_file",
          "ca_file", "connect_timeout_ms", "consumer_group_prefix", "producer_enable_idempotence",
          "producer_acks", "auto_create_topics", "initial_offset"}},
        {"redis",
         {"host", "port", "username", "password_file", "tls", "ca_file", "client_cert_file",
          "client_key_file", "pool_size", "command_timeout_ms", "maxmemory_policy"}},
        {"rate_limit", {"fail_closed"}},
        {"candoo",
         {"enabled", "base_url", "api_key_file", "max_messages_per_second",
          "max_requests_per_second", "max_in_flight_requests", "max_batch_size",
          "status_batch_size", "batch_flush_ms", "first_status_poll_minutes",
          "status_poll_interval_seconds", "verification_minutes", "connect_timeout_ms",
          "request_timeout_ms", "max_http_retries", "retry_base_ms", "retry_max_ms",
          "reconciliation_delay_ms", "reconciliation_max_age_hours"}},
        {"messaging", {"max_public_batch_size"}},
        {"finance", {"currency", "refund_min_age_hours", "refund_schedule", "refund_timezone"}},
        {"reporting", {"default_page_size", "max_page_size", "max_report_range_days"}},
        {"retention",
         {"hot_message_months", "archive_enabled", "archive_safety_days", "keep_reporting_rollups",
          "archive_root"}},
        {"observability",
         {"enabled", "otlp_endpoint", "sentry_dsn_file", "metrics_bind_address", "metrics_port",
          "trace_sample_ratio", "export_timeout_ms"}},
        {"admission",
         {"max_pending_messages", "max_pending_age_seconds", "max_outbox_backlog",
          "min_postgres_free_disk_gb", "max_db_pool_wait_ms"}},
    };
    for (const auto& [section_name, section_value] : root) {
        const auto section = allowed.find(section_name.str());
        if (section == allowed.end()) {
            throw Error{"unknown configuration section '" + std::string{section_name.str()} + "'"};
        }
        if (!section_value.is_table()) {
            continue;
        }
        for (const auto& [key, value] : *section_value.as_table()) {
            static_cast<void>(value);
            if (!section->second.contains(key.str())) {
                throw Error{"unknown configuration key '" + std::string{section_name.str()} + "." +
                            std::string{key.str()} + "'"};
            }
        }
    }
}

const toml::table& section(const toml::table& root, const std::string_view name) {
    const auto node = root[name];
    if (!node) {
        static const toml::table empty;
        return empty;
    }
    if (!node.is_table()) {
        throw Error{"configuration section '" + std::string{name} + "' must be a table"};
    }
    return *node.as_table();
}

Secret load_secret(const std::filesystem::path& path) {
    if (path.empty()) {
        return Secret{};
    }
    std::ifstream stream{path, std::ios::binary};
    if (!stream) {
        throw Error{"cannot read secret file '" + path.string() + "'"};
    }
    std::ostringstream contents;
    contents << stream.rdbuf();
    std::string value = contents.str();
    if (value.size() > 4096) {
        throw Error{"secret file '" + path.string() + "' exceeds 4096 bytes"};
    }
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) {
        value.pop_back();
    }
    if (value.empty()) {
        throw Error{"secret file '" + path.string() + "' is empty"};
    }
    return Secret{value};
}

void require(const bool condition, const std::string& message) {
    if (!condition) {
        throw Error{message};
    }
}

void validate_url(const std::string& value, const std::string& field, const bool require_tls) {
    const auto separator = value.find("://");
    require(separator != std::string::npos, field + " must be an absolute HTTP(S) URL");
    const auto scheme = value.substr(0, separator);
    require(scheme == "http" || scheme == "https", field + " must use HTTP or HTTPS");
    if (require_tls) {
        require(scheme == "https", field + " must use HTTPS in production");
    }
    const auto authority_end = value.find_first_of("/?#", separator + 3);
    const auto authority = value.substr(separator + 3, authority_end - separator - 3);
    require(!authority.empty() && !authority.contains('@'),
            field + " must have a host and no user information");
    require(std::ranges::none_of(
                value, [](const unsigned char character) { return std::isspace(character) != 0; }),
            field + " cannot contain whitespace");
}

void validate_positive(const std::int64_t value, const std::string& field) {
    require(value > 0, field + " must be positive");
}

void validate_refund_schedule(const std::string& schedule) {
    std::stringstream input{schedule};
    std::vector<std::string> fields;
    std::string field;
    while (input >> field) {
        fields.push_back(field);
    }
    require(fields.size() == 5 && fields[2] == "*" && fields[3] == "*" && fields[4] == "*",
            "finance.refund_schedule must contain minute, hour, and three wildcards");
    const auto valid_field = [](const std::string& value, const int minimum, const int maximum) {
        if (value == "*") {
            return true;
        }
        int parsed = 0;
        const auto* const begin = value.data();
        const auto* const end = value.data() + value.size();
        const auto [position, error] = std::from_chars(begin, end, parsed);
        return error == std::errc{} && position == end && parsed >= minimum && parsed <= maximum;
    };
    require(valid_field(fields[0], 0, 59) && valid_field(fields[1], 0, 23),
            "finance.refund_schedule minute or hour is invalid");
}

std::string_view environment_name(const Environment environment) {
    return environment == Environment::production ? "production" : "development";
}

}  // namespace

Secret::Secret(std::string value) : value_{std::move(value)} {
    if (value_.empty()) {
        throw Error{"secret value cannot be empty"};
    }
}

bool Secret::configured() const noexcept { return !value_.empty(); }

const std::string& Secret::value() const noexcept { return value_; }

Config load(const std::filesystem::path& path, const EnvironmentOverrides& overrides) {
    toml::table root;
    try {
        root = toml::parse_file(path.string());
    } catch (const toml::parse_error& error) {
        throw Error{"cannot parse configuration '" + path.string() +
                    "': " + std::string{error.description()}};
    }

    for (const auto& [name, value] : overrides) {
        if (name.starts_with(override_prefix) && name != "JAZEBEH__ROLE" &&
            name != "JAZEBEH__CONFIG") {
            apply_override(root, name, value);
        }
    }
    validate_known_keys(root);

    Config config;
    const auto& app = section(root, "app");
    read_string(app, "name", config.app.name);
    read_string(app, "public_base_url", config.app.public_base_url);
    read_string(app, "timezone", config.app.timezone);
    read_string(app, "log_level", config.app.log_level);
    std::string environment{environment_name(config.app.environment)};
    read_string(app, "environment", environment);
    if (environment == "development") {
        config.app.environment = Environment::development;
    } else if (environment == "production") {
        config.app.environment = Environment::production;
    } else {
        throw Error{"app.environment must be development or production"};
    }

    const auto& http = section(root, "http");
    read_string(http, "bind_address", config.http.bind_address);
    read_port(http, "port", config.http.port);
    read_integer(http, "max_body_bytes", config.http.max_body_bytes);
    read_integer(http, "request_timeout_ms", config.http.request_timeout_ms);
    read_integer(http, "shutdown_grace_ms", config.http.shutdown_grace_ms);
    read_integer(http, "max_in_flight", config.http.max_in_flight);
    read_integer(http, "health_check_interval_ms", config.http.health_check_interval_ms);
    read_string(http, "trusted_proxies", config.http.trusted_proxies);
    read_integer(http, "default_ip_requests_per_second",
                 config.http.default_ip_requests_per_second);
    read_integer(http, "default_ip_burst", config.http.default_ip_burst);
    read_path(http, "openapi_path", config.http.openapi_path);

    const auto& database = section(root, "database");
    read_string(database, "host", config.database.host);
    read_port(database, "port", config.database.port);
    read_string(database, "database", config.database.database);
    read_string(database, "username", config.database.username);
    read_path(database, "password_file", config.database.password_file);
    read_string(database, "sslmode", config.database.sslmode);
    read_path(database, "root_ca_file", config.database.root_ca_file);
    read_path(database, "client_cert_file", config.database.client_cert_file);
    read_path(database, "client_key_file", config.database.client_key_file);
    read_integer(database, "total_pool_budget", config.database.total_pool_budget);
    read_integer(database, "deployment_slots", config.database.deployment_slots);
    read_integer(database, "api_pool_size", config.database.api_pool_size);
    read_integer(database, "worker_pool_size", config.database.worker_pool_size);
    read_integer(database, "connect_timeout_ms", config.database.connect_timeout_ms);
    read_integer(database, "statement_timeout_ms", config.database.statement_timeout_ms);
    read_integer(database, "lock_timeout_ms", config.database.lock_timeout_ms);
    read_path(database, "migrations_path", config.database.migrations_path);

    const auto& kafka = section(root, "kafka");
    read_string(kafka, "brokers", config.kafka.brokers);
    read_string(kafka, "security_protocol", config.kafka.security_protocol);
    read_string(kafka, "sasl_mechanism", config.kafka.sasl_mechanism);
    read_path(kafka, "username_file", config.kafka.username_file);
    read_path(kafka, "password_file", config.kafka.password_file);
    read_path(kafka, "ca_file", config.kafka.ca_file);
    read_integer(kafka, "connect_timeout_ms", config.kafka.connect_timeout_ms);
    read_string(kafka, "consumer_group_prefix", config.kafka.consumer_group_prefix);
    read_string(kafka, "initial_offset", config.kafka.initial_offset);
    read_bool(kafka, "producer_enable_idempotence", config.kafka.producer_enable_idempotence);
    read_string(kafka, "producer_acks", config.kafka.producer_acks);
    read_bool(kafka, "auto_create_topics", config.kafka.auto_create_topics);

    const auto& redis = section(root, "redis");
    read_string(redis, "host", config.redis.host);
    read_port(redis, "port", config.redis.port);
    read_string(redis, "username", config.redis.username);
    read_path(redis, "password_file", config.redis.password_file);
    read_bool(redis, "tls", config.redis.tls);
    read_path(redis, "ca_file", config.redis.ca_file);
    read_path(redis, "client_cert_file", config.redis.client_cert_file);
    read_path(redis, "client_key_file", config.redis.client_key_file);
    read_integer(redis, "pool_size", config.redis.pool_size);
    read_integer(redis, "command_timeout_ms", config.redis.command_timeout_ms);
    read_string(redis, "maxmemory_policy", config.redis.maxmemory_policy);

    read_bool(section(root, "rate_limit"), "fail_closed", config.rate_limit.fail_closed);

    const auto& candoo = section(root, "candoo");
    read_bool(candoo, "enabled", config.candoo.enabled);
    read_string(candoo, "base_url", config.candoo.base_url);
    read_path(candoo, "api_key_file", config.candoo.api_key_file);
    read_integer(candoo, "max_messages_per_second", config.candoo.max_messages_per_second);
    read_integer(candoo, "max_requests_per_second", config.candoo.max_requests_per_second);
    read_integer(candoo, "max_in_flight_requests", config.candoo.max_in_flight_requests);
    read_integer(candoo, "max_batch_size", config.candoo.max_batch_size);
    read_integer(candoo, "status_batch_size", config.candoo.status_batch_size);
    read_integer(candoo, "batch_flush_ms", config.candoo.batch_flush_ms);
    read_integer(candoo, "first_status_poll_minutes", config.candoo.first_status_poll_minutes);
    read_integer(candoo, "status_poll_interval_seconds",
                 config.candoo.status_poll_interval_seconds);
    read_integer(candoo, "verification_minutes", config.candoo.verification_minutes);
    read_integer(candoo, "connect_timeout_ms", config.candoo.connect_timeout_ms);
    read_integer(candoo, "request_timeout_ms", config.candoo.request_timeout_ms);
    read_integer(candoo, "max_http_retries", config.candoo.max_http_retries);
    read_integer(candoo, "retry_base_ms", config.candoo.retry_base_ms);
    read_integer(candoo, "retry_max_ms", config.candoo.retry_max_ms);
    read_integer(candoo, "reconciliation_delay_ms", config.candoo.reconciliation_delay_ms);
    read_integer(candoo, "reconciliation_max_age_hours",
                 config.candoo.reconciliation_max_age_hours);

    read_integer(section(root, "messaging"), "max_public_batch_size",
                 config.messaging.max_public_batch_size);

    const auto& finance = section(root, "finance");
    read_string(finance, "currency", config.finance.currency);
    read_integer(finance, "refund_min_age_hours", config.finance.refund_min_age_hours);
    read_string(finance, "refund_schedule", config.finance.refund_schedule);
    read_string(finance, "refund_timezone", config.finance.refund_timezone);

    const auto& reporting = section(root, "reporting");
    read_integer(reporting, "default_page_size", config.reporting.default_page_size);
    read_integer(reporting, "max_page_size", config.reporting.max_page_size);
    read_integer(reporting, "max_report_range_days", config.reporting.max_report_range_days);

    const auto& retention = section(root, "retention");
    read_integer(retention, "hot_message_months", config.retention.hot_message_months);
    read_bool(retention, "archive_enabled", config.retention.archive_enabled);
    read_integer(retention, "archive_safety_days", config.retention.archive_safety_days);
    read_bool(retention, "keep_reporting_rollups", config.retention.keep_reporting_rollups);
    read_path(retention, "archive_root", config.retention.archive_root);

    const auto& observability = section(root, "observability");
    read_bool(observability, "enabled", config.observability.enabled);
    read_string(observability, "otlp_endpoint", config.observability.otlp_endpoint);
    read_path(observability, "sentry_dsn_file", config.observability.sentry_dsn_file);
    read_string(observability, "metrics_bind_address", config.observability.metrics_bind_address);
    read_port(observability, "metrics_port", config.observability.metrics_port);
    read_double(observability, "trace_sample_ratio", config.observability.trace_sample_ratio);
    read_integer(observability, "export_timeout_ms", config.observability.export_timeout_ms);

    const auto& admission = section(root, "admission");
    read_integer(admission, "max_pending_messages", config.admission.max_pending_messages);
    read_integer(admission, "max_pending_age_seconds", config.admission.max_pending_age_seconds);
    read_integer(admission, "max_outbox_backlog", config.admission.max_outbox_backlog);
    read_integer(admission, "min_postgres_free_disk_gb",
                 config.admission.min_postgres_free_disk_gb);
    read_integer(admission, "max_db_pool_wait_ms", config.admission.max_db_pool_wait_ms);

    config.database.password = load_secret(config.database.password_file);
    config.kafka.username = config.kafka.username_file.empty()
                                ? std::string{}
                                : load_secret(config.kafka.username_file).value();
    config.kafka.password = load_secret(config.kafka.password_file);
    config.redis.password = load_secret(config.redis.password_file);
    config.candoo.api_key = load_secret(config.candoo.api_key_file);
    config.observability.sentry_dsn = load_secret(config.observability.sentry_dsn_file);

    validate(config);
    return config;
}

void validate(const Config& config) {
    require(!config.app.name.empty(), "app.name is required");
    require(!config.app.timezone.empty(), "app.timezone is required");
    require(config.app.log_level == "debug" || config.app.log_level == "info" ||
                config.app.log_level == "warn" || config.app.log_level == "error",
            "app.log_level must be debug, info, warn or error");
    validate_url(config.app.public_base_url, "app.public_base_url", false);
    require(!config.http.bind_address.empty(), "http.bind_address is required");
    validate_positive(config.http.max_body_bytes, "http.max_body_bytes");
    validate_positive(config.http.request_timeout_ms, "http.request_timeout_ms");
    validate_positive(config.http.shutdown_grace_ms, "http.shutdown_grace_ms");
    validate_positive(config.http.max_in_flight, "http.max_in_flight");
    validate_positive(config.http.health_check_interval_ms, "http.health_check_interval_ms");
    validate_positive(config.http.default_ip_requests_per_second,
                      "http.default_ip_requests_per_second");
    validate_positive(config.http.default_ip_burst, "http.default_ip_burst");
    require(!config.http.openapi_path.empty(), "http.openapi_path is required");

    require(!config.database.host.empty() && !config.database.database.empty() &&
                !config.database.username.empty(),
            "database host, database and username are required");
    require(config.database.sslmode == "disable" || config.database.sslmode == "allow" ||
                config.database.sslmode == "prefer" || config.database.sslmode == "require" ||
                config.database.sslmode == "verify-ca" || config.database.sslmode == "verify-full",
            "database.sslmode must be disable, allow, prefer, require, verify-ca or verify-full");
    validate_positive(config.database.api_pool_size, "database.api_pool_size");
    validate_positive(config.database.worker_pool_size, "database.worker_pool_size");
    validate_positive(config.database.connect_timeout_ms, "database.connect_timeout_ms");
    validate_positive(config.database.statement_timeout_ms, "database.statement_timeout_ms");
    validate_positive(config.database.lock_timeout_ms, "database.lock_timeout_ms");
    require(!config.database.migrations_path.empty(), "database.migrations_path is required");
    validate_positive(config.database.total_pool_budget, "database.total_pool_budget");
    validate_positive(config.database.deployment_slots, "database.deployment_slots");
    const auto slot_budget = config.database.total_pool_budget / config.database.deployment_slots;
    require(
        config.database.api_pool_size <= slot_budget &&
            config.database.worker_pool_size <= (slot_budget - config.database.api_pool_size) / 6,
        "API and six non-API pools across all deployment slots exceed database.total_pool_budget");

    require(!config.kafka.brokers.empty(), "kafka.brokers is required");
    validate_positive(config.kafka.connect_timeout_ms, "kafka.connect_timeout_ms");
    require(!config.kafka.consumer_group_prefix.empty(), "kafka.consumer_group_prefix is required");
    require(config.kafka.initial_offset == "earliest" ||
                (config.app.environment == Environment::development &&
                 config.kafka.initial_offset == "latest"),
            "kafka.initial_offset must be earliest outside development");
    require(config.kafka.producer_enable_idempotence, "kafka producer idempotence must be enabled");
    require(config.kafka.producer_acks == "all", "kafka.producer_acks must be all");
    require(!config.kafka.auto_create_topics, "kafka.auto_create_topics must be false");
    require(config.redis.pool_size > 0 && config.redis.pool_size <= 128,
            "redis.pool_size must be between 1 and 128");
    validate_positive(config.redis.command_timeout_ms, "redis.command_timeout_ms");
    require(config.redis.maxmemory_policy == "noeviction",
            "redis.maxmemory_policy must be noeviction");

    require(config.candoo.max_messages_per_second >= 0,
            "candoo.max_messages_per_second cannot be negative");
    require(config.candoo.max_requests_per_second >= 0,
            "candoo.max_requests_per_second cannot be negative");
    validate_positive(config.candoo.max_in_flight_requests, "candoo.max_in_flight_requests");
    require(config.candoo.max_batch_size >= 1 && config.candoo.max_batch_size <= 100,
            "candoo.max_batch_size must be between 1 and 100");
    require(config.candoo.status_batch_size >= 1 && config.candoo.status_batch_size <= 100,
            "candoo.status_batch_size must be between 1 and 100");
    validate_positive(config.candoo.batch_flush_ms, "candoo.batch_flush_ms");
    require(config.candoo.verification_minutes >= 15 && config.candoo.verification_minutes <= 120,
            "candoo.verification_minutes must be between 15 and 120");
    validate_positive(config.candoo.status_poll_interval_seconds,
                      "candoo.status_poll_interval_seconds");
    require(config.candoo.first_status_poll_minutes > 0 &&
                config.candoo.first_status_poll_minutes <= config.candoo.verification_minutes,
            "candoo.first_status_poll_minutes must be positive and no greater than "
            "verification_minutes");
    validate_positive(config.candoo.connect_timeout_ms, "candoo.connect_timeout_ms");
    validate_positive(config.candoo.request_timeout_ms, "candoo.request_timeout_ms");
    validate_positive(config.candoo.reconciliation_delay_ms, "candoo.reconciliation_delay_ms");
    validate_positive(config.candoo.reconciliation_max_age_hours,
                      "candoo.reconciliation_max_age_hours");
    require(config.candoo.max_http_retries >= 0, "candoo.max_http_retries cannot be negative");
    validate_positive(config.candoo.retry_base_ms, "candoo.retry_base_ms");
    require(config.candoo.retry_max_ms >= config.candoo.retry_base_ms,
            "candoo.retry_max_ms must be at least retry_base_ms");

    require(config.messaging.max_public_batch_size >= 1 &&
                config.messaging.max_public_batch_size <= 1000,
            "messaging.max_public_batch_size must be between 1 and 1000");
    require(config.finance.currency == "TOMAN", "finance.currency must be TOMAN");
    require(config.finance.refund_min_age_hours >= 0,
            "finance.refund_min_age_hours cannot be negative");
    validate_refund_schedule(config.finance.refund_schedule);
    require(!config.finance.refund_timezone.empty(), "finance.refund_timezone is required");
    require(config.reporting.default_page_size > 0 &&
                config.reporting.default_page_size <= config.reporting.max_page_size &&
                config.reporting.max_page_size <= 1000,
            "reporting page sizes must be positive, ordered and capped at 1000");
    validate_positive(config.reporting.max_report_range_days, "reporting.max_report_range_days");
    validate_positive(config.retention.hot_message_months, "retention.hot_message_months");
    validate_positive(config.retention.archive_safety_days, "retention.archive_safety_days");
    require(!config.retention.archive_root.empty(), "retention.archive_root is required");
    validate_url(config.observability.otlp_endpoint, "observability.otlp_endpoint", false);
    require(config.observability.trace_sample_ratio >= 0.0 &&
                config.observability.trace_sample_ratio <= 1.0,
            "observability.trace_sample_ratio must be between 0 and 1");
    validate_positive(config.observability.export_timeout_ms, "observability.export_timeout_ms");
    require(config.observability.export_timeout_ms <= 60000,
            "observability.export_timeout_ms cannot exceed 60000");
    validate_positive(config.admission.max_pending_messages, "admission.max_pending_messages");
    validate_positive(config.admission.max_pending_age_seconds,
                      "admission.max_pending_age_seconds");
    validate_positive(config.admission.max_outbox_backlog, "admission.max_outbox_backlog");
    validate_positive(config.admission.min_postgres_free_disk_gb,
                      "admission.min_postgres_free_disk_gb");
    validate_positive(config.admission.max_db_pool_wait_ms, "admission.max_db_pool_wait_ms");

    validate_url(config.candoo.base_url, "candoo.base_url", false);
    if (config.candoo.enabled) {
        require(config.candoo.api_key.configured(),
                "candoo.api_key_file is required when Candoo is enabled");
        require(config.candoo.max_messages_per_second > 0,
                "candoo.max_messages_per_second must be configured before Candoo is enabled");
    }

    if (config.app.environment == Environment::production) {
        if (config.retention.archive_enabled) {
            require(config.retention.archive_root.is_absolute(),
                    "retention.archive_root must be an absolute off-server mount in production");
        }
        validate_url(config.app.public_base_url, "app.public_base_url", true);
        require(config.database.sslmode == "verify-full",
                "database.sslmode must be verify-full in production");
        require(config.database.password.configured(),
                "database.password_file is required in production");
        require(!config.database.root_ca_file.empty(),
                "database.root_ca_file is required in production");
        require(config.kafka.security_protocol == "SASL_SSL",
                "kafka.security_protocol must be SASL_SSL in production");
        require(!config.kafka.username.empty() && config.kafka.password.configured(),
                "Kafka username_file and password_file are required in production");
        require(!config.kafka.ca_file.empty(), "kafka.ca_file is required in production");
        require(config.redis.tls, "redis.tls must be enabled in production");
        require(config.redis.password.configured(),
                "redis.password_file is required in production");
        require(!config.redis.ca_file.empty(), "redis.ca_file is required in production");
        require(config.rate_limit.fail_closed, "rate_limit.fail_closed must be true in production");
        if (config.candoo.enabled) {
            validate_url(config.candoo.base_url, "candoo.base_url", true);
        }
    }
}

std::string safe_diagnostics(const Config& config) {
    const nlohmann::json document{
        {"app",
         {{"name", config.app.name},
          {"environment", environment_name(config.app.environment)},
          {"public_base_url", config.app.public_base_url},
          {"timezone", config.app.timezone},
          {"log_level", config.app.log_level}}},
        {"http",
         {{"bind_address", config.http.bind_address},
          {"port", config.http.port},
          {"max_body_bytes", config.http.max_body_bytes},
          {"request_timeout_ms", config.http.request_timeout_ms},
          {"shutdown_grace_ms", config.http.shutdown_grace_ms},
          {"max_in_flight", config.http.max_in_flight}}},
        {"database",
         {{"host", config.database.host},
          {"port", config.database.port},
          {"database", config.database.database},
          {"username", config.database.username},
          {"password_configured", config.database.password.configured()},
          {"sslmode", config.database.sslmode},
          {"api_pool_size", config.database.api_pool_size},
          {"worker_pool_size", config.database.worker_pool_size}}},
        {"kafka",
         {{"brokers", config.kafka.brokers},
          {"security_protocol", config.kafka.security_protocol},
          {"username_configured", !config.kafka.username.empty()},
          {"password_configured", config.kafka.password.configured()},
          {"producer_enable_idempotence", config.kafka.producer_enable_idempotence},
          {"producer_acks", config.kafka.producer_acks},
          {"auto_create_topics", config.kafka.auto_create_topics}}},
        {"redis",
         {{"host", config.redis.host},
          {"port", config.redis.port},
          {"password_configured", config.redis.password.configured()},
          {"tls", config.redis.tls},
          {"pool_size", config.redis.pool_size}}},
        {"candoo",
         {{"enabled", config.candoo.enabled},
          {"base_url", config.candoo.base_url},
          {"api_key_configured", config.candoo.api_key.configured()},
          {"max_messages_per_second", config.candoo.max_messages_per_second},
          {"max_requests_per_second", config.candoo.max_requests_per_second}}},
        {"observability",
         {{"enabled", config.observability.enabled},
          {"otlp_endpoint", config.observability.otlp_endpoint},
          {"sentry_dsn_configured", config.observability.sentry_dsn.configured()},
          {"trace_sample_ratio", config.observability.trace_sample_ratio}}},
    };
    return document.dump(2);
}

std::string mask_recipient(const std::string_view recipient) {
    if (recipient.size() < 10) {
        return "<masked>";
    }
    return std::string{recipient.substr(0, 2)} + "********" +
           std::string{recipient.substr(recipient.size() - 2)};
}

std::string redact(std::string_view text) {
    static const std::regex sensitive{
        R"((api[_-]?key|password|authorization|token|secret|body)(["']?\s*[:=]\s*)("[^"]*"|'[^']*'|[^,\s}]+))",
        std::regex_constants::icase};
    std::string result = std::regex_replace(std::string{text}, sensitive, "$1$2<redacted>");

    static const std::regex gateway_key{"jzb_[0-9a-f]{64}"};
    result = std::regex_replace(result, gateway_key, "<redacted>");
    for (std::size_t index = 0; index + 12 <= result.size();) {
        const bool iranian =
            result[index] == '9' && result[index + 1] == '8' && result[index + 2] == '9';
        const bool digits =
            iranian && std::ranges::all_of(result.begin() + static_cast<std::ptrdiff_t>(index) + 3,
                                           result.begin() + static_cast<std::ptrdiff_t>(index) + 12,
                                           [](const unsigned char character) {
                                               return std::isdigit(character) != 0;
                                           });
        if (digits) {
            result.replace(index, 12, mask_recipient(result.substr(index, 12)));
            index += 12;
        } else {
            ++index;
        }
    }
    return result;
}

}  // namespace jazebeh::config
