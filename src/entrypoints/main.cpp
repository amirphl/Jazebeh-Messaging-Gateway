#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <jazebeh/version.hpp>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

#include "adapters/dependency_checks.hpp"
#include "adapters/postgresql.hpp"
#include "adapters/redis_rate_limiter.hpp"
#include "application/config.hpp"
#include "application/finance_service.hpp"
#include "application/health_service.hpp"
#include "application/identity_service.hpp"
#include "application/logger.hpp"
#include "application/message_service.hpp"
#include "application/runtime.hpp"
#include "application/telemetry.hpp"
#include "application/worker_loop.hpp"
#include "application/worker_service.hpp"
#include "domain/role.hpp"
#include "entrypoints/http_server.hpp"
#include "entrypoints/signal_waiter.hpp"
#include "ports/message_archive.hpp"

extern char** environ;

namespace jazebeh {
namespace {

struct Arguments {
    Role role{Role::api};
    bool role_provided{false};
    std::filesystem::path config_path{"config/app.development.toml"};
    bool check_config{false};
    std::string command;
    std::string operator_name;
    std::string reason;
    std::filesystem::path input_path;
};

void usage(std::ostream& output) {
    output << "Usage:\n"
           << "  jazebeh-gateway --version\n"
           << "  jazebeh-gateway --role ROLE [--config PATH] [--check-config]\n"
           << "  jazebeh-gateway --role admin --command migrate|migration-status [--config PATH]\n"
           << "  jazebeh-gateway --role admin --command COMMAND --operator NAME --reason TEXT "
              "--input FILE|-\n"
           << "Identity commands: tenant-create/get/update/disable, "
              "api-key-create/list/rotate/revoke, "
              "sender-upsert/assign/revoke, provider-bind, rate-limit-configure, audit-query\n"
           << "Roles: api, outbox-relay, submit-worker, status-worker, "
              "inbound-sync-worker, refund-worker, admin\n";
}

config::EnvironmentOverrides process_environment() {
    config::EnvironmentOverrides result;
    for (char** current = environ; current != nullptr && *current != nullptr; ++current) {
        const std::string entry{*current};
        const auto separator = entry.find('=');
        if (separator != std::string::npos) {
            result.insert_or_assign(entry.substr(0, separator), entry.substr(separator + 1));
        }
    }
    return result;
}

Arguments parse_arguments(int argc, char* argv[], const config::EnvironmentOverrides& environment) {
    Arguments arguments;
    if (const auto role = environment.find("JAZEBEH__ROLE"); role != environment.end()) {
        arguments.role = parse_role(role->second);
        arguments.role_provided = true;
    }
    if (const auto path = environment.find("JAZEBEH__CONFIG"); path != environment.end()) {
        arguments.config_path = path->second;
    }

    for (int index = 1; index < argc; ++index) {
        const std::string_view argument{argv[index]};
        const auto next_value = [argc, argv, &index, argument]() -> std::string {
            if (index + 1 >= argc) {
                throw std::invalid_argument{"missing value for " + std::string{argument}};
            }
            return argv[++index];
        };
        if (argument == "--role") {
            arguments.role = parse_role(next_value());
            arguments.role_provided = true;
        } else if (argument.starts_with("--role=")) {
            arguments.role = parse_role(argument.substr(7));
            arguments.role_provided = true;
        } else if (argument == "--config") {
            arguments.config_path = next_value();
        } else if (argument.starts_with("--config=")) {
            arguments.config_path = argument.substr(9);
        } else if (argument == "--check-config") {
            arguments.check_config = true;
        } else if (argument == "--command") {
            arguments.command = next_value();
        } else if (argument.starts_with("--command=")) {
            arguments.command = argument.substr(10);
        } else if (argument == "--operator") {
            arguments.operator_name = next_value();
        } else if (argument.starts_with("--operator=")) {
            arguments.operator_name = argument.substr(11);
        } else if (argument == "--reason") {
            arguments.reason = next_value();
        } else if (argument.starts_with("--reason=")) {
            arguments.reason = argument.substr(9);
        } else if (argument == "--input") {
            arguments.input_path = next_value();
        } else if (argument.starts_with("--input=")) {
            arguments.input_path = argument.substr(8);
        } else {
            throw std::invalid_argument{"unknown argument '" + std::string{argument} + "'"};
        }
    }
    if (!arguments.role_provided) {
        throw std::invalid_argument{"--role is required (or set JAZEBEH__ROLE)"};
    }
    return arguments;
}

int run(const Arguments& arguments, const config::EnvironmentOverrides& environment) {
    trantor::Logger::setOutputFunction(
        [](const char* message, const std::uint64_t length) {
            static_cast<void>(std::fwrite(message, 1, static_cast<std::size_t>(length), stderr));
        },
        [] { static_cast<void>(std::fflush(stderr)); });
    drogon::app().setLogLevel(trantor::Logger::kNumberOfLogLevels);
    // Driver diagnostics may contain SQL or connection details. Health transitions
    // are emitted separately by HealthService through the structured logger.
    trantor::Logger::setOutputFunction([](const char*, std::uint64_t) {}, [] {});
    SignalWaiter signals;
    const auto configuration = config::load(arguments.config_path, environment);
    if (arguments.check_config) {
        std::cout << config::safe_diagnostics(configuration) << '\n';
        return 0;
    }
    if (!arguments.command.empty()) {
        if (arguments.role != Role::admin) {
            throw std::invalid_argument{"--command is supported only by the admin role"};
        }
        auto context = OperationContext::create();
        if (arguments.command == "migrate" || arguments.command == "migration-status") {
            MigrationRunner migrations{configuration.database,
                                       configuration.database.migrations_path};
            if (arguments.command == "migrate") {
                migrations.migrate(context);
            }
            nlohmann::json output = nlohmann::json::array();
            for (const auto& migration : migrations.status(context)) {
                output.push_back({{"version", migration.version},
                                  {"description", migration.description},
                                  {"checksum", migration.checksum},
                                  {"applied", migration.applied}});
            }
            std::cout << output.dump(2) << '\n';
            return 0;
        }
        nlohmann::json input = nlohmann::json::object();
        if (!arguments.input_path.empty()) {
            if (arguments.input_path == "-") {
                input = nlohmann::json::parse(std::cin);
            } else {
                std::ifstream stream{arguments.input_path};
                if (!stream) {
                    throw std::invalid_argument{"cannot read admin input file"};
                }
                input = nlohmann::json::parse(stream);
            }
        }
        Database database{configuration.database, arguments.role,
                          static_cast<std::size_t>(configuration.database.worker_pool_size)};
        IdentityService identity{database};
        DatabasePricingPolicy pricing;
        FinanceService finance{database, pricing};
        ReportingService reporting{database, configuration.reporting};
        FilesystemMessageArchive archive{database, configuration.retention};
        RedisRateLimiter rate_limiter{configuration.redis, configuration.rate_limit,
                                      configuration.candoo};
        nlohmann::json output;
        if (arguments.command.starts_with("archive-")) {
            output = archive.execute_admin(context, arguments.command, input,
                                           arguments.operator_name, arguments.reason);
        } else if (arguments.command == "reporting-refresh") {
            reporting.refresh_rollups(context, arguments.operator_name, arguments.reason);
            output = nlohmann::json{{"status", "refreshed"}};
        } else if (arguments.command == "provider-balance") {
            validate_admin_identity(arguments.operator_name, arguments.reason);
            if (!configuration.candoo.enabled) {
                throw std::invalid_argument{"Candoo must be enabled for provider-balance"};
            }
            CandooAdapter candoo{configuration.candoo, rate_limiter};
            output =
                nlohmann::json{{"provider_id", "candoo"}, {"balance", candoo.balance(context)}};
        } else if (arguments.command.starts_with("wallet-") ||
                   arguments.command.starts_with("pricing-") ||
                   arguments.command.starts_with("finance-")) {
            output = finance.execute_admin(context, arguments.command, input,
                                           arguments.operator_name, arguments.reason);
        } else {
            output = identity.execute_admin(context, arguments.command, input,
                                            arguments.operator_name, arguments.reason);
        }
        database.close();
        std::cout << output.dump(2) << '\n';
        return 0;
    }

    Logger logger{arguments.role, std::string{jazebeh::version}, configuration.app.log_level};
    logger.info("process starting");
    Runtime runtime{static_cast<std::size_t>(configuration.http.max_in_flight)};
    Telemetry telemetry{arguments.role, std::string{jazebeh::version}, logger.host(),
                        configuration.observability};
    Database database{configuration.database, arguments.role,
                      static_cast<std::size_t>(arguments.role == Role::api
                                                   ? configuration.database.api_pool_size
                                                   : configuration.database.worker_pool_size),
                      &telemetry};
    HealthService health{make_dependency_checks(configuration, database),
                         std::chrono::milliseconds{configuration.http.health_check_interval_ms},
                         logger, telemetry};
    health.start();
    IdentityService identity{database};
    DatabasePricingPolicy pricing;
    FinanceService finance{database, pricing};
    MessageService messages{database, finance, configuration.messaging};
    ReportingService reporting{database, configuration.reporting};
    RedisRateLimiter rate_limiter{configuration.redis, configuration.rate_limit,
                                  configuration.candoo};
    std::unique_ptr<WorkerService> worker_service;
    if (arguments.role != Role::api) {
        worker_service = std::make_unique<WorkerService>(arguments.role, configuration, database,
                                                         finance, rate_limiter);
    }
    WorkerLoop worker{arguments.role, logger, telemetry};
    if (worker_service) {
        worker.start(runtime.stop_token(),
                     [&worker_service](JobContext& job) { worker_service->run_once(job); });
    }
    HttpServer server{configuration.http,
                      runtime,
                      health,
                      logger,
                      telemetry,
                      identity,
                      finance,
                      messages,
                      reporting,
                      rate_limiter,
                      arguments.role == Role::api};
    signals.start([&runtime, &server](const int) {
        runtime.request_stop();
        server.stop();
    });

    logger.info("process started");
    server.run();
    runtime.request_stop();
    auto close_context = OperationContext::create(std::chrono::seconds{5});
    worker.close();
    if (worker_service) {
        try {
            database.set_operation_timeout(close_context.remaining());
            worker_service->close(close_context);
        } catch (const std::exception&) {
            logger.info("worker lease release encountered an unavailable dependency");
        }
    }
    const auto drained =
        runtime.drain(std::chrono::milliseconds{configuration.http.shutdown_grace_ms});
    health.close();
    runtime.release_leases();
    database.close();
    telemetry.shutdown();
    signals.close();
    if (!drained) {
        std::cerr << "shutdown grace expired with in-flight work\n";
        return 1;
    }
    logger.info("process stopped");
    return 0;
}

}  // namespace
}  // namespace jazebeh

int main(int argc, char* argv[]) {
    using namespace jazebeh;
    if (argc == 2 && std::string_view{argv[1]} == "--version") {
        std::cout << application_name << ' ' << version << '\n';
        return 0;
    }
    if (argc == 2 && (std::string_view{argv[1]} == "--help" || std::string_view{argv[1]} == "-h")) {
        usage(std::cout);
        return 0;
    }

    try {
        const auto environment = process_environment();
        const auto arguments = parse_arguments(argc, argv, environment);
        return run(arguments, environment);
    } catch (const std::exception& error) {
        std::cerr << "startup error: " << config::redact(error.what()) << '\n';
        usage(std::cerr);
        return 2;
    }
}
