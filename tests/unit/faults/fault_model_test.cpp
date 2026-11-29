// The fault model, the lab allow-list, the loopback HTTP client parser, the process runner and
// ft-faultctl's options (Phase 6).

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>
#include <variant>

#include "faultctl_options.hpp"
#include "faults_test_support.hpp"
#include "faulttwin/core/json.hpp"
#include "faulttwin/faults/fault.hpp"
#include "faulttwin/faults/http_client.hpp"
#include "faulttwin/faults/lab_config.hpp"
#include "faulttwin/faults/process.hpp"

#ifndef FAULTTWIN_SOURCE_DIR
#error "FAULTTWIN_SOURCE_DIR must be defined"
#endif

namespace {

using namespace faulttwin::faults;
using std::chrono::milliseconds;

FaultRequest valid() {
    FaultRequest r;
    r.kind = FaultKind::kNetworkLatency;
    r.target = "pg-primary";
    r.path = NetworkPath::kClient;
    r.params.latency_ms = 100;
    r.duration = milliseconds{5000};
    r.experiment_id = "exp-1";
    return r;
}

TEST(FaultModel, KindNamesRoundTrip) {
    for (const auto k : kAllFaultKinds) {
        EXPECT_EQ(fault_kind_from_string(to_string(k)), std::optional<FaultKind>(k));
    }
    EXPECT_FALSE(fault_kind_from_string("rm -rf").has_value());
    EXPECT_TRUE(is_controller_kind(FaultKind::kNodeCrash));
    EXPECT_FALSE(is_controller_kind(FaultKind::kWorkloadSpike));
}

TEST(FaultModel, ValidationRules) {
    EXPECT_EQ(validate_fault_request(valid()), "");
    auto r = valid();
    r.params.latency_ms.reset();
    EXPECT_NE(validate_fault_request(r), "") << "latency_ms is required";
    r = valid();
    r.params.latency_ms = 20000;
    EXPECT_NE(validate_fault_request(r), "") << "out of range";
    r = valid();
    r.params.jitter_ms = 200;
    EXPECT_NE(validate_fault_request(r), "") << "jitter above latency";
    r = valid();
    r.params.memory_mb = 64;
    EXPECT_NE(validate_fault_request(r), "") << "parameter of another kind";
    r = valid();
    r.path.reset();
    EXPECT_NE(validate_fault_request(r), "") << "network faults need a path";
    r = valid();
    r.duration = milliseconds{500};
    EXPECT_NE(validate_fault_request(r), "");
    r = valid();
    r.target = "pg primary; rm";
    EXPECT_NE(validate_fault_request(r), "");
    r = valid();
    r.experiment_id = "has space";
    EXPECT_NE(validate_fault_request(r), "");
    FaultRequest crash;
    crash.kind = FaultKind::kNodeCrash;
    crash.target = "pg-replica-1";
    crash.duration = milliseconds{5000};
    EXPECT_EQ(validate_fault_request(crash), "");
    crash.path = NetworkPath::kClient;
    EXPECT_NE(validate_fault_request(crash), "") << "node faults take no path";
    FaultRequest loss;
    loss.kind = FaultKind::kTelemetryLoss;
    loss.target = "pg-primary";
    loss.duration = milliseconds{5000};
    EXPECT_EQ(validate_fault_request(loss), "");
    EXPECT_EQ(effective_path(loss), std::optional<NetworkPath>(NetworkPath::kMonitor));
    loss.path = NetworkPath::kClient;
    EXPECT_NE(validate_fault_request(loss), "");
}

TEST(FaultModel, JsonRoundTripAndStrictParsing) {
    const auto r = valid();
    const auto text = fault_request_json(r);
    const auto parsed = faulttwin::core::parse_json(text);
    ASSERT_TRUE(std::holds_alternative<faulttwin::core::JsonValue>(parsed));
    const auto back = fault_request_from_json(std::get<faulttwin::core::JsonValue>(parsed));
    ASSERT_TRUE(std::holds_alternative<FaultRequest>(back)) << std::get<std::string>(back);
    EXPECT_EQ(std::get<FaultRequest>(back), r);

    const auto reject = [](const char* json) {
        const auto v = faulttwin::core::parse_json(json);
        return std::holds_alternative<std::string>(
            fault_request_from_json(std::get<faulttwin::core::JsonValue>(v)));
    };
    EXPECT_TRUE(reject(R"({"kind":"node_crash","target":"pg-primary","duration_ms":5000,"x":1})"));
    EXPECT_TRUE(reject(R"({"kind":"node_crash","target":"pg-primary","duration_ms":5000.5})"));
    EXPECT_TRUE(reject(R"({"kind":"node_crash","target":"pg-primary","duration_ms":-1})"));
    EXPECT_TRUE(reject(R"({"kind":"node_crash","duration_ms":5000})"));
    EXPECT_TRUE(reject(R"({"kind":"network_latency","target":"pg-primary","path":"client",)"
                       R"("params":{"latency_ms":"100"},"duration_ms":5000})"));
    EXPECT_FALSE(reject(R"({"kind":"node_crash","target":"pg-primary","duration_ms":5000})"));
}

TEST(LabConfig, RepositoryAllowListParsesAndExcludesTheObserver) {
    std::ifstream in(std::string(FAULTTWIN_SOURCE_DIR) + "/lab/faultctl/lab-targets.json");
    ASSERT_TRUE(in) << "lab/faultctl/lab-targets.json";
    std::ostringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();
    const auto parsed = lab_config_from_json(text);
    ASSERT_TRUE(std::holds_alternative<LabConfig>(parsed)) << std::get<std::string>(parsed);
    const auto& c = std::get<LabConfig>(parsed);
    EXPECT_EQ(c.nodes.size(), 3U);
    EXPECT_EQ(c.find("meta-db"), nullptr);
    EXPECT_EQ(c.compose_project, "faulttwin-lab");
    EXPECT_EQ(c.find("pg-replica-2")->replication_proxy,
              std::optional<std::string>("repl-pg-replica-2"));
}

TEST(LabConfig, RejectsUnsafeConfigs) {
    using faulttwin::faults::testing::kLabTargetsJson;
    const auto bad = [](std::string text) {
        return std::holds_alternative<std::string>(lab_config_from_json(text));
    };
    std::string s = kLabTargetsJson;
    EXPECT_FALSE(bad(s));
    EXPECT_TRUE(bad(std::string(s).replace(s.find("127.0.0.1:58474"), 15, "10.0.0.1:58474")))
        << "toxiproxy admin must be loopback";
    EXPECT_TRUE(bad(std::string(s).replace(s.find("\"max_duration_s\": 300"), 21,
                                           "\"max_duration_s\": 99999")));
    EXPECT_TRUE(
        bad(std::string(s).replace(s.find("\"role\": \"replica\""), 17, "\"role\": \"primary\"")))
        << "two primaries";
    EXPECT_TRUE(bad(std::string(s).insert(1, "\"surprise\": 1,"))) << "unknown field";
    EXPECT_TRUE(bad(std::string(s).replace(s.find("\"service\": \"pg-replica-2\""), 25,
                                           "\"service\": \"toxiproxy\"")))
        << "toxiproxy cannot be a target";
    EXPECT_TRUE(bad("[]"));
}

TEST(HttpClient, LoopbackOnly) {
    EXPECT_TRUE(parse_loopback_endpoint("127.0.0.1:58475").has_value());
    EXPECT_TRUE(parse_loopback_endpoint("127.1.2.3:1").has_value());
    EXPECT_FALSE(parse_loopback_endpoint("10.0.0.1:80").has_value());
    EXPECT_FALSE(parse_loopback_endpoint("localhost:80").has_value());
    EXPECT_FALSE(parse_loopback_endpoint("127.0.0.1").has_value());
    EXPECT_FALSE(parse_loopback_endpoint("127.0.0.1:0").has_value());
    EXPECT_FALSE(parse_loopback_endpoint("127.0.0.1:70000").has_value());
}

TEST(HttpClient, ParsesContentLengthChunkedAndCloseDelimited) {
    const auto ok = [](std::string_view raw) {
        auto r = parse_http_response(raw);
        EXPECT_TRUE(std::holds_alternative<HttpClientResponse>(r)) << raw;
        return std::holds_alternative<HttpClientResponse>(r) ? std::get<HttpClientResponse>(r)
                                                             : HttpClientResponse{};
    };
    const auto a = ok("HTTP/1.1 201 Created\r\nContent-Length: 5\r\n\r\nhello");
    EXPECT_EQ(a.status, 201);
    EXPECT_EQ(a.body, "hello");
    const auto b =
        ok("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n");
    EXPECT_EQ(b.body, "abcde");
    const auto c = ok("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\nmissing");
    EXPECT_EQ(c.status, 404);
    EXPECT_EQ(c.body, "missing");
    EXPECT_TRUE(std::holds_alternative<HttpClientError>(parse_http_response("garbage")));
    EXPECT_TRUE(std::holds_alternative<HttpClientError>(
        parse_http_response("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nshort")));
}

TEST(HttpClient, ConnectionRefusedIsAnError) {
    // Port 1 on loopback is essentially never listening.
    const auto r = http_request({"127.0.0.1", 1}, "GET", "/", "", {}, {milliseconds{500}, 1024});
    EXPECT_TRUE(std::holds_alternative<HttpClientError>(r));
}

TEST(ProcessRunner, RunsWithoutAShellAndCapturesOutput) {
    PosixProcessRunner runner;
    const auto r =
        runner.run({"sh", "-c", "printf out; printf err >&2; exit 3"}, milliseconds{5000});
    EXPECT_FALSE(r.spawn_failed);
    EXPECT_EQ(r.exit_code, 3);
    EXPECT_EQ(r.out, "out");
    EXPECT_EQ(r.err, "err");
    // Arguments are passed as-is: no shell expansion.
    const auto echo = runner.run({"echo", "$HOME;", "`id`"}, milliseconds{5000});
    EXPECT_EQ(echo.out, "$HOME; `id`\n");
}

TEST(ProcessRunner, MissingProgramAndTimeout) {
    PosixProcessRunner runner;
    EXPECT_TRUE(runner.run({"faulttwin-no-such-program"}, milliseconds{2000}).spawn_failed);
    const auto slow = runner.run({"sleep", "5"}, milliseconds{200});
    EXPECT_TRUE(slow.timed_out);
    EXPECT_FALSE(slow.ok());
}

TEST(ProcessRunner, OutputIsCapped) {
    PosixProcessRunner runner(100);
    const auto r = runner.run({"sh", "-c", "head -c 10000 /dev/zero"}, milliseconds{5000});
    EXPECT_TRUE(r.output_truncated);
    EXPECT_LE(r.out.size(), 100U);
}

using faulttwin::faultctl::FaultctlOptions;
using faulttwin::faultctl::parse_faultctl_options;
using faulttwin::faultctl::UsageError;

std::optional<std::string> lab_env(std::string_view key) {
    if (key == "FAULTTWIN_ENV") {
        return std::string("lab");
    }
    return std::nullopt;
}

TEST(FaultctlOptions, RefusesToStartOutsideTheLab) {
    const auto none = [](std::string_view) -> std::optional<std::string> { return std::nullopt; };
    EXPECT_TRUE(std::holds_alternative<UsageError>(parse_faultctl_options({}, none)));
    const auto prod = [](std::string_view) -> std::optional<std::string> { return "production"; };
    EXPECT_TRUE(std::holds_alternative<UsageError>(parse_faultctl_options({}, prod)));
    EXPECT_TRUE(std::holds_alternative<FaultctlOptions>(parse_faultctl_options({}, lab_env)));
}

TEST(FaultctlOptions, ListensOnLoopbackOnly) {
    EXPECT_TRUE(std::holds_alternative<UsageError>(
        parse_faultctl_options({"--listen", "0.0.0.0:58475"}, lab_env)));
    const auto ok = parse_faultctl_options(
        {"--listen", "127.0.0.1:9000", "--reap-interval-ms", "100"}, lab_env);
    ASSERT_TRUE(std::holds_alternative<FaultctlOptions>(ok));
    EXPECT_EQ(std::get<FaultctlOptions>(ok).listen_port, 9000);
    EXPECT_TRUE(std::holds_alternative<UsageError>(
        parse_faultctl_options({"--reap-interval-ms", "10"}, lab_env)));
    EXPECT_TRUE(std::holds_alternative<UsageError>(parse_faultctl_options({"--bogus"}, lab_env)));
}

}  // namespace
