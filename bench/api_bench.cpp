// Phase 11 micro-benchmarks: the HTTP API as plain C++ (ApiService::handle), without sockets.
// They measure routing, validation, store access, JSON rendering, the access log line (formatted,
// then discarded) and request metrics, which is everything faulttwind does per request except
// the Drogon transport. The transport is measured separately by faulttwin_http_load against a
// running faulttwind (scripts/run-final-benchmarks.sh). Release builds only (ADR-0011).
//
// Fixture: a MemoryIncidentStore holding 10,000 incidents (its default capacity) over 3 nodes x
// 5 rules with 2 evidence values each. The newest incident of each of the 15 (rule, node) pairs
// is open, the other 9,985 are resolved. A StatusBoard holds 3 nodes.

#include <benchmark/benchmark.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "faulttwin/api/api_service.hpp"
#include "faulttwin/api/http.hpp"
#include "faulttwin/api/status_board.hpp"
#include "faulttwin/core/logger.hpp"
#include "faulttwin/observability/metrics.hpp"
#include "faulttwin/storage/memory_incident_store.hpp"

namespace {

namespace api = faulttwin::api;
namespace core = faulttwin::core;
namespace storage = faulttwin::storage;
using std::chrono::seconds;

constexpr std::size_t kIncidents = 10'000;
constexpr std::string_view kApiKey = "bench-api-key-0123456789abcdef";
const core::WallTime kT0{std::chrono::sys_days{std::chrono::year{2026} / 1 / 1}};

struct Fixture {
    storage::MemoryIncidentStore store;
    api::StatusBoard board;
    std::atomic<std::uint64_t> log_bytes{0};
    core::Logger logger{[this](std::string_view line) {
                            log_bytes.fetch_add(line.size(), std::memory_order_relaxed);
                        },
                        core::LogLevel::kInfo, [] { return kT0; }};
    faulttwin::observability::Registry metrics;
    std::unique_ptr<api::ApiService> service;
    bool ok{true};

