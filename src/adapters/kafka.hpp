#pragma once

#include <librdkafka/rdkafka.h>

#include <memory>
#include <string>
#include <vector>

#include "application/config.hpp"
#include "domain/context.hpp"

namespace jazebeh {

class KafkaProducer {
   public:
    explicit KafkaProducer(const config::Kafka& config);
    ~KafkaProducer();
    KafkaProducer(const KafkaProducer&) = delete;
    KafkaProducer& operator=(const KafkaProducer&) = delete;

    [[nodiscard]] bool publish(const OperationContext& context, const std::string& topic,
                               const std::string& key, const std::string& payload);

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class KafkaMessage {
   public:
    KafkaMessage(rd_kafka_t* consumer, rd_kafka_message_t* message);
    ~KafkaMessage();
    KafkaMessage(const KafkaMessage&) = delete;
    KafkaMessage& operator=(const KafkaMessage&) = delete;

    [[nodiscard]] std::string topic() const;
    [[nodiscard]] std::string key() const;
    [[nodiscard]] std::string payload() const;
    [[nodiscard]] int partition() const;
    [[nodiscard]] std::int64_t offset() const;
    void preserve_retry_offset() noexcept;
    [[nodiscard]] bool seek_for_retry() noexcept;
    void commit(const OperationContext& context);

   private:
    rd_kafka_t* consumer_;
    rd_kafka_message_t* message_;
};

class KafkaConsumer {
   public:
    KafkaConsumer(const config::Kafka& config, const std::string& consumer_name,
                  const std::vector<std::string>& topics);
    ~KafkaConsumer();
    KafkaConsumer(const KafkaConsumer&) = delete;
    KafkaConsumer& operator=(const KafkaConsumer&) = delete;

    [[nodiscard]] std::unique_ptr<KafkaMessage> poll(const OperationContext& context,
                                                     std::chrono::milliseconds timeout);
    void reset();
    void close();

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    config::Kafka config_;
    std::string consumer_name_;
    std::vector<std::string> topics_;
    void connect();
};

}  // namespace jazebeh
