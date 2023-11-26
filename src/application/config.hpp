#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>

namespace jazebeh::config {

class Error : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
};

enum class Environment {
    development,
    production,
};

class Secret {
   public:
    Secret() = default;
    explicit Secret(std::string value);

    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] const std::string& value() const noexcept;

   private:
    std::string value_;
};

struct App {
    std::string name{"jazebeh-messaging-gateway"};
    Environment environment{Environment::development};
    std::string public_base_url{"https://api.jazebeh.ir"};
    std::string timezone{"Asia/Tehran"};
    std::string log_level{"info"};
};

struct Http {
    std::string bind_address{"0.0.0.0"};
    std::uint16_t port{8080};
    std::int64_t max_body_bytes{1048576};
    std::int64_t request_timeout_ms{10000};
    std::int64_t shutdown_grace_ms{15000};
    std::int64_t max_in_flight{128};
    std::int64_t health_check_interval_ms{2000};
    std::string trusted_proxies;
    std::int64_t default_ip_requests_per_second{1000};
    std::int64_t default_ip_burst{1000};
    std::filesystem::path openapi_path{"openapi/openapi-v1.yaml"};
};

struct Database {
    std::string host{"127.0.0.1"};
    std::uint16_t port{5432};
    std::string database{"jazebeh"};
    std::string username{"jazebeh_app"};
    std::filesystem::path password_file;
    Secret password;
    std::string sslmode{"prefer"};
    std::filesystem::path root_ca_file;
    std::filesystem::path client_cert_file;
    std::filesystem::path client_key_file;
    std::int64_t total_pool_budget{64};
    std::int64_t deployment_slots{1};
    std::int64_t api_pool_size{8};
    std::int64_t worker_pool_size{5};
    std::int64_t connect_timeout_ms{3000};
    std::int64_t statement_timeout_ms{5000};
    std::int64_t lock_timeout_ms{1500};
    std::filesystem::path migrations_path{"migrations"};
};

struct Kafka {
    std::string brokers{"127.0.0.1:9092"};
    std::string security_protocol{"PLAINTEXT"};
    std::string sasl_mechanism{"SCRAM-SHA-512"};
    std::filesystem::path username_file;
    std::filesystem::path password_file;
    std::filesystem::path ca_file;
    std::int64_t connect_timeout_ms{3000};
    std::string username;
    Secret password;
    std::string consumer_group_prefix{"jazebeh"};
    std::string initial_offset{"earliest"};
    bool producer_enable_idempotence{true};
    std::string producer_acks{"all"};
    bool auto_create_topics{false};
};

struct Redis {
    std::string host{"127.0.0.1"};
    std::uint16_t port{6379};
    std::string username{"default"};
    std::filesystem::path password_file;
    Secret password;
    bool tls{false};
    std::filesystem::path ca_file;
    std::filesystem::path client_cert_file;
    std::filesystem::path client_key_file;
    std::int64_t pool_size{16};
    std::int64_t command_timeout_ms{100};
    std::string maxmemory_policy{"noeviction"};
};

struct RateLimit {
    bool fail_closed{true};
};

struct Candoo {
    bool enabled{false};
    std::string base_url{"https://api.candoosms.com"};
    std::filesystem::path api_key_file;
    Secret api_key;
    std::int64_t max_messages_per_second{0};
    std::int64_t max_requests_per_second{0};
    std::int64_t max_in_flight_requests{16};
    std::int64_t max_batch_size{100};
    std::int64_t status_batch_size{100};
    std::int64_t batch_flush_ms{5};
    std::int64_t first_status_poll_minutes{15};
    std::int64_t status_poll_interval_seconds{60};
    std::int64_t verification_minutes{60};
    std::int64_t connect_timeout_ms{3000};
    std::int64_t request_timeout_ms{10000};
    std::int64_t max_http_retries{8};
    std::int64_t retry_base_ms{500};
    std::int64_t retry_max_ms{300000};
    std::int64_t reconciliation_delay_ms{30000};
    std::int64_t reconciliation_max_age_hours{24};
};

struct Messaging {
    std::int64_t max_public_batch_size{1000};
};

struct Finance {
    std::string currency{"TOMAN"};
    std::int64_t refund_min_age_hours{72};
    std::string refund_schedule{"0 3 * * *"};
    std::string refund_timezone{"Asia/Tehran"};
};

struct Reporting {
    std::int64_t default_page_size{100};
    std::int64_t max_page_size{1000};
    std::int64_t max_report_range_days{366};
};

struct Retention {
    std::int64_t hot_message_months{1};
    bool archive_enabled{false};
    std::int64_t archive_safety_days{14};
    bool keep_reporting_rollups{true};
    std::filesystem::path archive_root{"uploads/archive"};
};

struct Observability {
    bool enabled{true};
    std::string otlp_endpoint{"http://127.0.0.1:4318"};
    std::filesystem::path sentry_dsn_file;
    Secret sentry_dsn;
    std::string metrics_bind_address{"127.0.0.1"};
    std::uint16_t metrics_port{9090};
    double trace_sample_ratio{1.0};
    std::int64_t export_timeout_ms{5000};
};

struct Admission {
    std::int64_t max_pending_messages{10000000};
    std::int64_t max_pending_age_seconds{86400};
    std::int64_t max_outbox_backlog{1000000};
    std::int64_t min_postgres_free_disk_gb{30};
    std::int64_t max_db_pool_wait_ms{500};
};

struct Config {
    App app;
    Http http;
    Database database;
    Kafka kafka;
    Redis redis;
    RateLimit rate_limit;
    Candoo candoo;
    Messaging messaging;
    Finance finance;
    Reporting reporting;
    Retention retention;
    Observability observability;
    Admission admission;
};

using EnvironmentOverrides = std::map<std::string, std::string>;

Config load(const std::filesystem::path& path, const EnvironmentOverrides& overrides = {});
void validate(const Config& config);
[[nodiscard]] std::string safe_diagnostics(const Config& config);
[[nodiscard]] std::string redact(std::string_view text);
[[nodiscard]] std::string mask_recipient(std::string_view recipient);

}  // namespace jazebeh::config
