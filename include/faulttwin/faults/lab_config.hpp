#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "faulttwin/faults/fault.hpp"
#include "faulttwin/faults/http_client.hpp"

namespace faulttwin::faults {

enum class LabNodeRole : std::uint8_t { kPrimary, kReplica };

/// One lab node as ft-faultctl knows it. The container is found by its Compose labels
/// (project + service), never by a name taken from a request.
struct LabNode {
    std::string node;     ///< "pg-replica-1"
    std::string service;  ///< Compose service name
    LabNodeRole role{LabNodeRole::kReplica};
    std::optional<std::string> client_proxy;  ///< Toxiproxy proxy names per path
    std::optional<std::string> replication_proxy;
    std::optional<std::string> monitor_proxy;

    [[nodiscard]] const std::optional<std::string>& proxy(NetworkPath path) const noexcept;
};

/// ft-faultctl's allow-list (lab/faultctl/lab-targets.json). Everything a fault may touch is
/// named here; a request can only pick from it.
struct LabConfig {
    std::string compose_project{"faulttwin-lab"};
    std::string network{"faulttwin-lab"};  ///< the only network targets may be on
    std::string role_label_key{"faulttwin.role"};
    std::string role_label_value{"lab-target"};
    std::string guc_name{"faulttwin.lab"};
    LoopbackEndpoint toxiproxy_admin{"127.0.0.1", 58474};
    std::string toxiproxy_service{"toxiproxy"};
    std::uint16_t postgres_port{5432};  ///< upstream port every proxy must point at
    std::chrono::milliseconds max_duration{std::chrono::minutes{5}};
    std::size_t max_active_faults{4};
    std::vector<LabNode> nodes;

    [[nodiscard]] const LabNode* find(std::string_view node) const noexcept;
};

/// Parses and checks the configuration (schema "faulttwin.lab-targets.v1"): unique node and
/// service names, proxies only on the paths that make sense for the role, a loopback admin
/// endpoint, max_duration within the hard ceiling.
[[nodiscard]] std::variant<LabConfig, std::string> lab_config_from_json(std::string_view text);

}  // namespace faulttwin::faults
