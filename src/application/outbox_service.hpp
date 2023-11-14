#pragma once

#include "adapters/kafka.hpp"
#include "adapters/postgresql.hpp"

namespace jazebeh {

class OutboxService {
   public:
    OutboxService(const Database& database, KafkaProducer& producer);
    int relay_once(const OperationContext& context, const std::string& owner);

   private:
    const Database& database_;
    KafkaProducer& producer_;
};

}  // namespace jazebeh
