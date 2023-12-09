#pragma once

#include <memory>
#include <vector>

#include "application/config.hpp"
#include "ports/dependency_check.hpp"

namespace jazebeh {

class Database;

class PostgreSQLCheck final : public IDependencyCheck {
   public:
    explicit PostgreSQLCheck(const Database& database);
    [[nodiscard]] std::string_view name() const noexcept override;
    [[nodiscard]] DependencyStatus check(const OperationContext& context) noexcept override;

   private:
    const Database& database_;
};

class KafkaCheck final : public IDependencyCheck {
   public:
    explicit KafkaCheck(config::Kafka config);
    [[nodiscard]] std::string_view name() const noexcept override;
    [[nodiscard]] DependencyStatus check(const OperationContext& context) noexcept override;

   private:
    config::Kafka config_;
};

class RedisCheck final : public IDependencyCheck {
   public:
    explicit RedisCheck(config::Redis config);
    [[nodiscard]] std::string_view name() const noexcept override;
    [[nodiscard]] DependencyStatus check(const OperationContext& context) noexcept override;

   private:
    config::Redis config_;
};

class AdmissionCheck final : public IDependencyCheck {
   public:
    AdmissionCheck(const Database& database, config::Admission config);
    [[nodiscard]] std::string_view name() const noexcept override;
    [[nodiscard]] DependencyStatus check(const OperationContext& context) noexcept override;

   private:
    const Database& database_;
    config::Admission config_;
};

[[nodiscard]] std::vector<std::unique_ptr<IDependencyCheck>> make_dependency_checks(
    const config::Config& config, const Database& database);

}  // namespace jazebeh
