// DockerToxiproxyBackend (Phase 6) with a fake docker runner and a fake Toxiproxy transport:
// what each fault runs, how it is undone, and how docker inspect output is read.

#include "faulttwin/faults/backend.hpp"

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <vector>

#include "faults_test_support.hpp"

namespace {

using namespace faulttwin::faults;
using faulttwin::faults::testing::lab_config;
using std::chrono::milliseconds;

std::string join(const std::vector<std::string>& argv) {
    std::string out;
    for (const auto& a : argv) {
        out += out.empty() ? "" : " ";
        out += a;
    }
    return out;
}

const char* const kInspectRunning = R"([{
  "Id": "abc123",
  "State": {"Running": true, "Paused": false},
  "Config": {"Labels": {"faulttwin.role": "lab-target",
                        "com.docker.compose.project": "faulttwin-lab",
                        "com.docker.compose.service": "pg-replica-1"}},
  "HostConfig": {"NanoCpus": 0},
  "NetworkSettings": {"Networks": {"faulttwin-lab": {"IPAddress": "172.18.0.4"}}}
}])";

class FakeRunner final : public ProcessRunner {
  public:
    ProcessResult run(const std::vector<std::string>& argv, milliseconds) override {
        const auto line = join(argv);
        calls.push_back(line);
        for (const auto& [prefix, result] : responses) {
            if (line.rfind(prefix, 0) == 0) {
                return result;
            }
        }
        ProcessResult ok;
        ok.exit_code = 0;
        return ok;
    }
    void respond(const std::string& prefix, std::string out, int code = 0) {
        ProcessResult r;
        r.exit_code = code;
        r.out = std::move(out);
        responses.emplace_back(prefix, std::move(r));
    }
    std::vector<std::pair<std::string, ProcessResult>> responses;
    std::vector<std::string> calls;
};

struct Http {
    std::vector<std::string> calls;
    std::map<std::string, HttpClientResponse> responses;  // "METHOD target"
    HttpTransport transport() {
        return [this](std::string_view method, std::string_view target,
                      std::string_view body) -> std::variant<HttpClientResponse, HttpClientError> {
            const std::string key = std::string(method) + " " + std::string(target);
            calls.push_back(key + (body.empty() ? "" : " " + std::string(body)));
            if (const auto it = responses.find(key); it != responses.end()) {
                return it->second;
            }
            return HttpClientResponse{200, "{}"};
        };
    }
};

struct Fixture {
    LabConfig config = lab_config();
    FakeRunner runner;
    Http http;
    DockerToxiproxyBackend backend{config, runner, http.transport(), "docker"};
};

FaultRequest request(FaultKind kind, const std::string& target,
                     std::optional<NetworkPath> path = std::nullopt) {
    FaultRequest r;
    r.kind = kind;
    r.target = target;
    r.path = path;
    r.duration = milliseconds{10000};
    r.experiment_id = "unit";
    return r;
}

TEST(DockerInspect, ReadsLabelsNetworksAndState) {
    const auto f = parse_docker_inspect(kInspectRunning);
    EXPECT_TRUE(f.found);
    EXPECT_EQ(f.id, "abc123");
    EXPECT_TRUE(f.running);
    EXPECT_EQ(f.labels.at("faulttwin.role"), "lab-target");
    ASSERT_EQ(f.networks.size(), 1U);
    EXPECT_EQ(f.networks[0].second, "172.18.0.4");
}

TEST(DockerInspect, StoppedContainerReportsNoNetworks) {
    std::string stopped = kInspectRunning;
    stopped.replace(stopped.find("\"Running\": true"), 15, "\"Running\": false");
    const auto f = parse_docker_inspect(stopped);
    EXPECT_TRUE(f.found);
    EXPECT_FALSE(f.running);
    EXPECT_TRUE(f.networks.empty());
}

TEST(DockerInspect, RejectsGarbageAndMultipleContainers) {
    EXPECT_FALSE(parse_docker_inspect("not json").found);
    EXPECT_FALSE(parse_docker_inspect("[]").found);
    EXPECT_FALSE(parse_docker_inspect(R"([{"Id":"a"},{"Id":"b"}])").found);
}

TEST(Backend, GatherFindsTheContainerByComposeLabelsAndChecksTheGuc) {
    Fixture f;
    f.runner.respond("docker ps", "abc123\n");
    f.runner.respond("docker inspect", kInspectRunning);
    f.runner.respond("docker exec abc123 psql", "on\n");
    const auto facts = f.backend.gather(*f.config.find("pg-replica-1"),
                                        request(FaultKind::kNodePause, "pg-replica-1"));
    EXPECT_TRUE(facts.container.found);
    EXPECT_TRUE(facts.guc.checked);
    EXPECT_EQ(facts.guc.value, std::optional<std::string>("on"));
    ASSERT_FALSE(f.runner.calls.empty());
    EXPECT_NE(f.runner.calls[0].find("label=com.docker.compose.project=faulttwin-lab"),
              std::string::npos);
    EXPECT_NE(f.runner.calls[0].find("label=com.docker.compose.service=pg-replica-1"),
              std::string::npos);
    EXPECT_FALSE(facts.proxy.has_value());
}

