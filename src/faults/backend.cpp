#include "faulttwin/faults/backend.hpp"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>

#include "faulttwin/core/json_writer.hpp"

namespace faulttwin::faults {
namespace {

constexpr core::JsonLimits kInspectLimits{4UL * 1024UL * 1024UL, 64, 256UL * 1024UL, 200000};

std::string trim(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' ||
                             text.back() == '\t')) {
        text.pop_back();
    }
    std::size_t start = 0;
    while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) {
        ++start;
    }
    return text.substr(start);
}

std::string one_line(std::string text, std::size_t max = 240) {
    for (char& c : text) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    text = trim(std::move(text));
    if (text.size() > max) {
        text.resize(max);
    }
    return text;
}

std::string describe_failure(const ProcessResult& r) {
    if (r.spawn_failed) {
        return one_line(r.err);
    }
    if (r.timed_out) {
        return "docker command timed out";
    }
    return "docker exited " + std::to_string(r.exit_code) + ": " +
           one_line(r.err.empty() ? r.out : r.err);
}

std::string pidfile(const std::string& fault_id) {
    return "/tmp/ft-" + fault_id + ".pid";
}
std::string iofile(const std::string& fault_id) {
    return "/var/lib/postgresql/ft-io-" + fault_id;
}

/// "0.250" for 250 millicores; docker update --cpus takes a decimal.
std::string cpus_text(std::int64_t nano_cpus) {
    const std::int64_t millis = nano_cpus / 1000000;
    std::string frac = std::to_string(millis % 1000);
    frac.insert(0, 3 - frac.size(), '0');
    return std::to_string(millis / 1000) + "." + frac;
}

const std::string* str(const core::JsonValue* v) {
    return v != nullptr ? v->as_string() : nullptr;
}

const core::JsonValue* at(const core::JsonValue& v, std::string_view outer,
                          std::string_view inner) {
    const auto* o = v.find(outer);
    return o != nullptr ? o->find(inner) : nullptr;
}
const bool* as_bool_at(const core::JsonValue& v, std::string_view outer, std::string_view inner) {
    const auto* x = at(v, outer, inner);
    return x != nullptr ? x->as_bool() : nullptr;
}
const double* as_number_at(const core::JsonValue& v, std::string_view outer,
                           std::string_view inner) {
    const auto* x = at(v, outer, inner);
    return x != nullptr ? x->as_number() : nullptr;
}
const core::JsonObject* as_object_at(const core::JsonValue& v, std::string_view outer,
                                     std::string_view inner) {
    const auto* x = at(v, outer, inner);
    return x != nullptr ? x->as_object() : nullptr;
}

}  // namespace

HttpTransport loopback_transport(LoopbackEndpoint endpoint, HttpClientOptions options) {
    return [endpoint = std::move(endpoint), options](
               std::string_view method, std::string_view target, std::string_view body) {
        return http_request(endpoint, method, target, body, {}, options);
    };
}

ContainerFacts parse_docker_inspect(std::string_view json) {
    ContainerFacts facts;
    auto parsed = core::parse_json(json, kInspectLimits);
    if (auto* error = std::get_if<core::JsonError>(&parsed)) {
        facts.error = "docker inspect output is not JSON: " + error->message;
        return facts;
    }
    const auto& root = std::get<core::JsonValue>(parsed);
    const auto* array = root.as_array();
    if (array == nullptr || array->size() != 1 || array->front().as_object() == nullptr) {
        facts.error = "docker inspect did not return exactly one container";
        return facts;
    }
    const auto& c = array->front();
    if (const auto* id = str(c.find("Id"))) {
        facts.id = *id;
    }
    if (const auto* running = as_bool_at(c, "State", "Running")) {
        facts.running = *running;
    }
    if (const auto* paused = as_bool_at(c, "State", "Paused")) {
        facts.paused = *paused;
    }
    if (const auto* labels = as_object_at(c, "Config", "Labels")) {
        for (const auto& [k, v] : *labels) {
            if (const auto* s = v.as_string()) {
                facts.labels.emplace(k, *s);
            }
        }
    }
    if (const auto* nano = as_number_at(c, "HostConfig", "NanoCpus")) {
        facts.nano_cpus = static_cast<std::int64_t>(*nano);
    }
    if (const auto* networks = as_object_at(c, "NetworkSettings", "Networks")) {
        for (const auto& [name, n] : *networks) {
            const auto* ip = str(n.find("IPAddress"));
            facts.networks.emplace_back(name, ip != nullptr ? *ip : std::string());
        }
    }
    facts.found = !facts.id.empty();
    if (!facts.found) {
        facts.error = "container has no Id";
    }
    // A stopped container keeps its network entries with empty addresses; report none.
    if (!facts.running) {
        facts.networks.clear();
    }
    return facts;
}

