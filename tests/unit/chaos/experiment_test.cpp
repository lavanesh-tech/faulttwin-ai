// The experiment runner end to end against fakes (Phase 6, ADR-0024): schedule, labels,
// integrity, files and manifest. One run takes about 15 s of wall time (the timeline is real).

#include "faulttwin/chaos/experiment.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>

#include "chaos_test_support.hpp"
#include "fake_lab.hpp"
#include "faulttwin/core/json.hpp"
#include "faulttwin/core/sha256.hpp"

namespace {

using namespace faulttwin::chaos;
using namespace faulttwin::chaos::testing;
using faulttwin::collectors::PgNodeSnapshot;

std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

faulttwin::core::JsonValue json_file(const std::filesystem::path& p) {
    auto parsed = faulttwin::core::parse_json(slurp(p));
    EXPECT_TRUE(std::holds_alternative<faulttwin::core::JsonValue>(parsed)) << p;
    return std::holds_alternative<faulttwin::core::JsonValue>(parsed)
               ? std::get<faulttwin::core::JsonValue>(parsed)
               : faulttwin::core::JsonValue{};
}

/// Member lookups that fail the test instead of dereferencing null.
const faulttwin::core::JsonValue* at(const faulttwin::core::JsonValue* v,
                                     std::initializer_list<std::string_view> path) {
    for (const auto key : path) {
        v = v != nullptr ? v->find(key) : nullptr;
    }
    EXPECT_NE(v, nullptr);
    return v;
}
std::string str_at(const faulttwin::core::JsonValue& v,
                   std::initializer_list<std::string_view> path) {
    const auto* x = at(&v, path);
    const auto* s = x != nullptr ? x->as_string() : nullptr;
    return s != nullptr ? *s : std::string("<missing>");
}
bool bool_at(const faulttwin::core::JsonValue& v, std::initializer_list<std::string_view> path) {
    const auto* x = at(&v, path);
    const auto* b = x != nullptr ? x->as_bool() : nullptr;
    EXPECT_NE(b, nullptr);
    return b != nullptr && *b;
}
double num_at(const faulttwin::core::JsonValue& v, std::initializer_list<std::string_view> path) {
    const auto* x = at(&v, path);
    const auto* n = x != nullptr ? x->as_number() : nullptr;
    return n != nullptr ? *n : -1.0;
}

struct Lab {
    std::shared_ptr<FakeDb> db = std::make_shared<FakeDb>();
    FakeFaultControl faults;
    std::atomic<bool> monitor_blind{false};

