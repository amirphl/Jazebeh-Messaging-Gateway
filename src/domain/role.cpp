#include "domain/role.hpp"

#include <array>
#include <stdexcept>
#include <string>
#include <utility>

namespace jazebeh {

Role parse_role(const std::string_view value) {
    static constexpr std::array<std::pair<std::string_view, Role>, 7> roles{{
        {"api", Role::api},
        {"outbox-relay", Role::outbox_relay},
        {"submit-worker", Role::submit_worker},
        {"status-worker", Role::status_worker},
        {"inbound-sync-worker", Role::inbound_sync_worker},
        {"refund-worker", Role::refund_worker},
        {"admin", Role::admin},
    }};

    for (const auto& [name, role] : roles) {
        if (name == value) {
            return role;
        }
    }
    throw std::invalid_argument("invalid role '" + std::string{value} +
                                "'; expected api, outbox-relay, submit-worker, status-worker, "
                                "inbound-sync-worker, refund-worker or admin");
}

std::string_view role_name(const Role role) noexcept {
    switch (role) {
        case Role::api:
            return "api";
        case Role::outbox_relay:
            return "outbox-relay";
        case Role::submit_worker:
            return "submit-worker";
        case Role::status_worker:
            return "status-worker";
        case Role::inbound_sync_worker:
            return "inbound-sync-worker";
        case Role::refund_worker:
            return "refund-worker";
        case Role::admin:
            return "admin";
    }
    std::unreachable();
}

}  // namespace jazebeh