DockerToxiproxyBackend::DockerToxiproxyBackend(const LabConfig& config, ProcessRunner& runner,
                                               HttpTransport toxiproxy, std::string docker_program,
                                               std::chrono::milliseconds command_timeout)
    : config_(config),
      runner_(runner),
      toxiproxy_(std::move(toxiproxy)),
      docker_(std::move(docker_program)),
      timeout_(command_timeout) {}

ProcessResult DockerToxiproxyBackend::docker(std::vector<std::string> args) {
    args.insert(args.begin(), docker_);
    return runner_.run(args, timeout_);
}

std::variant<std::string, std::string> DockerToxiproxyBackend::find_container(
    std::string_view service) {
    const auto r = docker({"ps", "-a", "-q", "--no-trunc", "--filter",
                           "label=com.docker.compose.project=" + config_.compose_project,
                           "--filter", "label=com.docker.compose.service=" + std::string(service)});
    if (!r.ok()) {
        return std::variant<std::string, std::string>(std::in_place_index<1>, describe_failure(r));
    }
    const std::string out = trim(r.out);
    if (out.empty()) {
        return std::variant<std::string, std::string>(
            std::in_place_index<1>, "no container for service " + std::string(service) +
                                        " in project " + config_.compose_project);
    }
    if (out.find('\n') != std::string::npos) {
        return std::variant<std::string, std::string>(
            std::in_place_index<1>, "more than one container for service " + std::string(service));
    }
    return std::variant<std::string, std::string>(std::in_place_index<0>, out);
}

ContainerFacts DockerToxiproxyBackend::inspect(std::string_view service) {
    auto id = find_container(service);
    if (id.index() == 1) {
        ContainerFacts facts;
        facts.error = std::get<1>(id);
        return facts;
    }
    const auto r = docker({"inspect", "--type", "container", std::get<0>(id)});
    if (!r.ok()) {
        ContainerFacts facts;
        facts.error = describe_failure(r);
        return facts;
    }
    return parse_docker_inspect(r.out);
}

ProxyFacts DockerToxiproxyBackend::proxy_facts(std::string_view proxy) {
    ProxyFacts facts;
    auto response = toxiproxy_("GET", "/proxies/" + std::string(proxy), "");
    if (auto* error = std::get_if<HttpClientError>(&response)) {
        facts.error = error->message;
        return facts;
    }
    const auto& ok = std::get<HttpClientResponse>(response);
    if (ok.status != 200) {
        facts.error = "toxiproxy returned HTTP " + std::to_string(ok.status);
        return facts;
    }
    auto parsed = core::parse_json(ok.body);
    if (std::holds_alternative<core::JsonError>(parsed)) {
        facts.error = "toxiproxy response is not JSON";
        return facts;
    }
    const auto& root = std::get<core::JsonValue>(parsed);
    const auto* upstream = str(root.find("upstream"));
    if (upstream == nullptr) {
        facts.error = "toxiproxy response has no upstream";
        return facts;
    }
    facts.found = true;
    facts.upstream = *upstream;
    if (const auto* enabled = root.find("enabled"); enabled != nullptr) {
        if (const auto* b = enabled->as_bool()) {
            facts.enabled = *b;
        }
    }
    return facts;
}

TargetFacts DockerToxiproxyBackend::gather(const LabNode& node, const FaultRequest& request) {
    TargetFacts facts;
    facts.container = inspect(node.service);
    if (facts.container.found && facts.container.running && !facts.container.paused) {
        const auto r = docker({"exec", facts.container.id, "psql", "-X", "-A", "-t", "-q", "-U",
                               "postgres", "-d", "postgres", "-c", "SHOW " + config_.guc_name});
        facts.guc.checked = r.ok();
        if (r.ok()) {
            facts.guc.value = trim(r.out);
        } else {
            facts.guc.error = describe_failure(r);
        }
    } else {
        facts.guc.error = "target container is not running";
    }
    if (const auto path = effective_path(request)) {
        facts.proxy_container = inspect(config_.toxiproxy_service);
        if (const auto& proxy = node.proxy(*path)) {
            facts.proxy = proxy_facts(*proxy);
        } else {
            facts.proxy = ProxyFacts{false, {}, true, "no proxy configured"};
        }
    }
    return facts;
}