TEST(Backend, GatherReportsAmbiguousOrMissingContainers) {
    Fixture f;
    f.runner.respond("docker ps", "a\nb\n");
    const auto two = f.backend.inspect("pg-primary");
    EXPECT_FALSE(two.found);
    EXPECT_NE(two.error.find("more than one"), std::string::npos);
    Fixture g;
    g.runner.respond("docker ps", "");
    EXPECT_FALSE(g.backend.inspect("pg-primary").found);
}

TEST(Backend, NetworkGatherReadsTheProxyUpstream) {
    Fixture f;
    f.runner.respond("docker ps", "abc123\n");
    f.runner.respond("docker inspect", kInspectRunning);
    f.runner.respond("docker exec abc123 psql", "on\n");
    f.http.responses["GET /proxies/repl-pg-replica-1"] = HttpClientResponse{
        200, R"({"name":"repl-pg-replica-1","upstream":"pg-primary:5432","enabled":true})"};
    const auto facts = f.backend.gather(
        *f.config.find("pg-replica-1"),
        request(FaultKind::kNetworkInterruption, "pg-replica-1", NetworkPath::kReplication));
    ASSERT_TRUE(facts.proxy.has_value());
    EXPECT_TRUE(facts.proxy->found);
    EXPECT_EQ(facts.proxy->upstream, "pg-primary:5432");
}

TEST(Backend, LatencyIsADownstreamToxicNamedAfterTheFault) {
    Fixture f;
    auto r = request(FaultKind::kNetworkLatency, "pg-primary", NetworkPath::kClient);
    r.params.latency_ms = 250;
    r.params.jitter_ms = 10;
    const auto& node = *f.config.find("pg-primary");
    TargetFacts facts;
    facts.container.id = "abc123";
    const auto plan = f.backend.plan(node, r, facts, "f-1");
    EXPECT_EQ(plan.proxy, std::optional<std::string>("client-pg-primary"));
    EXPECT_EQ(plan.toxic_name, std::optional<std::string>("ft-f-1"));
    EXPECT_EQ(f.backend.apply(node, r, plan), "");
    ASSERT_EQ(f.http.calls.size(), 1U);
    EXPECT_EQ(f.http.calls[0].rfind("POST /proxies/client-pg-primary/toxics ", 0), 0U);
    EXPECT_NE(f.http.calls[0].find("\"type\":\"latency\""), std::string::npos);
    EXPECT_NE(f.http.calls[0].find("\"stream\":\"downstream\""), std::string::npos);
    EXPECT_NE(f.http.calls[0].find("\"latency\":250"), std::string::npos);
    EXPECT_EQ(f.backend.revert(plan), "");
    EXPECT_EQ(f.http.calls.back(), "DELETE /proxies/client-pg-primary/toxics/ft-f-1");
}

TEST(Backend, RevertOfAnAlreadyRemovedToxicSucceeds) {
    Fixture f;
    f.http.responses["DELETE /proxies/client-pg-primary/toxics/ft-f-1"] =
        HttpClientResponse{404, ""};
    RevertPlan plan;
    plan.fault_id = "f-1";
    plan.kind = FaultKind::kNetworkLatency;
    plan.proxy = "client-pg-primary";
    plan.toxic_name = "ft-f-1";
    EXPECT_EQ(f.backend.revert(plan), "");
}

TEST(Backend, InterruptionDisablesAndReenablesTheProxy) {
    Fixture f;
    const auto r =
        request(FaultKind::kNetworkInterruption, "pg-replica-2", NetworkPath::kReplication);
    const auto& node = *f.config.find("pg-replica-2");
    const auto plan = f.backend.plan(node, r, {}, "f-2");
    EXPECT_FALSE(plan.toxic_name.has_value());
    EXPECT_EQ(f.backend.apply(node, r, plan), "");
    EXPECT_EQ(f.http.calls.back(), R"(POST /proxies/repl-pg-replica-2 {"enabled":false})");
    EXPECT_EQ(f.backend.revert(plan), "");
    EXPECT_EQ(f.http.calls.back(), R"(POST /proxies/repl-pg-replica-2 {"enabled":true})");
}

