#include "faultctl_options.hpp"

#include <array>
#include <charconv>
#include <utility>

#include "faulttwin/faults/http_client.hpp"

namespace faulttwin::faultctl {

std::string faultctl_usage(std::string_view program) {
    std::string u = "Usage: ";
    u += program;
    u += R"( [options]

ft-faultctl: FaultTwin's lab-only fault controller (Phase 6). The only FaultTwin process
that runs docker or talks to Toxiproxy. It applies a fault only if every environment
guard passes (docs/architecture/overview.md section 6.9) and writes every decision to an
append-only audit log. Faults revert at their deadline, on request, and on shutdown.

Environment:
  FAULTTWIN_ENV=lab       required; ft-faultctl refuses to start without it

Options:
  --listen HOST:PORT      loopback address to serve on (default 127.0.0.1:58475)
  --lab-config PATH       allow-list of lab targets (default lab/faultctl/lab-targets.json)
  --token-file PATH       lab token file, mode 600 (default .lab/faultctl.token)
  --audit-log PATH        JSON-lines audit log, appended (default .lab/faultctl-audit.jsonl)
  --docker PROGRAM        docker CLI to run (default docker, looked up on PATH)
  --reap-interval-ms N    how often deadlines are checked, 50-5000 (default 250)
  --log-level LEVEL       debug | info | warn | error (default info)
  -h, --help              show this help
)";
    return u;
}

namespace {

/// Applies one option that takes a value. Returns an error message, or empty.
std::string set_option(FaultctlOptions& o, std::string_view arg,
                       std::optional<std::string_view> v) {
    if (arg == "--listen") {
        const auto endpoint = v ? faults::parse_loopback_endpoint(*v) : std::nullopt;
        if (!endpoint) {
            return "--listen must be a 127.0.0.0/8 address with a port";
        }
        o.listen_host = endpoint->host;
        o.listen_port = endpoint->port;
        return {};
    }
    const std::array<std::pair<std::string_view, std::string*>, 4> paths{{
        {"--lab-config", &o.lab_config},
        {"--token-file", &o.token_file},
        {"--audit-log", &o.audit_log},
        {"--docker", &o.docker},
    }};
    for (const auto& [name, path] : paths) {
        if (arg != name) {
            continue;
        }
        if (!v || v->empty()) {
            return std::string(arg) + " needs a value";
        }
        *path = std::string(*v);
        return {};
    }
    if (arg == "--reap-interval-ms") {
        unsigned n = 0;
        if (!v || std::from_chars(v->data(), v->data() + v->size(), n).ec != std::errc{} ||
            n < 50 || n > 5000) {
            return "--reap-interval-ms must be 50-5000";
        }
        o.reap_interval = std::chrono::milliseconds{n};
        return {};
    }
    if (arg == "--log-level") {
        const auto level = v ? core::log_level_from_string(*v) : std::nullopt;
        if (!level) {
            return "--log-level must be debug, info, warn or error";
        }
        o.log_level = *level;
        return {};
    }
    return "unknown option '" + std::string(arg) + "'";
}

}  // namespace

std::variant<FaultctlOptions, HelpRequested, UsageError> parse_faultctl_options(
    const std::vector<std::string_view>& args, const EnvLookup& env) {
    FaultctlOptions o;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto arg = args[i];
        if (arg == "-h" || arg == "--help") {
            return HelpRequested{};
        }
        std::optional<std::string_view> value;
        if (i + 1 < args.size()) {
            value = args[++i];
        }
        auto error = set_option(o, arg, value);
        if (!error.empty()) {
            return UsageError{std::move(error)};
        }
    }
    const auto environment = env("FAULTTWIN_ENV");
    if (environment != "lab") {
        return UsageError{
            "FAULTTWIN_ENV must be 'lab' (ft-faultctl only runs against the "
            "disposable Compose lab)"};
    }
    o.environment = *environment;
    return o;
}

}  // namespace faulttwin::faultctl
