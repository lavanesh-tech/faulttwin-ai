#include "faulttwin/eval/recovery.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "faulttwin/chaos/analysis.hpp"
#include "faulttwin/faults/fault.hpp"

namespace faulttwin::eval {

namespace {

double seconds(core::WallTime later, core::WallTime earlier) {
    return std::chrono::duration<double>(later - earlier).count();
}

/// "network_latency@client" for network faults (the path matters: client-path and
/// replication-path latency are different incidents), the bare kind otherwise.
std::string fault_group(const RunData& run) {
    if (run.faults.size() != 1) {
        return "overlap";
    }
    std::string group{faults::to_string(run.faults.front().kind)};
    for (const auto& step : run.spec.faults) {
        if (step.id == run.faults.front().step_id && step.path) {
            group += "@" + std::string{faults::to_string(*step.path)};
        }
    }
    return group;
}

void add_detection(RunTimeline& t, const RunData& run, core::WallTime first_apply,
                   std::chrono::seconds grace) {
    const auto coverage = chaos::detection_coverage(run.rule_detections, run.faults, run.episodes,
                                                    first_apply, grace);
    std::optional<core::WallTime> first;
    for (const auto& s : coverage.steps) {
        if (s.detected && s.first_detection && (!first || *s.first_detection < *first)) {
            first = s.first_detection;
        }
    }
    t.detected = first.has_value();
    if (first) {
        t.time_to_detect_s = seconds(*first, first_apply);
    }
    for (std::size_t i = 0; i < run.episodes.size(); ++i) {
        const auto& ep = run.episodes[i];
        const double duration = seconds(ep.end, ep.onset);
        const auto& cov = coverage.episodes[i];
        if (cov.detected && cov.first_detection) {
            t.impact_detected = true;
            t.undetected_impact_s +=
                std::clamp(seconds(*cov.first_detection, ep.onset), 0.0, duration);
        } else {
            t.undetected_impact_s += duration;
        }
    }
}

void add_workload(RunTimeline& t, const RunData& run, core::WallTime first_apply) {
    for (const auto& r : run.oracle) {
        if (r.at < first_apply) {
            continue;
        }
        t.offered += r.offered;
        t.unserved += r.offered > r.ok ? r.offered - r.ok : 0;
        t.failed += r.failed;
        if (r.offered > 0 && r.ok == 0) {
            t.write_downtime_s += 1.0;  // oracle rows are one-second ticks (ADR-0024)
        }
        if (r.p99_ms && (!t.worst_p99_ms || *r.p99_ms > *t.worst_p99_ms)) {
            t.worst_p99_ms = r.p99_ms;
        }
    }
}

void add_recovery(RunTimeline& t, const RunData& run, core::WallTime first_apply) {
    const auto& o = run.outcome;
    t.recovered = o.recovery_evaluated && o.recovered;
    if (t.recovered) {
        t.time_to_recover_s = o.recovery_seconds;
        if (o.recovered_at) {
            t.time_to_restore_s = seconds(*o.recovered_at, first_apply);
        }
    }
    const double rto = std::chrono::duration<double>(run.spec.recovery.within).count();
    t.rto_met = t.recovered && t.time_to_recover_s.has_value() && *t.time_to_recover_s <= rto;
    t.rpo_met = o.no_acknowledged_write_lost;
    t.integrity_ok = o.no_acknowledged_write_lost && o.replicas_converge && o.single_primary &&
                     o.all_faults_reverted;
}

void push(std::vector<double>& v, const std::optional<double>& x) {
    if (x) {
        v.push_back(*x);
    }
}

}  // namespace

RunTimeline run_timeline(const RunData& run, std::chrono::seconds grace) {
    RunTimeline t;
    t.run_id = run.entry.run_id;
    t.scenario_id = run.entry.scenario_id;
    t.category = run.entry.category;
    t.run_index = run.entry.run_index;
    t.fault_group = fault_group(run);
    if (run.faults.empty()) {
        return t;
    }
    const auto first_apply =
        std::ranges::min_element(run.faults, {}, &chaos::FaultWindow::applied_at)->applied_at;
    const auto last_revert =
        std::ranges::max_element(run.faults, {}, &chaos::FaultWindow::reverted_at)->reverted_at;
    t.fault_s = seconds(last_revert, first_apply);
    t.impact = !run.episodes.empty();
    for (const auto& ep : run.episodes) {
        t.impact_s += seconds(ep.end, ep.onset);
    }
    if (t.impact) {
        const auto onset =
            std::ranges::min_element(run.episodes, {}, &chaos::FailureEpisode::onset)->onset;
        t.time_to_impact_s = seconds(onset, first_apply);
    }
    add_detection(t, run, first_apply, grace);
    add_workload(t, run, first_apply);
    add_recovery(t, run, first_apply);
    return t;
}

void GroupStats::add(const RunTimeline& t) {
    ++runs;
    impact_runs += t.impact ? 1U : 0U;
    detected_runs += t.detected ? 1U : 0U;
    impact_detected_runs += t.impact_detected ? 1U : 0U;
    recovered_runs += t.recovered ? 1U : 0U;
    rto_met_runs += t.rto_met ? 1U : 0U;
    rpo_met_runs += t.rpo_met ? 1U : 0U;
    integrity_ok_runs += t.integrity_ok ? 1U : 0U;
    impact_s += t.impact_s;
    undetected_impact_s += t.undetected_impact_s;
    write_downtime_s += t.write_downtime_s;
    offered += t.offered;
    unserved += t.unserved;
    push(time_to_detect_s, t.time_to_detect_s);
    push(time_to_impact_s, t.time_to_impact_s);
    push(time_to_recover_s, t.time_to_recover_s);
    push(time_to_restore_s, t.time_to_restore_s);
}

std::optional<double> median(std::vector<double> values) {
    if (values.empty()) {
        return std::nullopt;
    }
    std::ranges::sort(values);
    const std::size_t n = values.size();
    return n % 2 == 1 ? values[n / 2] : (values[(n / 2) - 1] + values[n / 2]) / 2.0;
}

std::optional<double> mean(const std::vector<double>& values) {
    if (values.empty()) {
        return std::nullopt;
    }
    return std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
}

std::optional<double> maximum(const std::vector<double>& values) {
    if (values.empty()) {
        return std::nullopt;
    }
    return *std::ranges::max_element(values);
}

Evaluation evaluate(const std::vector<RunData>& runs, std::chrono::seconds grace) {
    Evaluation out;
    for (const auto& run : runs) {
        auto t = run_timeline(run, grace);
        out.total.add(t);
        out.by_fault[t.fault_group].add(t);
        out.by_category[t.category].add(t);
        out.runs.push_back(std::move(t));
    }
    return out;
}

}  // namespace faulttwin::eval
