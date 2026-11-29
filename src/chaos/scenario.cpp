#include "faulttwin/chaos/scenario.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <utility>

#include "faulttwin/core/json.hpp"
#include "faulttwin/core/json_writer.hpp"
#include "faulttwin/core/sha256.hpp"
#include "faulttwin/telemetry/node_id.hpp"

namespace faulttwin::chaos {
namespace {

using core::JsonValue;
using faults::FaultKind;
using faults::NetworkPath;

/// Error type for the parser: the first problem found, with its location.
struct Problem {
    std::string message;
};

/// Strict member access: every key of `object` must be in `allowed`, and `required` keys must
/// be present.
std::optional<Problem> check_members(const JsonValue& object, std::string_view where,
                                     std::initializer_list<std::string_view> required,
                                     std::initializer_list<std::string_view> optional = {}) {
    const auto* members = object.as_object();
    if (members == nullptr) {
        return Problem{std::string(where) + " must be an object"};
    }
    for (const auto& [key, unused] : *members) {
        const bool known = std::ranges::find(required, key) != required.end() ||
                           std::ranges::find(optional, key) != optional.end();
        if (!known) {
            return Problem{std::string(where) + ": unknown field '" + key + "'"};
        }
    }
    for (const auto key : required) {
        if (object.find(key) == nullptr) {
            return Problem{std::string(where) + ": missing field '" + std::string(key) + "'"};
        }
    }
    return std::nullopt;
}

std::optional<std::uint64_t> uint_in(const JsonValue* v, std::uint64_t min, std::uint64_t max) {
    if (v == nullptr) {
        return std::nullopt;
    }
    const auto n = faults::json_uint(*v, max);
    if (!n || *n < min) {
        return std::nullopt;
    }
    return n;
}

std::optional<double> number_in(const JsonValue* v, double min, double max) {
    if (v == nullptr || v->as_number() == nullptr) {
        return std::nullopt;
    }
    const double d = *v->as_number();
    if (!std::isfinite(d) || d < min || d > max) {
        return std::nullopt;
    }
    return d;
}

bool valid_name(std::string_view s) {
    return !telemetry::check_node_id(s).has_value();
}

std::string reasons_json(const std::vector<FailureReason>& reasons) {
    core::JsonArrayBuilder a;
    for (const auto r : reasons) {
        a.add_str(to_string(r));
    }
    return a.done();
}

std::string step_json(const FaultStep& step, bool with_id) {
    core::JsonObjectBuilder o;
    if (with_id) {
        o.str("id", step.id);
    }
    o.str("kind", faults::to_string(step.kind)).str("target", step.target);
    if (step.path) {
        o.str("path", faults::to_string(*step.path));
    }
    o.raw("params", faults::params_json(step.params))
        .num("start_s", static_cast<double>(step.start.count()) / 1000.0)
        .num("duration_s", static_cast<double>(step.duration.count()) / 1000.0);
    return o.done();
}

std::string topology_json(const TopologySpec& t) {
    core::JsonArrayBuilder replicas;
    for (const auto& r : t.replicas) {
        replicas.add_str(r);
    }
    return core::JsonObjectBuilder()
        .str("primary", t.primary)
        .raw("replicas", replicas.done())
        .done();
}

std::string workload_json(const WorkloadSpec& w) {
    return core::JsonObjectBuilder()
        .uinteger("clients", w.clients)
        .uinteger("rate_per_client", w.rate_per_client)
        .uinteger("payload_bytes", w.payload_bytes)
        .done();
}

std::string timeline_json(const TimelineSpec& t) {
    return core::JsonObjectBuilder()
        .integer("baseline_s", t.baseline.count())
        .integer("max_recovery_s", t.max_recovery.count())
        .integer("tail_s", t.tail.count())
        .done();
}

std::string failure_json(const FailureDefinition& f) {
    return core::JsonObjectBuilder()
        .num("write_availability_below", f.write_availability_below)
        .num("p99_latency_ms_above", f.p99_latency_ms_above)
        .num("replica_lag_seconds_above", f.replica_lag_seconds_above)
        .num("replica_lag_bytes_above", f.replica_lag_bytes_above)
        .integer("node_unavailable_s", f.node_unavailable_for.count())
        .integer("sustain_s", f.sustain.count())
        .done();
}

std::string recovery_json(const RecoveryCriteria& r) {
    return core::JsonObjectBuilder()
        .integer("within_s", r.within.count())
        .num("write_availability_at_least", r.write_availability_at_least)
        .num("replica_lag_bytes_below", r.replica_lag_bytes_below)
        .boolean("all_nodes_up", r.all_nodes_up)
        .integer("hold_s", r.hold.count())
        .done();
}

/// Reads id, kind and target. Returns a problem suffix (".id must ..."), or empty.
std::string step_identity(const JsonValue& v, FaultStep& step) {
    const auto* id = v.find("id")->as_string();
    if (id == nullptr || !faults::valid_identifier(*id)) {
        return ".id must be 1-64 characters of [A-Za-z0-9._-]";
    }
    step.id = *id;
    const auto* kind = v.find("kind")->as_string();
    const auto parsed_kind = kind != nullptr ? faults::fault_kind_from_string(*kind) : std::nullopt;
    if (!parsed_kind) {
        return ".kind is not a known fault kind";
    }
    step.kind = *parsed_kind;
    const auto* target = v.find("target")->as_string();
    if (target == nullptr || !valid_name(*target)) {
        return ".target must be a node name";
    }
    step.target = *target;
    return {};
}

/// Checks that the step's kind, path and parameters fit its target node.
std::string step_target_problem(const FaultStep& step, bool is_primary) {
    auto error = faults::validate_fault_params(step.kind, step.path, step.params);
    if (!error.empty()) {
        return error;
    }
    if (step.path == NetworkPath::kClient && !is_primary) {
        return "the client path exists only for the primary";
    }
    if (step.path == NetworkPath::kReplication && is_primary) {
        return "the replication path exists only for replicas";
    }
    if (step.kind == FaultKind::kReplicationStall && is_primary) {
        return "replication_stall needs a replica target";
    }
    if (step.kind == FaultKind::kWorkloadSpike && !is_primary) {
        return "workload_spike targets the primary";
    }
    return {};
}

std::variant<FaultStep, Problem> parse_step(const JsonValue& v, std::size_t index,
                                            const TopologySpec& topology) {
    const std::string where = "faults[" + std::to_string(index) + "]";
    if (auto p = check_members(v, where, {"id", "kind", "target", "start_s", "duration_s"},
                               {"path", "params"})) {
        return *p;
    }
    FaultStep step;
    if (auto problem = step_identity(v, step); !problem.empty()) {
        return Problem{where + problem};
    }
    const bool is_primary = step.target == topology.primary;
    const bool is_replica =
        std::ranges::find(topology.replicas, step.target) != topology.replicas.end();
    if (!is_primary && !is_replica) {
        return Problem{where + ".target '" + step.target + "' is not in the topology"};
    }
    if (const auto* path = v.find("path")) {
        const auto* s = path->as_string();
        const auto p = s != nullptr ? faults::network_path_from_string(*s) : std::nullopt;
        if (!p) {
            return Problem{where + ".path must be client, replication or monitor"};
        }
        step.path = p;
    }
    if (const auto* params = v.find("params")) {
        auto parsed = faults::params_from_json(*params);
        if (auto* error = std::get_if<std::string>(&parsed)) {
            return Problem{where + ": " + *error};
        }
        step.params = std::get<faults::FaultParams>(parsed);
    }
    const auto start = number_in(v.find("start_s"), 0.0, 300.0);
    const auto duration = number_in(v.find("duration_s"), 1.0, 300.0);
    if (!start || !duration) {
        return Problem{where + ": start_s must be 0-300 and duration_s 1-300 seconds"};
    }
    step.start = milliseconds{static_cast<std::int64_t>(std::llround(*start * 1000.0))};
    step.duration = milliseconds{static_cast<std::int64_t>(std::llround(*duration * 1000.0))};
    auto error = step_target_problem(step, is_primary);
    if (!error.empty()) {
        return Problem{where + ": " + error};
    }
    return step;
}

}  // namespace

std::string_view to_string(FailureReason reason) noexcept {
    switch (reason) {
        case FailureReason::kWriteAvailability:
            return "write_availability";
        case FailureReason::kWriteLatency:
            return "write_latency";
        case FailureReason::kPrimaryUnavailable:
            return "primary_unavailable";
        case FailureReason::kReplicaUnavailable:
            return "replica_unavailable";
        case FailureReason::kReplicaLag:
            return "replica_lag";
    }
    return "unknown";
}

std::optional<FailureReason> failure_reason_from_string(std::string_view text) noexcept {
    for (const auto r : kAllFailureReasons) {
        if (to_string(r) == text) {
            return r;
        }
    }
    return std::nullopt;
}

std::string_view to_string(Invariant invariant) noexcept {
    switch (invariant) {
        case Invariant::kNoAcknowledgedWriteLost:
            return "no_acknowledged_write_lost";
        case Invariant::kReplicasConverge:
            return "replicas_converge";
        case Invariant::kSinglePrimary:
            return "single_primary";
        case Invariant::kAllFaultsReverted:
            return "all_faults_reverted";
    }
    return "unknown";
}

std::optional<Invariant> invariant_from_string(std::string_view text) noexcept {
    for (const auto i : {Invariant::kNoAcknowledgedWriteLost, Invariant::kReplicasConverge,
                         Invariant::kSinglePrimary, Invariant::kAllFaultsReverted}) {
        if (to_string(i) == text) {
            return i;
        }
    }
    return std::nullopt;
}

std::uint64_t run_seed(std::uint64_t scenario_seed, std::uint32_t run_index) noexcept {
    std::uint64_t z =
        scenario_seed + (0x9E3779B97F4A7C15ULL * (static_cast<std::uint64_t>(run_index) + 1));
    z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31U);
}

