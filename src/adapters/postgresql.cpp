#include "adapters/postgresql.hpp"

#include <libpq-fe.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "domain/crypto.hpp"

namespace jazebeh {
namespace {

using Connection = std::unique_ptr<PGconn, decltype(&PQfinish)>;
using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;

std::string quote_connection_value(const std::string_view value) {
    std::string escaped;
    escaped.reserve(value.size() + 2);
    escaped.push_back('\'');
    for (const char character : value) {
        if (character == '\'' || character == '\\') {
            escaped.push_back('\\');
        }
        escaped.push_back(character);
    }
    escaped.push_back('\'');
    return escaped;
}

std::string sql_state(const PGresult* result) {
    const char* state = PQresultErrorField(result, PG_DIAG_SQLSTATE);
    return state == nullptr ? std::string{} : std::string{state};
}

Result execute(PGconn* connection, const std::string& sql) {
    Result result{PQexec(connection, sql.c_str()), &PQclear};
    if (!result || (PQresultStatus(result.get()) != PGRES_COMMAND_OK &&
                    PQresultStatus(result.get()) != PGRES_TUPLES_OK)) {
        const auto state = result ? sql_state(result.get()) : std::string{};
        throw DatabaseError{"PostgreSQL command failed" +
                            (state.empty() ? std::string{} : " with SQLSTATE " + state)};
    }
    return result;
}

Result execute(PGconn* connection, const std::string& sql,
               const std::vector<std::string>& parameters) {
    std::vector<const char*> values;
    values.reserve(parameters.size());
    for (const auto& parameter : parameters) {
        values.push_back(parameter.c_str());
    }
    Result result{PQexecParams(connection, sql.c_str(), static_cast<int>(values.size()), nullptr,
                               values.data(), nullptr, nullptr, 0),
                  &PQclear};
    if (!result || (PQresultStatus(result.get()) != PGRES_COMMAND_OK &&
                    PQresultStatus(result.get()) != PGRES_TUPLES_OK)) {
        const auto state = result ? sql_state(result.get()) : std::string{};
        throw DatabaseError{"PostgreSQL parameterized command failed" +
                            (state.empty() ? std::string{} : " with SQLSTATE " + state)};
    }
    return result;
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input{path, std::ios::binary};
    if (!input) {
        throw DatabaseError{"cannot read migration file"};
    }
    std::ostringstream contents;
    contents << input.rdbuf();
    if (input.bad()) {
        throw DatabaseError{"cannot read migration file"};
    }
    return contents.str();
}

MigrationStatus parse_migration(const std::filesystem::path& path) {
    const auto filename = path.filename().string();
    if (filename.size() < 11 || !filename.starts_with('V') || filename.substr(4, 2) != "__" ||
        !filename.ends_with(".sql")) {
        throw DatabaseError{"invalid migration filename"};
    }
    const auto version = filename.substr(1, 3);
    if (!std::ranges::all_of(
            version, [](const unsigned char character) { return std::isdigit(character) != 0; })) {
        throw DatabaseError{"invalid migration version"};
    }
    return MigrationStatus{.version = "V" + version,
                           .description = filename.substr(6, filename.size() - 10),
                           .checksum = sha256_hex(read_file(path)),
                           .applied = false};
}

}  // namespace

std::string postgresql_placeholders(const std::string_view sql) {
    std::string result;
    result.reserve(sql.size() + 16);
    std::size_t parameter = 0;
    char quote = '\0';
    std::string dollar_quote;
    bool line_comment = false;
    bool block_comment = false;
    for (std::size_t index = 0; index < sql.size(); ++index) {
        const auto character = sql[index];
        if (line_comment) {
            result.push_back(character);
            line_comment = character != '\n';
            continue;
        }
        if (block_comment) {
            result.push_back(character);
            if (character == '*' && index + 1 < sql.size() && sql[index + 1] == '/') {
                result.push_back(sql[++index]);
                block_comment = false;
            }
            continue;
        }
        if (!dollar_quote.empty()) {
            if (character == '$' && sql.substr(index, dollar_quote.size()) == dollar_quote) {
                result += dollar_quote;
                index += dollar_quote.size() - 1;
                dollar_quote.clear();
            } else {
                result.push_back(character);
            }
            continue;
        }
        if (quote != '\0') {
            result.push_back(character);
            if (character == quote) {
                if (index + 1 < sql.size() && sql[index + 1] == quote) {
                    result.push_back(sql[++index]);
                } else {
                    quote = '\0';
                }
            }
            continue;
        }
        if (character == '-' && index + 1 < sql.size() && sql[index + 1] == '-') {
            result += "--";
            ++index;
            line_comment = true;
        } else if (character == '/' && index + 1 < sql.size() && sql[index + 1] == '*') {
            result += "/*";
            ++index;
            block_comment = true;
        } else if (character == '$') {
            const auto end = sql.find('$', index + 1);
            const auto valid_tag =
                end != std::string_view::npos &&
                std::ranges::all_of(
                    sql.substr(index + 1, end - index - 1), [](const unsigned char tag_character) {
                        return std::isalnum(tag_character) != 0 || tag_character == '_';
                    });
            if (valid_tag) {
                dollar_quote = sql.substr(index, end - index + 1);
                result += dollar_quote;
                index = end;
            } else {
                result.push_back(character);
            }
        } else if (character == '\'' || character == '"') {
            quote = character;
            result.push_back(character);
        } else if (character == '?') {
            result += "$" + std::to_string(++parameter);
        } else {
            result.push_back(character);
        }
    }
    return result;
}

std::string database_connection_string(const config::Database& config) {
    std::string result =
        "host=" + quote_connection_value(config.host) + " port=" + std::to_string(config.port) +
        " dbname=" + quote_connection_value(config.database) +
        " user=" + quote_connection_value(config.username) +
        " sslmode=" + quote_connection_value(config.sslmode) + " connect_timeout=" +
        std::to_string(std::max<std::int64_t>(1, config.connect_timeout_ms / 1000));
    if (config.password.configured()) {
        result += " password=" + quote_connection_value(config.password.value());
    }
    const auto add = [&result](const std::string_view key, const std::filesystem::path& value) {
        if (!value.empty()) {
            result += " " + std::string{key} + "=" + quote_connection_value(value.string());
        }
    };
    add("sslrootcert", config.root_ca_file);
    add("sslcert", config.client_cert_file);
    add("sslkey", config.client_key_file);
    result +=
        " options=" + quote_connection_value(
                          "-c statement_timeout=" + std::to_string(config.statement_timeout_ms) +
                          " -c lock_timeout=" + std::to_string(config.lock_timeout_ms));
    result += " application_name='jazebeh-gateway'";
    return result;
}

SqlTransaction::SqlTransaction(std::shared_ptr<drogon::orm::Transaction> transaction,
                               Telemetry* telemetry)
    : transaction_{std::move(transaction)}, telemetry_{telemetry} {
    if (!transaction_) {
        throw DatabaseError{"could not acquire a PostgreSQL transaction"};
    }
}

SqlTransaction::~SqlTransaction() { rollback(); }

SqlTransaction::SqlTransaction(SqlTransaction&& other) noexcept
    : transaction_{std::move(other.transaction_)}, telemetry_{other.telemetry_} {}

SqlTransaction& SqlTransaction::operator=(SqlTransaction&& other) noexcept {
    if (this != &other) {
        rollback();
        transaction_ = std::move(other.transaction_);
        telemetry_ = other.telemetry_;
    }
    return *this;
}

void SqlTransaction::commit(const OperationContext& context) {
    context.throw_if_cancelled();
    if (!transaction_) {
        throw DatabaseError{"transaction is already completed"};
    }
    auto completed = std::make_shared<std::promise<bool>>();
    auto result = completed->get_future();
    transaction_->setCommitCallback(
        [completed](const bool succeeded) { completed->set_value(succeeded); });
    auto transaction = std::move(transaction_);
    transaction.reset();
    if (result.wait_for(context.remaining()) != std::future_status::ready || !result.get()) {
        throw DatabaseError{"transaction commit did not complete successfully"};
    }
}

void SqlTransaction::rollback() noexcept {
    if (transaction_) {
        transaction_->rollback();
        transaction_.reset();
    }
}

Database::Database(const config::Database& config, const Role role, const std::size_t pool_size,
                   Telemetry* telemetry)
    : pool_size_{pool_size}, telemetry_{telemetry} {
    if (pool_size == 0) {
        throw std::invalid_argument{"database pool size must be positive"};
    }
    static_cast<void>(role);
    client_ = drogon::orm::DbClient::newPgClient(database_connection_string(config), pool_size);
    client_->setTimeout(static_cast<double>(config.statement_timeout_ms) / 1000.0);
    client_->setReconnectInterval(1.0);
}

Database::~Database() { close(); }

SqlTransaction Database::begin(const OperationContext& context) const {
    context.throw_if_cancelled();
    auto transaction = [this] {
        DatabaseTiming timing{telemetry_, "acquire"};
        return client_->newTransaction();
    }();
    SqlTransaction result{std::move(transaction), telemetry_};
    result.execute(context, "SET TRANSACTION ISOLATION LEVEL READ COMMITTED");
    return result;
}

bool Database::available() const noexcept { return client_ && client_->hasAvailableConnections(); }
std::size_t Database::pool_size() const noexcept { return pool_size_; }
void Database::set_operation_timeout(const std::chrono::milliseconds timeout) {
    if (client_) {
        client_->setTimeout(static_cast<double>(std::max<std::int64_t>(1, timeout.count())) /
                            1000.0);
    }
}
void Database::close() {
    if (client_) {
        client_->closeAll();
    }
}

struct MigrationRunner::Impl {
    Impl(config::Database database_config, std::filesystem::path path)
        : config{std::move(database_config)}, migrations_path{std::move(path)} {}

