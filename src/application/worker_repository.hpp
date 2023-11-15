#pragma once

#include <string>

#include "adapters/postgresql.hpp"
#include "domain/context.hpp"

namespace jazebeh {

[[nodiscard]] bool acquire_singleton(const Database& database, const OperationContext& context,
                                     const std::string& role, const std::string& owner);
void release_singleton(const Database& database, const OperationContext& context,
                       const std::string& role, const std::string& owner);
void insert_worker_event(SqlTransaction& transaction, const OperationContext& context,
                         const std::string& event_type, const std::string& message_id,
                         const std::string& tenant_id, const std::string& status,
                         const std::string& correlation_id);

}  // namespace jazebeh
