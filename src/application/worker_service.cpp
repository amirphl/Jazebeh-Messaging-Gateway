#include "application/worker_service.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "application/logger.hpp"
#include "application/worker_repository.hpp"
#include "domain/crypto.hpp"

namespace jazebeh {
namespace {

bool cron_field_matches(const std::string& field, const unsigned int value) {
    return field == "*" ||
           (!field.empty() && field.find_first_not_of("0123456789") == std::string::npos &&
            static_cast<unsigned int>(std::stoul(field)) == value);
}

bool refund_due(const config::Finance& config,
                const std::optional<std::chrono::system_clock::time_point>& last_run) {
    std::stringstream schedule{config.refund_schedule};
    std::vector<std::string> fields;
    std::string field;
    while (schedule >> field) {
        fields.push_back(field);
    }
    if (fields.size() != 5 || fields[2] != "*" || fields[3] != "*" || fields[4] != "*") {
        throw std::invalid_argument{
            "refund_schedule must contain minute, hour, and three wildcards"};
    }
    const auto now = std::chrono::system_clock::now();
    const auto current_minute = std::chrono::floor<std::chrono::minutes>(now);
    if (last_run && std::chrono::floor<std::chrono::minutes>(*last_run) == current_minute) {
        return false;
    }
    unsigned int minute;
    unsigned int hour;
#if __cpp_lib_chrono >= 201907L
    const auto zone = std::chrono::locate_zone(config.refund_timezone);
    const std::chrono::zoned_time zoned{zone, now};
    const auto local = zoned.get_local_time();
    const auto time = std::chrono::hh_mm_ss{local - std::chrono::floor<std::chrono::days>(local)};
    minute = static_cast<unsigned int>(time.minutes().count());
    hour = static_cast<unsigned int>(time.hours().count());
#else
    static std::mutex timezone_mutex;
    std::lock_guard lock{timezone_mutex};
    const char* previous = std::getenv("TZ");
    const std::optional<std::string> saved =
        previous == nullptr ? std::nullopt : std::optional<std::string>{previous};
    if (setenv("TZ", config.refund_timezone.c_str(), 1) != 0) {
        throw std::runtime_error{"cannot configure refund timezone"};
    }
    tzset();
    const auto current = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_r(&current, &local);
    if (saved) {
        static_cast<void>(setenv("TZ", saved->c_str(), 1));
    } else {
        static_cast<void>(unsetenv("TZ"));
    }
    tzset();
    minute = static_cast<unsigned int>(local.tm_min);
    hour = static_cast<unsigned int>(local.tm_hour);
#endif
    return cron_field_matches(fields[0], minute) && cron_field_matches(fields[1], hour);
}

}  // namespace

struct WorkerService::Impl {
    Impl(const Role worker_role, config::Config worker_config, const Database& db,
         FinanceService& finance_service, RedisRateLimiter& limiter)
        : role{worker_role},
          config{std::move(worker_config)},
          database{db},
          finance{finance_service},
          rate_limiter{limiter},
          owner{host_name() + "-" + generate_id()} {
        if (config.candoo.enabled && (role == Role::submit_worker || role == Role::status_worker ||
                                      role == Role::inbound_sync_worker)) {
            candoo = std::make_unique<CandooAdapter>(config.candoo, rate_limiter);
        }
        if (role == Role::outbox_relay) {
            producer = std::make_unique<KafkaProducer>(config.kafka);
            outbox = std::make_unique<OutboxService>(database, *producer);
        }
        if (role == Role::submit_worker) {
            consumer = std::make_unique<KafkaConsumer>(
                config.kafka, "submit-worker", std::vector<std::string>{"jazebeh.message.submit"});
            inbox = std::make_unique<InboxService>(database, *consumer);
            submission =
                std::make_unique<SubmissionService>(database, finance, candoo.get(), config.candoo);
        }
        if (role == Role::status_worker) {
            status = std::make_unique<StatusService>(database, finance, candoo.get(), config.candoo,
                                                     config.app.timezone);
        }
        if (role == Role::submit_worker || role == Role::status_worker ||
            role == Role::inbound_sync_worker || role == Role::refund_worker) {
            housekeeping = std::make_unique<HousekeepingService>(
                database, finance, candoo.get(), config.finance, config.app.timezone,
                config.candoo.verification_minutes);
        }
    }

