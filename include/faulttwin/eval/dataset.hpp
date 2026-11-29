#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "faulttwin/chaos/analysis.hpp"
#include "faulttwin/chaos/scenario.hpp"
#include "faulttwin/core/time.hpp"
#include "faulttwin/detection/rule_engine.hpp"

namespace faulttwin::eval {

/// Splits one CSV line (RFC 4180 quoting, as the Phase 6 writer produces it).
[[nodiscard]] std::vector<std::string> split_csv_line(std::string_view line);

/// One row of a Phase 6 campaign index.csv.
struct IndexEntry {
    std::string run_id;
    std::string scenario_id;
    std::string category;
    std::uint32_t run_index{0};
    std::string directory;  ///< relative to the datasets directory
    bool valid{false};
};

[[nodiscard]] std::variant<std::vector<IndexEntry>, std::string> read_index(
    const std::filesystem::path& datasets_dir);

/// One second of one run: its ground-truth label (labels.csv).
struct TickData {
    std::size_t tick{0};
    core::WallTime at;         ///< tick time from labels.csv
    bool fault_active{false};  ///< a fault step was in effect (labels.csv active_steps)
    bool failure{false};       ///< users were affected (labels.csv failure, from the oracle)
};

/// One second of the ground-truth (oracle) path: what the load generator's writers saw.
struct OracleRow {
    core::WallTime at;
    std::uint64_t offered{0};
    std::uint64_t ok{0};
    std::uint64_t failed{0};
    std::uint64_t in_doubt{0};
    std::optional<double> p99_ms;
    bool primary_up{false};
};

/// Recovery and invariant results recorded in outcome.json.
struct OutcomeFacts {
    bool recovery_evaluated{false};
    bool recovered{false};
    std::optional<core::WallTime> recovered_at;
    std::optional<double> recovery_seconds;  ///< recovered_at - last revert
    bool no_acknowledged_write_lost{false};
    bool replicas_converge{false};
    bool single_primary{false};
    bool all_faults_reverted{false};
};

/// A Phase 6 run reloaded from its dataset directory (ADR-0024 file set).
struct RunData {
    IndexEntry entry;
    chaos::ScenarioSpec spec;
    std::vector<std::string> nodes;  ///< primary, then replicas in scenario order
    std::vector<TickData> ticks;
    std::vector<OracleRow> oracle;
    OutcomeFacts outcome;
    std::vector<chaos::FaultWindow> faults;             ///< from outcome.json ground truth
    std::vector<chaos::FailureEpisode> episodes;        ///< from outcome.json ground truth
    std::vector<detection::Detection> rule_detections;  ///< the live rules (detections.jsonl)
};

[[nodiscard]] std::variant<RunData, std::string> load_run(const std::filesystem::path& datasets_dir,
                                                          const IndexEntry& entry);

}  // namespace faulttwin::eval
