// FaultController (Phase 6, ADR-0023) with a fake backend: guards gate every fault, the revert
// plan is registered before anything changes, deadlines revert, failures are audited.

#include "faulttwin/faults/controller.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "faults_test_support.hpp"
#include "faulttwin/core/json.hpp"
#include "faulttwin/core/logger.hpp"
#include "faulttwin/faults/controller_service.hpp"

namespace {

using namespace faulttwin::faults;
using faulttwin::core::WallTime;
using faulttwin::faults::testing::kToken;
using faulttwin::faults::testing::lab_config;
using faulttwin::faults::testing::lab_container;
using std::chrono::milliseconds;

class FakeBackend final : public FaultBackend {
  public:
    TargetFacts gather(const LabNode& node, const FaultRequest& request) override {
        ++gathers;
        TargetFacts f;
        f.container = lab_container(node.service, "172.18.0.2");
        f.guc = {true, guc_value, {}};
        if (effective_path(request)) {
            f.proxy_container = lab_container("toxiproxy", "172.18.0.9");
            const bool monitor = effective_path(request) == NetworkPath::kMonitor;
            f.proxy = ProxyFacts{
                true, (monitor ? node.service : "pg-primary") + std::string(":5432"), true, {}};
        }
        return f;
    }
    RevertPlan plan(const LabNode&, const FaultRequest& request, const TargetFacts& facts,
                    const std::string& id) override {
        RevertPlan p;
        p.fault_id = id;
        p.kind = request.kind;
        p.container_id = facts.container.id;
        return p;
    }
    std::string apply(const LabNode&, const FaultRequest&, const RevertPlan& plan) override {
        calls.push_back("apply " + plan.fault_id);
        if (on_apply) {
            on_apply(plan);
        }
        return apply_error;
    }
    std::string revert(const RevertPlan& plan) override {
        calls.push_back("revert " + plan.fault_id);
        if (revert_failures > 0) {
            --revert_failures;
            return "docker start failed";
        }
        return {};
    }

    int gathers{0};
    std::string guc_value{"on"};
    std::string apply_error;
    int revert_failures{0};
    std::vector<std::string> calls;
    std::function<void(const RevertPlan&)> on_apply;
};

struct Fixture {
    explicit Fixture(std::optional<std::string> env = std::string("lab"))
        : controller(
              lab_config(), backend, audit,
              [] { return TokenFacts{true, true, true, true, kToken}; }, std::move(env),
              [this] { return now; }) {}
    FakeBackend backend;
    MemoryAuditSink audit;
    WallTime now{std::chrono::sys_days{std::chrono::year{2026} / 11 / 28}};
    FaultController controller;