RevertPlan DockerToxiproxyBackend::plan(const LabNode& node, const FaultRequest& request,
                                        const TargetFacts& facts, const std::string& fault_id) {
    RevertPlan plan;
    plan.fault_id = fault_id;
    plan.kind = request.kind;
    plan.container_id = facts.container.id;
    if (const auto path = effective_path(request)) {
        plan.proxy = node.proxy(*path);
        if (request.kind != FaultKind::kNetworkInterruption) {
            plan.toxic_name = "ft-" + fault_id;
        }
    }
    if (request.kind == FaultKind::kCpuPressure && request.params.cpu_millicores) {
        plan.restore_nano_cpus = facts.container.nano_cpus;
    }
    plan.burner = request.kind == FaultKind::kCpuPressure ||
                  request.kind == FaultKind::kMemoryPressure ||
                  request.kind == FaultKind::kDiskIoPressure;
    return plan;
}

std::string DockerToxiproxyBackend::burner_script(const FaultRequest& request,
                                                  const std::string& fault_id) {
    // Every value below is either an enum-derived constant or a validated integer; the fault
    // id is generated by the controller ([0-9a-f-]). Each script ends on its own after the
    // fault duration (plus 5 s), so a fault cannot outlive a controller that died.
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(request.duration).count() + 5;
    const std::string d = std::to_string(seconds);
    const std::string pid = pidfile(fault_id);
    switch (request.kind) {
        case FaultKind::kCpuPressure: {
            const std::string w = std::to_string(request.params.workers.value_or(1));
            return "echo $$ > " + pid + "; i=0; while [ \"$i\" -lt " + w + " ]; do timeout " + d +
                   " sh -c 'while :; do :; done' & i=$((i+1)); done; wait; rm -f " + pid;
        }
        case FaultKind::kMemoryPressure: {
            const std::string bytes = std::to_string(
                static_cast<std::uint64_t>(request.params.memory_mb.value_or(16)) * 1048576ULL);
            return "echo $$ > " + pid + "; { head -c " + bytes + " /dev/zero; sleep " + d +
                   "; } | tail > /dev/null; rm -f " + pid;
        }
        case FaultKind::kDiskIoPressure: {
            const std::string mb = std::to_string(request.params.io_mb.value_or(16));
            const std::string file = iofile(fault_id);
            return "echo $$ > " + pid + "; end=$(( $(date +%s) + " + d +
                   " )); while [ \"$(date +%s)\" -lt \"$end\" ]; do dd if=/dev/zero of=" + file +
                   " bs=1048576 count=" + mb + " conv=fdatasync 2>/dev/null; rm -f " + file +
                   "; done; rm -f " + pid;
        }
        default:
            return {};
    }
}

std::string DockerToxiproxyBackend::toxiproxy_call(std::string_view method,
                                                   const std::string& target,
                                                   const std::string& body, bool missing_ok) {
    auto response = toxiproxy_(method, target, body);
    if (auto* error = std::get_if<HttpClientError>(&response)) {
        return "toxiproxy: " + error->message;
    }
    const auto& ok = std::get<HttpClientResponse>(response);
    if (ok.status >= 200 && ok.status < 300) {
        return {};
    }
    if (missing_ok && ok.status == 404) {
        return {};
    }
    return "toxiproxy returned HTTP " + std::to_string(ok.status) + ": " + one_line(ok.body, 160);
}

std::vector<std::string> DockerToxiproxyBackend::reconcile_proxies() {
    std::vector<std::string> changes;
    for (const auto& node : config_.nodes) {
        for (const auto path :
             {NetworkPath::kClient, NetworkPath::kReplication, NetworkPath::kMonitor}) {
            if (const auto& proxy = node.proxy(path)) {
                reconcile_proxy(*proxy, changes);
            }
        }
    }
    return changes;
}

