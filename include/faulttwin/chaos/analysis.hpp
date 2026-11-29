#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "faulttwin/chaos/loadgen.hpp"
#include "faulttwin/chaos/scenario.hpp"
#include "faulttwin/core/time.hpp"
#include "faulttwin/detection/rule_engine.hpp"

namespace faulttwin::chaos {

using core::WallTime;

/// One second of ground truth: the direct ("oracle") view of every node plus what the load
/// generator's writers experienced. Neither depends on the monitored path.
struct OracleTick {
    WallTime at;
    bool primary_up{false};
    bool primary_is_primary{false};  ///< reachable and out of recovery
    struct Replica {
        std::string node;
        bool up{false};
        std::optional<double> lag_bytes;
        std::optional<double> lag_seconds;
    };
    std::vector<Replica> replicas;
    std::uint64_t offered{0};
    std::uint64_t ok{0};
    std::uint64_t failed{0};
    std::uint64_t in_doubt{0};
    std::optional<double> p50_ms;
    std::optional<double> p95_ms;
    std::optional<double> p99_ms;

    [[nodiscard]] std::optional<double> write_availability() const {
        if (offered == 0) {
            return std::nullopt;
        }
        return static_cast<double>(ok) / static_cast<double>(offered);
    }
};

/// When a fault step was really in effect (from the controller's timestamps).
struct FaultWindow {
    std::string step_id;
    faults::FaultKind kind{faults::FaultKind::kNetworkLatency};
    std::string target;
    WallTime applied_at;
    WallTime reverted_at;
};

enum class Phase : std::uint8_t { kBaseline, kFault, kRecovery };
[[nodiscard]] std::string_view to_string(Phase phase) noexcept;

struct TickLabel {
    std::size_t tick{0};
    WallTime at;
    Phase phase{Phase::kBaseline};
    bool failure{false};
    std::vector<FailureReason> reasons;
    std::vector<std::string> active_steps;
    bool onset_within_horizon{false};  ///< a failure episode starts in (at, at + horizon]
};

struct FailureEpisode {
    std::size_t first_tick{0};
    std::size_t last_tick{0};
    WallTime onset;
    WallTime end;  ///< exclusive: last failing tick + one tick
    std::vector<FailureReason> reasons;
};

struct LabelResult {
    std::vector<TickLabel> ticks;
    std::vector<FailureEpisode> episodes;
    std::vector<FailureReason> observed_reasons;  ///< in kAllFailureReasons order
};

/// Ground-truth labels (ADR-0024). A raw condition must hold for `sustain` consecutive ticks
/// (`node_unavailable_for` for unreachable nodes); every tick of such a run is a failure tick,
/// so onsets are back-dated to the first violating tick. Episodes are maximal runs of failure
/// ticks. `horizon` is the prediction horizon for onset_within_horizon.
[[nodiscard]] LabelResult label_ticks(const std::vector<OracleTick>& ticks,
                                      const FailureDefinition& definition,
                                      const std::vector<FaultWindow>& faults,
                                      std::chrono::milliseconds tick, std::chrono::seconds horizon);

struct RecoveryResult {
    bool evaluated{false};
    bool recovered{false};
    std::optional<WallTime> recovered_at;    ///< first tick of the first window that holds
    std::optional<double> recovery_seconds;  ///< recovered_at - last revert
};

/// Recovery: the first tick at or after `last_revert` from which, for `hold` consecutive ticks,
/// writes reach `write_availability_at_least`, every node is up (if required) and every replica
/// is within `replica_lag_bytes_below`. Successful if that tick is within `within`.
[[nodiscard]] RecoveryResult evaluate_recovery(const std::vector<OracleTick>& ticks,
                                               const RecoveryCriteria& criteria,
                                               WallTime last_revert,
                                               std::chrono::milliseconds tick);

struct StepCoverage {
    std::string step_id;
    bool detected{false};
    std::optional<WallTime> first_detection;
    std::string first_rule;
    std::string first_node;
    std::optional<double> latency_seconds;  ///< first detection - applied_at
};

struct EpisodeCoverage {
    std::size_t episode{0};
    bool detected{false};
    std::optional<WallTime> first_detection;
    std::optional<double> lead_seconds;  ///< onset - first detection (positive = before onset)
};

struct CoverageResult {
    std::vector<StepCoverage> steps;
    std::vector<EpisodeCoverage> episodes;
    std::uint64_t fired_total{0};
    std::uint64_t fired_in_baseline{0};  ///< alerts before the first fault: false alarms
};

/// Detection coverage of the Phase 4 rules on the monitored path. A step counts as detected
/// when any alert fires between its application and `grace` after its revert; an episode when
/// any alert fires between `grace` before its onset and `grace` after its end.
[[nodiscard]] CoverageResult detection_coverage(const std::vector<detection::Detection>& detections,
                                                const std::vector<FaultWindow>& faults,
                                                const std::vector<FailureEpisode>& episodes,
                                                std::optional<WallTime> first_fault,
                                                std::chrono::seconds grace);

struct IntegrityResult {
    std::uint64_t acked{0};
    std::uint64_t in_doubt{0};
    std::uint64_t primary_rows{0};
    std::uint64_t missing_acked{0};     ///< acknowledged but not on the primary: data loss
    std::uint64_t unexplained_rows{0};  ///< on the primary but neither acked nor in doubt
    std::uint64_t in_doubt_committed{0};
    bool no_acknowledged_write_lost{false};
};

/// Compares the writers' acknowledgements with the (client, seq) rows found on the primary.
[[nodiscard]] IntegrityResult check_integrity(
    const AckLog& acks, const std::vector<std::pair<std::uint32_t, std::uint64_t>>& primary_rows);

/// Exact nearest-rank percentiles of one second of latencies; fills p50/p95/p99.
void fill_latency(OracleTick& tick, const SecondStats& stats);

}  // namespace faulttwin::chaos
