#include "faulttwin/faults/lab_config.hpp"

#include <set>
#include <utility>

#include "faulttwin/telemetry/node_id.hpp"

namespace faulttwin::faults {
namespace {

const std::string* string_member(const core::JsonValue& object, std::string_view key) {
    const auto* v = object.find(key);
    return v != nullptr ? v->as_string() : nullptr;
}

bool valid_name(std::string_view text) {
    return !telemetry::check_node_id(text).has_value();
}

}  // namespace

const std::optional<std::string>& LabNode::proxy(NetworkPath path) const noexcept {
    switch (path) {
        case NetworkPath::kClient:
            return client_proxy;
        case NetworkPath::kReplication:
            return replication_proxy;
        case NetworkPath::kMonitor:
            return monitor_proxy;
    }
    return monitor_proxy;
}

const LabNode* LabConfig::find(std::string_view node) const noexcept {
    for (const auto& n : nodes) {
        if (n.node == node) {
            return &n;
        }
    }
    return nullptr;
}

namespace {

struct Seen {
    std::set<std::string> names;
    std::set<std::string> services;
    std::set<std::string> proxies;
    std::size_t primaries{0};
};

std::string parse_limits(const core::JsonValue& root, LabConfig& config) {
    if (const auto* v = root.find("max_duration_s")) {
        const auto n = json_uint(
            *v, static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::seconds>(kMaxFaultDurationCeiling)
                        .count()));
        if (!n || *n == 0) {
            return "max_duration_s must be an integer in [1, 1800]";
        }
        config.max_duration = std::chrono::seconds{static_cast<std::int64_t>(*n)};
    }
    if (const auto* v = root.find("max_active_faults")) {
        const auto n = json_uint(*v, 16);
        if (!n || *n == 0) {
            return "max_active_faults must be an integer in [1, 16]";
        }
        config.max_active_faults = static_cast<std::size_t>(*n);
    }
    return {};
}

std::string parse_header(const core::JsonValue& root, LabConfig& config) {
    const auto* schema = string_member(root, "schema");
    if (schema == nullptr || *schema != "faulttwin.lab-targets.v1") {
        return "lab config schema must be faulttwin.lab-targets.v1";
    }
    const auto take = [&root](std::string_view key, std::string& out) -> bool {
        const auto* s = string_member(root, key);
        if (s == nullptr || s->empty() || !valid_name(*s)) {
            return false;
        }
        out = *s;
        return true;
    };
    if (!take("compose_project", config.compose_project) || !take("network", config.network) ||
        !take("toxiproxy_service", config.toxiproxy_service)) {
        return "compose_project, network and toxiproxy_service must be names";
    }
    const auto* admin = string_member(root, "toxiproxy_admin");
    if (admin == nullptr) {
        return "toxiproxy_admin is required";
    }
    auto endpoint = parse_loopback_endpoint(*admin);
    if (!endpoint) {
        return "toxiproxy_admin must be a 127.0.0.0/8 address with a port";
    }
    config.toxiproxy_admin = *endpoint;
    return parse_limits(root, config);
}

std::string parse_proxies(const core::JsonValue& proxies, LabNode& node, Seen& seen) {
    const auto* object = proxies.as_object();
    if (object == nullptr) {
        return "node " + node.node + ": proxies must be an object";
    }
    for (const auto& [path_name, proxy] : *object) {
        const auto path = network_path_from_string(path_name);
        const auto* proxy_name = proxy.as_string();
        if (!path || proxy_name == nullptr || !valid_name(*proxy_name)) {
            return "node " + node.node + ": bad proxy entry " + path_name;
        }
        if (*path == NetworkPath::kReplication && node.role == LabNodeRole::kPrimary) {
            return "node " + node.node + ": a primary has no replication proxy";
        }
        if (!seen.proxies.insert(*proxy_name).second) {
            return "proxy " + *proxy_name + " is listed twice";
        }
        switch (*path) {
            case NetworkPath::kClient:
                node.client_proxy = *proxy_name;
                break;
            case NetworkPath::kReplication:
                node.replication_proxy = *proxy_name;
                break;
            case NetworkPath::kMonitor:
                node.monitor_proxy = *proxy_name;
                break;
        }
    }
    return {};
}

std::string parse_node(const core::JsonValue& entry, LabConfig& config, Seen& seen) {
    LabNode node;
    const auto* name = string_member(entry, "node");
    const auto* service = string_member(entry, "service");
    const auto* role = string_member(entry, "role");
    if (name == nullptr || service == nullptr || role == nullptr || !valid_name(*name) ||
        !valid_name(*service)) {
        return "every node needs node, service and role";
    }
    node.node = *name;
    node.service = *service;
    if (*role == "primary") {
        node.role = LabNodeRole::kPrimary;
        ++seen.primaries;
    } else if (*role == "replica") {
        node.role = LabNodeRole::kReplica;
    } else {
        return "node " + *name + ": role must be primary or replica";
    }
    if (const auto* p = entry.find("proxies")) {
        auto error = parse_proxies(*p, node, seen);
        if (!error.empty()) {
            return error;
        }
    }
    if (!seen.names.insert(node.node).second || !seen.services.insert(node.service).second) {
        return "node or service " + node.node + " is listed twice";
    }
    if (node.service == config.toxiproxy_service) {
        return "the toxiproxy service cannot be a fault target";
    }
    config.nodes.push_back(std::move(node));
    return {};
}

}  // namespace

std::variant<LabConfig, std::string> lab_config_from_json(std::string_view text) {
    auto parsed = core::parse_json(text);
    if (auto* error = std::get_if<core::JsonError>(&parsed)) {
        return "lab config is not valid JSON at byte " + std::to_string(error->offset) + ": " +
               error->message;
    }
    const auto& root = std::get<core::JsonValue>(parsed);
    const auto* object = root.as_object();
    if (object == nullptr) {
        return std::string("lab config must be a JSON object");
    }
    LabConfig config;
    if (auto error = parse_header(root, config); !error.empty()) {
        return error;
    }
    const auto* nodes = root.find("nodes");
    const auto* entries = nodes != nullptr ? nodes->as_array() : nullptr;
    if (entries == nullptr || entries->empty()) {
        return std::string("nodes must be a non-empty array");
    }
    Seen seen;
    for (const auto& entry : *entries) {
        if (auto error = parse_node(entry, config, seen); !error.empty()) {
            return error;
        }
    }
    if (seen.primaries != 1) {
        return std::string("exactly one node must have role primary");
    }
    static const std::set<std::string> kKnown{
        "schema",         "compose_project",   "network", "toxiproxy_admin", "toxiproxy_service",
        "max_duration_s", "max_active_faults", "nodes",   "comment"};
    for (const auto& [key, unused] : *object) {
        if (!kKnown.contains(key)) {
            return "unknown field " + key;
        }
    }
    return config;
}

}  // namespace faulttwin::faults
