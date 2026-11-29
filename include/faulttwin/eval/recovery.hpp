#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "faulttwin/eval/dataset.hpp"

namespace faulttwin::eval {

/// The incident timeline of one chaos run (ADR-0025). All durations are in seconds and are
/// measured from ground truth: fault times from the fault controller, impact from the oracle
/// path and the load generator, detection from the live Phase 4 rules. Nothing is estimated.
struct RunTimeline {
    std::string run_id;
    std::string scenario_id;
    std::string category;
    std::string fault_group;  ///< the fault kind, or "overlap" for a run with several faults
    std::uint32_t run_index{0};

    double fault_s{0.0};                     ///< first apply -> last revert
    bool impact{false};                      ///< at least one failure episode (users were affected)
    double impact_s{0.0};                    ///< total duration of the failure episodes
    std::optional<double> time_to_impact_s;  ///< first episode onset - first fault apply
    bool detected{false};  ///< a rule alert fired for a fault step (Phase 6 definition)
    std::optional<double> time_to_detect_s;  ///< MON-DETLAT: first such alert - first apply
    bool impact_detected{false};             ///< an alert fired for a failure episode
    double undetected_impact_s{0.0};         ///< impact seconds before the first episode alert
    double write_downtime_s{0.0};  ///< REC-DT: seconds with writes offered but none served
    std::optional<double> time_to_recover_s;  ///< last revert -> recovery criteria hold
    std::optional<double> time_to_restore_s;  ///< first apply -> recovery criteria hold
    bool recovered{false};
    bool rto_met{false};        ///< recovered within the scenario's recovery window
    bool rpo_met{false};        ///< no acknowledged write lost (RPO = 0)
    bool integrity_ok{false};   ///< all four Phase 6 invariants held
    std::uint64_t offered{0};   ///< writes offered from the first fault to the end of the run
    std::uint64_t unserved{0};  ///< offered - acknowledged in that span
    std::uint64_t failed{0};
    std::optional<double> worst_p99_ms;
};

[[nodiscard]] RunTimeline run_timeline(const RunData& run, std::chrono::seconds grace);

/// Aggregates over a group of runs (a fault kind, a category or all runs).
struct GroupStats {
    std::uint64_t runs{0};
    std::uint64_t impact_runs{0};
    std::uint64_t detected_runs{0};
    std::uint64_t impact_detected_runs{0};
    std::uint64_t recovered_runs{0};
    std::uint64_t rto_met_runs{0};
    std::uint64_t rpo_met_runs{0};
    std::uint64_t integrity_ok_runs{0};
    double impact_s{0.0};
    double undetected_impact_s{0.0};
    double write_downtime_s{0.0};
    std::uint64_t offered{0};
    std::uint64_t unserved{0};
    std::vector<double> time_to_detect_s;   ///< detected runs only
    std::vector<double> time_to_impact_s;   ///< impact runs only
    std::vector<double> time_to_recover_s;  ///< recovered runs only
    std::vector<double> time_to_restore_s;  ///< recovered runs only

    void add(const RunTimeline& t);
};

/// Median of a sample (mean of the two middle values for an even count); nullopt when empty.
[[nodiscard]] std::optional<double> median(std::vector<double> values);
[[nodiscard]] std::optional<double> mean(const std::vector<double>& values);
[[nodiscard]] std::optional<double> maximum(const std::vector<double>& values);

struct Evaluation {
    std::vector<RunTimeline> runs;
    GroupStats total;
    std::map<std::string, GroupStats> by_fault;
    std::map<std::string, GroupStats> by_category;
};

[[nodiscard]] Evaluation evaluate(const std::vector<RunData>& runs, std::chrono::seconds grace);

}  // namespace faulttwin::eval
