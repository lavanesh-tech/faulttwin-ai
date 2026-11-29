#pragma once

#include <gtest/gtest.h>

#include <string>
#include <variant>

#include "faulttwin/faults/guards.hpp"
#include "faulttwin/faults/lab_config.hpp"

namespace faulttwin::faults::testing {

/// Same shape as lab/faultctl/lab-targets.json.
inline const char* const kLabTargetsJson = R"({
  "schema": "faulttwin.lab-targets.v1",
  "compose_project": "faulttwin-lab",
  "network": "faulttwin-lab",
  "toxiproxy_admin": "127.0.0.1:58474",
  "toxiproxy_service": "toxiproxy",
  "max_duration_s": 300,
  "max_active_faults": 4,
  "nodes": [
    {"node": "pg-primary", "service": "pg-primary", "role": "primary",
     "proxies": {"client": "client-pg-primary", "monitor": "monitor-pg-primary"}},
    {"node": "pg-replica-1", "service": "pg-replica-1", "role": "replica",
     "proxies": {"replication": "repl-pg-replica-1", "monitor": "monitor-pg-replica-1"}},
    {"node": "pg-replica-2", "service": "pg-replica-2", "role": "replica",
     "proxies": {"replication": "repl-pg-replica-2", "monitor": "monitor-pg-replica-2"}}
  ]
})";

inline LabConfig lab_config() {
    auto parsed = lab_config_from_json(kLabTargetsJson);
    if (auto* error = std::get_if<std::string>(&parsed)) {
        ADD_FAILURE() << *error;
        return {};
    }
    return std::get<LabConfig>(parsed);
}

inline const std::string kToken(64, 'a');

inline ContainerFacts lab_container(const std::string& service, const std::string& ip) {
    ContainerFacts c;
    c.found = true;
    c.id = "id-" + service;
    c.running = true;
    c.labels = {{"faulttwin.role", "lab-target"},
                {"com.docker.compose.project", "faulttwin-lab"},
                {"com.docker.compose.service", service}};
    c.networks = {{"faulttwin-lab", ip}};
    return c;
}

/// Facts under which every guard passes for `request` on `node`.
inline GuardInput passing_input(const LabConfig& config, const LabNode* node,
                                const FaultRequest& request) {
    GuardInput in;
    in.environment = "lab";
    in.token = {true, true, true, true, kToken};
    in.presented_token = kToken;
    in.node = node;
    in.container = lab_container(node != nullptr ? node->service : "x", "172.18.0.2");
    in.guc = {true, std::string("on"), {}};
    if (effective_path(request)) {
        in.proxy_container = lab_container(config.toxiproxy_service, "172.18.0.9");
        const bool monitor = effective_path(request) == NetworkPath::kMonitor;
        in.proxy = ProxyFacts{
            true,
            (monitor && node != nullptr ? node->service : "pg-primary") + std::string(":5432"),
            true,
            {}};
    }
    in.duration = request.duration;
    return in;
}

}  // namespace faulttwin::faults::testing
