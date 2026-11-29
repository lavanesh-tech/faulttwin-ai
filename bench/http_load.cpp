// faulttwin_http_load (Phase 11): a closed-loop HTTP/1.1 load generator for faulttwind.
//
// Each of N connections is one thread that sends a GET, waits for the whole response, records
// the latency and sends the next one (keep-alive, no pipelining). Requests in the warm-up period
// are sent but not recorded. Any non-200 status, short read or closed connection counts as an
// error and the connection is reopened. Only 127.0.0.0/8 endpoints are accepted, like the other
// lab clients (ADR-0023), so it cannot be pointed at another machine.
//
// Usage: faulttwin_http_load --endpoint 127.0.0.1:PORT --path /healthz
//                            [--connections 4] [--duration-ms 5000] [--warmup-ms 1000]
// Prints one JSON object on stdout. Exit status 0 if at least one request succeeded and none
// failed, 1 otherwise, 2 for a usage error.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "faulttwin/faults/http_client.hpp"

namespace {

using Clock = std::chrono::steady_clock;

struct Options {
    faulttwin::faults::LoopbackEndpoint endpoint;
    std::string path{"/healthz"};
    std::size_t connections{4};
    std::chrono::milliseconds duration{5000};
    std::chrono::milliseconds warmup{1000};
};

std::optional<std::uint64_t> parse_uint(std::string_view text) {
    std::uint64_t v = 0;
    const auto r = std::from_chars(text.data(), text.data() + text.size(), v);
    if (r.ec != std::errc{} || r.ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return v;
}

/// Applies one numeric option; false (after printing why) if it is unknown or out of range.
bool apply_numeric(Options& o, std::string_view key, std::string_view value) {
    const auto n = parse_uint(value);
    if (!n) {
        std::cerr << key << " needs a non-negative integer\n";
        return false;
    }
    if (key == "--connections" && *n >= 1 && *n <= 256) {
        o.connections = static_cast<std::size_t>(*n);
    } else if (key == "--duration-ms" && *n >= 100 && *n <= 600'000) {
        o.duration = std::chrono::milliseconds{*n};
    } else if (key == "--warmup-ms" && *n <= 60'000) {
        o.warmup = std::chrono::milliseconds{*n};
    } else {
        std::cerr << "unknown option or value out of range: " << key << "\n";
        return false;
    }
    return true;
}

/// Applies one option; false (after printing why) if it is invalid.
bool apply_option(Options& o, bool& have_endpoint, std::string_view key, std::string_view value) {
    if (key == "--endpoint") {
        const auto e = faulttwin::faults::parse_loopback_endpoint(value);
        if (!e) {
            std::cerr << "--endpoint must be 127.x.x.x:PORT\n";
            return false;
        }
        o.endpoint = *e;
        have_endpoint = true;
        return true;
    }
    if (key == "--path") {
        if (value.empty() || value.front() != '/' ||
            value.find_first_of("\r\n ") != std::string_view::npos) {
            std::cerr << "--path must start with / and contain no spaces\n";
            return false;
        }
        o.path = std::string(value);
        return true;
    }
    return apply_numeric(o, key, value);
}

std::optional<Options> parse_options(int argc, char** argv) {
    Options o;
    bool have_endpoint = false;
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    for (std::size_t i = 0; i + 1 < args.size(); i += 2) {
        if (!apply_option(o, have_endpoint, args[i], args[i + 1])) {
            return std::nullopt;
        }
    }
    if (args.size() % 2 != 0 || !have_endpoint) {
        std::cerr << "usage: faulttwin_http_load --endpoint 127.0.0.1:PORT --path /healthz "
                     "[--connections N] [--duration-ms MS] [--warmup-ms MS]\n";
        return std::nullopt;
    }
    return o;
}

/// One keep-alive connection. Returns false from request() on any transport or protocol error.
class Connection {
  public:
    explicit Connection(faulttwin::faults::LoopbackEndpoint endpoint)
        : endpoint_(std::move(endpoint)) {}
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    Connection(Connection&&) = delete;
    Connection& operator=(Connection&&) = delete;
    ~Connection() { close_fd(); }

    /// Sends `wire` and reads one response. `status` receives the HTTP status.
    bool request(std::string_view wire, int& status) {
        if (fd_ < 0 && !open()) {
            return false;
        }
        if (!send_all(wire) || !read_response(status)) {
            close_fd();
            return false;
        }
        return true;
    }

  private:
    bool open() {
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) {
            return false;
        }
        int one = 1;
        (void)::setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(endpoint_.port);
        if (::inet_pton(AF_INET, endpoint_.host.c_str(), &addr.sin_addr) != 1 ||
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the BSD socket API
            ::connect(fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
            close_fd();
            return false;
        }
        buffer_.clear();
        return true;
    }

    void close_fd() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    [[nodiscard]] bool send_all(std::string_view data) const {
        while (!data.empty()) {
            const auto n = ::send(fd_, data.data(), data.size(), 0);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                return false;
            }
            data.remove_prefix(static_cast<std::size_t>(n));
        }
        return true;
    }

    bool fill() {
        std::array<char, 16384> chunk{};
        for (;;) {
            const auto n = ::recv(fd_, chunk.data(), chunk.size(), 0);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                return false;
            }
            buffer_.append(chunk.data(), static_cast<std::size_t>(n));
            return true;
        }
    }

