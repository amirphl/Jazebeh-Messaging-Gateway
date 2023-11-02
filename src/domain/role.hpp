#pragma once

#include <string_view>

namespace jazebeh {

enum class Role {
    api,
    outbox_relay,
    submit_worker,
    status_worker,
    inbound_sync_worker,
    refund_worker,
    admin,
};

Role parse_role(std::string_view value);
[[nodiscard]] std::string_view role_name(Role role) noexcept;

}  // namespace jazebeh