milliseconds fault_phase_length(const ScenarioSpec& spec) {
    milliseconds end{0};
    for (const auto& s : spec.faults) {
        end = std::max(end, s.start + s.duration);
    }
    return end;
}

namespace {

std::string parse_identity(const JsonValue& root, ScenarioSpec& spec) {
    const auto* schema = root.find("schema")->as_string();
    if (schema == nullptr || *schema != "faulttwin.scenario.v1") {
        return "schema must be faulttwin.scenario.v1";
    }
    const auto* id = root.find("id")->as_string();
    if (id == nullptr || !faults::valid_identifier(*id)) {
        return "id must be 1-64 characters of [A-Za-z0-9._-]";
    }
    spec.id = *id;
    const auto* description = root.find("description")->as_string();
    if (description == nullptr || description->empty() || description->size() > 400) {
        return "description must be 1-400 characters";
    }
    spec.description = *description;
    static const std::set<std::string> kCategories{
        "network", "database", "replication", "resource", "workload", "telemetry", "overlap"};
    const auto* category = root.find("category")->as_string();
    if (category == nullptr || !kCategories.contains(*category)) {
        return "category must be network, database, replication, resource, workload, telemetry or "
               "overlap";
    }
    spec.category = *category;
    return {};
}

std::string parse_topology(const JsonValue& root, ScenarioSpec& spec) {
    const auto& topology = *root.find("topology");
    if (auto p = check_members(topology, "topology", {"primary", "replicas"})) {
        return p->message;
    }
    const auto* primary = topology.find("primary")->as_string();
    const auto* replicas = topology.find("replicas")->as_array();
    if (primary == nullptr || !valid_name(*primary) || replicas == nullptr || replicas->empty() ||
        replicas->size() > 8) {
        return "topology needs a primary name and 1-8 replica names";
    }
    spec.topology.primary = *primary;
    std::set<std::string> names{*primary};
    for (const auto& r : *replicas) {
        const auto* name = r.as_string();
        if (name == nullptr || !valid_name(*name) || !names.insert(*name).second) {
            return "topology replicas must be distinct node names";
        }
        spec.topology.replicas.push_back(*name);
    }
    return {};
}

std::string parse_workload(const JsonValue& root, ScenarioSpec& spec) {
    const auto& workload = *root.find("workload");
    if (auto p =
            check_members(workload, "workload", {"clients", "rate_per_client", "payload_bytes"})) {
        return p->message;
    }
    const auto clients = uint_in(workload.find("clients"), 1, 32);
    const auto rate = uint_in(workload.find("rate_per_client"), 1, 100);
    const auto payload = uint_in(workload.find("payload_bytes"), 16, 4096);
    if (!clients || !rate || !payload) {
        return "workload: clients 1-32, rate_per_client 1-100, payload_bytes 16-4096";
    }
    spec.workload = {static_cast<std::uint32_t>(*clients), static_cast<std::uint32_t>(*rate),
                     static_cast<std::uint32_t>(*payload)};

    const auto seed = uint_in(root.find("seed"), 0, (1ULL << 53U));
    if (!seed) {
        return "seed must be an integer in [0, 2^53]";
    }
    spec.seed = *seed;
    return {};
}

std::string parse_timeline(const JsonValue& root, ScenarioSpec& spec) {
    const auto& timeline = *root.find("timeline");
    if (auto p = check_members(timeline, "timeline", {"baseline_s", "max_recovery_s", "tail_s"})) {
        return p->message;
    }
    const auto baseline = uint_in(timeline.find("baseline_s"), 5, 120);
    const auto max_recovery = uint_in(timeline.find("max_recovery_s"), 10, 300);
    const auto tail = uint_in(timeline.find("tail_s"), 0, 60);
    if (!baseline || !max_recovery || !tail) {
        return "timeline: baseline_s 5-120, max_recovery_s 10-300, tail_s 0-60";
    }
    spec.timeline = {seconds{static_cast<std::int64_t>(*baseline)},
                     seconds{static_cast<std::int64_t>(*max_recovery)},
                     seconds{static_cast<std::int64_t>(*tail)}};
    return {};
}

std::string check_overlaps(const ScenarioSpec& spec) {
    // The controller allows one active fault per target; overlapping steps on one target would
    // be refused at run time, so they are rejected here.
    for (std::size_t i = 0; i < spec.faults.size(); ++i) {
        for (std::size_t j = i + 1; j < spec.faults.size(); ++j) {
            const auto& a = spec.faults[i];
            const auto& b = spec.faults[j];
            const bool overlap = a.start < b.start + b.duration && b.start < a.start + a.duration;
            const bool controller =
                faults::is_controller_kind(a.kind) && faults::is_controller_kind(b.kind);
            if (a.target == b.target && overlap && controller) {
                return "fault steps '" + a.id + "' and '" + b.id + "' overlap on the same target";
            }
        }
    }
    return {};
}

std::string parse_faults(const JsonValue& root, ScenarioSpec& spec) {
    const auto* steps = root.find("faults")->as_array();
    if (steps == nullptr || steps->empty() || steps->size() > 4) {
        return "faults must be an array of 1-4 steps";
    }
    std::set<std::string> step_ids;
    for (std::size_t i = 0; i < steps->size(); ++i) {
        auto step = parse_step((*steps)[i], i, spec.topology);
        if (auto* p = std::get_if<Problem>(&step)) {
            return p->message;
        }
        auto s = std::get<FaultStep>(std::move(step));
        if (!step_ids.insert(s.id).second) {
            return "fault step id '" + s.id + "' is used twice";
        }
        spec.faults.push_back(std::move(s));
    }
    return check_overlaps(spec);
    return {};
}

std::string parse_ground_truth(const JsonValue& root, ScenarioSpec& spec) {
    const auto& ground_truth = *root.find("ground_truth");
    if (auto p = check_members(ground_truth, "ground_truth", {"record"})) {
        return p->message;
    }
    const auto* record = ground_truth.find("record")->as_array();
    if (record == nullptr || record->empty()) {
        return "ground_truth.record must list the events to timestamp";
    }
    for (const auto& e : *record) {
        const auto* name = e.as_string();
        if (name == nullptr ||
            std::ranges::find(kGroundTruthEvents, *name) == kGroundTruthEvents.end()) {
            return "ground_truth.record has an unknown event";
        }
        if (std::ranges::find(spec.ground_truth_events, *name) != spec.ground_truth_events.end()) {
            return "ground_truth.record lists " + *name + " twice";
        }
        spec.ground_truth_events.push_back(*name);
    }
    for (const auto* const required : {"fault_applied", "fault_reverted"}) {
        if (std::ranges::find(spec.ground_truth_events, required) ==
            spec.ground_truth_events.end()) {
            return "ground_truth.record must include fault_applied and fault_reverted";
        }
    }
    return {};
}

std::string parse_failure_definition(const JsonValue& root, ScenarioSpec& spec) {
    const auto& failure = *root.find("failure_definition");
    if (auto p = check_members(
            failure, "failure_definition",
            {"write_availability_below", "p99_latency_ms_above", "replica_lag_seconds_above",
             "replica_lag_bytes_above", "node_unavailable_s", "sustain_s"})) {
        return p->message;
    }
    const auto availability = number_in(failure.find("write_availability_below"), 0.0, 1.0);
    const auto p99 = number_in(failure.find("p99_latency_ms_above"), 1.0, 60000.0);
    const auto lag_s = number_in(failure.find("replica_lag_seconds_above"), 0.5, 3600.0);
    const auto lag_b = number_in(failure.find("replica_lag_bytes_above"), 1024.0, 1e12);
    const auto unavailable = uint_in(failure.find("node_unavailable_s"), 1, 300);
    const auto sustain = uint_in(failure.find("sustain_s"), 1, 300);
    if (!availability || !p99 || !lag_s || !lag_b || !unavailable || !sustain) {
        return "failure_definition has an out-of-range value";
    }
    spec.failure = {*availability,
                    *p99,
                    *lag_s,
                    *lag_b,
                    seconds{static_cast<std::int64_t>(*unavailable)},
                    seconds{static_cast<std::int64_t>(*sustain)}};
    return {};
}

std::string parse_invariants(const JsonValue& root, ScenarioSpec& spec) {
    const auto* invariants = root.find("invariants")->as_array();
    if (invariants == nullptr || invariants->empty()) {
        return "invariants must be a non-empty array";
    }
    for (const auto& i : *invariants) {
        const auto* name = i.as_string();
        const auto inv = name != nullptr ? invariant_from_string(*name) : std::nullopt;
        if (!inv || std::ranges::find(spec.invariants, *inv) != spec.invariants.end()) {
            return "invariants must be distinct known invariant names";
        }
        spec.invariants.push_back(*inv);
    }
    return {};
}

std::string parse_recovery(const JsonValue& root, ScenarioSpec& spec) {
    const auto& recovery = *root.find("recovery_criteria");
    if (auto p = check_members(recovery, "recovery_criteria",
                               {"within_s", "write_availability_at_least",
                                "replica_lag_bytes_below", "all_nodes_up", "hold_s"})) {
        return p->message;
    }
    const auto within = uint_in(recovery.find("within_s"), 5, 300);
    const auto at_least = number_in(recovery.find("write_availability_at_least"), 0.0, 1.0);
    const auto lag_below = number_in(recovery.find("replica_lag_bytes_below"), 0.0, 1e12);
    const auto* all_up = recovery.find("all_nodes_up")->as_bool();
    const auto hold = uint_in(recovery.find("hold_s"), 1, 60);
    if (!within || !at_least || !lag_below || all_up == nullptr || !hold) {
        return "recovery_criteria has an out-of-range value";
    }
    if (static_cast<std::int64_t>(*within) > spec.timeline.max_recovery.count()) {
        return "recovery_criteria.within_s must not exceed timeline.max_recovery_s";
    }
    spec.recovery = {seconds{static_cast<std::int64_t>(*within)}, *at_least, *lag_below, *all_up,
                     seconds{static_cast<std::int64_t>(*hold)}};
    return {};
}

std::string parse_expected(const JsonValue& root, ScenarioSpec& spec) {
    const auto& expected = *root.find("expected_outcome");
    if (auto p = check_members(expected, "expected_outcome", {"failure", "reasons"})) {
        return p->message;
    }
    const auto* expect_failure = expected.find("failure")->as_bool();
    const auto* reasons = expected.find("reasons")->as_array();
    if (expect_failure == nullptr || reasons == nullptr) {
        return "expected_outcome needs failure (bool) and reasons (array)";
    }
    spec.expected.failure = *expect_failure;
    for (const auto& r : *reasons) {
        const auto* name = r.as_string();
        const auto reason = name != nullptr ? failure_reason_from_string(*name) : std::nullopt;
        if (!reason ||
            std::ranges::find(spec.expected.reasons, *reason) != spec.expected.reasons.end()) {
            return "expected_outcome.reasons must be distinct failure reasons";
        }
        spec.expected.reasons.push_back(*reason);
    }
    if (!spec.expected.failure && !spec.expected.reasons.empty()) {
        return "expected_outcome.reasons must be empty when failure is false";
    }
    if (spec.expected.failure && spec.expected.reasons.empty()) {
        return "expected_outcome.reasons must name at least one reason";
    }
    return {};
}

}  // namespace

