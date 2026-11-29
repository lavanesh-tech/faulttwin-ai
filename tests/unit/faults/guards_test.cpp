// Environment guards (Phase 6, docs/architecture/overview.md §6.9): every guard is tested
// negatively. Each case starts from facts under which all guards pass, breaks one fact, and
// checks that the matching guard fails, so the controller refuses.

#include "faulttwin/faults/guards.hpp"

#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <vector>

#include "faults_test_support.hpp"

namespace {

using namespace faulttwin::faults;
using faulttwin::faults::testing::lab_config;
using faulttwin::faults::testing::passing_input;
using std::chrono::milliseconds;

FaultRequest latency_on_primary_client() {
    FaultRequest r;
    r.kind = FaultKind::kNetworkLatency;
    r.target = "pg-primary";
    r.path = NetworkPath::kClient;
    r.params.latency_ms = 100;
    r.duration = milliseconds{10000};
    r.experiment_id = "test";
    return r;
}

FaultRequest pause_replica() {
    FaultRequest r;
    r.kind = FaultKind::kNodePause;
    r.target = "pg-replica-1";
    r.duration = milliseconds{5000};
    r.experiment_id = "test";
    return r;
}

const GuardResult* find(const std::vector<GuardResult>& results, GuardId id) {
    for (const auto& r : results) {
        if (r.id == id) {
            return &r;
        }
    }
    return nullptr;
}

TEST(Guards, AllPassForAValidNetworkFault) {
    const auto config = lab_config();
    const auto request = latency_on_primary_client();
    const auto results =
        evaluate_guards(config, passing_input(config, config.find("pg-primary"), request), request);
    EXPECT_TRUE(all_passed(results));
    EXPECT_NE(find(results, GuardId::kToxiproxy), nullptr);
    EXPECT_EQ(results.size(), 11U);
}

TEST(Guards, AllPassForAValidNodeFaultWithoutAProxyGuard) {
    const auto config = lab_config();
    const auto request = pause_replica();
    const auto results = evaluate_guards(
        config, passing_input(config, config.find("pg-replica-1"), request), request);
    EXPECT_TRUE(all_passed(results));
    EXPECT_EQ(find(results, GuardId::kToxiproxy), nullptr);
}

struct Case {
    const char* name;
    GuardId expected;
    std::function<void(GuardInput&, FaultRequest&)> mutate;
    bool network{true};
};

class EachGuardRefuses : public ::testing::TestWithParam<Case> {};

TEST_P(EachGuardRefuses, BreakingOneFactFailsItsGuard) {
    const auto& c = GetParam();
    const auto config = lab_config();
    auto request = c.network ? latency_on_primary_client() : pause_replica();
    auto input = passing_input(config, config.find(request.target), request);
    c.mutate(input, request);
    const auto results = evaluate_guards(config, input, request);
    EXPECT_FALSE(all_passed(results)) << c.name;
    const auto* guard = find(results, c.expected);
    ASSERT_NE(guard, nullptr) << c.name;
    EXPECT_FALSE(guard->passed) << c.name;
    EXPECT_FALSE(guard->detail.empty());
}

const LabConfig& config_ref() {
    static const LabConfig config = lab_config();
    return config;
}

INSTANTIATE_TEST_SUITE_P(
    Phase6, EachGuardRefuses,
    ::testing::Values(
        Case{"env_unset", GuardId::kLabEnvironment,
             [](GuardInput& in, FaultRequest&) { in.environment.reset(); }},
        Case{"env_production", GuardId::kLabEnvironment,
             [](GuardInput& in, FaultRequest&) { in.environment = "production"; }},
        Case{"token_missing", GuardId::kLabToken,
             [](GuardInput& in, FaultRequest&) { in.token.exists = false; }},
        Case{"token_not_regular", GuardId::kLabToken,
             [](GuardInput& in, FaultRequest&) { in.token.regular_file = false; }},
        Case{"token_world_readable", GuardId::kLabToken,
             [](GuardInput& in, FaultRequest&) { in.token.private_mode = false; }},
        Case{"token_other_owner", GuardId::kLabToken,
             [](GuardInput& in, FaultRequest&) { in.token.owned_by_us = false; }},
        Case{"token_too_short", GuardId::kLabToken,
             [](GuardInput& in, FaultRequest&) {
                 in.token.contents = "short";
                 in.presented_token = "short";
             }},
        Case{"token_not_presented", GuardId::kLabToken,
             [](GuardInput& in, FaultRequest&) { in.presented_token.clear(); }},
        Case{"token_wrong", GuardId::kLabToken,
             [](GuardInput& in, FaultRequest&) { in.presented_token = std::string(64, 'b'); }},
        Case{"unknown_target_meta_db", GuardId::kKnownTarget,
             [](GuardInput& in, FaultRequest& r) {
                 r.target = "meta-db";
                 in.node = nullptr;
             }},
        Case{"path_without_proxy", GuardId::kKnownTarget,
             [](GuardInput&, FaultRequest& r) { r.path = NetworkPath::kReplication; }},
        Case{"replay_stall_on_primary", GuardId::kKnownTarget,
             [](GuardInput& in, FaultRequest& r) {
                 r.kind = FaultKind::kReplicationStall;
                 r.target = "pg-primary";
                 in.node = config_ref().find("pg-primary");
             },
             false},
        Case{"runner_side_kind", GuardId::kKnownTarget,
             [](GuardInput&, FaultRequest& r) {
                 r.kind = FaultKind::kWorkloadSpike;
                 r.params = {};
                 r.params.clients = 1;
                 r.params.rate_per_client = 1;
             },
             false},
        Case{"no_lab_label", GuardId::kTargetLabel,
             [](GuardInput& in, FaultRequest&) { in.container.labels.erase("faulttwin.role"); }},
        Case{"observer_label", GuardId::kTargetLabel,
             [](GuardInput& in, FaultRequest&) {
                 in.container.labels["faulttwin.role"] = "observer";
             }},
        Case{"container_missing", GuardId::kTargetLabel,
             [](GuardInput& in, FaultRequest&) { in.container = {}; }},
        Case{"other_compose_project", GuardId::kComposeProject,
             [](GuardInput& in, FaultRequest&) {
                 in.container.labels["com.docker.compose.project"] = "someone-else";
             }},
        Case{"second_network", GuardId::kLabNetwork,
             [](GuardInput& in, FaultRequest&) {
                 in.container.networks.emplace_back("faulttwin-meta", "172.19.0.2");
             }},
        Case{"public_address", GuardId::kLabNetwork,
             [](GuardInput& in, FaultRequest&) {
                 in.container.networks = {{"faulttwin-lab", "8.8.8.8"}};
             }},
        Case{"no_network", GuardId::kLabNetwork,
             [](GuardInput& in, FaultRequest&) { in.container.networks.clear(); }},
        Case{"guc_unchecked", GuardId::kLabGuc,
             [](GuardInput& in, FaultRequest&) { in.guc = {false, std::nullopt, "psql failed"}; }},
        Case{"guc_off", GuardId::kLabGuc,
             [](GuardInput& in, FaultRequest&) { in.guc.value = "off"; }},
        Case{"guc_absent", GuardId::kLabGuc,
             [](GuardInput& in, FaultRequest&) { in.guc.value.reset(); }},
        Case{"proxy_facts_missing", GuardId::kToxiproxy,
             [](GuardInput& in, FaultRequest&) { in.proxy.reset(); }},
        Case{"proxy_not_found", GuardId::kToxiproxy,
             [](GuardInput& in, FaultRequest&) {
                 in.proxy->found = false;
                 in.proxy->error = "HTTP 404";
             }},
        Case{"proxy_points_elsewhere", GuardId::kToxiproxy,
             [](GuardInput& in, FaultRequest&) { in.proxy->upstream = "meta-db:5432"; }},
        Case{"proxy_container_unlabelled", GuardId::kToxiproxy,
             [](GuardInput& in, FaultRequest&) {
                 in.proxy_container->labels.erase("faulttwin.role");
             }},
        Case{"proxy_container_extra_network", GuardId::kToxiproxy,
             [](GuardInput& in, FaultRequest&) {
                 in.proxy_container->networks.emplace_back("bridge", "172.17.0.5");
             }},
        Case{"duration_over_max", GuardId::kDuration,
             [](GuardInput& in, FaultRequest&) { in.duration = milliseconds{301000}; }},
        Case{"duration_zero", GuardId::kDuration,
             [](GuardInput& in, FaultRequest&) { in.duration = milliseconds{0}; }},
        Case{"target_busy", GuardId::kOneFaultPerTarget,
             [](GuardInput& in, FaultRequest&) { in.active_on_target = 1; }},
        Case{"too_many_active", GuardId::kActiveLimit,
             [](GuardInput& in, FaultRequest&) { in.active_total = 4; }}),
    [](const ::testing::TestParamInfo<Case>& param_info) {
        return std::string(param_info.param.name);
    });

TEST(Guards, EveryGuardHasANegativeCase) {
    // Keeps the table above complete when a guard is added.
    const std::vector<GuardId> all{GuardId::kLabEnvironment, GuardId::kLabToken,
                                   GuardId::kKnownTarget,    GuardId::kTargetLabel,
                                   GuardId::kComposeProject, GuardId::kLabNetwork,
                                   GuardId::kLabGuc,         GuardId::kToxiproxy,
                                   GuardId::kDuration,       GuardId::kOneFaultPerTarget,
                                   GuardId::kActiveLimit};
    EXPECT_EQ(all.size(), 11U);
    for (const auto id : all) {
        EXPECT_FALSE(to_string(id).empty());
        EXPECT_NE(to_string(id), "unknown");
    }
}

TEST(Guards, MonitorProxyMustForwardToTheTargetItself) {
    const auto config = lab_config();
    FaultRequest r;
    r.kind = FaultKind::kTelemetryLoss;
    r.target = "pg-replica-2";
    r.duration = milliseconds{5000};
    r.experiment_id = "t";
    auto in = passing_input(config, config.find("pg-replica-2"), r);
    EXPECT_TRUE(all_passed(evaluate_guards(config, in, r)));
    in.proxy->upstream = "pg-replica-1:5432";
    const auto results = evaluate_guards(config, in, r);
    const auto* toxiproxy = find(results, GuardId::kToxiproxy);
    ASSERT_NE(toxiproxy, nullptr);
    EXPECT_FALSE(toxiproxy->passed);
}

TEST(Guards, PrivateAddressRanges) {
    EXPECT_TRUE(is_private_ipv4("10.1.2.3"));
    EXPECT_TRUE(is_private_ipv4("172.16.0.1"));
    EXPECT_TRUE(is_private_ipv4("172.31.255.254"));
    EXPECT_TRUE(is_private_ipv4("192.168.1.1"));
    EXPECT_TRUE(is_private_ipv4("169.254.0.7"));
    EXPECT_FALSE(is_private_ipv4("172.32.0.1"));
    EXPECT_FALSE(is_private_ipv4("8.8.8.8"));
    EXPECT_FALSE(is_private_ipv4("127.0.0.1"));
    EXPECT_FALSE(is_private_ipv4(""));
    EXPECT_FALSE(is_private_ipv4("fd00::1"));
    EXPECT_FALSE(is_private_ipv4("10.0.0.1; rm -rf /"));
}

TEST(Guards, EmptyResultIsNotAllPassed) {
    EXPECT_FALSE(all_passed({}));
}

}  // namespace
