#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "faulttwin/core/json.hpp"

namespace faulttwin::faults {

/// Every fault FaultTwin can inject (master specification, Module G). The controller turns
/// each kind into a fixed, enumerated action; nothing in a request is ever executed as text.
enum class FaultKind : std::uint8_t {
    kNetworkLatency,       ///< Toxiproxy latency toxic on a path (delay + jitter)
    kNetworkBandwidth,     ///< Toxiproxy bandwidth toxic (KB/s) on a path
    kNetworkInterruption,  ///< Toxiproxy proxy disabled: connections cut, new ones refused
    kConnectionReset,      ///< Toxiproxy reset_peer toxic: connections reset (TCP RST)
    kTelemetryLoss,        ///< Toxiproxy timeout toxic on the monitor path: the observer goes blind
    kNodeCrash,            ///< SIGKILL of the PostgreSQL container; revert starts it again
    kNodeStop,             ///< clean shutdown (docker stop); revert starts it again
    kNodePause,            ///< container frozen (docker pause); revert unpauses it
    kReplicationStall,     ///< WAL replay paused on a replica; revert resumes it
    kCpuPressure,          ///< busy loops in the container, optionally a lower CPU quota
    kMemoryPressure,       ///< a process in the container holds N MiB
    kDiskIoPressure,       ///< repeated N MiB synchronous writes in the container
    kWorkloadSpike,        ///< extra clients from the load generator (runner side, unprivileged)
};
inline constexpr std::size_t kFaultKindCount = 13;
inline constexpr std::array<FaultKind, kFaultKindCount> kAllFaultKinds{
    FaultKind::kNetworkLatency,  FaultKind::kNetworkBandwidth, FaultKind::kNetworkInterruption,
    FaultKind::kConnectionReset, FaultKind::kTelemetryLoss,    FaultKind::kNodeCrash,
    FaultKind::kNodeStop,        FaultKind::kNodePause,        FaultKind::kReplicationStall,
    FaultKind::kCpuPressure,     FaultKind::kMemoryPressure,   FaultKind::kDiskIoPressure,
    FaultKind::kWorkloadSpike,
};
[[nodiscard]] std::string_view to_string(FaultKind kind) noexcept;
[[nodiscard]] std::optional<FaultKind> fault_kind_from_string(std::string_view text) noexcept;

/// Which connections a network fault affects. Each path has its own Toxiproxy proxy, so a
/// fault on one path leaves the others alone (overview §6.9, ADR-0023).
enum class NetworkPath : std::uint8_t {
    kClient,       ///< load generator -> primary (what applications see)
    kReplication,  ///< replica WAL receiver -> primary
    kMonitor,      ///< FaultTwin's collectors -> node (what the monitor sees)
};
[[nodiscard]] std::string_view to_string(NetworkPath path) noexcept;
[[nodiscard]] std::optional<NetworkPath> network_path_from_string(std::string_view text) noexcept;

[[nodiscard]] bool is_network_kind(FaultKind kind) noexcept;
/// True for kinds that ft-faultctl executes; kWorkloadSpike is executed by the runner.
[[nodiscard]] bool is_controller_kind(FaultKind kind) noexcept;

/// Numeric parameters. Which ones a kind requires or allows is fixed (validate_fault_params);
/// any other field present is an error, so a typo cannot silently become a default.
struct FaultParams {
    std::optional<std::uint32_t> latency_ms;       ///< network_latency: 1-10000
    std::optional<std::uint32_t> jitter_ms;        ///< network_latency: 0-latency_ms
    std::optional<std::uint32_t> rate_kbps;        ///< network_bandwidth: 1-1000000 (KB/s)
    std::optional<std::uint32_t> toxicity_pct;     ///< connection_reset: 1-100 (default 100)
    std::optional<std::uint32_t> workers;          ///< cpu_pressure: 1-8 busy loops
    std::optional<std::uint32_t> cpu_millicores;   ///< cpu_pressure: 50-8000, optional quota
    std::optional<std::uint32_t> memory_mb;        ///< memory_pressure: 16-1024
    std::optional<std::uint32_t> io_mb;            ///< disk_io_pressure: 16-1024 per write
    std::optional<std::uint32_t> clients;          ///< workload_spike: 1-64 extra clients
    std::optional<std::uint32_t> rate_per_client;  ///< workload_spike: 1-200 tx/s per client
    std::optional<std::uint32_t> query_rows;  ///< workload_spike: 0-10000000 rows scanned per tx
    friend bool operator==(const FaultParams&, const FaultParams&) = default;
};

/// One fault to inject. `target` is a lab node name ("pg-primary"); the controller maps it to
/// a container and proxies through its own allow-listed configuration, never through the
/// request.
struct FaultRequest {
    FaultKind kind{FaultKind::kNetworkLatency};
    std::string target;
    std::optional<NetworkPath> path;  ///< required for network kinds except telemetry_loss
    FaultParams params;
    std::chrono::milliseconds duration{0};
    std::string experiment_id;  ///< caller's run id, recorded in the audit log
    friend bool operator==(const FaultRequest&, const FaultRequest&) = default;
};

/// Hard bounds, independent of any configuration.
inline constexpr std::chrono::milliseconds kMinFaultDuration{1000};
inline constexpr std::chrono::milliseconds kMaxFaultDurationCeiling{std::chrono::minutes{30}};

/// The path a request effectively uses (telemetry_loss is always kMonitor).
[[nodiscard]] std::optional<NetworkPath> effective_path(const FaultRequest& request) noexcept;

/// Checks kind/parameter combinations and ranges; empty string when valid.
[[nodiscard]] std::string validate_fault_params(FaultKind kind,
                                                const std::optional<NetworkPath>& path,
                                                const FaultParams& params);
/// Full static check: target name syntax, duration bounds, experiment id syntax, parameters.
[[nodiscard]] std::string validate_fault_request(const FaultRequest& request);

/// Experiment ids and fault ids: 1-64 characters of [A-Za-z0-9._-].
[[nodiscard]] bool valid_identifier(std::string_view text) noexcept;

// ---- JSON --------------------------------------------------------------------------------

[[nodiscard]] std::string params_json(const FaultParams& params);
[[nodiscard]] std::string fault_request_json(const FaultRequest& request);

/// Parses {"kind","target","path"?,"params"?,"duration_ms","experiment_id"?}. Unknown members
/// are errors. The result is also checked with validate_fault_request.
[[nodiscard]] std::variant<FaultRequest, std::string> fault_request_from_json(
    const core::JsonValue& value);
/// Parses a params object; unknown members are errors.
[[nodiscard]] std::variant<FaultParams, std::string> params_from_json(const core::JsonValue& value);

/// Reads a JSON number that must be a non-negative integer no larger than `max`.
[[nodiscard]] std::optional<std::uint64_t> json_uint(const core::JsonValue& value,
                                                     std::uint64_t max);

}  // namespace faulttwin::faults