void DockerToxiproxyBackend::reconcile_proxy(const std::string& proxy,
                                             std::vector<std::string>& changes) {
    const auto with_error = [](std::string text, const std::string& error) {
        if (!error.empty()) {
            text += " (failed: ";
            text += error;
            text += ")";
        }
        return text;
    };
    auto response = toxiproxy_("GET", "/proxies/" + proxy + "/toxics", "");
    const auto* ok = std::get_if<HttpClientResponse>(&response);
    if (ok == nullptr || ok->status != 200) {
        changes.push_back("could not list toxics of " + proxy);
        return;
    }
    auto parsed = core::parse_json(ok->body);
    const auto* root = std::get_if<core::JsonValue>(&parsed);
    const auto* toxics = root != nullptr ? root->as_array() : nullptr;
    if (toxics != nullptr) {
        for (const auto& toxic : *toxics) {
            const auto* name = str(toxic.find("name"));
            if (name == nullptr || !name->starts_with("ft-") || !valid_identifier(*name)) {
                continue;
            }
            const auto error =
                toxiproxy_call("DELETE", "/proxies/" + proxy + "/toxics/" + *name, "", true);
            changes.push_back(with_error("removed toxic " + *name + " from " + proxy, error));
        }
    }
    const auto facts = proxy_facts(proxy);
    if (facts.found && !facts.enabled) {
        const auto error =
            toxiproxy_call("POST", "/proxies/" + proxy,
                           core::JsonObjectBuilder().boolean("enabled", true).done(), false);
        changes.push_back(with_error("re-enabled " + proxy, error));
    }
}

std::string DockerToxiproxyBackend::apply(const LabNode& /*node*/, const FaultRequest& request,
                                          const RevertPlan& plan) {
    const auto toxic = [&](std::string_view type, std::string_view stream, double toxicity,
                           const std::string& attributes) -> std::string {
        if (!plan.proxy || !plan.toxic_name) {
            return "revert plan has no proxy or toxic name";
        }
        core::JsonObjectBuilder body;
        body.str("name", *plan.toxic_name)
            .str("type", type)
            .str("stream", stream)
            .num("toxicity", toxicity)
            .raw("attributes", attributes);
        return toxiproxy_call("POST", "/proxies/" + *plan.proxy + "/toxics", body.done(), false);
    };
    switch (request.kind) {
        case FaultKind::kNetworkLatency:
            return toxic("latency", "downstream", 1.0,
                         core::JsonObjectBuilder()
                             .uinteger("latency", request.params.latency_ms.value_or(0))
                             .uinteger("jitter", request.params.jitter_ms.value_or(0))
                             .done());
        case FaultKind::kNetworkBandwidth:
            return toxic("bandwidth", "downstream", 1.0,
                         core::JsonObjectBuilder()
                             .uinteger("rate", request.params.rate_kbps.value_or(1))
                             .done());
        case FaultKind::kConnectionReset:
            return toxic("reset_peer", "upstream",
                         static_cast<double>(request.params.toxicity_pct.value_or(100)) / 100.0,
                         core::JsonObjectBuilder().uinteger("timeout", 0).done());
        case FaultKind::kTelemetryLoss:
            return toxic("timeout", "upstream", 1.0,
                         core::JsonObjectBuilder().uinteger("timeout", 0).done());
        case FaultKind::kNetworkInterruption:
            if (!plan.proxy) {
                return "revert plan has no proxy";
            }
            return toxiproxy_call("POST", "/proxies/" + *plan.proxy,
                                  core::JsonObjectBuilder().boolean("enabled", false).done(),
                                  false);
        case FaultKind::kNodeCrash: {
            const auto r = docker({"kill", "--signal", "KILL", plan.container_id});
            return r.ok() ? std::string() : describe_failure(r);
        }
        case FaultKind::kNodeStop: {
            const auto r = docker({"stop", "--time", "10", plan.container_id});
            return r.ok() ? std::string() : describe_failure(r);
        }
        case FaultKind::kNodePause: {
            const auto r = docker({"pause", plan.container_id});
            return r.ok() ? std::string() : describe_failure(r);
        }
        case FaultKind::kReplicationStall: {
            const auto r = docker({"exec", plan.container_id, "psql", "-X", "-A", "-t", "-q", "-U",
                                   "postgres", "-d", "postgres", "-v", "ON_ERROR_STOP=1", "-c",
                                   "SELECT pg_wal_replay_pause()"});
            return r.ok() ? std::string() : describe_failure(r);
        }
        case FaultKind::kCpuPressure:
        case FaultKind::kMemoryPressure:
        case FaultKind::kDiskIoPressure: {
            if (request.kind == FaultKind::kCpuPressure && request.params.cpu_millicores) {
                const auto quota =
                    static_cast<std::int64_t>(*request.params.cpu_millicores) * 1000000;
                const auto r = docker({"update", "--cpus", cpus_text(quota), plan.container_id});
                if (!r.ok()) {
                    return describe_failure(r);
                }
            }
            const auto r = docker({"exec", "-d", plan.container_id, "setsid", "sh", "-c",
                                   burner_script(request, plan.fault_id)});
            return r.ok() ? std::string() : describe_failure(r);
        }
        case FaultKind::kWorkloadSpike:
            return "workload_spike is executed by the runner, not the controller";
    }
    return "unsupported fault kind";
}

