#include "adapters/kafka.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace jazebeh {
namespace {

void set_config(rd_kafka_conf_t* config, const char* key, const std::string& value) {
    char error[256]{};
    if (rd_kafka_conf_set(config, key, value.c_str(), error, sizeof(error)) != RD_KAFKA_CONF_OK) {
        throw std::runtime_error{"invalid Kafka client configuration"};
    }
}

void apply_security(rd_kafka_conf_t* client_config, const config::Kafka& config) {
    set_config(client_config, "bootstrap.servers", config.brokers);
    set_config(client_config, "security.protocol", config.security_protocol);
    set_config(client_config, "socket.timeout.ms", std::to_string(config.connect_timeout_ms));
    if (!config.username.empty()) {
        set_config(client_config, "sasl.mechanism", config.sasl_mechanism);
        set_config(client_config, "sasl.username", config.username);
    }
    if (config.password.configured()) {
        set_config(client_config, "sasl.password", config.password.value());
    }
    if (!config.ca_file.empty()) {
        set_config(client_config, "ssl.ca.location", config.ca_file.string());
    }
}

struct DeliveryState {
    std::mutex mutex;
    std::condition_variable changed;
    bool completed{false};
    bool succeeded{false};
};

void delivery_callback(rd_kafka_t*, const rd_kafka_message_t* message, void*) {
    auto* holder = static_cast<std::shared_ptr<DeliveryState>*>(message->_private);
    if (holder == nullptr) {
        return;
    }
    {
        const std::lock_guard lock{(*holder)->mutex};
        (*holder)->succeeded = message->err == RD_KAFKA_RESP_ERR_NO_ERROR;
        (*holder)->completed = true;
    }
    (*holder)->changed.notify_all();
    delete holder;
}

}  // namespace

struct KafkaProducer::Impl {
    explicit Impl(const config::Kafka& config) {
        auto* client_config = rd_kafka_conf_new();
        if (client_config == nullptr) {
            throw std::runtime_error{"cannot allocate Kafka producer configuration"};
        }
        apply_security(client_config, config);
        set_config(client_config, "enable.idempotence", "true");
        set_config(client_config, "acks", "all");
        set_config(client_config, "allow.auto.create.topics", "false");
        set_config(client_config, "message.timeout.ms", "10000");
        set_config(client_config, "queue.buffering.max.ms", "5");
        rd_kafka_conf_set_dr_msg_cb(client_config, delivery_callback);
        char error[256]{};
        producer = rd_kafka_new(RD_KAFKA_PRODUCER, client_config, error, sizeof(error));
        if (producer == nullptr) {
            rd_kafka_conf_destroy(client_config);
            throw std::runtime_error{"cannot create Kafka producer"};
        }
        polling = std::thread{[this] {
            while (!stopping) {
                rd_kafka_poll(producer, 100);
            }
        }};
    }

    ~Impl() {
        if (producer != nullptr) {
            rd_kafka_flush(producer, 5000);
            stopping = true;
            if (polling.joinable()) {
                polling.join();
            }
            rd_kafka_destroy(producer);
        }
    }

    rd_kafka_t* producer{nullptr};
    std::thread polling;
    std::atomic_bool stopping{false};
};

KafkaProducer::KafkaProducer(const config::Kafka& config) : impl_{std::make_unique<Impl>(config)} {}
KafkaProducer::~KafkaProducer() = default;

bool KafkaProducer::publish(const OperationContext& context, const std::string& topic,
                            const std::string& key, const std::string& payload) {
    context.throw_if_cancelled();
    auto state = std::make_shared<DeliveryState>();
    auto* opaque = new std::shared_ptr<DeliveryState>{state};
    auto* kafka_topic = rd_kafka_topic_new(impl_->producer, topic.c_str(), nullptr);
    if (kafka_topic == nullptr) {
        delete opaque;
        return false;
    }
    const auto result = rd_kafka_produce(kafka_topic, RD_KAFKA_PARTITION_UA, RD_KAFKA_MSG_F_COPY,
                                         const_cast<char*>(payload.data()), payload.size(),
                                         key.data(), key.size(), opaque);
    rd_kafka_topic_destroy(kafka_topic);
    if (result != 0) {
        delete opaque;
        return false;
    }
    std::unique_lock lock{state->mutex};
    while (!state->completed) {
        if (state->changed.wait_for(lock, std::chrono::milliseconds{50}) ==
                std::cv_status::timeout &&
            context.remaining().count() == 0) {
            return false;
        }
        if (context.stop_token().stop_requested()) {
            return false;
        }
    }
    return state->succeeded;
}

struct KafkaConsumer::Impl {
    rd_kafka_t* consumer{nullptr};
    bool closed{false};
};

// Copies keep the public constructor consistent with the other client adapters.
// NOLINTNEXTLINE(modernize-pass-by-value)
KafkaConsumer::KafkaConsumer(const config::Kafka& config, const std::string& consumer_name,
                             const std::vector<std::string>& topics)
    : impl_{std::make_unique<Impl>()},
      config_{config},
      consumer_name_{consumer_name},
      topics_{topics} {
    connect();
}

