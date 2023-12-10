#pragma once

#include "adapters/kafka.hpp"
#include "adapters/postgresql.hpp"

namespace jazebeh {

class InboxService {
   public:
    InboxService(const Database& database, KafkaConsumer& consumer);
    int consume_once(const OperationContext& context,
                     std::chrono::milliseconds poll_timeout = std::chrono::milliseconds{100});

   private:
    const Database& database_;
    KafkaConsumer& consumer_;
    bool needs_reset_{false};
};

}  // namespace jazebeh
