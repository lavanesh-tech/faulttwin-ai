#include "chaos_options.hpp"

#include <gtest/gtest.h>

#include <map>

namespace {

using namespace faulttwin::chaos_cli;

EnvLookup env(std::map<std::string, std::string> values) {
    return [values = std::move(values)](std::string_view key) -> std::optional<std::string> {
        const auto it = values.find(std::string(key));
        return it == values.end() ? std::nullopt : std::optional<std::string>(it->second);
    };
}

const std::map<std::string, std::string> kLab{
    {"FT_MONITOR_NODES", "pg-primary=127.0.0.1:55432,pg-replica-1=127.0.0.1:55433"},
    {"FT_CHAOS_MONITOR_NODES", "pg-primary=127.0.0.1:57432,pg-replica-1=127.0.0.1:57433"},
    {"FT_MONITOR_PASSWORD", "m"},
    {"FT_WORKLOAD_PASSWORD", "w"},
    {"FT_GIT_COMMIT", "abc1234"}};

TEST(ChaosOptions, ValidateNeedsOnlyPaths) {
    const auto r = parse_chaos_options({"validate", "scenarios"}, env({}));
    ASSERT_TRUE(std::holds_alternative<ChaosOptions>(r));
    EXPECT_EQ(std::get<ChaosOptions>(r).command, Command::kValidate);
    EXPECT_TRUE(std::holds_alternative<UsageError>(parse_chaos_options({"validate"}, env({}))));
    EXPECT_TRUE(std::holds_alternative<UsageError>(
        parse_chaos_options({"validate", "--repeat", "2", "x"}, env({}))));
}

TEST(ChaosOptions, RunReadsTheLabFromTheEnvironment) {
    const auto r = parse_chaos_options(
        {"run", "--repeat", "3", "--only", "a,b", "--out", "/tmp/x", "scenarios"}, env(kLab));
    ASSERT_TRUE(std::holds_alternative<ChaosOptions>(r)) << std::get<UsageError>(r).message;
    const auto& o = std::get<ChaosOptions>(r);
    EXPECT_EQ(o.repeat, 3U);
    EXPECT_EQ(o.only, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(o.git_commit, "abc1234");
    EXPECT_EQ(o.lab.oracle_nodes.size(), 2U) << "defaults to FT_MONITOR_NODES";
    EXPECT_EQ(o.lab.monitor_nodes[0].port, 57432);
    EXPECT_EQ(o.lab.client.port, 56432);
    EXPECT_EQ(o.lab.faultctl.port, 58475);
}

TEST(ChaosOptions, RunRefusesIncompleteOrUnsafeSettings) {
    auto lab = kLab;
    lab.erase("FT_WORKLOAD_PASSWORD");
    EXPECT_TRUE(std::holds_alternative<UsageError>(parse_chaos_options({"run", "s"}, env(lab))));
    lab = kLab;
    lab["FT_FAULTCTL_ADDR"] = "10.0.0.5:58475";
    EXPECT_TRUE(std::holds_alternative<UsageError>(parse_chaos_options({"run", "s"}, env(lab))));
    lab = kLab;
    lab["FT_CHAOS_MONITOR_NODES"] = "unknown=127.0.0.1:1";
    EXPECT_TRUE(std::holds_alternative<UsageError>(parse_chaos_options({"run", "s"}, env(lab))));
    EXPECT_TRUE(std::holds_alternative<UsageError>(
        parse_chaos_options({"run", "--repeat", "0", "s"}, env(kLab))));
    EXPECT_TRUE(std::holds_alternative<UsageError>(
        parse_chaos_options({"run", "--horizon-s", "5", "s"}, env(kLab))));
    EXPECT_TRUE(std::holds_alternative<UsageError>(parse_chaos_options({"destroy"}, env(kLab))));
    EXPECT_TRUE(std::holds_alternative<HelpRequested>(parse_chaos_options({"--help"}, env({}))));
}

}  // namespace
