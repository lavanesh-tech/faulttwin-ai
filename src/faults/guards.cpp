#include "faulttwin/faults/guards.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <algorithm>

namespace faulttwin::faults {
namespace {

/// Constant-time comparison: the time taken does not depend on where the first differing
/// byte is (it does depend on the lengths, which are not secret here: tokens are 64 hex).
bool same_secret(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff = static_cast<unsigned char>(
            diff | (static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i])));
    }
    return diff == 0;
}

GuardResult pass(GuardId id, std::string detail) {
    return {id, true, std::move(detail)};
}
GuardResult fail(GuardId id, std::string detail) {
    return {id, false, std::move(detail)};
}

/// Guard 2 for one container.
std::pair<GuardResult, GuardResult> label_guards(const LabConfig& config, const ContainerFacts& c,
                                                 std::string_view what) {
    const std::string prefix(what);
    if (!c.found) {
        const std::string reason =
            prefix + " container not found" + (c.error.empty() ? std::string() : ": " + c.error);
        return {fail(GuardId::kTargetLabel, reason), fail(GuardId::kComposeProject, reason)};
    }
    const auto role = c.labels.find(config.role_label_key);
    GuardResult label =
        role != c.labels.end() && role->second == config.role_label_value
            ? pass(GuardId::kTargetLabel,
                   prefix + " has " + config.role_label_key + "=" + config.role_label_value)
            : fail(GuardId::kTargetLabel, prefix + " lacks label " + config.role_label_key + "=" +
                                              config.role_label_value);
    const auto project = c.labels.find("com.docker.compose.project");
    GuardResult compose =
        project != c.labels.end() && project->second == config.compose_project
            ? pass(GuardId::kComposeProject,
                   prefix + " is in Compose project " + config.compose_project)
            : fail(GuardId::kComposeProject,
                   prefix + " is not in Compose project " + config.compose_project);
    return {std::move(label), std::move(compose)};
}

/// Guard 3 for one container: attached to the lab network only, with a private IPv4.
/// A stopped container has no addresses; that is acceptable only for reverting, which does
/// not go through the guards.
GuardResult network_guard(const LabConfig& config, const ContainerFacts& c, std::string_view what) {
    const std::string prefix(what);
    if (!c.found) {
        return fail(GuardId::kLabNetwork, prefix + " container not found");
    }
    if (c.networks.empty()) {
        return fail(GuardId::kLabNetwork, prefix + " is on no network (not running?)");
    }
    for (const auto& [network, ip] : c.networks) {
        std::string detail = prefix;
        if (network != config.network) {
            detail.append(" is attached to network ").append(network).append(", not only ");
            detail += config.network;
            return fail(GuardId::kLabNetwork, std::move(detail));
        }
        if (!is_private_ipv4(ip)) {
            detail.append(" address '").append(ip).append("' is not a private IPv4 address");
            return fail(GuardId::kLabNetwork, std::move(detail));
        }
    }
    return pass(GuardId::kLabNetwork,
                prefix + " is only on " + config.network + " with a private address");
}

}  // namespace

std::string_view to_string(GuardId id) noexcept {
    switch (id) {
        case GuardId::kLabEnvironment:
            return "lab_environment";
        case GuardId::kLabToken:
            return "lab_token";
        case GuardId::kKnownTarget:
            return "known_target";
        case GuardId::kTargetLabel:
            return "target_label";
        case GuardId::kComposeProject:
            return "compose_project";
        case GuardId::kLabNetwork:
            return "lab_network";
        case GuardId::kLabGuc:
            return "lab_guc";
        case GuardId::kToxiproxy:
            return "toxiproxy";
        case GuardId::kDuration:
            return "duration";
        case GuardId::kOneFaultPerTarget:
            return "one_fault_per_target";
        case GuardId::kActiveLimit:
            return "active_limit";
    }
    return "unknown";
}

bool is_private_ipv4(std::string_view text) noexcept {
    const std::string s(text);
    in_addr addr{};
    if (::inet_pton(AF_INET, s.c_str(), &addr) != 1) {
        return false;
    }
    const std::uint32_t ip = ntohl(addr.s_addr);
    const auto in = [ip](std::uint32_t net, int bits) {
        const std::uint32_t mask = bits == 0 ? 0U : (~0U << (32 - bits));
        return (ip & mask) == (net & mask);
    };
    return in(0x0A000000U, 8) || in(0xAC100000U, 12) || in(0xC0A80000U, 16) || in(0xA9FE0000U, 16);
}