    ExperimentIo io() {
        ExperimentIo io;
        io.faults = &faults;
        io.workload = fake_factory(db);
        const std::vector<std::string> nodes{"pg-primary", "pg-replica-1", "pg-replica-2"};
        for (const auto& n : nodes) {
            const bool primary = n == "pg-primary";
            io.nodes.push_back(
                {n,
                 [this, n, primary] {
                     return fake_snapshot(n, primary, !(primary && monitor_blind.load()));
                 },
                 [n, primary] { return fake_snapshot(n, primary); }, fake_factory(db)});
        }
        return io;
    }
};

ScenarioSpec spec_from(std::string text) {
    // Short timelines need a recovery limit within max_recovery_s.
    const std::string from = "\"within_s\": 60";
    if (const auto at = text.find(from); at != std::string::npos) {
        text.replace(at, from.size(), "\"within_s\": 10");
    }
    auto parsed = scenario_from_json(text);
    if (auto* e = std::get_if<std::string>(&parsed)) {
        ADD_FAILURE() << *e;
        return {};
    }
    return std::get<ScenarioSpec>(parsed);
}

TEST(Experiment, ClientCutRunProducesALabelledDataset) {
    // The fake "interruption" takes the database away for the client path only while active.
    Lab lab;
    lab.faults.on_apply = [&](const faulttwin::faults::FaultRequest&) { lab.db->down = true; };
    lab.faults.on_revert = [&](const std::string&) { lab.db->down = false; };
    const auto spec = spec_from(scenario_text(
        "unit-cut",
        R"([{"id":"cut","kind":"network_interruption","target":"pg-primary","path":"client",)"
        R"("start_s":0,"duration_s":7}])",
        5, 10, 0));
    const auto out = std::filesystem::temp_directory_path() / "faulttwin_experiment_test";
    std::filesystem::remove_all(out);
    RunOptions options;
    options.out_dir = out;
    options.git_commit = "test";
    options.environment = "unit";
    options.controller_margin = std::chrono::milliseconds{2000};
    options.converge_timeout = std::chrono::seconds{5};
    options.preflight_timeout = std::chrono::seconds{5};
    auto logger = faulttwin::core::Logger([](std::string_view) {});
    auto io = lab.io();
    const auto summary = run_experiment(spec, io, options, logger);

    ASSERT_TRUE(summary.valid) << summary.invalid_reason;
    ASSERT_EQ(lab.faults.requests.size(), 1U);
    EXPECT_EQ(lab.faults.requests[0].duration, std::chrono::milliseconds{9000})
        << "controller deadline = step duration + margin";
    EXPECT_EQ(lab.faults.requests[0].experiment_id, summary.run_id);
    EXPECT_EQ(lab.faults.reverts.size(), 1U);
    EXPECT_TRUE(summary.observed_failure);
    EXPECT_TRUE(summary.reproduced);
    EXPECT_TRUE(summary.recovered);
    EXPECT_TRUE(summary.integrity_checked);
    EXPECT_TRUE(summary.no_acknowledged_write_lost);
    EXPECT_TRUE(summary.replicas_converged);
    EXPECT_TRUE(summary.single_primary);
    EXPECT_TRUE(summary.all_faults_reverted);
    EXPECT_GT(summary.acked, 0U);

    const auto dir = out / "unit-cut" / "run-01";
    for (const auto* f : {"scenario.json", "observations.csv", "oracle.csv", "labels.csv",
                          "events.jsonl", "detections.jsonl", "outcome.json", "manifest.json"}) {
        EXPECT_TRUE(std::filesystem::exists(dir / f)) << f;
    }
    const auto manifest = json_file(dir / "manifest.json");
    EXPECT_EQ(str_at(manifest, {"schema"}), "faulttwin.dataset.v1");
    EXPECT_EQ(str_at(manifest, {"git_commit"}), "test");
    const auto* files_value = at(&manifest, {"files"});
    ASSERT_NE(files_value, nullptr);
    const auto* files = files_value->as_array();
    ASSERT_NE(files, nullptr);
    EXPECT_EQ(files->size(), 7U);
    for (const auto& f : *files) {
        const auto name = str_at(f, {"name"});
        EXPECT_EQ(str_at(f, {"sha256"}), faulttwin::core::sha256_file_hex(dir / name).value())
            << name;
    }
    const auto labels = slurp(dir / "labels.csv");
    EXPECT_EQ(labels.rfind("tick,time,phase,failure,reasons,active_steps,onset_within_60s\n", 0),
              0U);
    EXPECT_NE(labels.find(",fault,1,write_availability,cut,"), std::string::npos) << labels;
    const auto events = slurp(dir / "events.jsonl");
    for (const auto* e :
         {"fault_applied", "fault_reverted", "failure_onset", "failure_end", "recovered"}) {
        EXPECT_NE(events.find(std::string("\"type\":\"") + e + "\""), std::string::npos) << e;
    }
    const auto outcome = json_file(dir / "outcome.json");
    EXPECT_TRUE(bool_at(outcome, {"actual_outcome", "failure"}));
    EXPECT_TRUE(
        bool_at(outcome, {"actual_outcome", "invariants", "no_acknowledged_write_lost", "passed"}));

    write_campaign_files(out, {summary}, 1, 1, "test", "unit");
    const auto campaign = json_file(out / "campaign.json");
    EXPECT_EQ(num_at(campaign, {"runs"}), 1.0);
    EXPECT_EQ(num_at(campaign, {"runs_matching_expected"}), 1.0);
    EXPECT_NE(slurp(out / "index.csv").find("unit-cut"), std::string::npos);
    std::filesystem::remove_all(out);
}

TEST(Experiment, RefusesToStartWhileAFaultIsActive) {
    Lab lab;
    lab.faults.active_ids.push_back("left-over");
    const auto spec = spec_from(scenario_text());
    RunOptions options;
    options.out_dir = std::filesystem::temp_directory_path() / "faulttwin_experiment_refuse";
    auto logger = faulttwin::core::Logger([](std::string_view) {});
    auto io = lab.io();
    const auto summary = run_experiment(spec, io, options, logger);
    EXPECT_FALSE(summary.valid);
    EXPECT_NE(summary.invalid_reason.find("still active"), std::string::npos);
    EXPECT_TRUE(lab.faults.requests.empty());
    std::filesystem::remove_all(options.out_dir);
}

TEST(Experiment, ApplyRefusalMakesTheRunInvalid) {
    Lab lab;
    lab.faults.apply_error = "HTTP 403: lab_guc: faulttwin.lab is 'off', not 'on'";
    const auto spec = spec_from(scenario_text(
        "unit-refused",
        R"([{"id":"p","kind":"node_pause","target":"pg-replica-1","start_s":0,"duration_s":2}])", 5,
        10, 0));
    RunOptions options;
    options.out_dir = std::filesystem::temp_directory_path() / "faulttwin_experiment_refused";
    options.converge_timeout = std::chrono::seconds{3};
    auto logger = faulttwin::core::Logger([](std::string_view) {});
    auto io = lab.io();
    const auto summary = run_experiment(spec, io, options, logger);
    EXPECT_FALSE(summary.valid);
    EXPECT_NE(summary.invalid_reason.find("not applied"), std::string::npos)
        << summary.invalid_reason;
    std::filesystem::remove_all(options.out_dir);
}

TEST(OracleTick, LagFromLsnsAndStandbyLinks) {
    auto primary = fake_snapshot("pg-primary", true);
    auto r1 = fake_snapshot("pg-replica-1", false);
    r1.replica.replay_lsn = faulttwin::collectors::Reading<faulttwin::collectors::Lsn>::ok({400});
    auto r2 = fake_snapshot("pg-replica-2", false, false);
    SecondStats stats;
    stats.offered = 10;
    stats.ok = 9;
    stats.latency_ms = {1.0, 2.0};
    const auto t = oracle_tick(std::chrono::system_clock::now(), primary,
                               {{"pg-replica-1", r1}, {"pg-replica-2", r2}}, &stats);
    EXPECT_TRUE(t.primary_is_primary);
    ASSERT_EQ(t.replicas.size(), 2U);
    EXPECT_EQ(t.replicas[0].lag_bytes, std::optional<double>(600.0));
    EXPECT_EQ(t.replicas[0].lag_seconds, std::optional<double>(0.01)) << "from pg_stat_replication";
    EXPECT_FALSE(t.replicas[1].up);
    EXPECT_FALSE(t.replicas[1].lag_bytes.has_value());
    EXPECT_DOUBLE_EQ(*t.write_availability(), 0.9);

    // Link gone (partition): the replica's replay age is the lag while WAL is pending.
    primary.standbys.erase(primary.standbys.begin());
    r1.replica.last_replay_age_seconds = faulttwin::collectors::Reading<double>::ok(12.5);
    const auto cut =
        oracle_tick(std::chrono::system_clock::now(), primary, {{"pg-replica-1", r1}}, nullptr);
    EXPECT_EQ(cut.replicas[0].lag_seconds, std::optional<double>(12.5));

    // Caught up without a link: zero lag, whatever the idle replay age.
    r1.replica.replay_lsn = faulttwin::collectors::Reading<faulttwin::collectors::Lsn>::ok({1000});
    const auto idle =
        oracle_tick(std::chrono::system_clock::now(), primary, {{"pg-replica-1", r1}}, nullptr);
    EXPECT_EQ(idle.replicas[0].lag_seconds, std::optional<double>(0.0));

    const auto down = oracle_tick(std::chrono::system_clock::now(), std::nullopt, {}, nullptr);
    EXPECT_FALSE(down.primary_up);
    EXPECT_FALSE(down.primary_is_primary);
}

}  // namespace
