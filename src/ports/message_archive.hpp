#pragma once

#include <nlohmann/json.hpp>

#include "adapters/postgresql.hpp"

namespace jazebeh {

class IMessageArchive {
   public:
    virtual ~IMessageArchive() = default;
    [[nodiscard]] virtual nlohmann::json execute_admin(const OperationContext& context,
                                                       const std::string& command,
                                                       const nlohmann::json& input,
                                                       const std::string& operator_name,
                                                       const std::string& reason) = 0;
};

class FilesystemMessageArchive final : public IMessageArchive {
   public:
    FilesystemMessageArchive(const Database& database, config::Retention config);
    [[nodiscard]] nlohmann::json execute_admin(const OperationContext& context,
                                               const std::string& command,
                                               const nlohmann::json& input,
                                               const std::string& operator_name,
                                               const std::string& reason) override;

   private:
    const Database& database_;
    config::Retention config_;
};

}  // namespace jazebeh
