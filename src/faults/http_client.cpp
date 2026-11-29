#include "faulttwin/faults/http_client.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <system_error>

namespace faulttwin::faults {
namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

class Socket {
  public:
    explicit Socket(int fd) : fd_(fd) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&&) = delete;
    Socket& operator=(Socket&&) = delete;
    ~Socket() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    [[nodiscard]] int get() const noexcept { return fd_; }

  private:
    int fd_;
};

int remaining_ms(std::chrono::steady_clock::time_point deadline) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    return static_cast<int>(std::max<std::int64_t>(0, left.count()));
}

bool wait_for(int fd, short events, std::chrono::steady_clock::time_point deadline) {
    while (true) {
        const int ms = remaining_ms(deadline);
        if (ms <= 0) {
            return false;
        }
        pollfd p{fd, events, 0};
        const int rc = ::poll(&p, 1, ms);
        if (rc > 0) {
            return true;
        }
        if (rc == 0 || errno != EINTR) {
            return false;
        }
    }
}

std::optional<std::size_t> parse_size(std::string_view text, int base) {
    std::size_t value = 0;
    text = trim(text);
    if (text.empty()) {
        return std::nullopt;
    }
    const auto r = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (r.ec != std::errc{}) {
        return std::nullopt;
    }
    // Chunk sizes may carry extensions (";name=value"), which are ignored.
    if (r.ptr != text.data() + text.size() && *r.ptr != ';') {
        return std::nullopt;
    }
    return value;
}

}  // namespace

std::optional<LoopbackEndpoint> parse_loopback_endpoint(std::string_view text) {
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string host(text.substr(0, colon));
    const auto port_text = text.substr(colon + 1);
    unsigned port = 0;
    const auto r = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (r.ec != std::errc{} || r.ptr != port_text.data() + port_text.size() || port == 0 ||
        port > 65535) {
        return std::nullopt;
    }
    in_addr addr{};
    if (::inet_pton(AF_INET, host.c_str(), &addr) != 1) {
        return std::nullopt;
    }
    if ((ntohl(addr.s_addr) >> 24U) != 127U) {
        return std::nullopt;
    }
    return LoopbackEndpoint{host, static_cast<std::uint16_t>(port)};
}

namespace {

/// strerror is not thread-safe; the system category gives the same text without shared state.
std::string errno_text(int error) {
    return std::system_category().message(error);
}

struct BodyFraming {
    std::optional<std::size_t> content_length;
    bool chunked{false};
};

/// Parses the header lines after the status line. Returns an error message, or empty.
std::string parse_headers(std::string_view rest, BodyFraming& framing) {
    while (!rest.empty()) {
        const auto eol = rest.find("\r\n");
        const std::string_view line = rest.substr(0, eol);
        rest = eol == std::string_view::npos ? std::string_view{} : rest.substr(eol + 2);
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            return "malformed header line";
        }
        const std::string name = lower(trim(line.substr(0, colon)));
        const std::string_view value = trim(line.substr(colon + 1));
        if (name == "content-length") {
            framing.content_length = parse_size(value, 10);
            if (!framing.content_length) {
                return "malformed Content-Length";
            }
        } else if (name == "transfer-encoding") {
            framing.chunked = lower(value).find("chunked") != std::string::npos;
        }
    }
    return {};
}

/// Decodes a chunked body into `out`. Returns an error message, or empty.
std::string decode_chunked(std::string_view body, std::string& out) {
    while (true) {
        const auto eol = body.find("\r\n");
        if (eol == std::string_view::npos) {
            return "truncated chunked body";
        }
        const auto size = parse_size(body.substr(0, eol), 16);
        if (!size) {
            return "malformed chunk size";
        }
        body.remove_prefix(eol + 2);
        if (*size == 0) {
            return {};
        }
        if (body.size() < *size + 2) {
            return "truncated chunk";
        }
        out.append(body.substr(0, *size));
        body.remove_prefix(*size + 2);
    }
}

std::optional<int> parse_status_line(std::string_view status_line, std::string& error) {
    if (!status_line.starts_with("HTTP/1.")) {
        error = "not an HTTP/1.x response";
        return std::nullopt;
    }
    const auto sp = status_line.find(' ');
    if (sp == std::string_view::npos || status_line.size() < sp + 4) {
        error = "malformed status line";
        return std::nullopt;
    }
    int status = 0;
    const auto code = status_line.substr(sp + 1, 3);
    if (std::from_chars(code.data(), code.data() + code.size(), status).ec != std::errc{} ||
        status < 100 || status > 599) {
        error = "malformed status code";
        return std::nullopt;
    }
    return status;
}

bool transient(int error) {
    return error == EINTR || error == EAGAIN || error == EWOULDBLOCK;
}

/// Non-blocking connect with a deadline. Returns an error message, or empty.
std::string connect_loopback(int fd, const LoopbackEndpoint& endpoint,
                             std::chrono::steady_clock::time_point deadline) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(endpoint.port);
    (void)::inet_pton(AF_INET, endpoint.host.c_str(), &addr.sin_addr);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the BSD socket API
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0) {
        return {};
    }
    if (errno != EINPROGRESS) {
        return "connect " + endpoint.text() + ": " + errno_text(errno);
    }
    if (!wait_for(fd, POLLOUT, deadline)) {
        return "connect " + endpoint.text() + ": timed out";
    }
    int error = 0;
    socklen_t len = sizeof(error);
    (void)::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len);
    if (error != 0) {
        return "connect " + endpoint.text() + ": " + errno_text(error);
    }
    return {};
}