    void connect(const OperationContext& context) {
        if (connection) {
            return;
        }
        context.throw_if_cancelled();
        connection = Connection{PQconnectdb(database_connection_string(config).c_str()), &PQfinish};
        if (!connection || PQstatus(connection.get()) != CONNECTION_OK) {
            throw DatabaseError{"cannot connect to PostgreSQL for migrations"};
        }
        execute(connection.get(),
                "SET statement_timeout = " + std::to_string(config.statement_timeout_ms));
        execute(connection.get(), "SET lock_timeout = " + std::to_string(config.lock_timeout_ms));

        context.throw_if_cancelled();
    }

    [[nodiscard]] std::map<std::string, std::string> applied() const {
        auto existence =
            execute(connection.get(), "SELECT to_regclass('integration.schema_migrations')");
        if (PQntuples(existence.get()) != 1 || PQgetisnull(existence.get(), 0, 0) == 1) {
            return {};
        }
        auto result = execute(connection.get(),
                              "SELECT version, checksum FROM integration.schema_migrations");
        std::map<std::string, std::string> migrations;
        for (int row = 0; row < PQntuples(result.get()); ++row) {
            migrations.emplace(PQgetvalue(result.get(), row, 0), PQgetvalue(result.get(), row, 1));
        }
        return migrations;
    }

