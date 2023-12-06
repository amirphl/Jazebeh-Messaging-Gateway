#pragma once

#include <drogon/orm/DbClient.h>

#include <chrono>
#include <exception>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "application/config.hpp"
#include "application/telemetry.hpp"
#include "domain/context.hpp"
#include "domain/role.hpp"

namespace jazebeh {

[[nodiscard]] std::string postgresql_placeholders(std::string_view sql);

class DatabaseError : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
};

class DatabaseTiming {
   public:
    DatabaseTiming(Telemetry* telemetry, std::string_view operation)
        : telemetry_{telemetry}, operation_{operation} {}
    ~DatabaseTiming() {
        if (telemetry_ != nullptr) {
            telemetry_->record_database(operation_, std::chrono::steady_clock::now() - start_,
                                        std::uncaught_exceptions() == exceptions_);
        }
    }

   private:
    Telemetry* telemetry_;
    std::string_view operation_;
    std::chrono::steady_clock::time_point start_{std::chrono::steady_clock::now()};
    int exceptions_{std::uncaught_exceptions()};
};

class SqlTransaction {
   public:
    explicit SqlTransaction(std::shared_ptr<drogon::orm::Transaction> transaction,
                            Telemetry* telemetry);
    ~SqlTransaction();
    SqlTransaction(SqlTransaction&&) noexcept;
    SqlTransaction& operator=(SqlTransaction&& other) noexcept;
    SqlTransaction(const SqlTransaction&) = delete;
    SqlTransaction& operator=(const SqlTransaction&) = delete;

    template <typename... Arguments>
    drogon::orm::Result execute(const OperationContext& context, const std::string& sql,
                                Arguments&&... arguments) {
        context.throw_if_cancelled();
        if (!transaction_) {
            throw DatabaseError{"transaction is already completed"};
        }
        DatabaseTiming timing{telemetry_, "query"};
        return transaction_->execSqlSync(postgresql_placeholders(sql),
                                         std::forward<Arguments>(arguments)...);
    }

    void commit(const OperationContext& context);
    void rollback() noexcept;

   private:
    std::shared_ptr<drogon::orm::Transaction> transaction_;
    Telemetry* telemetry_;
};

class Database {
   public:
    Database(const config::Database& config, Role role, std::size_t pool_size,
             Telemetry* telemetry = nullptr);
    ~Database();
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    template <typename... Arguments>
    [[nodiscard]] drogon::orm::Result execute(const OperationContext& context,
                                              const std::string& sql,
                                              Arguments&&... arguments) const {
        context.throw_if_cancelled();
        DatabaseTiming timing{telemetry_, "query"};
        return client_->execSqlSync(postgresql_placeholders(sql),
                                    std::forward<Arguments>(arguments)...);
    }

    [[nodiscard]] SqlTransaction begin(const OperationContext& context) const;
    [[nodiscard]] bool available() const noexcept;
    [[nodiscard]] std::size_t pool_size() const noexcept;
    void set_operation_timeout(std::chrono::milliseconds timeout);
    void close();

   private:
    std::shared_ptr<drogon::orm::DbClient> client_;
    std::size_t pool_size_;
    Telemetry* telemetry_;
};

struct MigrationStatus {
    std::string version;
    std::string description;
    std::string checksum;
    bool applied{false};
};

class MigrationRunner {
   public:
    MigrationRunner(config::Database config, std::filesystem::path migrations_path);
    ~MigrationRunner();
    MigrationRunner(const MigrationRunner&) = delete;
    MigrationRunner& operator=(const MigrationRunner&) = delete;

    [[nodiscard]] std::vector<MigrationStatus> status(const OperationContext& context);
    void migrate(const OperationContext& context);

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::string database_connection_string(const config::Database& config);

}  // namespace jazebeh
