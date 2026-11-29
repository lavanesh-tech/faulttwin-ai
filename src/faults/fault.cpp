#include "faulttwin/faults/fault.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "faulttwin/core/json_writer.hpp"
#include "faulttwin/telemetry/node_id.hpp"

namespace faulttwin::faults {
namespace {

struct KindName {
    FaultKind kind;
    std::string_view name;
};
constexpr std::array<KindName, kFaultKindCount> kKindNames{{
    {FaultKind::kNetworkLatency, "network_latency"},
    {FaultKind::kNetworkBandwidth, "network_bandwidth"},
    {FaultKind::kNetworkInterruption, "network_interruption"},
    {FaultKind::kConnectionReset, "connection_reset"},
    {FaultKind::kTelemetryLoss, "telemetry_loss"},
    {FaultKind::kNodeCrash, "node_crash"},
    {FaultKind::kNodeStop, "node_stop"},
    {FaultKind::kNodePause, "node_pause"},
    {FaultKind::kReplicationStall, "replication_stall"},
    {FaultKind::kCpuPressure, "cpu_pressure"},
    {FaultKind::kMemoryPressure, "memory_pressure"},
    {FaultKind::kDiskIoPressure, "disk_io_pressure"},
    {FaultKind::kWorkloadSpike, "workload_spike"},
}};

/// Parameter table: name, member, min, max, and the kinds that accept it.
struct ParamSpec {
    std::string_view name;
    std::optional<std::uint32_t> FaultParams::*member;
    std::uint32_t min;
    std::uint32_t max;
};
constexpr std::array<ParamSpec, 11> kParams{{
    {"latency_ms", &FaultParams::latency_ms, 1, 10000},
    {"jitter_ms", &FaultParams::jitter_ms, 0, 10000},
    {"rate_kbps", &FaultParams::rate_kbps, 1, 1000000},
    {"toxicity_pct", &FaultParams::toxicity_pct, 1, 100},
    {"workers", &FaultParams::workers, 1, 8},
    {"cpu_millicores", &FaultParams::cpu_millicores, 50, 8000},
    {"memory_mb", &FaultParams::memory_mb, 16, 1024},
    {"io_mb", &FaultParams::io_mb, 16, 1024},
    {"clients", &FaultParams::clients, 1, 64},
    {"rate_per_client", &FaultParams::rate_per_client, 1, 200},
    {"query_rows", &FaultParams::query_rows, 0, 10000000},
}};

/// Required and optional parameters per kind.
struct KindParams {
    std::vector<std::string_view> required;
    std::vector<std::string_view> optional;
};

KindParams params_for(FaultKind kind) {
    switch (kind) {
        case FaultKind::kNetworkLatency:
            return {{"latency_ms"}, {"jitter_ms"}};
        case FaultKind::kNetworkBandwidth:
            return {{"rate_kbps"}, {}};
        case FaultKind::kConnectionReset:
            return {{}, {"toxicity_pct"}};
        case FaultKind::kCpuPressure:
            return {{"workers"}, {"cpu_millicores"}};
        case FaultKind::kMemoryPressure:
            return {{"memory_mb"}, {}};
        case FaultKind::kDiskIoPressure:
            return {{"io_mb"}, {}};
        case FaultKind::kWorkloadSpike:
            return {{"clients", "rate_per_client"}, {"query_rows"}};
        case FaultKind::kNetworkInterruption:
        case FaultKind::kTelemetryLoss:
        case FaultKind::kNodeCrash:
        case FaultKind::kNodeStop:
        case FaultKind::kNodePause:
        case FaultKind::kReplicationStall:
            return {};
    }
    return {};
}

bool contains(const std::vector<std::string_view>& names, std::string_view name) {
    return std::ranges::find(names, name) != names.end();
}

}  // namespace

std::string_view to_string(FaultKind kind) noexcept {
    for (const auto& k : kKindNames) {
        if (k.kind == kind) {
            return k.name;
        }
    }
    return "unknown";
}

std::optional<FaultKind> fault_kind_from_string(std::string_view text) noexcept {
    for (const auto& k : kKindNames) {
        if (k.name == text) {
            return k.kind;
        }
    }
    return std::nullopt;
}

std::string_view to_string(NetworkPath path) noexcept {
    switch (path) {
        case NetworkPath::kClient:
            return "client";
        case NetworkPath::kReplication:
            return "replication";
        case NetworkPath::kMonitor:
            return "monitor";
    }
    return "unknown";
}

std::optional<NetworkPath> network_path_from_string(std::string_view text) noexcept {
    for (const auto p : {NetworkPath::kClient, NetworkPath::kReplication, NetworkPath::kMonitor}) {
        if (to_string(p) == text) {
            return p;
        }
    }
    return std::nullopt;
}

bool is_network_kind(FaultKind kind) noexcept {
    switch (kind) {
        case FaultKind::kNetworkLatency:
        case FaultKind::kNetworkBandwidth:
        case FaultKind::kNetworkInterruption:
        case FaultKind::kConnectionReset:
        case FaultKind::kTelemetryLoss:
            return true;
        default:
            return false;
    }
}

bool is_controller_kind(FaultKind kind) noexcept {
    return kind != FaultKind::kWorkloadSpike;
}

std::optional<NetworkPath> effective_path(const FaultRequest& request) noexcept {
    if (request.kind == FaultKind::kTelemetryLoss) {
        return NetworkPath::kMonitor;
    }
    return is_network_kind(request.kind) ? request.path : std::nullopt;
}

bool valid_identifier(std::string_view text) noexcept {
    if (text.empty() || text.size() > 64) {
        return false;
    }
    return std::ranges::all_of(text, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '.' || c == '_' || c == '-';
    });
}