    void lock() {
        execute(connection.get(), "SELECT pg_advisory_lock(558567325674)");
        locked = true;
    }

    void unlock() noexcept {
        if (connection && locked) {
            Result result{PQexec(connection.get(), "SELECT pg_advisory_unlock(558567325674)"),
                          &PQclear};
            locked = false;
        }
    }

    config::Database config;
    std::filesystem::path migrations_path;
    Connection connection{nullptr, &PQfinish};
    bool locked{false};
};

MigrationRunner::MigrationRunner(config::Database config, std::filesystem::path migrations_path)
    : impl_{std::make_unique<Impl>(std::move(config), std::move(migrations_path))} {}

MigrationRunner::~MigrationRunner() { impl_->unlock(); }

std::vector<MigrationStatus> MigrationRunner::status(const OperationContext& context) {
    impl_->connect(context);
    if (!std::filesystem::is_directory(impl_->migrations_path)) {
        throw DatabaseError{"migrations directory does not exist"};
    }
    std::vector<MigrationStatus> files;
    for (const auto& entry : std::filesystem::directory_iterator{impl_->migrations_path}) {
        if (entry.is_regular_file() && entry.path().extension() == ".sql") {
            files.push_back(parse_migration(entry.path()));
        }
    }
    std::ranges::sort(files, {}, &MigrationStatus::version);
    if (std::ranges::adjacent_find(files, {}, &MigrationStatus::version) != files.end()) {
        throw DatabaseError{"duplicate migration version"};
    }
    const auto applied = impl_->applied();
    for (const auto& [version, checksum] : applied) {
        static_cast<void>(checksum);
        if (std::ranges::none_of(files, [&version](const MigrationStatus& file) {
                return file.version == version;
            })) {
            throw DatabaseError{"applied migration is missing locally: " + version};
        }
    }
    for (auto& file : files) {
        const auto existing = applied.find(file.version);
        file.applied = existing != applied.end();
        if (!file.applied && !applied.empty() && file.version < applied.rbegin()->first) {
            throw DatabaseError{"out-of-order migration " + file.version};
        }
        if (file.applied && existing->second != file.checksum) {
            throw DatabaseError{"checksum mismatch for applied migration " + file.version};
        }
    }
    return files;
}

void MigrationRunner::migrate(const OperationContext& context) {
    impl_->connect(context);
    impl_->lock();
    struct Unlock {
        Impl& runner;
        ~Unlock() { runner.unlock(); }
    } unlock{*impl_};
    const auto migrations = status(context);
    if (migrations.empty()) {
        throw DatabaseError{"no migrations found"};
    }
    for (const auto& migration : migrations) {
        context.throw_if_cancelled();
        if (migration.applied) {
            continue;
        }
        const auto filename = migration.version + "__" + migration.description + ".sql";
        const auto started = std::chrono::steady_clock::now();
        try {
            execute(impl_->connection.get(), "BEGIN");
            if (migration.version == "V001") {
                execute(impl_->connection.get(), "CREATE SCHEMA IF NOT EXISTS integration");
            }
            const auto sql = read_file(impl_->migrations_path / filename);
            if (sha256_hex(sql) != migration.checksum) {
                throw DatabaseError{"migration file changed during execution"};
            }
            execute(impl_->connection.get(), sql);
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - started)
                                     .count();
            execute(impl_->connection.get(),
                    "INSERT INTO integration.schema_migrations"
                    "(version, description, checksum, execution_ms) VALUES ($1, $2, $3, $4)",
                    {migration.version, migration.description, migration.checksum,
                     std::to_string(elapsed)});
            execute(impl_->connection.get(), "COMMIT");
        } catch (...) {
            if (impl_->connection && PQstatus(impl_->connection.get()) == CONNECTION_OK) {
                Result rollback{PQexec(impl_->connection.get(), "ROLLBACK"), &PQclear};
            }
            throw DatabaseError{"migration " + migration.version + " failed and was rolled back"};
        }
    }
}

}  // namespace jazebeh