std::variant<ScenarioSpec, std::string> scenario_from_json(std::string_view text) {
    auto parsed = core::parse_json(text);
    if (auto* error = std::get_if<core::JsonError>(&parsed)) {
        return "not valid JSON at byte " + std::to_string(error->offset) + ": " + error->message;
    }
    const auto& root = std::get<JsonValue>(parsed);
    if (auto p = check_members(root, "scenario",
                               {"schema", "id", "description", "category", "topology", "workload",
                                "seed", "timeline", "faults", "ground_truth", "failure_definition",
                                "invariants", "recovery_criteria", "expected_outcome"})) {
        return p->message;
    }
    ScenarioSpec spec;
    using Section = std::string (*)(const JsonValue&, ScenarioSpec&);
    static constexpr std::array<Section, 10> kSections{
        parse_identity, parse_topology,     parse_workload,           parse_timeline,
        parse_faults,   parse_ground_truth, parse_failure_definition, parse_invariants,
        parse_recovery, parse_expected};
    for (const auto section : kSections) {
        auto error = section(root, spec);
        if (!error.empty()) {
            return error;
        }
    }
    return spec;
}

std::string scenario_json(const ScenarioSpec& spec) {
    core::JsonArrayBuilder steps;
    for (const auto& s : spec.faults) {
        steps.add(step_json(s, true));
    }
    core::JsonArrayBuilder events;
    for (const auto& e : spec.ground_truth_events) {
        events.add_str(e);
    }
    core::JsonArrayBuilder invariants;
    for (const auto i : spec.invariants) {
        invariants.add_str(to_string(i));
    }
    return core::JsonObjectBuilder()
        .str("schema", "faulttwin.scenario.v1")
        .str("id", spec.id)
        .str("description", spec.description)
        .str("category", spec.category)
        .raw("topology", topology_json(spec.topology))
        .raw("workload", workload_json(spec.workload))
        .uinteger("seed", spec.seed)
        .raw("timeline", timeline_json(spec.timeline))
        .raw("faults", steps.done())
        .raw("ground_truth", core::JsonObjectBuilder().raw("record", events.done()).done())
        .raw("failure_definition", failure_json(spec.failure))
        .raw("invariants", invariants.done())
        .raw("recovery_criteria", recovery_json(spec.recovery))
        .raw("expected_outcome", core::JsonObjectBuilder()
                                     .boolean("failure", spec.expected.failure)
                                     .raw("reasons", reasons_json(spec.expected.reasons))
                                     .done())
        .done();
}

std::string configuration_key(const ScenarioSpec& spec) {
    core::JsonArrayBuilder steps;
    for (const auto& s : spec.faults) {
        steps.add(step_json(s, false));
    }
    return core::JsonObjectBuilder()
        .raw("topology", topology_json(spec.topology))
        .raw("workload", workload_json(spec.workload))
        .raw("timeline", timeline_json(spec.timeline))
        .raw("faults", steps.done())
        .raw("failure_definition", failure_json(spec.failure))
        .done();
}

std::string configuration_hash(const ScenarioSpec& spec) {
    return core::sha256_hex(configuration_key(spec));
}

}  // namespace faulttwin::chaos
