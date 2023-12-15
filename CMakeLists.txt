cmake_minimum_required(VERSION 3.28...3.31)

project(
    jazebeh-messaging-gateway
    VERSION 0.2.0
    DESCRIPTION "Multi-tenant messaging gateway"
    LANGUAGES CXX
)

include(CTest)
include(cmake/CompilerWarnings.cmake)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Drogon CONFIG REQUIRED)
find_package(CURL REQUIRED)
find_package(PostgreSQL CONFIG REQUIRED)
find_package(RdKafka CONFIG REQUIRED)
find_package(opentelemetry-cpp CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(redis++ CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)

configure_file(
    src/domain/version.hpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/jazebeh/version.hpp
    @ONLY
)

add_library(jazebeh_project_options INTERFACE)
target_compile_features(jazebeh_project_options INTERFACE cxx_std_23)
jazebeh_set_project_warnings(jazebeh_project_options)

add_library(
    jazebeh_core
    STATIC
        src/adapters/candoo_adapter.cpp
        src/adapters/dependency_checks.cpp
        src/adapters/filesystem_archive.cpp
        src/adapters/kafka.cpp
        src/adapters/postgresql.cpp
        src/adapters/pricing_policy.cpp
        src/adapters/redis_rate_limiter.cpp
        src/application/config.cpp
        src/application/finance_service.cpp
        src/application/health_service.cpp
        src/application/housekeeping_service.cpp
        src/application/identity_service.cpp
        src/application/inbox_service.cpp
        src/application/logger.cpp
        src/application/message_service.cpp
        src/application/outbox_service.cpp
        src/application/reporting_service.cpp
        src/application/retry_policy.cpp
        src/application/runtime.cpp
        src/application/sample_service.cpp
        src/application/service_error.cpp
        src/application/status_service.cpp
        src/application/submission_service.cpp
        src/application/telemetry.cpp
        src/application/worker_loop.cpp
        src/application/worker_repository.cpp
        src/application/worker_service.cpp
        src/domain/context.cpp
        src/domain/crypto.cpp
        src/domain/message.cpp
        src/domain/money.cpp
        src/domain/role.cpp
        src/domain/timestamp.cpp
        src/entrypoints/http_server.cpp
        src/entrypoints/signal_waiter.cpp
)
target_include_directories(
    jazebeh_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}/generated
)
target_link_libraries(
    jazebeh_core
    PUBLIC
        jazebeh_project_options
        Drogon::Drogon
        CURL::libcurl
        PostgreSQL::PostgreSQL
        RdKafka::rdkafka++
        opentelemetry-cpp::opentelemetry-cpp
        nlohmann_json::nlohmann_json
        OpenSSL::Crypto
        redis++::redis++_static
        spdlog::spdlog
        tomlplusplus::tomlplusplus
)

add_executable(jazebeh-gateway src/entrypoints/main.cpp)
target_link_libraries(jazebeh-gateway PRIVATE jazebeh_core)

if(BUILD_TESTING)
    find_package(GTest CONFIG REQUIRED)

    add_executable(
        jazebeh-unit-tests
        tests/unit/config_test.cpp
        tests/unit/context_test.cpp
        tests/unit/crypto_test.cpp
        tests/unit/message_test.cpp
        tests/unit/money_test.cpp
        tests/unit/postgresql_sql_test.cpp
        tests/unit/retry_policy_test.cpp
        tests/unit/runtime_test.cpp
        tests/unit/version_test.cpp
    )
    target_link_libraries(
        jazebeh-unit-tests
        PRIVATE jazebeh_core GTest::gtest_main
    )
    target_compile_definitions(
        jazebeh-unit-tests
        PRIVATE JAZEBEH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    )

    include(GoogleTest)
    gtest_discover_tests(jazebeh-unit-tests)

    add_test(
        NAME cli.version
        COMMAND ${CMAKE_COMMAND}
            -DGATEWAY=$<TARGET_FILE:jazebeh-gateway>
            -DEXPECTED_VERSION=${PROJECT_VERSION}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/version_cli.cmake
    )

    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(
        NAME process.roles
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/process_roles.py
            $<TARGET_FILE:jazebeh-gateway>
            ${CMAKE_CURRENT_SOURCE_DIR}/config/app.development.toml
    )
    set_tests_properties(process.roles PROPERTIES TIMEOUT 120)
    option(JAZEBEH_ENABLE_DEPENDENCY_TESTS "Run tests against local PostgreSQL/Redis/Kafka" OFF)
    add_executable(jazebeh-database-pool-test tests/integration/database_pool.cpp)
    target_link_libraries(jazebeh-database-pool-test PRIVATE jazebeh_core GTest::gtest_main)
    add_executable(jazebeh-candoo-contract-test tests/integration/candoo_contract.cpp)
    target_link_libraries(jazebeh-candoo-contract-test PRIVATE jazebeh_core GTest::gtest_main)
    if(JAZEBEH_ENABLE_DEPENDENCY_TESTS)
        add_test(NAME database.pool COMMAND jazebeh-database-pool-test)
        set_tests_properties(database.pool PROPERTIES TIMEOUT 20)
        add_test(
            NAME database.workflows
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/database_workflows.py
                $<TARGET_FILE:jazebeh-gateway>
                ${CMAKE_CURRENT_SOURCE_DIR}/config/app.development.toml
                ${CMAKE_CURRENT_SOURCE_DIR}/migrations
        )
        add_test(
            NAME api.acceptance
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/api_acceptance.py
                $<TARGET_FILE:jazebeh-gateway>
                ${CMAKE_CURRENT_SOURCE_DIR}/config/app.development.toml
                ${CMAKE_CURRENT_SOURCE_DIR}/migrations
        )
        add_test(
            NAME archive.reporting
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/archive_reporting.py
                $<TARGET_FILE:jazebeh-gateway>
                ${CMAKE_CURRENT_SOURCE_DIR}/config/app.development.toml
                ${CMAKE_CURRENT_SOURCE_DIR}/migrations
        )
        add_test(
            NAME admission
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/admission.py
                $<TARGET_FILE:jazebeh-gateway>
                ${CMAKE_CURRENT_SOURCE_DIR}/config/app.development.toml
                ${CMAKE_CURRENT_SOURCE_DIR}/migrations
        )
        add_test(
            NAME candoo.contract
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/candoo_contract.py
                $<TARGET_FILE:jazebeh-candoo-contract-test>
                ${CMAKE_CURRENT_SOURCE_DIR}/deploy/mock-candoo/server.py
        )
        add_test(
            NAME worker.lifecycle
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/worker_lifecycle.py
                $<TARGET_FILE:jazebeh-gateway>
                ${CMAKE_CURRENT_SOURCE_DIR}/config/app.development.toml
                ${CMAKE_CURRENT_SOURCE_DIR}/migrations
                ${CMAKE_CURRENT_SOURCE_DIR}/deploy/mock-candoo/server.py
        )
        set_tests_properties(database.workflows api.acceptance archive.reporting worker.lifecycle
            candoo.contract admission PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
    endif()
    add_test(
        NAME mock.candoo
        COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/deploy/mock-candoo
    )
    add_test(
        NAME single_host.workflow
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/single_host_workflow.py
    )
endif()