std::string DockerToxiproxyBackend::revert(const RevertPlan& plan) {
    switch (plan.kind) {
        case FaultKind::kNetworkLatency:
        case FaultKind::kNetworkBandwidth:
        case FaultKind::kConnectionReset:
        case FaultKind::kTelemetryLoss:
            if (!plan.proxy || !plan.toxic_name) {
                return "revert plan has no proxy or toxic name";
            }
            return toxiproxy_call(
                "DELETE", "/proxies/" + *plan.proxy + "/toxics/" + *plan.toxic_name, "", true);
        case FaultKind::kNetworkInterruption:
            if (!plan.proxy) {
                return "revert plan has no proxy";
            }
            return toxiproxy_call("POST", "/proxies/" + *plan.proxy,
                                  core::JsonObjectBuilder().boolean("enabled", true).done(), false);
        case FaultKind::kNodeCrash:
        case FaultKind::kNodeStop: {
            const auto r = docker({"start", plan.container_id});
            return r.ok() ? std::string() : describe_failure(r);
        }
        case FaultKind::kNodePause: {
            const auto r = docker({"inspect", "--type", "container", plan.container_id});
            if (r.ok() && !parse_docker_inspect(r.out).paused) {
                return {};  // already running (idempotent)
            }
            const auto u = docker({"unpause", plan.container_id});
            return u.ok() ? std::string() : describe_failure(u);
        }
        case FaultKind::kReplicationStall: {
            const auto r = docker({"exec", plan.container_id, "psql", "-X", "-A", "-t", "-q", "-U",
                                   "postgres", "-d", "postgres", "-v", "ON_ERROR_STOP=1", "-c",
                                   "SELECT pg_wal_replay_resume()"});
            return r.ok() ? std::string() : describe_failure(r);
        }
        case FaultKind::kCpuPressure:
        case FaultKind::kMemoryPressure:
        case FaultKind::kDiskIoPressure:
            return revert_pressure(plan);
        case FaultKind::kWorkloadSpike:
            return {};
    }
    return "unsupported fault kind";
}

std::string DockerToxiproxyBackend::restore_cpus(const RevertPlan& plan) {
    if (!plan.restore_nano_cpus) {
        return {};
    }
    // Docker cannot clear a CPU limit (`--cpus 0` is ignored), so a container that had none
    // gets a limit equal to every host CPU, which does not throttle it.
    std::int64_t restore = *plan.restore_nano_cpus;
    if (restore == 0) {
        const auto info = docker({"info", "--format", "{{.NCPU}}"});
        long long ncpu = 0;
        if (info.ok()) {
            ncpu = std::strtoll(info.out.c_str(), nullptr, 10);
        }
        restore = std::max(1LL, ncpu) * 1000000000LL;
    }
    const auto r = docker({"update", "--cpus", cpus_text(restore), plan.container_id});
    return r.ok() ? std::string() : describe_failure(r);
}

std::string DockerToxiproxyBackend::revert_pressure(const RevertPlan& plan) {
    std::string error = restore_cpus(plan);
    const auto pid = pidfile(plan.fault_id);
    const auto r = docker({"exec", plan.container_id, "sh", "-c",
                           "if [ -f " + pid + " ]; then kill -TERM -- -\"$(cat " + pid +
                               ")\" 2>/dev/null; rm -f " + pid + "; fi; rm -f " +
                               iofile(plan.fault_id) + "; true"});
    if (!r.ok() && error.empty()) {
        // A container that is not running has no burner left to stop.
        const auto state = docker({"inspect", "--type", "container", plan.container_id});
        if (!state.ok() || parse_docker_inspect(state.out).running) {
            error = describe_failure(r);
        }
    }
    return error;
}

}  // namespace faulttwin::faults
