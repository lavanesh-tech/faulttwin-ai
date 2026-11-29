#include "faulttwin/eval/recovery.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "faulttwin/eval/dataset.hpp"

#ifndef FAULTTWIN_SOURCE_DIR
#error "FAULTTWIN_SOURCE_DIR must be defined"
#endif

namespace {

namespace ev = faulttwin::eval;
namespace det = faulttwin::detection;
using std::chrono::milliseconds;
using std::chrono::seconds;

const faulttwin::core::WallTime kT0{std::chrono::sys_days{std::chrono::year{2026} / 1 / 1}};

std::filesystem::path datasets() {
    return std::filesystem::path(FAULTTWIN_SOURCE_DIR) / "results" / "phase-06" / "datasets";
}

ev::RunData load(const std::string& scenario, std::uint32_t run_index) {
    auto index = ev::read_index(datasets());
    EXPECT_TRUE(std::holds_alternative<std::vector<ev::IndexEntry>>(index));
    for (const auto& e : std::get<std::vector<ev::IndexEntry>>(index)) {
        if (e.scenario_id == scenario && e.run_index == run_index) {
            auto run = ev::load_run(datasets(), e);
            EXPECT_TRUE(std::holds_alternative<ev::RunData>(run)) << std::get<std::string>(run);
            return std::get<ev::RunData>(run);
        }
    }
    ADD_FAILURE() << "no run " << scenario << " #" << run_index;
    return {};
}

/// A hand-built run: fault 10-30 s, users affected 12-20 s, one rule alert at 15 s, writes
/// fully failing at 12-14 s, recovered 2 s after the revert.
ev::RunData synthetic_run() {
    ev::RunData run;
    run.entry = {"r1", "s1", "database", 1, "s1/run-01", true};
    run.spec.recovery.within = seconds{60};
    run.faults.push_back({"crash", faulttwin::faults::FaultKind::kNodeCrash, "pg-primary",
                          kT0 + seconds{10}, kT0 + seconds{30}});
    faulttwin::chaos::FailureEpisode ep;
    ep.onset = kT0 + seconds{12};
    ep.end = kT0 + seconds{20};
    run.episodes.push_back(ep);
    det::Detection d;
    d.kind = det::DetectionKind::kFired;
    d.rule_id = "primary_unavailable";
    d.node = "pg-primary";
    d.at = kT0 + seconds{15};
    run.rule_detections.push_back(d);
    for (int s = 0; s < 40; ++s) {
        ev::OracleRow r{kT0 + seconds{s}, 20, 20, 0, 0, 2.0, true};
        if (s >= 12 && s < 15) {
            r.ok = 0;
            r.failed = 20;
            r.p99_ms = 900.0;
        }
        run.oracle.push_back(r);
    }
    run.outcome = {true, true, kT0 + seconds{32}, 2.0, true, true, true, true};
    return run;
}

TEST(RecoveryEvalTest, SplitsQuotedCsvFields) {
    const auto f = ev::split_csv_line(R"(a,"b,c","say ""hi""",)");
    ASSERT_EQ(f.size(), 4U);
    EXPECT_EQ(f[1], "b,c");
    EXPECT_EQ(f[2], R"(say "hi")");
    EXPECT_EQ(f[3], "");
}

TEST(RecoveryEvalTest, SummaryStatistics) {
    EXPECT_FALSE(ev::median({}).has_value());
    EXPECT_DOUBLE_EQ(*ev::median({3.0, 1.0, 2.0}), 2.0);
    EXPECT_DOUBLE_EQ(*ev::median({4.0, 1.0, 3.0, 2.0}), 2.5);
    EXPECT_DOUBLE_EQ(*ev::mean({1.0, 2.0, 6.0}), 3.0);
    EXPECT_DOUBLE_EQ(*ev::maximum({1.0, 7.0, 6.0}), 7.0);
}

TEST(RecoveryEvalTest, TimelineOfAHandBuiltRun) {
    const auto t = ev::run_timeline(synthetic_run(), seconds{30});
    EXPECT_EQ(t.fault_group, "node_crash");
    EXPECT_DOUBLE_EQ(t.fault_s, 20.0);
    EXPECT_TRUE(t.impact);
    EXPECT_DOUBLE_EQ(t.impact_s, 8.0);
    EXPECT_DOUBLE_EQ(*t.time_to_impact_s, 2.0);
    EXPECT_TRUE(t.detected);
    EXPECT_DOUBLE_EQ(*t.time_to_detect_s, 5.0);
    EXPECT_TRUE(t.impact_detected);
    EXPECT_DOUBLE_EQ(t.undetected_impact_s, 3.0);  // 12 s onset -> 15 s alert
    EXPECT_DOUBLE_EQ(t.write_downtime_s, 3.0);
    EXPECT_EQ(t.offered, 30U * 20U);
    EXPECT_EQ(t.unserved, 60U);
    EXPECT_DOUBLE_EQ(*t.worst_p99_ms, 900.0);
    EXPECT_TRUE(t.recovered);
    EXPECT_DOUBLE_EQ(*t.time_to_recover_s, 2.0);
    EXPECT_DOUBLE_EQ(*t.time_to_restore_s, 22.0);
    EXPECT_TRUE(t.rto_met);
    EXPECT_TRUE(t.rpo_met);
    EXPECT_TRUE(t.integrity_ok);
}

TEST(RecoveryEvalTest, AnAlertAfterTheGraceWindowIsNotADetection) {
    auto run = synthetic_run();
    run.rule_detections.front().at = kT0 + seconds{61};  // revert 30 s + grace 30 s < 61 s
    const auto t = ev::run_timeline(run, seconds{30});
    EXPECT_FALSE(t.detected);
    EXPECT_FALSE(t.impact_detected);
    EXPECT_DOUBLE_EQ(t.undetected_impact_s, 8.0);
}

TEST(RecoveryEvalTest, SlowRecoveryMissesTheRto) {
    auto run = synthetic_run();
    run.outcome.recovery_seconds = 61.0;
    EXPECT_FALSE(ev::run_timeline(run, seconds{30}).rto_met);
    run.outcome.recovered = false;
    const auto t = ev::run_timeline(run, seconds{30});
    EXPECT_FALSE(t.recovered);
    EXPECT_FALSE(t.time_to_recover_s.has_value());
}

TEST(RecoveryEvalTest, CrashOfThePrimaryIsDetectedAndRecovered) {
    const auto t = ev::run_timeline(load("db-crash-primary", 1), seconds{30});
    EXPECT_EQ(t.fault_group, "node_crash");
    EXPECT_TRUE(t.impact);
    EXPECT_TRUE(t.detected);
    EXPECT_TRUE(t.impact_detected);
    ASSERT_TRUE(t.time_to_detect_s.has_value());
    EXPECT_GT(*t.time_to_detect_s, 0.0);
    EXPECT_LT(*t.time_to_detect_s, 10.0);
    EXPECT_LT(t.undetected_impact_s, t.impact_s);
    EXPECT_GT(t.write_downtime_s, 0.0);
    EXPECT_TRUE(t.recovered);
    EXPECT_TRUE(t.rto_met);
    EXPECT_TRUE(t.integrity_ok);
}

TEST(RecoveryEvalTest, ClientPathLatencyHurtsUsersWithoutAnyAlert) {
    const auto t = ev::run_timeline(load("net-client-latency-300ms", 1), seconds{30});
    EXPECT_EQ(t.fault_group, "network_latency@client");
    EXPECT_TRUE(t.impact);
    EXPECT_FALSE(t.impact_detected);
    EXPECT_DOUBLE_EQ(t.undetected_impact_s, t.impact_s);
    EXPECT_GT(t.unserved, 0U);
}

TEST(RecoveryEvalTest, OverlappingFaultsFormTheirOwnGroup) {
    EXPECT_EQ(ev::run_timeline(load("ovl-latency-and-replica-crash", 1), seconds{30}).fault_group,
              "overlap");
}

}  // namespace
