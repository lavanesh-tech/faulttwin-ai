#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "faulttwin/api/http.hpp"
#include "faulttwin/core/logger.hpp"
#include "faulttwin/faults/controller.hpp"

namespace faulttwin::faults {

/// ft-faultctl's REST API (ADR-0023), transport-independent like faulttwind's ApiService:
///   GET    /v1/healthz        no auth; liveness only
///   GET    /v1/faults         active faults
///   POST   /v1/faults         apply a fault (201, 400, 401, 403 guard_refused, 502 apply_failed)
///   DELETE /v1/faults/{id}    revert one fault (200, 404, 502)
///   DELETE /v1/faults         revert every fault
/// Every route except healthz needs "Authorization: Bearer <lab token>". Error bodies use the
/// /api/v1 error format.
class ControllerService {
  public:
    ControllerService(FaultController& controller, core::Logger& logger);

    [[nodiscard]] api::HttpResponse handle(const api::HttpRequest& request);

  private:
    [[nodiscard]] std::string request_id(const api::HttpRequest& request);
    [[nodiscard]] api::HttpResponse route(const api::HttpRequest& request, const std::string& id);
    [[nodiscard]] api::HttpResponse post_fault(const api::HttpRequest& request,
                                               const std::string& id);
    [[nodiscard]] api::HttpResponse faults_collection(const api::HttpRequest& request,
                                                      const std::string& id);
    [[nodiscard]] api::HttpResponse fault_item(const api::HttpRequest& request,
                                               const std::string& id);

    FaultController& controller_;
    core::Logger& logger_;
    std::atomic<std::uint64_t> next_request_{1};
};

}  // namespace faulttwin::faults
