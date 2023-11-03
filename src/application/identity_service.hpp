#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "adapters/postgresql.hpp"
#include "domain/context.hpp"

namespace jazebeh {

struct AuthenticatedKey {
    std::string key_id;
    std::string tenant_id;
    std::set<std::string> scopes;
    int requests_per_second{0};
    int burst{0};

    [[nodiscard]] bool has_scope(std::string_view scope) const;
};

class IdentityService {
   public:
    explicit IdentityService(const Database& database);

    [[nodiscard]] std::optional<AuthenticatedKey> authenticate(const OperationContext& context,
                                                               const std::string& api_key);
    [[nodiscard]] nlohmann::json execute_admin(const OperationContext& context,
                                               const std::string& command,
                                               const nlohmann::json& input,
                                               const std::string& operator_name,
                                               const std::string& reason);
    [[nodiscard]] nlohmann::json list_senders(const OperationContext& context,
                                              const std::string& tenant_id) const;
    [[nodiscard]] nlohmann::json tenant_status(const OperationContext& context,
                                               const std::string& tenant_id) const;
    [[nodiscard]] std::pair<int, int> default_ip_rate_limit(const OperationContext& context) const;

   private:
    const Database& database_;
};

void validate_admin_identity(const std::string& operator_name, const std::string& reason);
void insert_audit(SqlTransaction& transaction, const OperationContext& context,
                  const std::string& operator_name, const std::string& reason,
                  const std::string& action, const std::string& entity_type,
                  const std::string& entity_id, const std::optional<std::string>& tenant_id,
                  const nlohmann::json& details = nlohmann::json::object());

}  // namespace jazebeh