std::string validate_fault_params(FaultKind kind, const std::optional<NetworkPath>& path,
                                  const FaultParams& params) {
    const auto allowed = params_for(kind);
    for (const auto& spec : kParams) {
        const auto& value = params.*spec.member;
        const bool required = contains(allowed.required, spec.name);
        const bool optional = contains(allowed.optional, spec.name);
        if (!value) {
            if (required) {
                return std::string(to_string(kind)) + " requires params." + std::string(spec.name);
            }
            continue;
        }
        if (!required && !optional) {
            return std::string(to_string(kind)) + " does not take params." + std::string(spec.name);
        }
        if (*value < spec.min || *value > spec.max) {
            return "params." + std::string(spec.name) + " must be in [" + std::to_string(spec.min) +
                   ", " + std::to_string(spec.max) + "]";
        }
    }
    if (params.jitter_ms && params.latency_ms && *params.jitter_ms > *params.latency_ms) {
        return "params.jitter_ms must not exceed params.latency_ms";
    }
    if (kind == FaultKind::kTelemetryLoss) {
        if (path && *path != NetworkPath::kMonitor) {
            return "telemetry_loss always uses the monitor path";
        }
    } else if (is_network_kind(kind)) {
        if (!path) {
            return std::string(to_string(kind)) +
                   " requires a path (client, replication or monitor)";
        }
    } else if (path) {
        return std::string(to_string(kind)) + " does not take a path";
    }
    return {};
}

std::string validate_fault_request(const FaultRequest& request) {
    if (telemetry::check_node_id(request.target)) {
        return "target must be a node name (letters, digits, '.', '_', '-', at most 64)";
    }
    if (request.duration < kMinFaultDuration || request.duration > kMaxFaultDurationCeiling) {
        return "duration_ms must be in [1000, 1800000]";
    }
    if (!request.experiment_id.empty() && !valid_identifier(request.experiment_id)) {
        return "experiment_id must be 1-64 characters of [A-Za-z0-9._-]";
    }
    return validate_fault_params(request.kind, request.path, request.params);
}

std::optional<std::uint64_t> json_uint(const core::JsonValue& value, std::uint64_t max) {
    const double* n = value.as_number();
    if (n == nullptr || !std::isfinite(*n) || *n < 0.0 || *n > static_cast<double>(max) ||
        std::floor(*n) != *n) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(*n);
}