    Role role;
    config::Config config;
    const Database& database;
    FinanceService& finance;
    RedisRateLimiter& rate_limiter;
    std::string owner;
    std::unique_ptr<KafkaProducer> producer;
    std::unique_ptr<KafkaConsumer> consumer;
    std::unique_ptr<CandooAdapter> candoo;
    std::unique_ptr<OutboxService> outbox;
    std::unique_ptr<InboxService> inbox;
    std::unique_ptr<SubmissionService> submission;
    std::unique_ptr<StatusService> status;
    std::unique_ptr<HousekeepingService> housekeeping;
    std::optional<std::chrono::steady_clock::time_point> next_submission_flush;
    std::chrono::steady_clock::time_point last_recovery{};
    std::chrono::steady_clock::time_point last_inbound{};
    std::optional<std::chrono::steady_clock::time_point> last_reconciliation;
    std::optional<std::chrono::system_clock::time_point> last_refund;
    bool refund_pending{false};
};

WorkerService::WorkerService(const Role role, const config::Config& config,
                             const Database& database, FinanceService& finance,
                             RedisRateLimiter& rate_limiter)
    : impl_{std::make_unique<Impl>(role, config, database, finance, rate_limiter)} {}
WorkerService::~WorkerService() = default;

void WorkerService::run_once(JobContext& context) {
    const auto now = std::chrono::steady_clock::now();
    if (impl_->outbox) {
        impl_->outbox->relay_once(context.operation(), impl_->owner);
    }
    if (impl_->inbox) {
        for (int index = 0; index < impl_->config.candoo.max_batch_size; ++index) {
            const auto consumed = impl_->inbox->consume_once(
                context.operation(), std::chrono::milliseconds{index == 0 ? 100 : 0});
            if (consumed == 0) {
                break;
            }
        }
    }
    if (impl_->submission && now >= impl_->next_submission_flush.value_or(now)) {
        impl_->submission->submit_once(context.operation(), impl_->owner);
        impl_->next_submission_flush =
            now + std::chrono::milliseconds{impl_->config.candoo.batch_flush_ms};
    }
    if (impl_->status) {
        impl_->status->poll_once(context.operation(), impl_->owner);
    }
    if (impl_->housekeeping &&
        (impl_->role == Role::submit_worker || impl_->role == Role::status_worker) &&
        now - impl_->last_recovery >= std::chrono::seconds{30}) {
        impl_->housekeeping->recover_once(context.operation(), impl_->owner);
        impl_->last_recovery = now;
    }
    if (impl_->housekeeping && impl_->role == Role::inbound_sync_worker &&
        now - impl_->last_inbound >= std::chrono::seconds{60}) {
        impl_->housekeeping->inbound_once(context.operation(), impl_->owner);
        impl_->last_inbound = now;
    }
    if (impl_->housekeeping && impl_->role == Role::refund_worker) {
        if (refund_due(impl_->config.finance, impl_->last_refund)) {
            impl_->refund_pending = true;
        }
        if (impl_->refund_pending &&
            impl_->housekeeping->refund_once(context.operation(), impl_->owner) == 0) {
            impl_->refund_pending = false;
            impl_->last_refund = std::chrono::system_clock::now();
        }
        if (now - impl_->last_reconciliation.value_or(now - std::chrono::hours{1}) >=
            std::chrono::hours{1}) {
            static_cast<void>(
                impl_->housekeeping->reconcile_once(context.operation(), impl_->owner));
            impl_->last_reconciliation = now;
        }
    }
}

void WorkerService::close(const OperationContext& context) {
    if (impl_->consumer) {
        impl_->consumer->close();
    }
    if (impl_->role == Role::refund_worker || impl_->role == Role::inbound_sync_worker) {
        release_singleton(impl_->database, context, std::string{role_name(impl_->role)},
                          impl_->owner);
    }
}

}  // namespace jazebeh
