#include "chaos_options.hpp"

#include <charconv>
#include <string>
#include <utility>

namespace faulttwin::chaos_cli {
namespace {

std::optional<std::uint32_t> parse_u32(std::string_view text, std::uint32_t lo, std::uint32_t hi) {
    std::uint32_t n = 0;
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, n);
    if (ec != std::errc{} || ptr != end || n < lo || n > hi) {
        return std::nullopt;
    }
    return n;
}

std::optional<std::string> parse_lab(LabAccess& lab, const EnvLookup& env) {
    const auto list = [&](std::string_view key, std::vector<collectors::PgEndpoint>& out,
                          std::optional<std::string> fallback) -> std::optional<std::string> {
        auto text = env(key);
        if (!text) {
            text = std::move(fallback);
        }
        if (!text) {
            return std::string(key) + " is not set (see .env.example)";
        }
        auto parsed = collectors::parse_endpoint_list(*text);
        if (const auto* e = std::get_if<collectors::EndpointParseError>(&parsed)) {
            return std::string(key) + ": " + e->message;
        }
        out = std::get<std::vector<collectors::PgEndpoint>>(parsed);
        return std::nullopt;
    };
    if (auto e = list("FT_CHAOS_ORACLE_NODES", lab.oracle_nodes, env("FT_MONITOR_NODES"))) {
        return e;
    }
    if (auto e = list("FT_CHAOS_MONITOR_NODES", lab.monitor_nodes, std::nullopt)) {
        return e;
    }
    std::vector<collectors::PgEndpoint> client;
    if (auto e = list("FT_CHAOS_CLIENT_NODE", client, std::string("pg-primary=127.0.0.1:56432"))) {
        return e;
    }
    if (client.size() != 1) {
        return std::string("FT_CHAOS_CLIENT_NODE must name exactly one endpoint");
    }
    lab.client = client.front();
    lab.monitor_user = env("FT_MONITOR_USER").value_or("ft_monitor");
    lab.workload_user = env("FT_WORKLOAD_USER").value_or("ft_workload");
    lab.dbname = env("FT_WORKLOAD_DBNAME").value_or("postgres");
    const auto monitor_pw = env("FT_MONITOR_PASSWORD");
    const auto workload_pw = env("FT_WORKLOAD_PASSWORD");
    if (!monitor_pw || monitor_pw->empty()) {
        return std::string("FT_MONITOR_PASSWORD is not set (see .env.example)");
    }
    if (!workload_pw || workload_pw->empty()) {
        return std::string("FT_WORKLOAD_PASSWORD is not set (see .env.example)");
    }
    lab.monitor_password = *monitor_pw;
    lab.workload_password = *workload_pw;
    if (const auto url = env("FT_FAULTCTL_ADDR")) {
        const auto endpoint = faults::parse_loopback_endpoint(*url);
        if (!endpoint) {
            return std::string("FT_FAULTCTL_ADDR must be a 127.0.0.0/8 HOST:PORT");
        }
        lab.faultctl = *endpoint;
    }
    if (const auto token = env("FT_FAULTCTL_TOKEN_FILE"); token && !token->empty()) {
        lab.token_file = *token;
    }
    for (const auto& monitor : lab.monitor_nodes) {
        bool known = false;
        for (const auto& oracle : lab.oracle_nodes) {
            known = known || oracle.node == monitor.node;
        }
        if (!known) {
            return "FT_CHAOS_MONITOR_NODES names " + monitor.node +
                   ", which FT_CHAOS_ORACLE_NODES does not";
        }
    }
    return std::nullopt;
}

}  // namespace

