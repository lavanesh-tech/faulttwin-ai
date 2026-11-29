// faulttwin-chaos: runs chaos experiments against the Compose lab and writes labelled datasets.

#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include "chaos_options.hpp"
#include "faulttwin/chaos/catalog.hpp"
#include "faulttwin/chaos/experiment.hpp"
#include "faulttwin/chaos/fault_client.hpp"
#include "faulttwin/collectors/libpq_session.hpp"

namespace {

namespace chaos = faulttwin::chaos;
namespace cli = faulttwin::chaos_cli;
namespace col = faulttwin::collectors;

constexpr int kExitOk = 0;
constexpr int kExitInvalid = 1;
constexpr int kExitUsage = 2;
constexpr int kExitInternalError = 3;
constexpr int kExitRunsInvalid = 4;

// Set by the signal thread, read by the run loop.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<bool> g_stop{false};

std::optional<std::string> read_token(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) {
        return std::nullopt;
    }
    std::string token;
    std::getline(in, token);
    while (!token.empty() && (token.back() == '\r' || token.back() == ' ')) {
        token.pop_back();
    }
    return token.empty() ? std::nullopt : std::optional{token};
}

chaos::SessionFactory factory(col::PgEndpoint endpoint, col::PgCredentials credentials,
                              col::ConnectOptions options) {
    return [endpoint = std::move(endpoint), credentials = std::move(credentials),
            options = std::move(
                options)]() -> std::variant<std::unique_ptr<col::SqlSession>, col::SqlError> {
        auto connected = col::LibpqSession::connect(endpoint, credentials, options);
        if (auto* error = std::get_if<col::SqlError>(&connected)) {
            return std::move(*error);
        }
        return std::unique_ptr<col::SqlSession>(
            std::move(std::get<std::unique_ptr<col::LibpqSession>>(connected)));
    };
}

chaos::SnapshotFn collector(col::PgEndpoint endpoint, col::PgCredentials credentials,
                            col::ConnectOptions options) {
    auto c = std::make_shared<col::PgNodeCollector>(std::move(endpoint), std::move(credentials),
                                                    std::move(options));
    return [c] { return c->collect(); };
}

const col::PgEndpoint* find(const std::vector<col::PgEndpoint>& list, const std::string& node) {
    for (const auto& e : list) {
        if (e.node == node) {
            return &e;
        }
    }
    return nullptr;
}

int validate(const cli::ChaosOptions& options) {
    const auto catalog = chaos::load_catalog(options.paths);
    std::cout << chaos::catalog_report(catalog);
    return catalog.errors.empty() && !catalog.entries.empty() ? kExitOk : kExitInvalid;
}

/// Connection settings for the four kinds of session a run opens.
struct Connections {
    col::PgCredentials monitor_creds;
    col::PgCredentials workload_creds;
    col::ConnectOptions monitor;
    col::ConnectOptions oracle;
    col::ConnectOptions verify;
    col::ConnectOptions load;
};

Connections connections(const cli::LabAccess& lab) {
    Connections c{{lab.monitor_user, lab.monitor_password, lab.dbname},
                  {lab.workload_user, lab.workload_password, lab.dbname},
                  {},
                  {},
                  {},
                  {}};
    c.monitor.application_name = "faulttwin-chaos-monitor";
    c.oracle.application_name = "faulttwin-chaos-oracle";
    c.verify.application_name = "faulttwin-chaos-verify";
    c.verify.read_only = false;
    c.verify.query_timeout = std::chrono::milliseconds{15000};
    c.verify.statement_timeout = std::chrono::milliseconds{12000};
    c.load.application_name = "faulttwin-chaos-load";
    c.load.read_only = false;
    return c;
}

/// The scenario's nodes wired to the lab. Returns an error message, or empty.
std::string build_io(const chaos::ScenarioSpec& spec, const cli::LabAccess& lab,
                     const Connections& c, chaos::ExperimentIo& io) {
    std::vector<std::string> names{spec.topology.primary};
    names.insert(names.end(), spec.topology.replicas.begin(), spec.topology.replicas.end());
    for (const auto& name : names) {
        const auto* oracle = find(lab.oracle_nodes, name);
        const auto* monitor = find(lab.monitor_nodes, name);
        if (oracle == nullptr || monitor == nullptr) {
            return spec.id + " uses node " + name +
                   ", which FT_CHAOS_ORACLE_NODES/FT_CHAOS_MONITOR_NODES lack";
        }
        io.nodes.push_back({name, collector(*monitor, c.monitor_creds, c.monitor),
                            collector(*oracle, c.monitor_creds, c.oracle),
                            factory(*oracle, c.workload_creds, c.verify)});
    }
    io.workload = factory(lab.client, c.workload_creds, c.load);
    return {};
}

/// The catalog entries to run, in catalog order; an unknown id in --only is an error.
std::variant<std::vector<const chaos::CatalogEntry*>, std::string> select_entries(
    const chaos::Catalog& catalog, const std::vector<std::string>& only) {
    std::vector<const chaos::CatalogEntry*> selected;
    std::set<std::string> wanted(only.begin(), only.end());
    const bool all = wanted.empty();
    for (const auto& e : catalog.entries) {
        if (all || wanted.erase(e.spec.id) > 0) {
            selected.push_back(&e);
        }
    }
    if (!wanted.empty()) {
        return "unknown scenario id " + *wanted.begin();
    }
    return selected;
}