TEST(Backend, CrashKillsAndRevertStarts) {
    Fixture f;
    const auto r = request(FaultKind::kNodeCrash, "pg-primary");
    TargetFacts facts;
    facts.container.id = "abc123";
    const auto& node = *f.config.find("pg-primary");
    const auto plan = f.backend.plan(node, r, facts, "f-3");
    EXPECT_EQ(f.backend.apply(node, r, plan), "");
    EXPECT_EQ(f.runner.calls.back(), "docker kill --signal KILL abc123");
    EXPECT_EQ(f.backend.revert(plan), "");
    EXPECT_EQ(f.runner.calls.back(), "docker start abc123");
}

TEST(Backend, DockerFailureIsReported) {
    Fixture f;
    f.runner.respond("docker pause", "", 1);
    const auto r = request(FaultKind::kNodePause, "pg-primary");
    TargetFacts facts;
    facts.container.id = "abc123";
    const auto& node = *f.config.find("pg-primary");
    const auto plan = f.backend.plan(node, r, facts, "f-4");
    EXPECT_FALSE(f.backend.apply(node, r, plan).empty());
}

TEST(Backend, CpuQuotaIsRestoredAndUnlimitedBecomesAllHostCpus) {
    Fixture f;
    f.runner.respond("docker info", "4\n");
    auto r = request(FaultKind::kCpuPressure, "pg-primary");
    r.params.workers = 2;
    r.params.cpu_millicores = 250;
    TargetFacts facts;
    facts.container.id = "abc123";
    facts.container.nano_cpus = 0;
    const auto& node = *f.config.find("pg-primary");
    const auto plan = f.backend.plan(node, r, facts, "f-5");
    EXPECT_TRUE(plan.burner);
    EXPECT_EQ(plan.restore_nano_cpus, std::optional<std::int64_t>(0));
    EXPECT_EQ(f.backend.apply(node, r, plan), "");
    EXPECT_EQ(f.runner.calls[0], "docker update --cpus 0.250 abc123");
    EXPECT_EQ(f.runner.calls[1].rfind("docker exec -d abc123 setsid sh -c ", 0), 0U);
    f.runner.calls.clear();
    EXPECT_EQ(f.backend.revert(plan), "");
    EXPECT_EQ(f.runner.calls[0], "docker info --format {{.NCPU}}");
    EXPECT_EQ(f.runner.calls[1], "docker update --cpus 4.000 abc123");
    EXPECT_NE(f.runner.calls[2].find("kill -TERM"), std::string::npos);
}

TEST(Backend, BurnerScriptsEndOnTheirOwn) {
    auto r = request(FaultKind::kCpuPressure, "pg-primary");
    r.params.workers = 3;
    const auto cpu = DockerToxiproxyBackend::burner_script(r, "f-6");
    EXPECT_NE(cpu.find("timeout 15 "), std::string::npos) << cpu;  // 10 s + 5 s
    EXPECT_NE(cpu.find("/tmp/ft-f-6.pid"), std::string::npos);
    r.kind = FaultKind::kMemoryPressure;
    r.params = {};
    r.params.memory_mb = 32;
    const auto mem = DockerToxiproxyBackend::burner_script(r, "f-6");
    EXPECT_NE(mem.find("head -c 33554432"), std::string::npos) << mem;
    EXPECT_NE(mem.find("sleep 15"), std::string::npos);
    r.kind = FaultKind::kDiskIoPressure;
    r.params = {};
    r.params.io_mb = 64;
    const auto io = DockerToxiproxyBackend::burner_script(r, "f-6");
    EXPECT_NE(io.find("count=64 conv=fdatasync"), std::string::npos) << io;
}

TEST(Backend, ReconcileRemovesLeftoverToxicsAndReenablesProxies) {
    Fixture f;
    f.http.responses["GET /proxies/client-pg-primary/toxics"] = HttpClientResponse{
        200, R"([{"name":"ft-old-1","type":"latency"},{"name":"someone-else"}])"};
    f.http.responses["GET /proxies/repl-pg-replica-1"] =
        HttpClientResponse{200, R"({"upstream":"pg-primary:5432","enabled":false})"};
    f.http.responses["GET /proxies/repl-pg-replica-1/toxics"] = HttpClientResponse{200, "[]"};
    const auto changes = f.backend.reconcile_proxies();
    bool removed = false;
    bool reenabled = false;
    for (const auto& c : changes) {
        removed = removed || c.find("removed toxic ft-old-1") != std::string::npos;
        reenabled = reenabled || c.find("re-enabled repl-pg-replica-1") != std::string::npos;
        EXPECT_EQ(c.find("someone-else"), std::string::npos) << "only ft- toxics are touched";
    }
    EXPECT_TRUE(removed);
    EXPECT_TRUE(reenabled);
}

}  // namespace