std::string params_json(const FaultParams& params) {
    core::JsonObjectBuilder o;
    for (const auto& spec : kParams) {
        if (const auto& v = params.*spec.member) {
            o.uinteger(spec.name, *v);
        }
    }
    return o.done();
}

std::string fault_request_json(const FaultRequest& request) {
    core::JsonObjectBuilder o;
    o.str("kind", to_string(request.kind)).str("target", request.target);
    if (request.path) {
        o.str("path", to_string(*request.path));
    }
    o.raw("params", params_json(request.params))
        .integer("duration_ms", request.duration.count())
        .str("experiment_id", request.experiment_id);
    return o.done();
}

std::variant<FaultParams, std::string> params_from_json(const core::JsonValue& value) {
    const auto* object = value.as_object();
    if (object == nullptr) {
        return std::string("params must be an object");
    }
    FaultParams params;
    for (const auto& [key, member_value] : *object) {
        const ParamSpec* spec = nullptr;
        for (const auto& s : kParams) {
            if (s.name == key) {
                spec = &s;
            }
        }
        if (spec == nullptr) {
            return "unknown parameter params." + key;
        }
        const auto n = json_uint(member_value, 0xFFFFFFFFULL);
        if (!n) {
            return "params." + key + " must be a non-negative integer";
        }
        params.*spec->member = static_cast<std::uint32_t>(*n);
    }
    return params;
}

namespace {

struct RequiredFields {
    bool kind{false};
    bool target{false};
    bool duration{false};
};

std::string string_field(const core::JsonValue& v, std::string_view name, std::string& to) {
    const auto* s = v.as_string();
    if (s == nullptr) {
        return std::string(name) + " must be a string";
    }
    to = *s;
    return {};
}

/// Sets one field of the request; returns an error message, or empty.
std::string request_field(FaultRequest& request, const std::string& key, const core::JsonValue& v,
                          RequiredFields& seen) {
    if (key == "kind") {
        const auto* s = v.as_string();
        const auto kind = s != nullptr ? fault_kind_from_string(*s) : std::nullopt;
        if (!kind) {
            return "kind must be one of the documented fault kinds";
        }
        request.kind = *kind;
        seen.kind = true;
        return {};
    }
    if (key == "target") {
        seen.target = true;
        return string_field(v, "target", request.target);
    }
    if (key == "path") {
        const auto* s = v.as_string();
        auto path = s != nullptr ? network_path_from_string(*s) : std::nullopt;
        if (!path) {
            return "path must be client, replication or monitor";
        }
        request.path = path;
        return {};
    }
    if (key == "params") {
        auto parsed = params_from_json(v);
        if (auto* error = std::get_if<std::string>(&parsed)) {
            return std::move(*error);
        }
        request.params = std::get<FaultParams>(parsed);
        return {};
    }
    if (key == "duration_ms") {
        const auto n = json_uint(v, static_cast<std::uint64_t>(kMaxFaultDurationCeiling.count()));
        if (!n) {
            return "duration_ms must be an integer in [1000, 1800000]";
        }
        request.duration = std::chrono::milliseconds{static_cast<std::int64_t>(*n)};
        seen.duration = true;
        return {};
    }
    if (key == "experiment_id") {
        return string_field(v, "experiment_id", request.experiment_id);
    }
    return "unknown field " + key;
}

}  // namespace

std::variant<FaultRequest, std::string> fault_request_from_json(const core::JsonValue& value) {
    const auto* object = value.as_object();
    if (object == nullptr) {
        return std::string("request body must be a JSON object");
    }
    FaultRequest request;
    RequiredFields seen;
    for (const auto& [key, v] : *object) {
        auto error = request_field(request, key, v, seen);
        if (!error.empty()) {
            return error;
        }
    }
    if (!seen.kind || !seen.target || !seen.duration) {
        return std::string("kind, target and duration_ms are required");
    }
    auto error = validate_fault_request(request);
    if (!error.empty()) {
        return error;
    }
    return request;
}

}  // namespace faulttwin::faults
