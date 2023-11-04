#include "application/service_error.hpp"

namespace jazebeh {

ServiceError::ServiceError(const int http_status, std::string code, const std::string& message)
    : std::runtime_error{message}, http_status_{http_status}, code_{std::move(code)} {}

int ServiceError::http_status() const noexcept { return http_status_; }
const std::string& ServiceError::code() const noexcept { return code_; }

}  // namespace jazebeh
