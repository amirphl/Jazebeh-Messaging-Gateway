#pragma once

#include <nlohmann/json.hpp>

#include "adapters/postgresql.hpp"

namespace jazebeh {

class ReportingService {
   public:
    ReportingService(const Database& database, config::Reporting config);

    [[nodiscard]] nlohmann::json messages(const OperationContext& context,
                                          const std::string& tenant_id,
                                          const nlohmann::json& filters) const;
    [[nodiscard]] nlohmann::json summary(const OperationContext& context,
                                         const std::string& tenant_id,
                                         const nlohmann::json& filters) const;
    [[nodiscard]] nlohmann::json inbound(const OperationContext& context,
                                         const std::string& tenant_id,
                                         const nlohmann::json& filters) const;
    void refresh_rollups(const OperationContext& context, const std::string& operator_name,
                         const std::string& reason) const;

   private:
    const Database& database_;
    config::Reporting config_;
};

}  // namespace jazebeh