namespace {

GuardResult environment_guard(const GuardInput& input) {
    if (input.environment == "lab") {
        return pass(GuardId::kLabEnvironment, "FAULTTWIN_ENV=lab");
    }
    if (input.environment) {
        return fail(GuardId::kLabEnvironment, "FAULTTWIN_ENV is '" + *input.environment + "'");
    }
    return fail(GuardId::kLabEnvironment, "FAULTTWIN_ENV is not set");
}

GuardResult token_guard(const GuardInput& input) {
    const auto& t = input.token;
    if (!t.exists) {
        return fail(GuardId::kLabToken, "lab token file does not exist");
    }
    if (!t.regular_file) {
        return fail(GuardId::kLabToken, "lab token path is not a regular file");
    }
    if (!t.private_mode) {
        return fail(GuardId::kLabToken, "lab token file is readable by group or others");
    }
    if (!t.owned_by_us) {
        return fail(GuardId::kLabToken, "lab token file is owned by another user");
    }
    if (t.contents.size() < 32) {
        return fail(GuardId::kLabToken, "lab token is shorter than 32 characters");
    }
    if (input.presented_token.empty()) {
        return fail(GuardId::kLabToken, "no bearer token presented");
    }
    if (!same_secret(input.presented_token, t.contents)) {
        return fail(GuardId::kLabToken, "presented token does not match the lab token");
    }
    return pass(GuardId::kLabToken, "token matches the private lab token file");
}

/// Allow-list: the target and path must be configured.
GuardResult known_target_guard(const GuardInput& input, const FaultRequest& request,
                               const std::optional<NetworkPath>& path) {
    if (input.node == nullptr) {
        return fail(GuardId::kKnownTarget,
                    "target '" + request.target + "' is not in the lab config");
    }
    if (path && !input.node->proxy(*path)) {
        return fail(GuardId::kKnownTarget, "target '" + request.target + "' has no " +
                                               std::string(to_string(*path)) + " proxy");
    }
    if (!input.path_known) {
        return fail(GuardId::kKnownTarget, "path not configured");
    }
    if (request.kind == FaultKind::kReplicationStall && input.node->role != LabNodeRole::kReplica) {
        return fail(GuardId::kKnownTarget, "replication_stall needs a replica target");
    }
    if (!is_controller_kind(request.kind)) {
        return fail(GuardId::kKnownTarget,
                    std::string(to_string(request.kind)) + " is not a controller fault");
    }
    return pass(GuardId::kKnownTarget, "target '" + request.target + "' is allow-listed");
}

GuardResult guc_guard(const LabConfig& config, const GuardInput& input) {
    if (!input.guc.checked) {
        std::string detail = "faulttwin.lab could not be checked";
        if (!input.guc.error.empty()) {
            detail.append(": ").append(input.guc.error);
        }
        return fail(GuardId::kLabGuc, std::move(detail));
    }
    if (input.guc.value == "on") {
        return pass(GuardId::kLabGuc, config.guc_name + " = on");
    }
    return fail(GuardId::kLabGuc,
                config.guc_name + " is '" + input.guc.value.value_or("") + "', not 'on'");
}

std::string upstream_of(const LabConfig& config, const std::string& service) {
    return service + ":" + std::to_string(config.postgres_port);
}

/// Toxiproxy (network faults): the proxy container passes guards 2 and 3 as well, and the
/// proxy forwards to the target node (so a proxy name cannot be used to reach another host).
GuardResult toxiproxy_guard(const LabConfig& config, const GuardInput& input, NetworkPath path) {
    if (!input.proxy_container || !input.proxy) {
        return fail(GuardId::kToxiproxy, "proxy facts not gathered");
    }
    auto [plabel, pcompose] = label_guards(config, *input.proxy_container, "toxiproxy");
    auto pnet = network_guard(config, *input.proxy_container, "toxiproxy");
    for (const auto* g : {&plabel, &pcompose, &pnet}) {
        if (!g->passed) {
            return fail(GuardId::kToxiproxy, g->detail);
        }
    }
    // The monitor proxy forwards to the target node; the replication and client proxies of
    // every node forward to the primary.
    std::string want;
    if (path == NetworkPath::kMonitor) {
        want = input.node != nullptr ? upstream_of(config, input.node->service) : std::string();
    } else {
        for (const auto& n : config.nodes) {
            if (n.role == LabNodeRole::kPrimary) {
                want = upstream_of(config, n.service);
            }
        }
    }
    if (!input.proxy->found) {
        return fail(GuardId::kToxiproxy, "proxy not found: " + input.proxy->error);
    }
    if (input.proxy->upstream != want) {
        return fail(GuardId::kToxiproxy,
                    "proxy upstream is '" + input.proxy->upstream + "', expected '" + want + "'");
    }
    return pass(GuardId::kToxiproxy, "proxy forwards to " + want);
}

GuardResult duration_guard(const LabConfig& config, const GuardInput& input) {
    const auto ms = std::to_string(input.duration.count());
    if (input.duration > std::chrono::milliseconds{0} && input.duration <= config.max_duration) {
        return pass(GuardId::kDuration, "duration " + ms + " ms within the maximum");
    }
    return fail(GuardId::kDuration, "duration " + ms + " ms exceeds the maximum of " +
                                        std::to_string(config.max_duration.count()) + " ms");
}

}  // namespace

std::vector<GuardResult> evaluate_guards(const LabConfig& config, const GuardInput& input,
                                         const FaultRequest& request) {
    std::vector<GuardResult> out;
    // 1. Environment and token, then the allow-list.
    out.push_back(environment_guard(input));
    out.push_back(token_guard(input));
    const auto path = effective_path(request);
    out.push_back(known_target_guard(input, request, path));

    // 2. and 3. on the target container, 4. the GUC on the target server, then Toxiproxy.
    auto [label, compose] = label_guards(config, input.container, "target");
    out.push_back(std::move(label));
    out.push_back(std::move(compose));
    out.push_back(network_guard(config, input.container, "target"));
    out.push_back(guc_guard(config, input));
    if (path) {
        out.push_back(toxiproxy_guard(config, input, *path));
    }

    // 5. Duration, one fault per target, bounded number of faults.
    out.push_back(duration_guard(config, input));
    out.push_back(
        input.active_on_target == 0
            ? pass(GuardId::kOneFaultPerTarget, "no active fault on the target")
            : fail(GuardId::kOneFaultPerTarget, "the target already has an active fault"));
    out.push_back(
        input.active_total < config.max_active_faults
            ? pass(GuardId::kActiveLimit, std::to_string(input.active_total) + " active fault(s)")
            : fail(GuardId::kActiveLimit, "limit of " + std::to_string(config.max_active_faults) +
                                              " active faults reached"));
    return out;
}

bool all_passed(const std::vector<GuardResult>& results) noexcept {
    return !results.empty() &&
           std::ranges::all_of(results, [](const GuardResult& r) { return r.passed; });
}

}  // namespace faulttwin::faults
