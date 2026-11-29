#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "faulttwin/chaos/analysis.hpp"
#include "faulttwin/chaos/fault_client.hpp"
#include "faulttwin/chaos/loadgen.hpp"
#include "faulttwin/chaos/scenario.hpp"
#include "faulttwin/collectors/pg_snapshot.hpp"
#include "faulttwin/core/logger.hpp"

namespace faulttwin::chaos {

/// Collects one snapshot of one node (a PgNodeCollector in production, a fake in tests).
using SnapshotFn = std::function<collectors::PgNodeSnapshot()>;

/// How the runner reaches one lab node.
struct NodeProbe {
    std::string node;
    SnapshotFn monitor;     ///< the monitored path (through the monitor proxy)
    SnapshotFn oracle;      ///< the ground-truth path (direct)
    SessionFactory verify;  ///< direct ft_workload session for the integrity checks
};

struct ExperimentIo {
    std::vector<NodeProbe> nodes;  ///< the scenario's primary first, then its replicas in order
    SessionFactory workload;       ///< writer sessions (client path, through the client proxy)
    FaultControl* faults{nullptr};
};

struct RunOptions {
    std::uint32_t run_index{1};
    std::filesystem::path out_dir;  ///< the run's directory is out_dir/<scenario>/run-NN
    std::string git_commit{"unknown"};
    std::string environment{"unknown"};  ///< label recorded in the manifest
    std::chrono::seconds horizon{60};    ///< prediction horizon of onset_within_horizon
    std::chrono::seconds preflight_timeout{180};
    std::chrono::seconds detection_grace{30};
    std::chrono::milliseconds controller_margin{
        10000};  ///< controller deadline = duration + margin
    std::chrono::seconds converge_timeout{60};
};

/// One row of a campaign index.
struct RunSummary {
    std::string run_id;
    std::string scenario_id;
    std::string category;
    std::string configuration_hash;
    std::uint32_t run_index{0};
    std::filesystem::path directory;
    bool valid{false};
    std::string invalid_reason;
    bool expected_failure{false};
    bool observed_failure{false};
    std::vector<FailureReason> observed_reasons;
    bool reproduced{false};  ///< observed outcome matches the expected outcome
    std::size_t steps{0};
    std::size_t steps_detected{0};
    std::size_t episodes{0};
    std::size_t episodes_detected{0};
    std::uint64_t baseline_alerts{0};
    bool recovery_evaluated{false};
    bool recovered{false};
    std::optional<double> recovery_seconds;
    bool integrity_checked{false};
    bool no_acknowledged_write_lost{false};
    bool replicas_converged{false};
    bool single_primary{false};
    bool all_faults_reverted{false};
    std::uint64_t acked{0};
    std::uint64_t in_doubt{0};
    std::size_t ticks{0};
};

/// Runs one scenario once against the lab and writes its dataset (ADR-0024):
/// preflight (no active faults, healthy cluster), baseline, faults applied and reverted on
/// schedule through ft-faultctl, recovery watch, convergence, integrity checks, then labels,
/// detections and files. Never throws for lab failures: a run that cannot be carried out is
/// recorded as invalid with the reason.
[[nodiscard]] RunSummary run_experiment(const ScenarioSpec& spec, ExperimentIo& io,
                                        const RunOptions& options, core::Logger& logger);

/// Builds the ground-truth tick of one second from oracle snapshots (primary first) and the
/// load generator's counters. Exposed for tests.
[[nodiscard]] OracleTick oracle_tick(
    WallTime at, const std::optional<collectors::PgNodeSnapshot>& primary,
    const std::vector<std::pair<std::string, std::optional<collectors::PgNodeSnapshot>>>& replicas,
    const SecondStats* stats);

/// CSV field: quoted when it contains a comma, quote or newline.
[[nodiscard]] std::string csv_field(std::string_view text);

/// Campaign index (index.csv) and summary (campaign.json) over many runs.
void write_campaign_files(const std::filesystem::path& out_dir, const std::vector<RunSummary>& runs,
                          std::size_t scenarios, std::size_t distinct_configurations,
                          const std::string& git_commit, const std::string& environment);

}  // namespace faulttwin::chaos
