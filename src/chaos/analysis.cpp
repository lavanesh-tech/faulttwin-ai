#include "faulttwin/chaos/analysis.hpp"

#include <algorithm>
#include <set>
#include <span>

namespace faulttwin::chaos {
namespace {

std::size_t ticks_for(std::chrono::milliseconds span, std::chrono::milliseconds tick) {
    const auto n = (span.count() + tick.count() - 1) / tick.count();
    return static_cast<std::size_t>(std::max<std::int64_t>(1, n));
}

/// Marks every tick that belongs to a run of at least `need` consecutive true values.
std::vector<bool> sustained(const std::vector<bool>& raw, std::size_t need) {
    std::vector<bool> out(raw.size(), false);
    std::size_t i = 0;
    while (i < raw.size()) {
        if (!raw[i]) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < raw.size() && raw[j]) {
            ++j;
        }
        if (j - i >= need) {
            for (std::size_t k = i; k < j; ++k) {
                out[k] = true;
            }
        }
        i = j;
    }
    return out;
}

double seconds_between(WallTime a, WallTime b) {
    return std::chrono::duration<double>(a - b).count();
}

}  // namespace

std::string_view to_string(Phase phase) noexcept {
    switch (phase) {
        case Phase::kBaseline:
            return "baseline";
        case Phase::kFault:
            return "fault";
        case Phase::kRecovery:
            return "recovery";
    }
    return "unknown";
}

void fill_latency(OracleTick& tick, const SecondStats& stats) {
    tick.p50_ms = percentile(stats.latency_ms, 50.0);
    tick.p95_ms = percentile(stats.latency_ms, 95.0);
    tick.p99_ms = percentile(stats.latency_ms, 99.0);
}

namespace {

using ReasonMatrix = std::vector<std::vector<bool>>;

/// Per tick and reason, whether the failure condition holds in that tick alone.
ReasonMatrix raw_reasons(const std::vector<OracleTick>& ticks, const FailureDefinition& d) {
    const std::size_t n = ticks.size();
    ReasonMatrix raw(kFailureReasonCount, std::vector<bool>(n, false));
    for (std::size_t i = 0; i < n; ++i) {
        const auto& t = ticks[i];
        const auto availability = t.write_availability();
        raw[0][i] = availability && *availability < d.write_availability_below;
        raw[1][i] = t.p99_ms && *t.p99_ms > d.p99_latency_ms_above;
        raw[2][i] = !t.primary_up;
        const auto lagging = [&d](const OracleTick::Replica& r) {
            return (r.lag_seconds && *r.lag_seconds > d.replica_lag_seconds_above) ||
                   (r.lag_bytes && *r.lag_bytes > d.replica_lag_bytes_above);
        };
        raw[3][i] =
            std::ranges::any_of(t.replicas, [](const OracleTick::Replica& r) { return !r.up; });
        raw[4][i] = std::ranges::any_of(t.replicas, lagging);
    }
    return raw;
}

Phase phase_of(WallTime at, WallTime end, const std::vector<FaultWindow>& faults) {
    if (faults.empty()) {
        return Phase::kBaseline;
    }
    WallTime first_apply = faults.front().applied_at;
    WallTime last_revert = faults.front().reverted_at;
    for (const auto& f : faults) {
        first_apply = std::min(first_apply, f.applied_at);
        last_revert = std::max(last_revert, f.reverted_at);
    }
    if (end <= first_apply) {
        return Phase::kBaseline;
    }
    return at < last_revert ? Phase::kFault : Phase::kRecovery;
}

std::vector<FailureEpisode> find_episodes(const std::vector<OracleTick>& ticks,
                                          const std::vector<TickLabel>& labels,
                                          std::chrono::milliseconds tick) {
    std::vector<FailureEpisode> episodes;
    const std::size_t n = labels.size();
    std::size_t i = 0;
    while (i < n) {
        if (!labels[i].failure) {
            ++i;
            continue;
        }
        std::size_t j = i;
        std::set<std::size_t> reasons;
        for (; j < n && labels[j].failure; ++j) {
            for (const auto r : labels[j].reasons) {
                reasons.insert(static_cast<std::size_t>(r));
            }
        }
        FailureEpisode e;
        e.first_tick = i;
        e.last_tick = j - 1;
        e.onset = ticks[i].at;
        e.end = ticks[j - 1].at + tick;
        for (const auto r : reasons) {
            e.reasons.push_back(kAllFailureReasons.at(r));
        }
        episodes.push_back(std::move(e));
        i = j;
    }
    return episodes;
}

}  // namespace

LabelResult label_ticks(const std::vector<OracleTick>& ticks, const FailureDefinition& d,
                        const std::vector<FaultWindow>& faults, std::chrono::milliseconds tick,
                        std::chrono::seconds horizon) {
    const std::size_t n = ticks.size();
    const auto raw = raw_reasons(ticks, d);
    const std::size_t sustain = ticks_for(d.sustain, tick);
    const std::size_t unavailable = ticks_for(d.node_unavailable_for, tick);
    ReasonMatrix held(kFailureReasonCount);
    for (std::size_t r = 0; r < kFailureReasonCount; ++r) {
        held[r] = sustained(raw[r], (r == 2 || r == 3) ? unavailable : sustain);
    }

    LabelResult out;
    out.ticks.resize(n);
    std::set<std::size_t> observed;
    for (std::size_t i = 0; i < n; ++i) {
        auto& l = out.ticks[i];
        l.tick = i;
        l.at = ticks[i].at;
        // A tick covers [at, at + tick); it belongs to the fault phase, and a step is active
        // in it, when the fault window overlaps any part of it.
        const auto end = l.at + tick;
        l.phase = phase_of(l.at, end, faults);
        for (const auto& f : faults) {
            if (end > f.applied_at && l.at < f.reverted_at) {
                l.active_steps.push_back(f.step_id);
            }
        }
        for (std::size_t r = 0; r < kFailureReasonCount; ++r) {
            if (held[r][i]) {
                l.reasons.push_back(kAllFailureReasons.at(r));
                observed.insert(r);
            }
        }
        l.failure = !l.reasons.empty();
    }
    for (const auto r : observed) {
        out.observed_reasons.push_back(kAllFailureReasons.at(r));
    }
    out.episodes = find_episodes(ticks, out.ticks, tick);
    for (auto& l : out.ticks) {
        l.onset_within_horizon = std::ranges::any_of(out.episodes, [&](const FailureEpisode& e) {
            return e.onset > l.at && e.onset <= l.at + horizon;
        });
    }
    return out;
}

