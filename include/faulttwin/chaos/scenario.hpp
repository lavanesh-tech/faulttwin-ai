#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "faulttwin/faults/fault.hpp"

namespace faulttwin::chaos {

using std::chrono::milliseconds;
using std::chrono::seconds;

/// Reasons a tick is labelled a failure (overview §6.4: an SLO is breached). Measured by the
/// ground-truth path (load generator + direct oracle connections), never by the monitored
/// path, so a monitoring outage is not a database failure.
enum class FailureReason : std::uint8_t {
    kWriteAvailability,   ///< acknowledged writes / offered writes below the threshold
    kWriteLatency,        ///< client-side p99 write latency above the threshold
    kPrimaryUnavailable,  ///< the oracle cannot reach the primary
    kReplicaUnavailable,  ///< the oracle cannot reach a replica
    kReplicaLag,          ///< a replica is behind by more than the time or byte threshold
};
inline constexpr std::size_t kFailureReasonCount = 5;
inline constexpr std::array<FailureReason, kFailureReasonCount> kAllFailureReasons{
    FailureReason::kWriteAvailability, FailureReason::kWriteLatency,
    FailureReason::kPrimaryUnavailable, FailureReason::kReplicaUnavailable,
    FailureReason::kReplicaLag};
[[nodiscard]] std::string_view to_string(FailureReason reason) noexcept;
[[nodiscard]] std::optional<FailureReason> failure_reason_from_string(
    std::string_view text) noexcept;

enum class Invariant : std::uint8_t {
    kNoAcknowledgedWriteLost,  ///< every write the load generator saw acknowledged is on the
                               ///< primary
    kReplicasConverge,         ///< after recovery each replica holds exactly the primary's rows
    kSinglePrimary,            ///< exactly one node is out of recovery at the end
    kAllFaultsReverted,        ///< the controller reports no active fault at the end
};
[[nodiscard]] std::string_view to_string(Invariant invariant) noexcept;
[[nodiscard]] std::optional<Invariant> invariant_from_string(std::string_view text) noexcept;

struct TopologySpec {
    std::string primary;
    std::vector<std::string> replicas;
};

struct WorkloadSpec {
    std::uint32_t clients{4};          ///< 1-32 writer connections (client path)
    std::uint32_t rate_per_client{5};  ///< 1-100 transactions per second each
    std::uint32_t payload_bytes{64};   ///< 16-4096 bytes per row
};

struct TimelineSpec {
    seconds baseline{20};      ///< healthy period before the first fault
    seconds max_recovery{60};  ///< observation after the last revert, at most
    seconds tail{10};          ///< kept after recovery is detected
};

struct FaultStep {
    std::string id;  ///< unique within the scenario
    faults::FaultKind kind{faults::FaultKind::kNetworkLatency};
    std::string target;
    std::optional<faults::NetworkPath> path;
    faults::FaultParams params;
    milliseconds start{0};  ///< offset from the end of the baseline
    milliseconds duration{0};
};

struct FailureDefinition {
    double write_availability_below{0.9};
    double p99_latency_ms_above{500.0};
    double replica_lag_seconds_above{10.0};
    double replica_lag_bytes_above{16.0 * 1024.0 * 1024.0};
    seconds node_unavailable_for{5};  ///< consecutive seconds a node must be unreachable
    seconds sustain{5};               ///< consecutive seconds for the other conditions
};

struct RecoveryCriteria {
    seconds within{60};
    double write_availability_at_least{0.98};
    double replica_lag_bytes_below{1024.0 * 1024.0};
    bool all_nodes_up{true};
    seconds hold{5};  ///< the criteria must hold this long
};

struct ExpectedOutcome {
    bool failure{false};
    std::vector<FailureReason> reasons;  ///< reasons that must all be observed
};

/// A chaos scenario file (schema "faulttwin.scenario.v1"). The ten Module G fields are
/// id, topology, workload, faults, seed, ground_truth, failure_definition, invariants,
/// recovery_criteria and expected_outcome; every run records the actual ground-truth
/// timestamps and the actual outcome next to its dataset (outcome.json).
struct ScenarioSpec {
    std::string id;
    std::string description;
    std::string
        category;  ///< network | database | replication | resource | workload | telemetry | overlap
    TopologySpec topology;
    WorkloadSpec workload;
    std::uint64_t seed{0};
    TimelineSpec timeline;
    std::vector<FaultStep> faults;
    std::vector<std::string> ground_truth_events;  ///< which events the run timestamps
    FailureDefinition failure;
    std::vector<Invariant> invariants;
    RecoveryCriteria recovery;
    ExpectedOutcome expected;
};

/// The ground-truth events a run can record.
inline constexpr std::array<std::string_view, 7> kGroundTruthEvents{
    "fault_applied", "fault_reverted",  "failure_onset",     "failure_end",
    "recovered",     "detection_fired", "detection_resolved"};

/// Parses and validates one scenario file. All fields are required; unknown fields are errors.
[[nodiscard]] std::variant<ScenarioSpec, std::string> scenario_from_json(std::string_view text);

/// Canonical JSON (fixed member order, no whitespace): the bytes that are hashed and copied
/// into each run directory.
[[nodiscard]] std::string scenario_json(const ScenarioSpec& spec);

/// The configuration that makes two scenarios "the same experiment": topology, workload,
/// timeline, fault steps (ids excluded) and failure definition. Ids, descriptions, seeds and
/// expectations are not part of it, so renaming a scenario does not create a new configuration.
[[nodiscard]] std::string configuration_key(const ScenarioSpec& spec);
[[nodiscard]] std::string configuration_hash(const ScenarioSpec& spec);

/// End of the last fault step, measured from the end of the baseline.
[[nodiscard]] milliseconds fault_phase_length(const ScenarioSpec& spec);

/// Per-run seed: SplitMix64 of (scenario seed, run index); stable across platforms.
[[nodiscard]] std::uint64_t run_seed(std::uint64_t scenario_seed, std::uint32_t run_index) noexcept;

}  // namespace faulttwin::chaos
