#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace faulttwin::faults {

/// A numeric loopback endpoint: "127.0.0.1:8474". Only 127.0.0.0/8 is accepted. The lab's
/// control planes (Toxiproxy's admin API, ft-faultctl) are published on loopback only, so a
/// client that cannot address anything else cannot be pointed at another machine.
struct LoopbackEndpoint {
    std::string host;  ///< dotted IPv4 in 127.0.0.0/8
    std::uint16_t port{0};
    [[nodiscard]] std::string text() const { return host + ":" + std::to_string(port); }
};
[[nodiscard]] std::optional<LoopbackEndpoint> parse_loopback_endpoint(std::string_view text);

struct HttpClientResponse {
    int status{0};
    std::string body;
};

struct HttpClientError {
    std::string message;
};

struct HttpClientOptions {
    std::chrono::milliseconds timeout{3000};  ///< whole request: connect + write + read
    std::size_t max_response_bytes{1024UL * 1024UL};
};

/// One blocking HTTP/1.1 request with "Connection: close". Supports Content-Length,
/// chunked and read-until-close bodies. Header names in `headers` are sent as given; values
/// must not contain CR or LF (such a request is refused, never sent).
[[nodiscard]] std::variant<HttpClientResponse, HttpClientError> http_request(
    const LoopbackEndpoint& endpoint, std::string_view method, std::string_view target,
    std::string_view body, const std::vector<std::pair<std::string, std::string>>& headers = {},
    const HttpClientOptions& options = {});

/// Parses a complete HTTP/1.1 response (status line, headers, body). Exposed for tests.
[[nodiscard]] std::variant<HttpClientResponse, HttpClientError> parse_http_response(
    std::string_view raw);

}  // namespace faulttwin::faults