std::string send_all(int fd, std::string_view data,
                     std::chrono::steady_clock::time_point deadline) {
#ifdef MSG_NOSIGNAL
    constexpr int kFlags = MSG_NOSIGNAL;
#else
    constexpr int kFlags = 0;
#endif
    std::size_t sent = 0;
    while (sent < data.size()) {
        if (!wait_for(fd, POLLOUT, deadline)) {
            return "write timed out";
        }
        const auto n = ::send(fd, data.data() + sent, data.size() - sent, kFlags);
        if (n < 0 && transient(errno)) {
            continue;
        }
        if (n < 0) {
            return "write: " + errno_text(errno);
        }
        sent += static_cast<std::size_t>(n);
    }
    return {};
}

std::string read_all(int fd, std::chrono::steady_clock::time_point deadline, std::size_t limit,
                     std::string& raw) {
    std::array<char, 8192> buffer{};
    while (true) {
        if (!wait_for(fd, POLLIN, deadline)) {
            return "read timed out";
        }
        const auto n = ::recv(fd, buffer.data(), buffer.size(), 0);
        if (n < 0 && transient(errno)) {
            continue;
        }
        if (n < 0) {
            return "read: " + errno_text(errno);
        }
        if (n == 0) {
            return {};
        }
        raw.append(buffer.data(), static_cast<std::size_t>(n));
        if (raw.size() > limit) {
            return "response larger than the limit";
        }
    }
}

std::string build_request(const LoopbackEndpoint& endpoint, std::string_view method,
                          std::string_view target, std::string_view body,
                          const std::vector<std::pair<std::string, std::string>>& headers) {
    std::string request;
    request.append(method).append(" ").append(target).append(" HTTP/1.1\r\n");
    request.append("Host: ").append(endpoint.text()).append("\r\n");
    request.append("Connection: close\r\n");
    request.append("Accept: application/json\r\n");
    for (const auto& [name, value] : headers) {
        request.append(name).append(": ").append(value).append("\r\n");
    }
    if (!body.empty() || method == "POST" || method == "PUT") {
        request.append("Content-Type: application/json\r\n");
        request.append("Content-Length: ").append(std::to_string(body.size())).append("\r\n");
    }
    request.append("\r\n").append(body);
    return request;
}

}  // namespace

std::variant<HttpClientResponse, HttpClientError> parse_http_response(std::string_view raw) {
    const auto header_end = raw.find("\r\n\r\n");
    if (header_end == std::string_view::npos) {
        return HttpClientError{"incomplete response headers"};
    }
    const std::string_view head = raw.substr(0, header_end);
    const std::string_view body = raw.substr(header_end + 4);
    const auto line_end = head.find("\r\n");
    std::string error;
    const auto status = parse_status_line(head.substr(0, line_end), error);
    if (!status) {
        return HttpClientError{error};
    }
    BodyFraming framing;
    error = parse_headers(
        line_end == std::string_view::npos ? std::string_view{} : head.substr(line_end + 2),
        framing);
    if (!error.empty()) {
        return HttpClientError{error};
    }
    HttpClientResponse response;
    response.status = *status;
    if (framing.chunked) {
        error = decode_chunked(body, response.body);
        if (!error.empty()) {
            return HttpClientError{error};
        }
    } else if (framing.content_length) {
        if (body.size() < *framing.content_length) {
            return HttpClientError{"truncated body"};
        }
        response.body = std::string(body.substr(0, *framing.content_length));
    } else {
        response.body = std::string(body);
    }
    return response;
}

std::variant<HttpClientResponse, HttpClientError> http_request(
    const LoopbackEndpoint& endpoint, std::string_view method, std::string_view target,
    std::string_view body, const std::vector<std::pair<std::string, std::string>>& headers,
    const HttpClientOptions& options) {
    const auto has_crlf = [](std::string_view s) {
        return s.find('\r') != std::string_view::npos || s.find('\n') != std::string_view::npos;
    };
    if (has_crlf(method) || has_crlf(target) || target.empty() || target.front() != '/') {
        return HttpClientError{"invalid request line"};
    }
    if (std::ranges::any_of(headers, [&](const auto& h) {
            return has_crlf(h.first) || has_crlf(h.second) || h.first.empty();
        })) {
        return HttpClientError{"invalid header"};
    }
    if (!parse_loopback_endpoint(endpoint.text())) {
        return HttpClientError{"endpoint is not a loopback address"};
    }

    const auto deadline = std::chrono::steady_clock::now() + options.timeout;
    const Socket sock(::socket(AF_INET, SOCK_STREAM, 0));
    if (sock.get() < 0) {
        return HttpClientError{"socket: " + errno_text(errno)};
    }
    (void)::fcntl(sock.get(), F_SETFD, FD_CLOEXEC);          // NOLINT(*-pro-type-vararg): POSIX API
    const int flags = ::fcntl(sock.get(), F_GETFL, 0);       // NOLINT(*-pro-type-vararg): POSIX API
    (void)::fcntl(sock.get(), F_SETFL, flags | O_NONBLOCK);  // NOLINT(*-pro-type-vararg)
#ifdef SO_NOSIGPIPE
    int one = 1;
    (void)::setsockopt(sock.get(), SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    std::string error = connect_loopback(sock.get(), endpoint, deadline);
    if (error.empty()) {
        error =
            send_all(sock.get(), build_request(endpoint, method, target, body, headers), deadline);
    }
    std::string raw;
    if (error.empty()) {
        error = read_all(sock.get(), deadline, options.max_response_bytes, raw);
    }
    if (!error.empty()) {
        return HttpClientError{error};
    }
    return parse_http_response(raw);
}

}  // namespace faulttwin::faults
