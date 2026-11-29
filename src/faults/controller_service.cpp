#include "faulttwin/faults/controller_service.hpp"

#include <algorithm>
#include <utility>
#include <variant>

#include "faulttwin/api/api_service.hpp"
#include "faulttwin/core/json_writer.hpp"

namespace faulttwin::faults {
namespace {

constexpr std::string_view kBearer = "Bearer ";
constexpr std::size_t kMaxBody = 16UL * 1024UL;

std::string bearer(const api::HttpRequest& request) {
    const auto auth = request.header("authorization");
    if (!auth || !auth->starts_with(kBearer)) {
        return {};
    }
    return std::string(auth->substr(kBearer.size()));
}

api::HttpResponse json(int status, std::string body) {
    api::HttpResponse r;
    r.status = status;
    r.body = std::move(body);
    return r;
}

api::HttpResponse unauthorized(std::string_view id) {
    auto r = api::error_response(401, "unauthorized", "a valid lab Bearer token is required", id);
    r.headers.emplace_back("WWW-Authenticate", "Bearer");
    return r;
}

std::string guards_array(const std::vector<GuardResult>& guards) {
    core::JsonArrayBuilder a;
    for (const auto& g : guards) {
        a.add(core::JsonObjectBuilder()
                  .str("guard", to_string(g.id))
                  .boolean("passed", g.passed)
                  .str("detail", g.detail)
                  .done());
    }
    return a.done();
}

}  // namespace

ControllerService::ControllerService(FaultController& controller, core::Logger& logger)
    : controller_(controller), logger_(logger) {}

std::string ControllerService::request_id(const api::HttpRequest& request) {
    if (const auto given = request.header("x-request-id"); given && api::valid_request_id(*given)) {
        return std::string(*given);
    }
    return "fc-" + std::to_string(next_request_.fetch_add(1));
}

api::HttpResponse ControllerService::handle(const api::HttpRequest& request) {
    const std::string id = request_id(request);
    auto r = route(request, id);
    r.headers.emplace_back("X-Request-Id", id);
    logger_.info("http", "request",
                 {{"request_id", id},
                  {"method", request.method},
                  {"path", request.path},
                  {"status", r.status}});
    return r;
}

api::HttpResponse ControllerService::route(const api::HttpRequest& request, const std::string& id) {
    const std::string& path = request.path;
    if (path == "/v1/healthz") {
        if (request.method != "GET") {
            return api::error_response(405, "method_not_allowed", "use GET", id);
        }
        return json(200, core::JsonObjectBuilder()
                             .str("status", "ok")
                             .uinteger("active_faults", controller_.active().size())
                             .done());
    }
    if (path == "/v1/faults" && request.method == "POST") {
        return post_fault(request, id);
    }
    if (path == "/v1/faults" || path.starts_with("/v1/faults/")) {
        if (!controller_.token_ok(bearer(request))) {
            return unauthorized(id);
        }
        return path == "/v1/faults" ? faults_collection(request, id) : fault_item(request, id);
    }
    return api::error_response(404, "not_found", "no such route", id);
}

api::HttpResponse ControllerService::post_fault(const api::HttpRequest& request,
                                                const std::string& id) {
    if (request.body.size() > kMaxBody) {
        return api::error_response(413, "payload_too_large", "body over 16 KiB", id);
    }
    auto parsed = core::parse_json(request.body);
    if (std::holds_alternative<core::JsonError>(parsed)) {
        return api::error_response(400, "invalid_body", "body is not valid JSON", id);
    }
    auto fault = fault_request_from_json(std::get<core::JsonValue>(parsed));
    if (auto* error = std::get_if<std::string>(&fault)) {
        return api::error_response(400, "invalid_body", *error, id);
    }
    auto outcome = controller_.apply(std::get<FaultRequest>(fault), bearer(request), id);
    if (auto* active = std::get_if<ActiveFault>(&outcome)) {
        return json(201, core::JsonObjectBuilder().raw("fault", active_fault_json(*active)).done());
    }
    if (auto* refused = std::get_if<Refused>(&outcome)) {
        const auto& guards = refused->guards;
        if (std::ranges::any_of(guards, [](const GuardResult& g) {
                return g.id == GuardId::kLabToken && !g.passed;
            })) {
            return unauthorized(id);
        }
        std::string first;
        if (const auto it =
                std::ranges::find_if(guards, [](const GuardResult& g) { return !g.passed; });
            it != guards.end()) {
            first = std::string(to_string(it->id)) + ": " + it->detail;
        }
        return json(403, core::JsonObjectBuilder()
                             .raw("error", core::JsonObjectBuilder()
                                               .str("code", "guard_refused")
                                               .str("message", first)
                                               .str("request_id", id)
                                               .done())
                             .raw("guards", guards_array(guards))
                             .done());
    }
    const auto& failed = std::get<ApplyFailed>(outcome);
    return json(502, core::JsonObjectBuilder()
                         .raw("error", core::JsonObjectBuilder()
                                           .str("code", "apply_failed")
                                           .str("message", failed.message)
                                           .str("request_id", id)
                                           .done())
                         .boolean("reverted", failed.reverted)
                         .done());
}

api::HttpResponse ControllerService::faults_collection(const api::HttpRequest& request,
                                                       const std::string& id) {
    if (request.method == "GET") {
        core::JsonArrayBuilder a;
        for (const auto& f : controller_.active()) {
            a.add(active_fault_json(f));
        }
        return json(200, core::JsonObjectBuilder().raw("faults", a.done()).done());
    }
    if (request.method == "DELETE") {
        const auto remaining = controller_.revert_all("requested");
        return json(remaining == 0 ? 200 : 502,
                    core::JsonObjectBuilder().uinteger("remaining", remaining).done());
    }
    auto r = api::error_response(405, "method_not_allowed", "use GET, POST or DELETE", id);
    r.headers.emplace_back("Allow", "GET, POST, DELETE");
    return r;
}

api::HttpResponse ControllerService::fault_item(const api::HttpRequest& request,
                                                const std::string& id) {
    const std::string fault_id = request.path.substr(std::string_view("/v1/faults/").size());
    if (!valid_identifier(fault_id)) {
        return api::error_response(404, "not_found", "no such fault", id);
    }
    if (request.method != "DELETE") {
        auto r = api::error_response(405, "method_not_allowed", "use DELETE", id);
        r.headers.emplace_back("Allow", "DELETE");
        return r;
    }
    const auto result = controller_.revert(fault_id, "requested", id);
    if (!result.found) {
        return api::error_response(404, "not_found", "no such fault", id);
    }
    if (!result.reverted || !result.fault || !result.reverted_at) {
        return api::error_response(502, "revert_failed", result.error, id);
    }
    core::JsonObjectBuilder o;
    o.boolean("reverted", true).raw("fault", active_fault_json(*result.fault));
    o.str("reverted_at", core::iso8601(*result.reverted_at));
    return json(200, o.done());
}

}  // namespace faulttwin::faults
