#include "faulttwin/chaos/fault_client.hpp"

#include <utility>

#include "faulttwin/core/json.hpp"

namespace faulttwin::chaos {
namespace {

constexpr faults::HttpClientOptions kOptions{std::chrono::seconds{60}, 1024UL * 1024UL};

std::string error_text(const faults::HttpClientResponse& r) {
    auto parsed = core::parse_json(r.body);
    if (const auto* root = std::get_if<core::JsonValue>(&parsed)) {
        if (const auto* e = root->find("error")) {
            const auto* code = e->find("code");
            const auto* message = e->find("message");
            if (code != nullptr && code->as_string() != nullptr && message != nullptr &&
                message->as_string() != nullptr) {
                return "HTTP " + std::to_string(r.status) + " " + *code->as_string() + ": " +
                       *message->as_string();
            }
        }
    }
    return "HTTP " + std::to_string(r.status);
}

std::optional<core::WallTime> time_member(const core::JsonValue& object, std::string_view key) {
    const auto* v = object.find(key);
    if (v == nullptr || v->as_string() == nullptr) {
        return std::nullopt;
    }
    return core::parse_iso8601(*v->as_string());
}

}  // namespace

HttpFaultControl::HttpFaultControl(faults::LoopbackEndpoint endpoint, std::string token)
    : endpoint_(std::move(endpoint)), token_(std::move(token)) {}

std::variant<AppliedFault, std::string> HttpFaultControl::apply(
    const faults::FaultRequest& request) {
    auto response =
        faults::http_request(endpoint_, "POST", "/v1/faults", faults::fault_request_json(request),
                             {{"Authorization", "Bearer " + token_}}, kOptions);
    if (auto* error = std::get_if<faults::HttpClientError>(&response)) {
        return "ft-faultctl: " + error->message;
    }
    const auto& r = std::get<faults::HttpClientResponse>(response);
    if (r.status != 201) {
        return error_text(r);
    }
    auto parsed = core::parse_json(r.body);
    const auto* root = std::get_if<core::JsonValue>(&parsed);
    const auto* fault = root != nullptr ? root->find("fault") : nullptr;
    const auto* id = fault != nullptr ? fault->find("id") : nullptr;
    const auto applied = fault != nullptr ? time_member(*fault, "applied_at") : std::nullopt;
    if (id == nullptr || id->as_string() == nullptr || !applied) {
        return std::string("ft-faultctl: malformed apply response");
    }
    return AppliedFault{*id->as_string(), *applied};
}

std::variant<RevertOutcome, std::string> HttpFaultControl::revert(const std::string& id) {
    if (!faults::valid_identifier(id)) {
        return std::string("invalid fault id");
    }
    auto response = faults::http_request(endpoint_, "DELETE", "/v1/faults/" + id, "",
                                         {{"Authorization", "Bearer " + token_}}, kOptions);
    if (auto* error = std::get_if<faults::HttpClientError>(&response)) {
        return "ft-faultctl: " + error->message;
    }
    const auto& r = std::get<faults::HttpClientResponse>(response);
    if (r.status == 404) {
        return RevertOutcome{false, core::WallClock::now()};
    }
    if (r.status != 200) {
        return error_text(r);
    }
    auto parsed = core::parse_json(r.body);
    const auto* root = std::get_if<core::JsonValue>(&parsed);
    const auto at = root != nullptr ? time_member(*root, "reverted_at") : std::nullopt;
    if (!at) {
        return std::string("ft-faultctl: malformed revert response");
    }
    return RevertOutcome{true, *at};
}

std::variant<std::vector<std::string>, std::string> HttpFaultControl::active() {
    auto response = faults::http_request(endpoint_, "GET", "/v1/faults", "",
                                         {{"Authorization", "Bearer " + token_}}, kOptions);
    if (auto* error = std::get_if<faults::HttpClientError>(&response)) {
        return "ft-faultctl: " + error->message;
    }
    const auto& r = std::get<faults::HttpClientResponse>(response);
    if (r.status != 200) {
        return error_text(r);
    }
    auto parsed =
        core::parse_json(r.body, core::JsonLimits{1024UL * 1024UL, 32, 16UL * 1024UL, 100000});
    const auto* root = std::get_if<core::JsonValue>(&parsed);
    const auto* list = root != nullptr ? root->find("faults") : nullptr;
    if (list == nullptr || list->as_array() == nullptr) {
        return std::string("ft-faultctl: malformed list response");
    }
    std::vector<std::string> ids;
    for (const auto& f : *list->as_array()) {
        if (const auto* id = f.find("id"); id != nullptr && id->as_string() != nullptr) {
            ids.push_back(*id->as_string());
        }
    }
    return ids;
}

}  // namespace faulttwin::chaos
