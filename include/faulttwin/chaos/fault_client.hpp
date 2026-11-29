#pragma once

#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "faulttwin/core/time.hpp"
#include "faulttwin/faults/fault.hpp"
#include "faulttwin/faults/http_client.hpp"

namespace faulttwin::chaos {

struct AppliedFault {
    std::string id;
    core::WallTime applied_at;
};

struct RevertOutcome {
    bool found{true};  ///< false: the controller had already reverted it (deadline)
    core::WallTime reverted_at;
};

/// The runner's view of ft-faultctl. The runner holds a lab token but no Docker access; it can
/// only ask, and the controller decides (ADR-0002, ADR-0023).
class FaultControl {
  public:
    FaultControl() = default;
    FaultControl(const FaultControl&) = delete;
    FaultControl& operator=(const FaultControl&) = delete;
    FaultControl(FaultControl&&) = delete;
    FaultControl& operator=(FaultControl&&) = delete;
    virtual ~FaultControl() = default;

    [[nodiscard]] virtual std::variant<AppliedFault, std::string> apply(
        const faults::FaultRequest& request) = 0;
    [[nodiscard]] virtual std::variant<RevertOutcome, std::string> revert(
        const std::string& id) = 0;
    /// Ids of the active faults.
    [[nodiscard]] virtual std::variant<std::vector<std::string>, std::string> active() = 0;
};

/// HTTP client for ft-faultctl on loopback.
class HttpFaultControl final : public FaultControl {
  public:
    HttpFaultControl(faults::LoopbackEndpoint endpoint, std::string token);

    [[nodiscard]] std::variant<AppliedFault, std::string> apply(
        const faults::FaultRequest& request) override;
    [[nodiscard]] std::variant<RevertOutcome, std::string> revert(const std::string& id) override;
    [[nodiscard]] std::variant<std::vector<std::string>, std::string> active() override;

  private:
    faults::LoopbackEndpoint endpoint_;
    std::string token_;
};

}  // namespace faulttwin::chaos