void KafkaConsumer::connect() {
    const auto& config = config_;
    auto* client_config = rd_kafka_conf_new();
    if (client_config == nullptr) {
        throw std::runtime_error{"cannot allocate Kafka consumer configuration"};
    }
    apply_security(client_config, config);
    set_config(client_config, "group.id", config.consumer_group_prefix + "-" + consumer_name_);
    set_config(client_config, "enable.auto.commit", "false");
    set_config(client_config, "auto.offset.reset", config.initial_offset);
    set_config(client_config, "allow.auto.create.topics", "false");
    char error[256]{};
    impl_->consumer = rd_kafka_new(RD_KAFKA_CONSUMER, client_config, error, sizeof(error));
    if (impl_->consumer == nullptr) {
        rd_kafka_conf_destroy(client_config);
        throw std::runtime_error{"cannot create Kafka consumer"};
    }
    impl_->closed = false;
    auto* list = rd_kafka_topic_partition_list_new(static_cast<int>(topics_.size()));
    for (const auto& topic : topics_) {
        rd_kafka_topic_partition_list_add(list, topic.c_str(), RD_KAFKA_PARTITION_UA);
    }
    if (rd_kafka_subscribe(impl_->consumer, list) != RD_KAFKA_RESP_ERR_NO_ERROR) {
        rd_kafka_topic_partition_list_destroy(list);
        close();
        throw std::runtime_error{"cannot subscribe Kafka consumer"};
    }
    rd_kafka_topic_partition_list_destroy(list);
}

KafkaConsumer::~KafkaConsumer() { close(); }

void KafkaConsumer::reset() {
    close();
    // On retry, never skip an uncommitted first event for a fresh test group.
    config_.initial_offset = "earliest";
    connect();
}

std::unique_ptr<KafkaMessage> KafkaConsumer::poll(const OperationContext& context,
                                                  const std::chrono::milliseconds timeout) {
    context.throw_if_cancelled();
    if (impl_->closed) {
        return nullptr;
    }
    auto* message = rd_kafka_consumer_poll(impl_->consumer, static_cast<int>(timeout.count()));
    if (message == nullptr) {
        return nullptr;
    }
    if (message->err == RD_KAFKA_RESP_ERR__PARTITION_EOF) {
        rd_kafka_message_destroy(message);
        return nullptr;
    }
    if (message->err != RD_KAFKA_RESP_ERR_NO_ERROR) {
        rd_kafka_message_destroy(message);
        throw std::runtime_error{"Kafka consumer receive failed"};
    }
    return std::make_unique<KafkaMessage>(impl_->consumer, message);
}

void KafkaConsumer::close() {
    if (impl_->consumer != nullptr && !impl_->closed) {
        rd_kafka_consumer_close(impl_->consumer);
        rd_kafka_destroy(impl_->consumer);
        impl_->consumer = nullptr;
        impl_->closed = true;
    }
}

KafkaMessage::KafkaMessage(rd_kafka_t* consumer, rd_kafka_message_t* message)
    : consumer_{consumer}, message_{message} {}
KafkaMessage::~KafkaMessage() { rd_kafka_message_destroy(message_); }
std::string KafkaMessage::topic() const { return rd_kafka_topic_name(message_->rkt); }
std::string KafkaMessage::key() const {
    return message_->key == nullptr
               ? std::string{}
               : std::string{static_cast<const char*>(message_->key), message_->key_len};
}
std::string KafkaMessage::payload() const {
    return std::string{static_cast<const char*>(message_->payload), message_->len};
}
int KafkaMessage::partition() const { return message_->partition; }
std::int64_t KafkaMessage::offset() const { return message_->offset; }
bool KafkaMessage::seek_for_retry() noexcept {
    auto* offsets = rd_kafka_topic_partition_list_new(1);
    if (offsets == nullptr) {
        return false;
    }
    auto* item = rd_kafka_topic_partition_list_add(offsets, rd_kafka_topic_name(message_->rkt),
                                                   message_->partition);
    if (item == nullptr) {
        rd_kafka_topic_partition_list_destroy(offsets);
        return false;
    }
    item->offset = message_->offset;
    auto* error = rd_kafka_seek_partitions(consumer_, offsets, 3000);
    const bool success = error == nullptr && item->err == RD_KAFKA_RESP_ERR_NO_ERROR;
    if (error != nullptr) {
        rd_kafka_error_destroy(error);
    }
    rd_kafka_topic_partition_list_destroy(offsets);
    return success;
}
void KafkaMessage::preserve_retry_offset() noexcept {
    if (rd_kafka_assignment_lost(consumer_) != 0) {
        return;
    }
    auto* offsets = rd_kafka_topic_partition_list_new(1);
    if (offsets == nullptr) {
        return;
    }
    auto* item = rd_kafka_topic_partition_list_add(offsets, rd_kafka_topic_name(message_->rkt),
                                                   message_->partition);
    if (item == nullptr) {
        rd_kafka_topic_partition_list_destroy(offsets);
        return;
    }
    item->offset = message_->offset;
    // This commits the failing offset itself, so the record is read again.
    static_cast<void>(rd_kafka_commit(consumer_, offsets, 0));
    rd_kafka_topic_partition_list_destroy(offsets);
}
void KafkaMessage::commit(const OperationContext& context) {
    context.throw_if_cancelled();
    if (rd_kafka_commit_message(consumer_, message_, 0) != RD_KAFKA_RESP_ERR_NO_ERROR) {
        throw std::runtime_error{"Kafka offset commit failed"};
    }
    context.throw_if_cancelled();
}

}  // namespace jazebeh
