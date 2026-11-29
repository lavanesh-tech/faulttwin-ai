// Scenario files and the repository catalog (Phase 6, Module G).

#include "faulttwin/chaos/scenario.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include "chaos_test_support.hpp"
#include "faulttwin/chaos/catalog.hpp"

#ifndef FAULTTWIN_SOURCE_DIR
#error "FAULTTWIN_SOURCE_DIR must be defined"
#endif

namespace {

using namespace faulttwin::chaos;
using faulttwin::chaos::testing::scenario_text;

ScenarioSpec parse_ok(const std::string& text) {
    auto r = scenario_from_json(text);
    if (auto* e = std::get_if<std::string>(&r)) {
        ADD_FAILURE() << *e;
        return {};
    }
    return std::get<ScenarioSpec>(r);
}

bool rejected(const std::string& text) {
    return std::holds_alternative<std::string>(scenario_from_json(text));
}

std::string replace(std::string s, const std::string& from, const std::string& to) {
    const auto at = s.find(from);
    EXPECT_NE(at, std::string::npos) << from;
    if (at != std::string::npos) {
        s.replace(at, from.size(), to);
    }
    return s;
}

TEST(Scenario, ParsesEveryPart) {
    const auto s = parse_ok(scenario_text());
    EXPECT_EQ(s.id, "unit-latency");
    EXPECT_EQ(s.topology.replicas.size(), 2U);
    EXPECT_EQ(s.workload.clients, 2U);
    EXPECT_EQ(s.seed, 42U);
    ASSERT_EQ(s.faults.size(), 1U);
    EXPECT_EQ(s.faults[0].params.latency_ms, std::optional<std::uint32_t>(300));
    EXPECT_EQ(s.ground_truth_events.size(), 7U);
    EXPECT_EQ(s.invariants.size(), 4U);
    EXPECT_TRUE(s.expected.failure);
}

TEST(Scenario, EveryTopLevelFieldIsRequired) {
    for (const char* key : {"\"id\"", "\"topology\"", "\"workload\"", "\"seed\"", "\"faults\"",
                            "\"ground_truth\"", "\"failure_definition\"", "\"invariants\"",
                            "\"recovery_criteria\"", "\"expected_outcome\"", "\"timeline\""}) {
        auto text = scenario_text();
        text = replace(text, key, std::string("\"x_") + (key + 1));
        EXPECT_TRUE(rejected(text)) << key;
    }
}

TEST(Scenario, RejectsBadValues) {
    const auto t = scenario_text();
    EXPECT_TRUE(rejected(replace(t, "faulttwin.scenario.v1", "faulttwin.scenario.v0")));
    EXPECT_TRUE(rejected(replace(t, "\"category\": \"network\"", "\"category\": \"other\"")));
    EXPECT_TRUE(rejected(replace(t, "\"clients\": 2", "\"clients\": 0")));
    EXPECT_TRUE(rejected(replace(t, "\"latency_ms\":300", "\"latency_ms\":99999")));
    EXPECT_TRUE(rejected(replace(t, "\"target\":\"pg-primary\"", "\"target\":\"meta-db\"")))
        << "fault targets must be in the topology";
    EXPECT_TRUE(rejected(replace(t, "\"single_primary\"", "\"made_up\"")));
    EXPECT_TRUE(rejected(replace(t, "\"recovered\",", "\"recovered\", \"bogus\",")));
    EXPECT_TRUE(
        rejected(replace(t, "\"reasons\": [\"write_availability\"]", "\"reasons\": [\"x\"]")));
    EXPECT_TRUE(rejected(replace(t, "\"seed\": 42", "\"seed\": -1")));
    EXPECT_TRUE(rejected(scenario_text("bad id with spaces")));
    EXPECT_TRUE(rejected(replace(t, "\"start_s\":0", "\"start_s\":0, \"extra\":1")));
}

TEST(Scenario, RejectsOverlappingFaultsOnOneTarget) {
    const std::string two =
        R"([{"id":"a","kind":"node_pause","target":"pg-replica-1","start_s":0,"duration_s":10},)"
        R"({"id":"b","kind":"node_crash","target":"pg-replica-1","start_s":5,"duration_s":10}])";
    EXPECT_TRUE(rejected(scenario_text("x", two)));
    const std::string sequential =
        R"([{"id":"a","kind":"node_pause","target":"pg-replica-1","start_s":0,"duration_s":10},)"
        R"({"id":"b","kind":"node_crash","target":"pg-replica-1","start_s":10,"duration_s":10}])";
    EXPECT_FALSE(rejected(scenario_text("x", sequential)));
}

TEST(Scenario, ConfigurationHashIgnoresIdSeedAndExpectations) {
    const auto a = parse_ok(scenario_text("a"));
    auto b_text = replace(scenario_text("b"), "\"seed\": 42", "\"seed\": 7");
    b_text = replace(b_text, "\"failure\": true, \"reasons\": [\"write_availability\"]",
                     "\"failure\": false, \"reasons\": []");
    const auto b = parse_ok(b_text);
    EXPECT_EQ(configuration_hash(a), configuration_hash(b));
    const auto c =
        parse_ok(replace(scenario_text("c"), "\"latency_ms\":300", "\"latency_ms\":301"));
    EXPECT_NE(configuration_hash(a), configuration_hash(c));
}

TEST(Scenario, CanonicalJsonRoundTrips) {
    const auto a = parse_ok(scenario_text());
    const auto again = parse_ok(scenario_json(a));
    EXPECT_EQ(scenario_json(a), scenario_json(again));
    EXPECT_EQ(configuration_hash(a), configuration_hash(again));
}

TEST(Scenario, RunSeedsDifferPerRunAndAreDeterministic) {
    EXPECT_EQ(run_seed(42, 1), run_seed(42, 1));
    EXPECT_NE(run_seed(42, 1), run_seed(42, 2));
    EXPECT_NE(run_seed(42, 1), run_seed(43, 1));
}

TEST(Scenario, FaultPhaseLengthCoversOverlaps) {
    const std::string two =
        R"([{"id":"a","kind":"node_pause","target":"pg-replica-1","start_s":0,"duration_s":10},)"
        R"({"id":"b","kind":"node_crash","target":"pg-replica-2","start_s":5,"duration_s":20}])";
    const auto s = parse_ok(scenario_text("x", two));
    EXPECT_EQ(fault_phase_length(s), std::chrono::milliseconds{25000});
}

// ---- The repository catalog (acceptance criterion 6.1) -----------------------------------

TEST(ScenarioCatalog, RepositoryScenariosAreValidDistinctAndCoverEveryFaultKind) {
    const auto catalog = load_catalog({std::filesystem::path(FAULTTWIN_SOURCE_DIR) / "scenarios"});
    EXPECT_TRUE(catalog.errors.empty()) << catalog_report(catalog);
    EXPECT_GE(catalog.entries.size(), 30U);
    EXPECT_GE(catalog.distinct_configurations, 30U);
    EXPECT_EQ(catalog.kinds.size(), faulttwin::faults::kFaultKindCount) << catalog_report(catalog);
    EXPECT_GE(catalog.multi_fault_scenarios, 3U) << "overlapping faults";
    for (const auto* category :
         {"network", "database", "replication", "resource", "workload", "telemetry", "overlap"}) {
        EXPECT_TRUE(catalog.categories.contains(category)) << category;
    }
    std::set<std::uint64_t> seeds;
    for (const auto& e : catalog.entries) {
        seeds.insert(e.spec.seed);
        EXPECT_FALSE(e.spec.description.empty()) << e.spec.id;
    }
    EXPECT_EQ(seeds.size(), catalog.entries.size()) << "each scenario has its own seed";
}

TEST(ScenarioCatalog, FileNameMustMatchIdAndIdsMustBeUnique) {
    const auto dir = std::filesystem::temp_directory_path() / "faulttwin_catalog_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "sub");
    const auto write = [](const std::filesystem::path& p, const std::string& text) {
        std::ofstream(p) << text;
    };
    write(dir / "good.json", scenario_text("good"));
    write(dir / "wrong-name.json", scenario_text("other"));
    write(dir / "broken.json", "{");
    write(dir / "sub" / "good.json", scenario_text("good"));
    write(dir / "notes.txt", "ignored");
    auto catalog = load_catalog({dir, dir / "sub" / "good.json"});
    EXPECT_EQ(catalog.entries.size(), 1U);
    EXPECT_EQ(catalog.errors.size(), 3U) << catalog_report(catalog);
    std::filesystem::remove_all(dir);
}

}  // namespace
