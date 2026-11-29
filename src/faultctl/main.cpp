// ft-faultctl: the lab-only fault controller (Phase 6, ADR-0002, ADR-0023).
//
// Threads: main runs Drogon's event loop (one I/O thread: requests are serialised by the
// controller anyway); a reaper std::jthread reverts faults at their deadline; a signal thread
// takes SIGTERM/SIGINT with sigwait. Shutdown: stop accepting, revert every active fault,
// exit 0 if nothing is left active, 1 otherwise.

#include <drogon/drogon.h>
#include <pthread.h>

#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "drogon_adapter.hpp"
#include "faultctl_options.hpp"
#include "faulttwin/api/api_service.hpp"
#include "faulttwin/core/json_writer.hpp"
#include "faulttwin/faults/backend.hpp"
#include "faulttwin/faults/controller.hpp"
#include "faulttwin/faults/controller_service.hpp"

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define FAULTTWIN_TSAN 1
#endif
#endif
#if defined(__SANITIZE_THREAD__)
#define FAULTTWIN_TSAN 1
#endif

#ifdef FAULTTWIN_TSAN
// The same upstream Trantor shutdown race as faulttwind (src/server/main.cpp): quit() writes
// the wakeup eventfd while the I/O thread's thread_local EventLoop destructor closes it.
// NOLINTNEXTLINE(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming)
extern "C" const char* __tsan_default_suppressions() {
    return "race:trantor::EventLoop::~EventLoop\n";
}
#endif

