#include "application/config.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "domain/context.hpp"

namespace jazebeh::config {
namespace {

std::filesystem::path development_config() {
    return std::filesystem::path{JAZEBEH_SOURCE_DIR} / "config" / "app.development.toml";
}

class SecretFile {
   public:
    SecretFile()
        : path_{std::filesystem::temp_directory_path() / ("jazebeh-test-" + generate_id())} {
        std::ofstream output{path_};
        output << "do-not-print-this-secret\n";
    }
    ~SecretFile() { std::filesystem::remove(path_); }
    [[nodiscard]] std::string string() const { return path_.string(); }

   private:
    std::filesystem::path path_;
};

class ConfigFile {
   public:
    explicit ConfigFile(const std::string_view suffix)
        : path_{std::filesystem::temp_directory_path() / ("jazebeh-config-" + generate_id())} {
        std::ifstream input{development_config(), std::ios::binary};
        std::ofstream output{path_};
        output << input.rdbuf() << suffix;
    }
    ~ConfigFile() { std::filesystem::remove(path_); }
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

   private:
    std::filesystem::path path_;
};

TEST(ConfigTest, LoadsDevelopmentDefaults) {
    const auto config = load(development_config());
    EXPECT_EQ(config.database.host, "postgres");
    EXPECT_EQ(config.kafka.brokers, "kafka:9092");
    EXPECT_EQ(config.redis.port, 6379);
    EXPECT_EQ(config.http.max_in_flight, 128);
    EXPECT_FALSE(config.candoo.enabled);
}

TEST(ConfigTest, EnvironmentOverridesFileAndNativeTypes) {
    const auto config =
        load(development_config(), {{"JAZEBEH__HTTP__PORT", "18080"},
                                    {"JAZEBEH__DATABASE__HOST", "127.0.0.1"},
                                    {"JAZEBEH__OBSERVABILITY__ENABLED", "false"},
                                    {"JAZEBEH__OBSERVABILITY__TRACE_SAMPLE_RATIO", "0.25"}});
    EXPECT_EQ(config.http.port, 18080);
    EXPECT_EQ(config.database.host, "127.0.0.1");
    EXPECT_FALSE(config.observability.enabled);
    EXPECT_DOUBLE_EQ(config.observability.trace_sample_ratio, 0.25);
}

TEST(ConfigTest, RejectsUnknownAndMistypedOverrides) {
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__UNKNOWN__VALUE", "1"}}), Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__HTTP__PORT", "not-a-port"}}), Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__DATABASE__PASSWORD", "secret"}}), Error);
}

TEST(ConfigTest, KafkaLatestOffsetIsDevelopmentOnly) {
    EXPECT_EQ(load(development_config(), {{"JAZEBEH__KAFKA__INITIAL_OFFSET", "latest"}})
                  .kafka.initial_offset,
              "latest");
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__KAFKA__INITIAL_OFFSET", "invalid"}}),
                 Error);
}

TEST(ConfigTest, RejectsInvalidPoolsUrlsAndProviderLimits) {
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__DATABASE__API_POOL_SIZE", "0"}}), Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__APP__PUBLIC_BASE_URL", "not-a-url"}}),
                 Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__CANDOO__BASE_URL", "not-a-url"}}), Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__DATABASE__SSLMODE", "invalid"}}), Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__CANDOO__MAX_BATCH_SIZE", "101"}}), Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__CANDOO__BATCH_FLUSH_MS", "0"}}), Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__CANDOO__VERIFICATION_MINUTES", "14"}}),
                 Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__CANDOO__VERIFICATION_MINUTES", "121"}}),
                 Error);
    EXPECT_NO_THROW(
        load(development_config(), {{"JAZEBEH__CANDOO__VERIFICATION_MINUTES", "120"},
                                    {"JAZEBEH__CANDOO__FIRST_STATUS_POLL_MINUTES", "120"}}));
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__FINANCE__REFUND_SCHEDULE", "61 3 * * *"}}),
                 Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__FINANCE__REFUND_SCHEDULE", "0 3 1 * *"}}),
                 Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__FINANCE__REFUND_TIMEZONE", ""}}), Error);
}

TEST(ConfigTest, RejectsUnknownTomlSectionsAndKeys) {
    const ConfigFile unknown_section{"\n[unknown]\nvalue = 1\n"};
    EXPECT_THROW(load(unknown_section.path()), Error);

    const ConfigFile unknown_key{"\nunknown_key = 1\n"};
    EXPECT_THROW(load(unknown_key.path()), Error);
}