void print_run(const chaos::RunSummary& s, std::uint32_t r) {
    std::string verdict;
    if (!s.valid) {
        verdict = "invalid (" + s.invalid_reason + ")";
    } else {
        verdict = s.reproduced ? "matches expected" : "differs from expected";
    }
    std::cout << s.scenario_id << " run " << r << ": " << verdict
              << ", failure=" << (s.observed_failure ? "yes" : "no") << ", steps detected "
              << s.steps_detected << "/" << s.steps << '\n'
              << std::flush;
}

int run(const cli::ChaosOptions& options) {
    auto logger = faulttwin::core::Logger::to_stderr(options.log_level);
    const auto catalog = chaos::load_catalog(options.paths);
    if (!catalog.errors.empty()) {
        std::cerr << chaos::catalog_report(catalog);
        return kExitInvalid;
    }
    auto chosen = select_entries(catalog, options.only);
    if (const auto* error = std::get_if<std::string>(&chosen)) {
        std::cerr << "faulttwin-chaos: " << *error << '\n';
        return kExitUsage;
    }
    const auto& selected = std::get<std::vector<const chaos::CatalogEntry*>>(chosen);
    const auto token = read_token(options.lab.token_file);
    if (!token) {
        std::cerr << "faulttwin-chaos: cannot read the lab token from "
                  << options.lab.token_file.string() << " (run scripts/lab-init-env.sh)\n";
        return kExitUsage;
    }
    chaos::HttpFaultControl control(options.lab.faultctl, *token);
    const auto conn = connections(options.lab);

    std::error_code ec;
    std::filesystem::create_directories(options.out_dir, ec);
    if (ec) {
        std::cerr << "faulttwin-chaos: cannot create " << options.out_dir.string() << ": "
                  << ec.message() << '\n';
        return kExitUsage;
    }
    chaos::RunOptions run_options;
    run_options.out_dir = options.out_dir;
    run_options.git_commit = options.git_commit;
    run_options.environment = options.environment;
    run_options.horizon = options.horizon;

    std::vector<chaos::RunSummary> runs;
    for (std::uint32_t r = 1; r <= options.repeat; ++r) {
        for (const auto* entry : selected) {
            if (g_stop) {
                break;
            }
            chaos::ExperimentIo io;
            io.faults = &control;
            if (auto error = build_io(entry->spec, options.lab, conn, io); !error.empty()) {
                std::cerr << "faulttwin-chaos: " << error << '\n';
                return kExitUsage;
            }
            run_options.run_index = r;
            runs.push_back(chaos::run_experiment(entry->spec, io, run_options, logger));
            print_run(runs.back(), r);
            chaos::write_campaign_files(options.out_dir, runs, catalog.entries.size(),
                                        catalog.distinct_configurations, options.git_commit,
                                        options.environment);
        }
    }
    if (g_stop) {
        std::cerr << "faulttwin-chaos: stopped by signal after " << runs.size() << " run(s)\n";
    }
    const bool all_valid =
        std::ranges::all_of(runs, [](const chaos::RunSummary& s) { return s.valid; });
    return all_valid ? kExitOk : kExitRunsInvalid;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::vector<std::string_view> args(argv + 1, argv + argc);
        const auto env = [](std::string_view key) -> std::optional<std::string> {
            // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread is started
            const char* value = std::getenv(std::string(key).c_str());
            return value == nullptr ? std::nullopt : std::optional<std::string>(value);
        };
        const auto parsed = cli::parse_chaos_options(args, env);
        if (std::holds_alternative<cli::HelpRequested>(parsed)) {
            std::cout << cli::chaos_usage("faulttwin-chaos");
            return kExitOk;
        }
        if (const auto* error = std::get_if<cli::UsageError>(&parsed)) {
            std::cerr << "faulttwin-chaos: " << error->message << "\n\n"
                      << cli::chaos_usage("faulttwin-chaos");
            return kExitUsage;
        }
        const auto& options = std::get<cli::ChaosOptions>(parsed);
        if (options.command == cli::Command::kValidate) {
            return validate(options);
        }
        // SIGINT/SIGTERM: finish the current run (its faults are reverted on schedule), then
        // stop. A second signal exits at once; ft-faultctl still reverts at each deadline.
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGINT);
        sigaddset(&signals, SIGTERM);
        pthread_sigmask(SIG_BLOCK, &signals, nullptr);
        std::atomic<bool> finished{false};
        std::jthread signal_thread([signals, &finished] {
            int sig = 0;
            while (sigwait(&signals, &sig) == 0 && !finished) {
                if (g_stop.exchange(true)) {
                    _exit(130);
                }
                const std::string_view msg =
                    "faulttwin-chaos: stopping after the current run (signal again to abort)\n";
                const auto written = ::write(STDERR_FILENO, msg.data(), msg.size());
                (void)written;
            }
        });
        int code = kExitInternalError;
        try {
            code = run(options);
        } catch (const std::exception& e) {
            std::cerr << "faulttwin-chaos: internal error: " << e.what() << '\n';
        }
        finished = true;
        // Wakes the thread blocked in sigwait (SIGTERM is in its set) so it can be joined.
        // NOLINTNEXTLINE(bugprone-bad-signal-to-kill-thread)
        (void)pthread_kill(signal_thread.native_handle(), SIGTERM);
        signal_thread.join();
        return code;
    } catch (const std::exception& e) {
        std::cerr << "faulttwin-chaos: internal error: " << e.what() << '\n';
        return kExitInternalError;
    }
}