namespace {

bool healthy_tick(const OracleTick& t, const RecoveryCriteria& c) {
    const auto availability = t.write_availability();
    if (!availability || *availability < c.write_availability_at_least) {
        return false;
    }
    if (c.all_nodes_up && !t.primary_up) {
        return false;
    }
    const auto replica_ok = [&c](const OracleTick::Replica& r) {
        return (!c.all_nodes_up || r.up) && r.lag_bytes &&
               *r.lag_bytes <= c.replica_lag_bytes_below;
    };
    return std::ranges::all_of(t.replicas, replica_ok) && t.primary_is_primary;
}

}  // namespace

RecoveryResult evaluate_recovery(const std::vector<OracleTick>& ticks, const RecoveryCriteria& c,
                                 WallTime last_revert, std::chrono::milliseconds tick) {
    RecoveryResult out;
    out.evaluated = true;
    const std::size_t hold = ticks_for(c.hold, tick);
    for (std::size_t i = 0; i < ticks.size(); ++i) {
        if (ticks[i].at < last_revert) {
            continue;
        }
        if (i + hold > ticks.size()) {
            break;
        }
        const auto window = std::span(ticks).subspan(i, hold);
        if (std::ranges::all_of(window, [&c](const OracleTick& t) { return healthy_tick(t, c); })) {
            const double elapsed = std::max(0.0, seconds_between(ticks[i].at, last_revert));
            out.recovered_at = ticks[i].at;
            out.recovery_seconds = elapsed;
            out.recovered = elapsed <= static_cast<double>(c.within.count());
            return out;
        }
    }
    return out;
}

CoverageResult detection_coverage(const std::vector<detection::Detection>& detections,
                                  const std::vector<FaultWindow>& faults,
                                  const std::vector<FailureEpisode>& episodes,
                                  std::optional<WallTime> first_fault, std::chrono::seconds grace) {
    CoverageResult out;
    std::vector<const detection::Detection*> fired;
    for (const auto& d : detections) {
        if (d.kind == detection::DetectionKind::kFired) {
            fired.push_back(&d);
            ++out.fired_total;
            if (!first_fault || d.at < *first_fault) {
                ++out.fired_in_baseline;
            }
        }
    }
    std::ranges::sort(fired, [](const auto* a, const auto* b) { return a->at < b->at; });
    for (const auto& f : faults) {
        StepCoverage s;
        s.step_id = f.step_id;
        for (const auto* d : fired) {
            if (d->at >= f.applied_at && d->at <= f.reverted_at + grace) {
                s.detected = true;
                s.first_detection = d->at;
                s.first_rule = d->rule_id;
                s.first_node = d->node;
                s.latency_seconds = seconds_between(d->at, f.applied_at);
                break;
            }
        }
        out.steps.push_back(std::move(s));
    }
    for (std::size_t i = 0; i < episodes.size(); ++i) {
        EpisodeCoverage e;
        e.episode = i;
        for (const auto* d : fired) {
            if (d->at >= episodes[i].onset - grace && d->at <= episodes[i].end + grace) {
                e.detected = true;
                e.first_detection = d->at;
                e.lead_seconds = seconds_between(episodes[i].onset, d->at);
                break;
            }
        }
        out.episodes.push_back(e);
    }
    return out;
}

IntegrityResult check_integrity(
    const AckLog& acks, const std::vector<std::pair<std::uint32_t, std::uint64_t>>& primary_rows) {
    IntegrityResult out;
    const std::set<std::pair<std::uint32_t, std::uint64_t>> present(primary_rows.begin(),
                                                                    primary_rows.end());
    out.primary_rows = present.size();
    std::set<std::pair<std::uint32_t, std::uint64_t>> explained;
    for (std::size_t c = 0; c < acks.acked.size(); ++c) {
        for (const auto seq : acks.acked[c]) {
            ++out.acked;
            const std::pair key{static_cast<std::uint32_t>(c), seq};
            explained.insert(key);
            if (!present.contains(key)) {
                ++out.missing_acked;
            }
        }
    }
    for (std::size_t c = 0; c < acks.in_doubt.size(); ++c) {
        for (const auto seq : acks.in_doubt[c]) {
            ++out.in_doubt;
            const std::pair key{static_cast<std::uint32_t>(c), seq};
            explained.insert(key);
            if (present.contains(key)) {
                ++out.in_doubt_committed;
            }
        }
    }
    for (const auto& row : present) {
        if (!explained.contains(row)) {
            ++out.unexplained_rows;
        }
    }
    out.no_acknowledged_write_lost = out.missing_acked == 0 && out.unexplained_rows == 0;
    return out;
}

}  // namespace faulttwin::chaos