    [[nodiscard]] std::vector<std::string> events() const {
        std::vector<std::string> out;
        for (const auto& line : audit.lines()) {
            const auto parsed = faulttwin::core::parse_json(line);
            const auto* v = std::get_if<faulttwin::core::JsonValue>(&parsed);
            if (v != nullptr && v->find("event") != nullptr) {
                out.push_back(*v->find("event")->as_string());
            }
        }
        return out;
    }
};

FaultRequest pause(const std::string& target, milliseconds duration = milliseconds{5000}) {
    FaultRequest r;
    r.kind = FaultKind::kNodePause;
    r.target = target;
    r.duration = duration;
    r.experiment_id = "unit";
    return r;
}

TEST(FaultController, AppliesWhenEveryGuardPassesAndAuditsInOrder) {
    Fixture f;
    const auto outcome = f.controller.apply(pause("pg-replica-1"), kToken, "r1");
    ASSERT_TRUE(std::holds_alternative<ActiveFault>(outcome));
    const auto& fault = std::get<ActiveFault>(outcome);
    EXPECT_EQ(fault.status, FaultStatus::kActive);
    EXPECT_EQ(f.controller.active().size(), 1U);
    EXPECT_EQ(f.events(),
              (std::vector<std::string>{"guard_evaluation", "revert_registered", "applied"}));
}

TEST(FaultController, RevertPlanIsRegisteredBeforeTheFaultIsApplied) {
    Fixture f;
    std::vector<ActiveFault> seen;
    f.backend.on_apply = [&](const RevertPlan&) { seen = f.controller.active(); };
    (void)f.controller.apply(pause("pg-replica-1"), kToken, "r1");
    ASSERT_EQ(seen.size(), 1U);
    EXPECT_EQ(seen.front().status, FaultStatus::kApplying);
    EXPECT_EQ(seen.front().deadline, f.now + milliseconds{5000});
}

TEST(FaultController, WrongTokenIsRefusedWithoutTouchingDocker) {
    Fixture f;
    const auto outcome = f.controller.apply(pause("pg-replica-1"), std::string(64, 'z'), "r1");
    ASSERT_TRUE(std::holds_alternative<Refused>(outcome));
    EXPECT_EQ(f.backend.gathers, 0);
    EXPECT_TRUE(f.backend.calls.empty());
    EXPECT_EQ(f.events(), (std::vector<std::string>{"guard_evaluation"}));
}

TEST(FaultController, NonLabEnvironmentIsRefusedWithoutTouchingDocker) {
    Fixture f(std::nullopt);
    const auto outcome = f.controller.apply(pause("pg-replica-1"), kToken, "r1");
    ASSERT_TRUE(std::holds_alternative<Refused>(outcome));
    EXPECT_EQ(f.backend.gathers, 0);
}

TEST(FaultController, ServerWithoutTheLabGucIsRefused) {
    Fixture f;
    f.backend.guc_value = "off";
    const auto outcome = f.controller.apply(pause("pg-replica-1"), kToken, "r1");
    ASSERT_TRUE(std::holds_alternative<Refused>(outcome));
    EXPECT_TRUE(f.backend.calls.empty());
}

TEST(FaultController, OneFaultPerTargetAndActiveLimit) {
    Fixture f;
    ASSERT_TRUE(std::holds_alternative<ActiveFault>(
        f.controller.apply(pause("pg-replica-1"), kToken, "a")));
    EXPECT_TRUE(
        std::holds_alternative<Refused>(f.controller.apply(pause("pg-replica-1"), kToken, "b")));
    ASSERT_TRUE(std::holds_alternative<ActiveFault>(
        f.controller.apply(pause("pg-replica-2"), kToken, "c")));
    ASSERT_TRUE(
        std::holds_alternative<ActiveFault>(f.controller.apply(pause("pg-primary"), kToken, "d")));
    auto stall = pause("pg-replica-1");
    stall.kind = FaultKind::kReplicationStall;
    EXPECT_TRUE(std::holds_alternative<Refused>(f.controller.apply(stall, kToken, "e")));
    EXPECT_EQ(f.controller.active().size(), 3U);
}

TEST(FaultController, ApplyFailureRevertsAndForgetsTheFault) {
    Fixture f;
    f.backend.apply_error = "docker pause failed";
    const auto outcome = f.controller.apply(pause("pg-replica-1"), kToken, "r1");
    ASSERT_TRUE(std::holds_alternative<ApplyFailed>(outcome));
    EXPECT_TRUE(std::get<ApplyFailed>(outcome).reverted);
    EXPECT_TRUE(f.controller.active().empty());
    ASSERT_EQ(f.backend.calls.size(), 2U);
    EXPECT_EQ(f.backend.calls[1].rfind("revert ", 0), 0U);
    EXPECT_EQ(f.events().back(), "apply_failed");
}

TEST(FaultController, DeadlineRevertsAutomatically) {
    Fixture f;
    (void)f.controller.apply(pause("pg-replica-1", milliseconds{3000}), kToken, "r1");
    f.now += milliseconds{2999};
    EXPECT_EQ(f.controller.reap(), 0U);
    EXPECT_EQ(f.controller.active().size(), 1U);
    f.now += milliseconds{1};
    EXPECT_EQ(f.controller.reap(), 1U);
    EXPECT_TRUE(f.controller.active().empty());
    EXPECT_EQ(f.events().back(), "reverted");
}

TEST(FaultController, FailedRevertIsRetriedByReap) {
    Fixture f;
    const auto applied = f.controller.apply(pause("pg-replica-1"), kToken, "r1");
    const auto id = std::get<ActiveFault>(applied).id;
    f.backend.revert_failures = 1;
    const auto first = f.controller.revert(id, "request");
    EXPECT_TRUE(first.found);
    EXPECT_FALSE(first.reverted);
    ASSERT_EQ(f.controller.active().size(), 1U);
    EXPECT_EQ(f.controller.active().front().status, FaultStatus::kRevertFailed);
    EXPECT_EQ(f.controller.reap(), 1U);  // retried before its deadline
    EXPECT_TRUE(f.controller.active().empty());
}

TEST(FaultController, RevertUnknownIdIsNotFound) {
    Fixture f;
    EXPECT_FALSE(f.controller.revert("nope", "request").found);
}

TEST(FaultController, RevertAllUndoesNewestFirst) {
    Fixture f;
    const auto a = std::get<ActiveFault>(f.controller.apply(pause("pg-replica-1"), kToken, "a")).id;
    const auto b = std::get<ActiveFault>(f.controller.apply(pause("pg-replica-2"), kToken, "b")).id;
    f.backend.calls.clear();
    EXPECT_EQ(f.controller.revert_all("shutdown"), 0U);
    EXPECT_EQ(f.backend.calls, (std::vector<std::string>{"revert " + b, "revert " + a}));
}

TEST(FaultController, AuditLinesAreJsonWithTheGuardResults) {
    Fixture f;
    (void)f.controller.apply(pause("meta-db"), kToken, "r1");
    const auto lines = f.audit.lines();
    ASSERT_EQ(lines.size(), 1U);
    const auto parsed = faulttwin::core::parse_json(lines.front());
    ASSERT_TRUE(std::holds_alternative<faulttwin::core::JsonValue>(parsed));
    const auto& v = std::get<faulttwin::core::JsonValue>(parsed);
    const auto* data = v.find("data");
    ASSERT_NE(data, nullptr);
    const auto* allowed = data->find("allowed");
    ASSERT_NE(allowed, nullptr);
    const auto* flag = allowed->as_bool();
    ASSERT_NE(flag, nullptr);
    EXPECT_FALSE(*flag);
    EXPECT_EQ(lines.front().find(kToken), std::string::npos) << "the token must never be logged";
}

// ---- REST routes -------------------------------------------------------------------------

faulttwin::api::HttpRequest http(std::string method, std::string path, std::string body = {},
                                 std::string token = kToken) {
    faulttwin::api::HttpRequest r;
    r.method = std::move(method);
    r.path = std::move(path);
    r.body = std::move(body);
    if (!token.empty()) {
        r.headers.emplace_back("authorization", "Bearer " + token);
    }
    r.headers.emplace_back("x-request-id", "req-1");
    return r;
}

struct ServiceFixture : Fixture {
    faulttwin::core::Logger logger{[](std::string_view) {}};
    ControllerService service{controller, logger};
};

const char* const kPauseBody =
    R"({"kind":"node_pause","target":"pg-replica-1","duration_ms":5000,"experiment_id":"t"})";

TEST(ControllerService, HealthNeedsNoToken) {
    ServiceFixture f;
    const auto r = f.service.handle(http("GET", "/v1/healthz", {}, ""));
    EXPECT_EQ(r.status, 200);
    EXPECT_NE(r.body.find("\"active_faults\":0"), std::string::npos);
}

TEST(ControllerService, ApplyListRevert) {
    ServiceFixture f;
    const auto created = f.service.handle(http("POST", "/v1/faults", kPauseBody));
    ASSERT_EQ(created.status, 201) << created.body;
    const auto id = f.controller.active().at(0).id;
    EXPECT_NE(f.service.handle(http("GET", "/v1/faults")).body.find(id), std::string::npos);
    const auto deleted = f.service.handle(http("DELETE", "/v1/faults/" + id));
    EXPECT_EQ(deleted.status, 200) << deleted.body;
    EXPECT_NE(deleted.body.find("reverted_at"), std::string::npos);
    EXPECT_EQ(f.service.handle(http("DELETE", "/v1/faults/" + id)).status, 404);
}

TEST(ControllerService, MissingOrWrongTokenIs401) {
    ServiceFixture f;
    EXPECT_EQ(f.service.handle(http("POST", "/v1/faults", kPauseBody, "")).status, 401);
    EXPECT_EQ(f.service.handle(http("POST", "/v1/faults", kPauseBody, std::string(64, 'q'))).status,
              401);
    EXPECT_EQ(f.service.handle(http("GET", "/v1/faults", {}, "")).status, 401);
    EXPECT_EQ(f.service.handle(http("DELETE", "/v1/faults", {}, "")).status, 401);
    EXPECT_TRUE(f.controller.active().empty());
}

TEST(ControllerService, GuardRefusalIs403WithEveryGuard) {
    ServiceFixture f;
    const auto r = f.service.handle(
        http("POST", "/v1/faults",
             R"({"kind":"node_crash","target":"meta-db","duration_ms":5000,"experiment_id":"t"})"));
    EXPECT_EQ(r.status, 403);
    EXPECT_NE(r.body.find("guard_refused"), std::string::npos);
    EXPECT_NE(r.body.find("\"guard\":\"known_target\",\"passed\":false"), std::string::npos)
        << r.body;
}

TEST(ControllerService, BadBodiesAre400) {
    ServiceFixture f;
    EXPECT_EQ(f.service.handle(http("POST", "/v1/faults", "{")).status, 400);
    EXPECT_EQ(f.service.handle(http("POST", "/v1/faults", R"({"kind":"rm -rf"})")).status, 400);
    EXPECT_EQ(f.service
                  .handle(http("POST", "/v1/faults",
                               R"({"kind":"node_pause","target":"pg-replica-1","duration_ms":5000,)"
                               R"("experiment_id":"t","extra":1})"))
                  .status,
              400);
    EXPECT_EQ(f.service.handle(http("POST", "/v1/faults", std::string(17 * 1024, ' '))).status,
              413);
}

TEST(ControllerService, ApplyFailureIs502) {
    ServiceFixture f;
    f.backend.apply_error = "boom";
    EXPECT_EQ(f.service.handle(http("POST", "/v1/faults", kPauseBody)).status, 502);
}

TEST(ControllerService, UnknownRoutesAndMethods) {
    ServiceFixture f;
    EXPECT_EQ(f.service.handle(http("GET", "/v1/nope")).status, 404);
    EXPECT_EQ(f.service.handle(http("PUT", "/v1/faults")).status, 405);
    EXPECT_EQ(f.service.handle(http("GET", "/v1/faults/abc")).status, 405);
    EXPECT_EQ(f.service.handle(http("DELETE", "/v1/faults/..%2f")).status, 404);
}

TEST(ControllerService, DeleteAllRevertsEverything) {
    ServiceFixture f;
    ASSERT_EQ(f.service.handle(http("POST", "/v1/faults", kPauseBody)).status, 201);
    const auto r = f.service.handle(http("DELETE", "/v1/faults"));
    EXPECT_EQ(r.status, 200);
    EXPECT_TRUE(f.controller.active().empty());
}

}  // namespace