namespace {

namespace fc = faulttwin::faultctl;
namespace faults = faulttwin::faults;
namespace core = faulttwin::core;
namespace api = faulttwin::api;

constexpr int kExitOk = 0;
constexpr int kExitFaultsLeft = 1;
constexpr int kExitUsage = 2;
constexpr int kExitStartup = 3;

sigset_t shutdown_signals() {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    return set;
}

// NOLINTBEGIN(misc-const-correctness): mutated through references (see src/server/main.cpp)
int run(const fc::FaultctlOptions& options) {
    core::Logger logger = core::Logger::to_stderr(options.log_level);

    std::ifstream config_file(options.lab_config);
    if (!config_file) {
        logger.error("faultctl", "cannot read the lab config", {{"path", options.lab_config}});
        return kExitStartup;
    }
    std::stringstream text;
    text << config_file.rdbuf();
    auto parsed = faults::lab_config_from_json(text.str());
    if (auto* error = std::get_if<std::string>(&parsed)) {
        logger.error("faultctl", "invalid lab config", {{"error", *error}});
        return kExitStartup;
    }
    const auto config = std::get<faults::LabConfig>(std::move(parsed));

    faults::FileAuditSink audit(options.audit_log);
    if (!audit.is_open()) {
        logger.error("faultctl", "cannot open the audit log", {{"path", options.audit_log}});
        return kExitStartup;
    }
    faults::PosixProcessRunner runner;
    faults::DockerToxiproxyBackend backend(
        config, runner, faults::loopback_transport(config.toxiproxy_admin), options.docker);
    faults::FaultController controller(
        config, backend, audit, faults::file_token_reader(options.token_file), options.environment);
    faults::ControllerService service(controller, logger);

    // Startup reconciliation: an earlier controller that died cannot have left a toxic or a
    // disabled proxy behind (pressure processes end on their own; see backend.cpp).
    for (const auto& change : backend.reconcile_proxies()) {
        logger.warn("faultctl", "startup reconciliation", {{"change", change}});
        (void)audit.write(core::JsonObjectBuilder()
                              .str("ts", core::iso8601(core::WallClock::now()))
                              .str("event", "startup_reconciliation")
                              .raw("data", core::JsonObjectBuilder().str("change", change).done())
                              .done());
    }

    std::jthread reaper([&controller, &options](const std::stop_token& stop) {
        while (!stop.stop_requested()) {
            (void)controller.reap();
            std::mutex m;
            std::condition_variable_any cv;
            std::unique_lock lock(m);
            (void)cv.wait_for(lock, stop, options.reap_interval, [] { return false; });
        }
    });

    auto& app = drogon::app();
    app.setLogLevel(trantor::Logger::kWarn)
        .setThreadNum(1)
        .setClientMaxBodySize(16UL * 1024UL)
        // Drogon creates its upload directory tree at startup, relative to the working
        // directory by default; nothing is uploaded here, so keep it out of the repository.
        .setUploadPath(
            (std::filesystem::temp_directory_path() / "faulttwin-drogon-uploads").string())
        .setIdleConnectionTimeout(30)
        .enableServerHeader(false)
        .addListener(options.listen_host, options.listen_port)
        .setDefaultHandler([&service](const drogon::HttpRequestPtr& request,
                                      std::function<void(const drogon::HttpResponsePtr&)>&& reply) {
            const auto respond = std::move(reply);
            auto converted = faulttwin::server::to_api_request(request);
            if (!converted) {
                respond(faulttwin::server::to_drogon_response(
                    api::error_response(400, "invalid_parameter", "malformed query string", "")));
                return;
            }
            respond(faulttwin::server::to_drogon_response(service.handle(*converted)));
        });
    app.disableSigtermHandling();
    std::jthread signal_waiter;
    app.registerBeginningAdvice([&logger, &app, &signal_waiter, &options] {
        signal_waiter = std::jthread([&logger, &app](const std::stop_token& stop) {
            const sigset_t signals = shutdown_signals();
            int sig = 0;
            if (sigwait(&signals, &sig) != 0 || stop.stop_requested()) {
                return;
            }
            logger.info("faultctl", "shutdown requested", {{"signal", sig}});
            app.quit();
        });
        logger.info("faultctl", "listening",
                    {{"address", options.listen_host + ":" + std::to_string(options.listen_port)}});
    });
    app.run();

    if (signal_waiter.joinable()) {
        signal_waiter.request_stop();
        // Wakes the thread blocked in sigwait (SIGTERM is in its set); it does not terminate it.
        // NOLINTNEXTLINE(bugprone-bad-signal-to-kill-thread)
        (void)pthread_kill(signal_waiter.native_handle(), SIGTERM);
        signal_waiter.join();
    }
    reaper.request_stop();
    reaper.join();
    const auto left = controller.revert_all("shutdown");
    logger.info("faultctl", "stopped", {{"faults_left_active", static_cast<std::uint64_t>(left)}});
    return left == 0 ? kExitOk : kExitFaultsLeft;
}
// NOLINTEND(misc-const-correctness)

}  // namespace

int main(int argc, char** argv) {
    try {
        // Block the shutdown signals in every thread before any thread exists; the signal
        // thread takes them with sigwait.
        const sigset_t signals = shutdown_signals();
        pthread_sigmask(SIG_BLOCK, &signals, nullptr);

        const std::vector<std::string_view> args(argv + 1, argv + argc);
        const std::string_view program = argc > 0 ? argv[0] : "ft-faultctl";
        const auto env = [](std::string_view name) -> std::optional<std::string> {
            const std::string key(name);
            // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread is started
            const char* value = std::getenv(key.c_str());
            return value != nullptr ? std::optional<std::string>(value) : std::nullopt;
        };
        const auto parsed = fc::parse_faultctl_options(args, env);
        if (std::holds_alternative<fc::HelpRequested>(parsed)) {
            std::cout << fc::faultctl_usage(program);
            return kExitOk;
        }
        if (const auto* usage = std::get_if<fc::UsageError>(&parsed)) {
            std::cerr << "error: " << usage->message << "\n\n" << fc::faultctl_usage(program);
            return kExitUsage;
        }
        return run(std::get<fc::FaultctlOptions>(parsed));
    } catch (const std::exception& e) {
        std::cerr << "fatal: " << e.what() << '\n';
        return kExitStartup;
    } catch (...) {
        std::cerr << "fatal: unknown exception\n";
        return kExitStartup;
    }
}