TEST(ConfigTest, ValidatesAllRolePoolsAcrossDeploymentSlots) {
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__DATABASE__TOTAL_POOL_BUDGET", "37"}}),
                 Error);
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__DATABASE__DEPLOYMENT_SLOTS", "2"}}), Error);
    EXPECT_NO_THROW(load(development_config(), {{"JAZEBEH__DATABASE__DEPLOYMENT_SLOTS", "2"},
                                                {"JAZEBEH__DATABASE__TOTAL_POOL_BUDGET", "76"}}));
}

TEST(ConfigTest, RejectsUnsafeProductionSettings) {
    EnvironmentOverrides production{{"JAZEBEH__APP__ENVIRONMENT", "production"},
                                    {"JAZEBEH__APP__PUBLIC_BASE_URL", "https://api.jazebeh.ir"}};
    EXPECT_THROW(load(development_config(), production), Error);

    auto with_tls = production;
    with_tls.emplace("JAZEBEH__DATABASE__SSLMODE", "verify-full");
    EXPECT_THROW(load(development_config(), with_tls), Error);
}

TEST(ConfigTest, EnabledProviderRequiresSecretAndContractedLimit) {
    EXPECT_THROW(load(development_config(), {{"JAZEBEH__CANDOO__ENABLED", "true"}}), Error);
}

TEST(ConfigTest, DiagnosticsNeverContainSecrets) {
    SecretFile secret;
    EnvironmentOverrides production{
        {"JAZEBEH__APP__ENVIRONMENT", "production"},
        {"JAZEBEH__APP__PUBLIC_BASE_URL", "https://api.jazebeh.ir"},
        {"JAZEBEH__DATABASE__SSLMODE", "verify-full"},
        {"JAZEBEH__DATABASE__PASSWORD_FILE", secret.string()},
        {"JAZEBEH__DATABASE__ROOT_CA_FILE", "/run/secrets/postgres-ca"},
        {"JAZEBEH__KAFKA__SECURITY_PROTOCOL", "SASL_SSL"},
        {"JAZEBEH__KAFKA__USERNAME_FILE", secret.string()},
        {"JAZEBEH__KAFKA__PASSWORD_FILE", secret.string()},
        {"JAZEBEH__KAFKA__CA_FILE", "/run/secrets/kafka-ca"},
        {"JAZEBEH__REDIS__TLS", "true"},
        {"JAZEBEH__REDIS__PASSWORD_FILE", secret.string()},
        {"JAZEBEH__REDIS__CA_FILE", "/run/secrets/redis-ca"},
        {"JAZEBEH__CANDOO__ENABLED", "true"},
        {"JAZEBEH__CANDOO__BASE_URL", "https://api.candoosms.com"},
        {"JAZEBEH__CANDOO__API_KEY_FILE", secret.string()},
        {"JAZEBEH__CANDOO__MAX_MESSAGES_PER_SECOND", "10"},
    };
    const auto config = load(development_config(), production);
    const auto diagnostics = safe_diagnostics(config);
    EXPECT_EQ(diagnostics.find("do-not-print-this-secret"), std::string::npos);
    EXPECT_NE(diagnostics.find("password_configured"), std::string::npos);
    EXPECT_NE(diagnostics.find("api_key_configured"), std::string::npos);
    production.emplace("JAZEBEH__KAFKA__INITIAL_OFFSET", "latest");
    EXPECT_THROW(load(development_config(), production), Error);
}

TEST(ConfigTest, RedactsCredentialsBodiesAndRecipients) {
    const auto result = redact(
        "api_key=abc password: xyz body=\"hello world\" 989121234567 +989121234568 00989121234569");
    EXPECT_EQ(result.find("abc"), std::string::npos);
    EXPECT_EQ(result.find("xyz"), std::string::npos);
    EXPECT_EQ(result.find("hello world"), std::string::npos);
    EXPECT_EQ(result.find("989121234567"), std::string::npos);
    EXPECT_EQ(result.find("+989121234568"), std::string::npos);
    EXPECT_EQ(result.find("00989121234569"), std::string::npos);
    EXPECT_EQ(result,
              "api_key=<redacted> password: <redacted> body=<redacted> 98********67 +98********68 "
              "0098********69");
}

}  // namespace
}  // namespace jazebeh::config
