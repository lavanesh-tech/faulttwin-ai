#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "faulttwin/faults/fault.hpp"
#include "faulttwin/faults/guards.hpp"
#include "faulttwin/faults/http_client.hpp"
#include "faulttwin/faults/lab_config.hpp"
#include "faulttwin/faults/process.hpp"

namespace faulttwin::faults {

/// The facts the guards need about one request's target.
struct TargetFacts {
    ContainerFacts container;
    GucFacts guc;
    std::optional<ContainerFacts> proxy_container;
    std::optional<ProxyFacts> proxy;
};

/// Everything needed to undo a fault, decided *before* the fault is applied (so the revert is
/// registered first, overview §6.9 guard 5). Revert is idempotent.
struct RevertPlan {
    std::string fault_id;
    FaultKind kind{FaultKind::kNetworkLatency};
    std::string container_id;
    std::optional<std::string> proxy;               ///< network faults
    std::optional<std::string> toxic_name;          ///< toxic-based faults
    std::optional<std::int64_t> restore_nano_cpus;  ///< cpu_pressure with a quota
    bool burner{false};                             ///< a process was started in the container
};

/// The side-effecting part of fault injection. The controller decides *whether*; the backend
/// knows *how*. Tests use a fake; production uses DockerToxiproxyBackend.
class FaultBackend {
  public:
    FaultBackend() = default;
    FaultBackend(const FaultBackend&) = delete;
    FaultBackend& operator=(const FaultBackend&) = delete;
    FaultBackend(FaultBackend&&) = delete;
    FaultBackend& operator=(FaultBackend&&) = delete;
    virtual ~FaultBackend() = default;

    [[nodiscard]] virtual TargetFacts gather(const LabNode& node, const FaultRequest& request) = 0;
    /// Pure: what revert() will need. Called before apply().
    [[nodiscard]] virtual RevertPlan plan(const LabNode& node, const FaultRequest& request,
                                          const TargetFacts& facts,
                                          const std::string& fault_id) = 0;
    /// Empty string on success, otherwise a one-line error.
    [[nodiscard]] virtual std::string apply(const LabNode& node, const FaultRequest& request,
                                            const RevertPlan& plan) = 0;
    [[nodiscard]] virtual std::string revert(const RevertPlan& plan) = 0;
};

/// HTTP transport for the Toxiproxy admin API: (method, target, body) -> response.
using HttpTransport = std::function<std::variant<HttpClientResponse, HttpClientError>(
    std::string_view method, std::string_view target, std::string_view body)>;

[[nodiscard]] HttpTransport loopback_transport(LoopbackEndpoint endpoint,
                                               HttpClientOptions options = {});

/// Parses one container object of `docker inspect` output (a JSON array with one element).
[[nodiscard]] ContainerFacts parse_docker_inspect(std::string_view json);

/// The argument vectors and in-container scripts are built here from enums and numbers only.
class DockerToxiproxyBackend final : public FaultBackend {
  public:
    DockerToxiproxyBackend(const LabConfig& config, ProcessRunner& runner, HttpTransport toxiproxy,
                           std::string docker_program = "docker",
                           std::chrono::milliseconds command_timeout = std::chrono::seconds{30});

    [[nodiscard]] TargetFacts gather(const LabNode& node, const FaultRequest& request) override;
    [[nodiscard]] RevertPlan plan(const LabNode& node, const FaultRequest& request,
                                  const TargetFacts& facts, const std::string& fault_id) override;
    [[nodiscard]] std::string apply(const LabNode& node, const FaultRequest& request,
                                    const RevertPlan& plan) override;
    [[nodiscard]] std::string revert(const RevertPlan& plan) override;

    /// Container id of a Compose service, or an error.
    [[nodiscard]] std::variant<std::string, std::string> find_container(std::string_view service);
    [[nodiscard]] ContainerFacts inspect(std::string_view service);
    [[nodiscard]] ProxyFacts proxy_facts(std::string_view proxy);

    /// Startup reconciliation after an unclean exit: removes every "ft-*" toxic from the
    /// configured proxies and re-enables them. Returns one line per change (for the audit log).
    [[nodiscard]] std::vector<std::string> reconcile_proxies();

    /// The shell script run inside the container for a pressure fault (exposed for tests).
    [[nodiscard]] static std::string burner_script(const FaultRequest& request,
                                                   const std::string& fault_id);

  private:
    [[nodiscard]] ProcessResult docker(std::vector<std::string> args);
    [[nodiscard]] std::string toxiproxy_call(std::string_view method, const std::string& target,
                                             const std::string& body, bool missing_ok);
    void reconcile_proxy(const std::string& proxy, std::vector<std::string>& changes);
    [[nodiscard]] std::string revert_pressure(const RevertPlan& plan);
    [[nodiscard]] std::string restore_cpus(const RevertPlan& plan);

    const LabConfig& config_;
    ProcessRunner& runner_;
    HttpTransport toxiproxy_;
    std::string docker_;
    std::chrono::milliseconds timeout_;
};

}  // namespace faulttwin::faults
