#pragma once

#include <stdexcept>
#include <string>

namespace jazebeh {

class ServiceError : public std::runtime_error {
   public:
    ServiceError(int http_status, std::string code, const std::string& message);

    [[nodiscard]] int http_status() const noexcept;
    [[nodiscard]] const std::string& code() const noexcept;

   private:
    int http_status_;
    std::string code_;
};

}  // namespace jazebeh