std::string chaos_usage(std::string_view program) {
    std::string u = "Usage:\n  ";
    u += program;
    u += " validate PATH...\n  ";
    u += program;
    u += R"( run [options] PATH...

faulttwin-chaos (Phase 6): runs chaos experiments against the disposable Compose lab and
writes labelled datasets. PATH is a scenario file or a directory of them (scenarios/).
Faults are applied only through ft-faultctl, which enforces the lab guards.

validate   checks every scenario file (all ten required parts, ranges, unique ids) and
           reports distinct configurations and fault-kind coverage; exit 1 if any is invalid
run        runs each scenario --repeat times and writes one dataset per run plus
           index.csv and campaign.json under --out

Options (run):
  --out DIR             output directory (default results/phase-06/datasets)
  --repeat N            independent runs per scenario, 1-20 (default 1)
  --only ID[,ID...]     run only these scenario ids
  --environment LABEL   label recorded in each manifest (default local-lab)
  --git-commit SHA      commit recorded in each manifest (default $FT_GIT_COMMIT or unknown)
  --horizon-s N         prediction horizon for onset_within_<N>s labels, 10-600 (default 60)
  --log-level LEVEL     debug | info | warn | error (default info)
  -h, --help            show this help

Environment (run):
  FT_CHAOS_ORACLE_NODES   direct node endpoints (default: FT_MONITOR_NODES)
  FT_CHAOS_MONITOR_NODES  monitored endpoints through Toxiproxy, name=host:port,...
  FT_CHAOS_CLIENT_NODE    the primary through the client proxy (default
                          pg-primary=127.0.0.1:56432)
  FT_MONITOR_USER / FT_MONITOR_PASSWORD    read-only monitoring role
  FT_WORKLOAD_USER / FT_WORKLOAD_PASSWORD  workload role (owns schema lab_app)
  FT_FAULTCTL_ADDR        ft-faultctl address (default 127.0.0.1:58475)
  FT_FAULTCTL_TOKEN_FILE  lab token file (default .lab/faultctl.token)
)";
    return u;
}

namespace {

void split_ids(std::string_view rest, std::vector<std::string>& out) {
    while (!rest.empty()) {
        const auto comma = rest.find(',');
        const auto id = rest.substr(0, comma);
        if (!id.empty()) {
            out.emplace_back(id);
        }
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
    }
}

/// Applies one `run` option with its value. Returns an error message, or empty.
std::string set_run_option(ChaosOptions& o, std::string_view arg, std::string_view v) {
    if (arg == "--out") {
        o.out_dir = std::string(v);
    } else if (arg == "--repeat") {
        const auto n = parse_u32(v, 1, 20);
        if (!n) {
            return "--repeat must be 1-20";
        }
        o.repeat = *n;
    } else if (arg == "--only") {
        split_ids(v, o.only);
    } else if (arg == "--environment") {
        o.environment = std::string(v);
    } else if (arg == "--git-commit") {
        o.git_commit = std::string(v);
    } else if (arg == "--horizon-s") {
        const auto n = parse_u32(v, 10, 600);
        if (!n) {
            return "--horizon-s must be 10-600";
        }
        o.horizon = std::chrono::seconds{*n};
    } else if (arg == "--log-level") {
        const auto level = core::log_level_from_string(v);
        if (!level) {
            return "--log-level must be debug, info, warn or error";
        }
        o.log_level = *level;
    } else {
        return "unknown option '" + std::string(arg) + "'";
    }
    return {};
}

}  // namespace

std::variant<ChaosOptions, HelpRequested, UsageError> parse_chaos_options(
    const std::vector<std::string_view>& args, const EnvLookup& env) {
    ChaosOptions o;
    if (const auto commit = env("FT_GIT_COMMIT"); commit && !commit->empty()) {
        o.git_commit = *commit;
    }
    if (args.empty()) {
        return UsageError{"missing command (validate or run)"};
    }
    if (args[0] == "-h" || args[0] == "--help") {
        return HelpRequested{};
    }
    if (args[0] == "validate") {
        o.command = Command::kValidate;
    } else if (args[0] == "run") {
        o.command = Command::kRun;
    } else {
        return UsageError{"unknown command '" + std::string(args[0]) + "'"};
    }
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto arg = args[i];
        if (arg == "-h" || arg == "--help") {
            return HelpRequested{};
        }
        if (!arg.starts_with("--")) {
            o.paths.emplace_back(std::string(arg));
            continue;
        }
        if (o.command == Command::kValidate) {
            return UsageError{"validate takes only paths"};
        }
        if (i + 1 >= args.size()) {
            return UsageError{std::string(arg) + " needs a value"};
        }
        auto error = set_run_option(o, arg, args[++i]);
        if (!error.empty()) {
            return UsageError{std::move(error)};
        }
    }
    if (o.paths.empty()) {
        return UsageError{"no scenario files or directories given"};
    }
    if (o.command == Command::kRun) {
        if (auto error = parse_lab(o.lab, env)) {
            return UsageError{*error};
        }
    }
    return o;
}

}  // namespace faulttwin::chaos_cli