    explicit Fixture(std::size_t incidents = kIncidents) : store{incidents} {
        static constexpr std::array<std::string_view, 3> kNodes{"pg-primary", "pg-replica-1",
                                                                "pg-replica-2"};
        static constexpr std::array<std::string_view, 5> kRules{
            "replication_lag_high", "probe_latency_high", "connections_saturated", "cpu_saturated",
            "node_unreachable"};
        for (std::size_t i = 0; i < incidents; ++i) {
            storage::NewIncident n;
            n.rule_set_version = "faulttwin.rules.v1";
            n.feature_schema_version = "faulttwin.features.v1";
            n.rule_id = std::string(kRules.at(i % kRules.size()));
            n.node = std::string(kNodes.at((i / kRules.size()) % kNodes.size()));
            n.severity = i % 7 == 0 ? storage::Severity::kCritical : storage::Severity::kWarning;
            const auto at = kT0 + seconds{static_cast<std::int64_t>(i) * 10};
            n.violation_since = at - seconds{5};
            n.opened_at = at;
            n.evidence = {{"lag_seconds.mean", 12.5}, {"lag_seconds.max", 30.0}};
            const auto opened = store.open(n);
            const auto* id = std::get_if<std::uint64_t>(&opened);
            if (id == nullptr) {
                ok = false;  // every benchmark then fails instead of measuring a short store
                continue;
            }
            // Only one incident per (rule, node) may be open, so all but the newest are resolved.
            if (i + 15 < incidents) {
                storage::IncidentEvent e;
                e.kind = faulttwin::detection::DetectionKind::kResolved;
                e.at = at + seconds{3};
                (void)store.resolve(*id, e, storage::Resolution::kRecovered);
            }
        }
        api::ClusterStatus status;
        status.cycles = 1;
        status.last_cycle_at = kT0;
        status.source = "synthetic";
        for (const auto node : kNodes) {
            api::NodeStatus s;
            s.node = std::string(node);
            s.role = node == kNodes[0] ? "primary" : "replica";
            s.availability = "up";
            s.observed_at = kT0;
            s.replication_lag_seconds = 0.25;
            s.probe_latency_ms = 1.5;
            status.nodes.push_back(std::move(s));
        }
        status.firing.push_back({"replication_lag_high", "pg-replica-2"});
        board.publish(std::move(status));

        api::ApiConfig config;
        config.api_key = std::string(kApiKey);
        config.build_version = "0.11.0";
        config.rule_set_version = "faulttwin.rules.v1";
        config.feature_schema_version = "faulttwin.features.v1";
        config.max_cycle_age = std::chrono::hours{24 * 365 * 100};
        auto ids = [n = std::make_shared<std::atomic<std::uint64_t>>(0)] {
            return "bench-" + std::to_string(n->fetch_add(1, std::memory_order_relaxed));
        };
        service = std::make_unique<api::ApiService>(store, board, logger, metrics, config,
                                                    std::move(ids), [] { return kT0; });
    }
};

/// One fixture per process, shared by every benchmark and thread (ApiService is thread-safe).
Fixture& fixture() {
    static Fixture f;
    return f;
}

api::HttpRequest get(std::string path, std::vector<std::pair<std::string, std::string>> q = {}) {
    api::HttpRequest r;
    r.method = "GET";
    r.path = std::move(path);
    r.query = std::move(q);
    return r;
}

/// Runs `request` through the service; any status other than `expected` fails the benchmark,
/// so a number is never reported for an error path by accident.
void run(benchmark::State& state, const api::HttpRequest& request, int expected = 200) {
    if (!fixture().ok) {
        state.SkipWithError("fixture: could not open every incident");
        return;
    }
    auto& service = *fixture().service;
    std::size_t bytes = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (auto _ : state) {
        const auto response = service.handle(request);
        if (response.status != expected) {
            state.SkipWithError("unexpected HTTP status " + std::to_string(response.status));
            break;
        }
        bytes += response.body.size();
        benchmark::DoNotOptimize(response.body.data());
    }
    const std::chrono::duration<double> wall = std::chrono::steady_clock::now() - t0;
    state.SetItemsProcessed(state.iterations());
    state.SetBytesProcessed(static_cast<std::int64_t>(bytes));
    // This thread's requests per second of its own wall time. Google Benchmark sums user
    // counters over threads, so with N threads this is the aggregate rate of all N.
    state.counters["agg_req_per_s"] =
        wall.count() > 0 ? static_cast<double>(state.iterations()) / wall.count() : 0.0;
}

void BM_ApiHealthz(benchmark::State& state) {
    run(state, get("/healthz"));
}
BENCHMARK(BM_ApiHealthz);

void BM_ApiVersion(benchmark::State& state) {
    run(state, get("/api/v1/version"));
}
BENCHMARK(BM_ApiVersion);

void BM_ApiNodes(benchmark::State& state) {
    run(state, get("/api/v1/nodes"));
}
BENCHMARK(BM_ApiNodes);

void BM_ApiGetIncident(benchmark::State& state) {
    run(state, get("/api/v1/incidents/" + std::to_string(kIncidents / 2)));
}
BENCHMARK(BM_ApiGetIncident);

/// The newest page of `limit` incidents (the dashboard's default view).
void BM_ApiListIncidents(benchmark::State& state) {
    run(state, get("/api/v1/incidents", {{"limit", std::to_string(state.range(0))}}));
}
BENCHMARK(BM_ApiListIncidents)->ArgName("limit")->Arg(10)->Arg(50)->Arg(500);

/// Worst case of the in-memory store: a filter that matches nothing walks all 10,000 entries.
void BM_ApiListIncidentsNoMatch(benchmark::State& state) {
    run(state, get("/api/v1/incidents", {{"node", "no-such-node"}, {"limit", "50"}}));
}
BENCHMARK(BM_ApiListIncidentsNoMatch);

/// A selective filter: the 5 open incidents of one node, found by walking the whole store.
void BM_ApiListIncidentsOpenOneNode(benchmark::State& state) {
    run(state, get("/api/v1/incidents", {{"state", "open"}, {"node", "pg-replica-1"}}));
}
BENCHMARK(BM_ApiListIncidentsOpenOneNode);

/// The Prometheus scrape (the registry grows with the routes used above; run order is fixed).
void BM_ApiMetrics(benchmark::State& state) {
    run(state, get("/metrics"));
}
BENCHMARK(BM_ApiMetrics);

/// Rejected request: an unknown query parameter answers 400 without touching the store.
void BM_ApiBadRequest(benchmark::State& state) {
    run(state, get("/api/v1/incidents", {{"bogus", "1"}}), 400);
}
BENCHMARK(BM_ApiBadRequest);

/// POST acknowledge with Bearer auth and a JSON body. Each incident can be acknowledged once, so
/// every repetition builds its own store (untimed) with one incident per iteration, and every
/// request is a 200.
constexpr std::int64_t kAckIterations = 5'000;
void BM_ApiAcknowledge(benchmark::State& state) {
    Fixture local{static_cast<std::size_t>(kAckIterations)};
    if (!local.ok) {
        state.SkipWithError("fixture: could not open every incident");
        return;
    }
    auto& service = *local.service;
    api::HttpRequest r;
    r.method = "POST";
    r.headers = {{"authorization", "Bearer " + std::string(kApiKey)},
                 {"content-type", "application/json"}};
    r.body = R"({"by":"oncall","note":"looking into it"})";
    std::uint64_t id = 1;
    const auto t0 = std::chrono::steady_clock::now();
    for (auto _ : state) {
        r.path = "/api/v1/incidents/" + std::to_string(id++) + "/acknowledge";
        const auto response = service.handle(r);
        if (response.status != 200) {
            state.SkipWithError("unexpected HTTP status " + std::to_string(response.status));
            break;
        }
        benchmark::DoNotOptimize(response.body.data());
    }
    const std::chrono::duration<double> wall = std::chrono::steady_clock::now() - t0;
    state.SetItemsProcessed(state.iterations());
    state.counters["agg_req_per_s"] =
        wall.count() > 0 ? static_cast<double>(state.iterations()) / wall.count() : 0.0;
}
BENCHMARK(BM_ApiAcknowledge)->Iterations(kAckIterations);

/// Reader scaling: GET /api/v1/incidents/{id} from 1-8 threads at once (shared lock on the
/// store, atomics for metrics, a mutex in the logger). agg_req_per_s is the rate of all threads.
void BM_ApiGetIncidentThreads(benchmark::State& state) {
    run(state, get("/api/v1/incidents/" + std::to_string(kIncidents / 3)));
}
BENCHMARK(BM_ApiGetIncidentThreads)->ThreadRange(1, 8)->UseRealTime();

/// Same for the newest 50 incidents, which copies 50 incidents under the shared lock.
void BM_ApiListIncidentsThreads(benchmark::State& state) {
    run(state, get("/api/v1/incidents", {{"limit", "50"}}));
}
BENCHMARK(BM_ApiListIncidentsThreads)->ThreadRange(1, 8)->UseRealTime();

}  // namespace

BENCHMARK_MAIN();
