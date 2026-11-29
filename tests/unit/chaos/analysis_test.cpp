// Ground-truth labels, recovery, detection coverage and integrity checks (Phase 6, ADR-0024).

#include "faulttwin/chaos/analysis.hpp"

#include <gtest/gtest.h>

#include <vector>

#include "faulttwin/chaos/experiment.hpp"

namespace {

using namespace faulttwin::chaos;
using std::chrono::milliseconds;
using std::chrono::seconds;

const WallTime kT0{std::chrono::sys_days{std::chrono::year{2026} / 11 / 28}};
constexpr milliseconds kTick{1000};

WallTime at(int s) {
    return kT0 + seconds{s};
}

/// n healthy ticks: all nodes up, 20 offered and 20 ok per second.
std::vector<OracleTick> healthy(int n) {
    std::vector<OracleTick> out;
    for (int i = 0; i < n; ++i) {
        OracleTick t;
        t.at = at(i);
        t.primary_up = true;
        t.primary_is_primary = true;
        t.replicas = {{"r1", true, 0.0, 0.0}, {"r2", true, 0.0, 0.0}};
        t.offered = 20;
        t.ok = 20;
        t.p99_ms = 3.0;
        out.push_back(t);
    }
    return out;
}

TEST(Labels, SustainedAvailabilityDropIsOneEpisodeWithBackdatedOnset) {
    auto ticks = healthy(40);
    for (int i = 10; i < 18; ++i) {
        ticks[static_cast<std::size_t>(i)].ok = 2;
    }
    const std::vector<FaultWindow> faults{{"cut",
                                           faulttwin::faults::FaultKind::kNetworkInterruption,
                                           "pg-primary", at(10) + milliseconds{300}, at(18)}};
    const auto r = label_ticks(ticks, FailureDefinition{}, faults, kTick, seconds{60});
    ASSERT_EQ(r.episodes.size(), 1U);
    EXPECT_EQ(r.episodes[0].first_tick, 10U) << "onset is back-dated to the first failing tick";
    EXPECT_EQ(r.episodes[0].last_tick, 17U);
    EXPECT_EQ(r.episodes[0].onset, at(10));
    EXPECT_EQ(r.episodes[0].end, at(18));
    EXPECT_EQ(r.observed_reasons, std::vector<FailureReason>{FailureReason::kWriteAvailability});
    EXPECT_FALSE(r.ticks[9].failure);
    EXPECT_TRUE(r.ticks[9].onset_within_horizon);
    EXPECT_TRUE(r.ticks[0].onset_within_horizon);
    EXPECT_FALSE(r.ticks[10].onset_within_horizon) << "already failing";
    EXPECT_FALSE(r.ticks[30].onset_within_horizon);
    EXPECT_EQ(r.ticks[9].phase, Phase::kBaseline);
    EXPECT_EQ(r.ticks[10].phase, Phase::kFault) << "the fault starts inside tick 10";
    EXPECT_EQ(r.ticks[10].active_steps, std::vector<std::string>{"cut"});
    EXPECT_EQ(r.ticks[18].phase, Phase::kRecovery);
}

TEST(Labels, DipShorterThanSustainIsNotAFailure) {
    auto ticks = healthy(30);
    for (int i = 10; i < 14; ++i) {
        ticks[static_cast<std::size_t>(i)].ok = 0;
    }
    const auto r = label_ticks(ticks, FailureDefinition{}, {}, kTick, seconds{60});
    EXPECT_TRUE(r.episodes.empty());
    for (const auto& l : r.ticks) {
        EXPECT_FALSE(l.failure);
        EXPECT_FALSE(l.onset_within_horizon);
    }
}

TEST(Labels, ReplicaDownAndLagAndLatency) {
    auto ticks = healthy(40);
    for (int i = 5; i < 12; ++i) {
        ticks[static_cast<std::size_t>(i)].replicas[0].up = false;
        ticks[static_cast<std::size_t>(i)].replicas[0].lag_bytes.reset();
        ticks[static_cast<std::size_t>(i)].replicas[0].lag_seconds.reset();
    }
    for (int i = 20; i < 27; ++i) {
        ticks[static_cast<std::size_t>(i)].replicas[1].lag_seconds = 15.0;
    }
    for (int i = 30; i < 36; ++i) {
        ticks[static_cast<std::size_t>(i)].p99_ms = 900.0;
    }
    const auto r = label_ticks(ticks, FailureDefinition{}, {}, kTick, seconds{60});
    EXPECT_EQ(r.episodes.size(), 3U);
    EXPECT_EQ(r.observed_reasons, (std::vector<FailureReason>{FailureReason::kWriteLatency,
                                                              FailureReason::kReplicaUnavailable,
                                                              FailureReason::kReplicaLag}));
}

TEST(Labels, PrimaryDownCountsAsPrimaryUnavailableNotTelemetry) {
    auto ticks = healthy(20);
    for (int i = 5; i < 12; ++i) {
        auto& t = ticks[static_cast<std::size_t>(i)];
        t.primary_up = false;
        t.primary_is_primary = false;
        t.ok = 0;
    }
    const auto r = label_ticks(ticks, FailureDefinition{}, {}, kTick, seconds{60});
    ASSERT_EQ(r.episodes.size(), 1U);
    EXPECT_NE(std::ranges::find(r.observed_reasons, FailureReason::kPrimaryUnavailable),
              r.observed_reasons.end());
}

TEST(Recovery, FirstWindowThatHoldsAfterTheLastRevert) {
    auto ticks = healthy(40);
    for (int i = 10; i < 22; ++i) {
        ticks[static_cast<std::size_t>(i)].ok = 0;
    }
    ticks[24].ok = 10;  // a relapse inside the first candidate window
    const auto r = evaluate_recovery(ticks, RecoveryCriteria{}, at(20), kTick);
    EXPECT_TRUE(r.evaluated);
    ASSERT_TRUE(r.recovered);
    EXPECT_EQ(r.recovered_at, std::optional<WallTime>(at(25)));
    EXPECT_DOUBLE_EQ(*r.recovery_seconds, 5.0);
}

TEST(Recovery, NotRecoveredWithinTheLimit) {
    auto ticks = healthy(30);
    for (auto& t : ticks) {
        t.replicas[1].lag_bytes = 5.0 * 1024 * 1024;
    }
    RecoveryCriteria c;
    c.within = seconds{20};
    const auto r = evaluate_recovery(ticks, c, at(5), kTick);
    EXPECT_TRUE(r.evaluated);
    EXPECT_FALSE(r.recovered);
}

faulttwin::detection::Detection fired(int s, const char* rule = "telemetry_stale") {
    faulttwin::detection::Detection d;
    d.kind = faulttwin::detection::DetectionKind::kFired;
    d.rule_id = rule;
    d.node = "pg-primary";
    d.at = at(s);
    return d;
}

TEST(Coverage, StepsEpisodesAndBaselineAlerts) {
    const std::vector<FaultWindow> faults{
        {"a", faulttwin::faults::FaultKind::kNodePause, "pg-primary", at(20), at(30)},
        {"b", faulttwin::faults::FaultKind::kNodePause, "pg-replica-1", at(40), at(50)}};
    FailureEpisode e;
    e.onset = at(22);
    e.end = at(31);
    auto resolved = fired(26);
    resolved.kind = faulttwin::detection::DetectionKind::kResolved;
    const std::vector<faulttwin::detection::Detection> detections{fired(5), fired(25), resolved,
                                                                  fired(95)};
    const auto c = detection_coverage(detections, faults, {e}, at(20), seconds{10});
    EXPECT_EQ(c.fired_total, 3U);
    EXPECT_EQ(c.fired_in_baseline, 1U);
    ASSERT_EQ(c.steps.size(), 2U);
    EXPECT_TRUE(c.steps[0].detected);
    EXPECT_DOUBLE_EQ(*c.steps[0].latency_seconds, 5.0);
    EXPECT_FALSE(c.steps[1].detected) << "95 s is past the 10 s grace";
    ASSERT_EQ(c.episodes.size(), 1U);
    EXPECT_TRUE(c.episodes[0].detected);
    EXPECT_DOUBLE_EQ(*c.episodes[0].lead_seconds, -3.0) << "detected 3 s after onset";
}

TEST(Integrity, LostAcknowledgedWriteIsReported) {
    AckLog acks;
    acks.acked = {{1, 2, 3}, {1, 2}};
    acks.in_doubt = {{4}, {}};
    const std::vector<std::pair<std::uint32_t, std::uint64_t>> rows{{0, 1}, {0, 2}, {0, 3},
                                                                    {0, 4}, {1, 1}, {1, 2}};
    const auto ok = check_integrity(acks, rows);
    EXPECT_TRUE(ok.no_acknowledged_write_lost);
    EXPECT_EQ(ok.acked, 5U);
    EXPECT_EQ(ok.in_doubt, 1U);
    EXPECT_EQ(ok.in_doubt_committed, 1U);
    EXPECT_EQ(ok.unexplained_rows, 0U);

    auto lost_rows = rows;
    lost_rows.erase(lost_rows.begin() + 1);  // (0, 2) acknowledged but gone
    const auto lost = check_integrity(acks, lost_rows);
    EXPECT_FALSE(lost.no_acknowledged_write_lost);
    EXPECT_EQ(lost.missing_acked, 1U);

    auto extra = rows;
    extra.emplace_back(1, 99);  // nobody wrote this
    const auto unexplained = check_integrity(acks, extra);
    EXPECT_EQ(unexplained.unexplained_rows, 1U);
    EXPECT_FALSE(unexplained.no_acknowledged_write_lost);
}

TEST(Latency, PercentilesFromTheLoadGenerator) {
    SecondStats s;
    for (int i = 1; i <= 100; ++i) {
        s.latency_ms.push_back(static_cast<double>(i));
    }
    OracleTick t;
    fill_latency(t, s);
    EXPECT_DOUBLE_EQ(*t.p50_ms, 50.0);
    EXPECT_DOUBLE_EQ(*t.p99_ms, 99.0);
    OracleTick empty;
    fill_latency(empty, SecondStats{});
    EXPECT_FALSE(empty.p99_ms.has_value());
    EXPECT_EQ(percentile({}, 50.0), std::nullopt);
}

TEST(Csv, QuotesOnlyWhenNeeded) {
    EXPECT_EQ(csv_field("plain"), "plain");
    EXPECT_EQ(csv_field("a,b"), "\"a,b\"");
    EXPECT_EQ(csv_field("say \"hi\""), "\"say \"\"hi\"\"\"");
    EXPECT_EQ(csv_field("two\nlines"), "\"two\nlines\"");
}

}  // namespace
