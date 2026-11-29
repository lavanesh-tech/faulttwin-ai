#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "faulttwin/faults/fault.hpp"
#include "faulttwin/faults/lab_config.hpp"

namespace faulttwin::faults {

/// The environment guards of overview §6.9. A fault is applied only if every guard passes;
/// each evaluation, pass or fail, goes to the audit log.
enum class GuardId : std::uint8_t {
    kLabEnvironment,     ///< 1. process started with FAULTTWIN_ENV=lab
    kLabToken,           ///< 1. lab token file exists, is private, and matches the caller's token
    kKnownTarget,        ///< the target and path exist in the allow-listed lab config
    kTargetLabel,        ///< 2. container carries faulttwin.role=lab-target
    kComposeProject,     ///< 2. container belongs to the allow-listed Compose project
    kLabNetwork,         ///< 3. container is only on the lab network, with a private address
    kLabGuc,             ///< 4. the PostgreSQL server reports faulttwin.lab = on
    kToxiproxy,          ///< network faults: proxy container labelled, upstream is the target
    kDuration,           ///< 5. duration within the configured maximum
    kOneFaultPerTarget,  ///< 5. no other active fault on the same target
    kActiveLimit,        ///< 5. bounded number of active faults
};
[[nodiscard]] std::string_view to_string(GuardId id) noexcept;

struct GuardResult {
    GuardId id{GuardId::kLabEnvironment};
    bool passed{false};
    std::string detail;
};

/// What the controller found out about the lab token file.
struct TokenFacts {
    bool exists{false};
    bool regular_file{false};
    bool private_mode{false};  ///< no group/other permission bits
    bool owned_by_us{false};
    std::string contents;  ///< trimmed of trailing whitespace; never logged
};

/// What docker inspect reported about a container.
struct ContainerFacts {
    bool found{false};
    std::string id;
    bool running{false};
    bool paused{false};
    std::map<std::string, std::string> labels;
    std::vector<std::pair<std::string, std::string>> networks;  ///< (network name, IPv4)
    std::int64_t nano_cpus{0};
    std::string error;
};

struct GucFacts {
    bool checked{false};
    std::optional<std::string> value;
    std::string error;
};

struct ProxyFacts {
    bool found{false};
    std::string upstream;  ///< "pg-primary:5432"
    bool enabled{true};
    std::string error;
};

/// Everything the guards look at for one request, gathered before evaluation so that
/// evaluation itself is a pure function (and every guard can be tested failing on its own).
struct GuardInput {
    std::optional<std::string> environment;  ///< FAULTTWIN_ENV captured at startup
    TokenFacts token;
    std::string presented_token;   ///< from the caller's Authorization header
    const LabNode* node{nullptr};  ///< nullptr when the target is unknown
    bool path_known{true};
    ContainerFacts container;                       ///< the target node's container
    GucFacts guc;                                   ///< checked on the target node
    std::optional<ContainerFacts> proxy_container;  ///< network faults only
    std::optional<ProxyFacts> proxy;                ///< network faults only
    std::chrono::milliseconds duration{0};
    std::size_t active_on_target{0};
    std::size_t active_total{0};
};

/// Evaluates every guard (none is skipped after a failure, so the audit record is complete).
/// Facts that the controller could not gather because an earlier fact was missing (for
/// example no container) make the dependent guards fail with a reason.
[[nodiscard]] std::vector<GuardResult> evaluate_guards(const LabConfig& config,
                                                       const GuardInput& input,
                                                       const FaultRequest& request);

[[nodiscard]] bool all_passed(const std::vector<GuardResult>& results) noexcept;

/// 10/8, 172.16/12, 192.168/16 (RFC 1918) and 169.254/16 (link-local). Loopback is not a
/// container address and is rejected.
[[nodiscard]] bool is_private_ipv4(std::string_view text) noexcept;

}  // namespace faulttwin::faults