    static std::optional<std::size_t> content_length(std::string_view headers) {
        constexpr std::string_view kName = "\r\ncontent-length:";
        for (std::size_t pos = 0; (pos = headers.find("\r\n", pos)) != std::string_view::npos;
             pos += 2) {
            const auto line = headers.substr(pos, kName.size());
            if (line.size() == kName.size() &&
                std::equal(line.begin(), line.end(), kName.begin(), [](char a, char b) {
                    return std::tolower(static_cast<unsigned char>(a)) == b;
                })) {
                auto rest = headers.substr(pos + kName.size());
                rest = rest.substr(0, rest.find("\r\n"));
                while (!rest.empty() && rest.front() == ' ') {
                    rest.remove_prefix(1);
                }
                const auto v = parse_uint(rest);
                return v ? std::optional<std::size_t>{static_cast<std::size_t>(*v)} : std::nullopt;
            }
        }
        return std::nullopt;
    }

    /// Reads a response that carries Content-Length (faulttwind always sends it).
    bool read_response(int& status) {
        std::size_t header_end = std::string::npos;
        while ((header_end = buffer_.find("\r\n\r\n")) == std::string::npos) {
            if (buffer_.size() > 64UL * 1024UL || !fill()) {
                return false;
            }
        }
        const std::string_view head{buffer_.data(), header_end};
        if (!head.starts_with("HTTP/1.1 ") || head.size() < 12) {
            return false;
        }
        const auto code = parse_uint(head.substr(9, 3));
        const auto length = content_length(head);
        if (!code || !length) {
            return false;
        }
        status = static_cast<int>(*code);
        const std::size_t total = header_end + 4 + *length;
        while (buffer_.size() < total) {
            if (!fill()) {
                return false;
            }
        }
        buffer_.erase(0, total);
        return true;
    }

    faulttwin::faults::LoopbackEndpoint endpoint_;
    int fd_{-1};
    std::string buffer_;
};

struct WorkerResult {
    std::vector<std::int64_t> latencies_ns;
    std::uint64_t errors{0};
    std::uint64_t non_200{0};
};

double nearest_rank_us(const std::vector<std::int64_t>& sorted, double percentile) {
    if (sorted.empty()) {
        return 0.0;
    }
    const auto n = static_cast<double>(sorted.size());
    auto rank = static_cast<std::size_t>(percentile / 100.0 * n + 0.999999999);
    rank = std::clamp<std::size_t>(rank, 1, sorted.size());
    return static_cast<double>(sorted[rank - 1]) / 1000.0;
}

}  // namespace

int main(int argc, char** argv) {
    const auto options = parse_options(argc, argv);
    if (!options) {
        return 2;
    }
    (void)std::signal(SIGPIPE, SIG_IGN);

    const std::string wire = "GET " + options->path +
                             " HTTP/1.1\r\nHost: " + options->endpoint.text() +
                             "\r\nUser-Agent: faulttwin_http_load\r\nAccept: */*\r\n\r\n";
    const auto start = Clock::now();
    const auto record_from = start + options->warmup;
    const auto stop_at = record_from + options->duration;

    std::vector<WorkerResult> results(options->connections);
    {
        std::vector<std::jthread> workers;
        workers.reserve(options->connections);
        for (std::size_t w = 0; w < options->connections; ++w) {
            workers.emplace_back([&, w] {
                auto& result = results[w];
                result.latencies_ns.reserve(1U << 20U);
                Connection connection{options->endpoint};
                for (;;) {
                    const auto t0 = Clock::now();
                    if (t0 >= stop_at) {
                        break;
                    }
                    int status = 0;
                    const bool ok = connection.request(wire, status);
                    const auto t1 = Clock::now();
                    if (t0 < record_from) {
                        continue;
                    }
                    if (!ok) {
                        ++result.errors;
                        std::this_thread::sleep_for(std::chrono::milliseconds{1});
                    } else if (status != 200) {
                        ++result.non_200;
                    } else {
                        result.latencies_ns.push_back(
                            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
                    }
                }
            });
        }
    }

    std::vector<std::int64_t> all;
    std::uint64_t errors = 0;
    std::uint64_t non_200 = 0;
    for (const auto& r : results) {
        all.insert(all.end(), r.latencies_ns.begin(), r.latencies_ns.end());
        errors += r.errors;
        non_200 += r.non_200;
    }
    std::sort(all.begin(), all.end());
    const double seconds = std::chrono::duration<double>(options->duration).count();

    std::ostringstream out;
    out << std::fixed << std::setprecision(1);
    out << R"({"path":")" << options->path << R"(","connections":)" << options->connections
        << R"(,"duration_s":)" << seconds << R"(,"ok":)" << all.size() << R"(,"errors":)" << errors
        << R"(,"non_200":)" << non_200 << R"(,"requests_per_s":)"
        << static_cast<double>(all.size()) / seconds << R"(,"latency_us":{"p50":)"
        << nearest_rank_us(all, 50) << R"(,"p90":)" << nearest_rank_us(all, 90) << R"(,"p99":)"
        << nearest_rank_us(all, 99) << R"(,"p999":)" << nearest_rank_us(all, 99.9) << R"(,"max":)"
        << (all.empty() ? 0.0 : static_cast<double>(all.back()) / 1000.0) << "}}\n";
    std::cout << out.str();
    return !all.empty() && errors == 0 && non_200 == 0 ? 0 : 1;
}
