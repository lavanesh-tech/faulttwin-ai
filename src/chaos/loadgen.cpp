#include "faulttwin/chaos/loadgen.hpp"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <utility>

namespace faulttwin::chaos {
namespace {

using collectors::SqlError;
using collectors::SqlErrorKind;
using collectors::SqlSession;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxLatenciesPerSecond = 20000;

/// SplitMix64: payload bytes are reproducible from (seed, client, seq).
std::uint64_t mix(std::uint64_t z) {
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31U);
}

std::string payload(std::uint64_t seed, std::uint32_t client, std::uint64_t seq, std::size_t n) {
    static constexpr std::string_view kHex = "0123456789abcdef";
    std::string out;
    out.reserve(n);
    std::uint64_t state = mix(seed ^ (static_cast<std::uint64_t>(client) << 40U) ^ seq);
    while (out.size() < n) {
        state = mix(state);
        for (int i = 0; i < 16 && out.size() < n; ++i) {
            out += kHex.at((state >> (4U * static_cast<unsigned>(i))) & 0xFU);
        }
    }
    return out;
}

/// Sleeps until `when` or until stop is requested; returns false when stopped.
bool sleep_until(const std::stop_token& stop, Clock::time_point when) {
    std::mutex m;
    std::condition_variable_any cv;
    std::unique_lock lock(m);
    return !cv.wait_until(lock, stop, when, [] { return false; }) && !stop.stop_requested();
}

bool connection_level(SqlErrorKind kind) {
    return kind == SqlErrorKind::kConnectionFailed || kind == SqlErrorKind::kTimeout;
}

/// Opens a session; on failure, sets the earliest time of the next attempt.
std::unique_ptr<SqlSession> connect_or_back_off(const SessionFactory& sessions,
                                                std::chrono::milliseconds backoff,
                                                std::chrono::steady_clock::time_point& next) {
    auto opened = sessions();
    if (auto* s = std::get_if<std::unique_ptr<SqlSession>>(&opened)) {
        return std::move(*s);
    }
    next = std::chrono::steady_clock::now() + backoff;
    return nullptr;
}

/// A slot that was offered but not attempted: still blocked on an earlier one, or no session.
void count_skipped(SecondStats& s, bool spike, bool no_session) {
    if (spike) {
        ++s.spike_offered;
        return;
    }
    ++s.offered;
    if (no_session) {
        ++s.attempted;
        ++s.failed;
        ++s.connect_failures;
    }
}

void count_attempt(SecondStats& s, bool spike, bool ok, bool in_doubt, double ms) {
    if (spike) {
        ++s.spike_offered;
        s.spike_ok += ok ? 1 : 0;
        return;
    }
    ++s.offered;
    ++s.attempted;
    if (ok) {
        ++s.ok;
    } else if (in_doubt) {
        ++s.in_doubt;
    } else {
        ++s.failed;
    }
    if (s.latency_ms.size() < kMaxLatenciesPerSecond) {
        s.latency_ms.push_back(ms);
    }
}

}  // namespace

std::optional<SqlError> prepare_workload_table(SqlSession& session) {
    auto r = session.query(
        "CREATE TABLE IF NOT EXISTS lab_app.chaos_writes ("
        " run_id text NOT NULL, client integer NOT NULL, seq bigint NOT NULL,"
        " payload text NOT NULL, written_at timestamptz NOT NULL DEFAULT clock_timestamp(),"
        " PRIMARY KEY (run_id, client, seq))");
    if (auto* error = std::get_if<SqlError>(&r)) {
        return *error;
    }
    return std::nullopt;
}

std::optional<double> percentile(std::vector<double> values, double p) {
    if (values.empty()) {
        return std::nullopt;
    }
    std::ranges::sort(values);
    const double rank = std::ceil((p / 100.0) * static_cast<double>(values.size()));
    const auto index =
        static_cast<std::size_t>(std::clamp(rank, 1.0, static_cast<double>(values.size()))) - 1;
    return values[index];
}

LoadGenerator::LoadGenerator(SessionFactory sessions, LoadgenConfig config)
    : sessions_(std::move(sessions)), config_(std::move(config)) {
    seconds_.resize(static_cast<std::size_t>(config_.horizon.count()));
    acks_.acked.resize(config_.clients);
    acks_.in_doubt.resize(config_.clients);
}

LoadGenerator::~LoadGenerator() {
    stop();
}

void LoadGenerator::record(std::size_t second, const std::function<void(SecondStats&)>& update) {
    const std::lock_guard lock(mutex_);
    if (second < seconds_.size()) {
        update(seconds_[second]);
    }
}

void LoadGenerator::start(Clock::time_point t0) {
    t0_ = t0;
    for (std::uint32_t c = 0; c < config_.clients; ++c) {
        writers_.emplace_back([this, c](const std::stop_token& stop) {
            run_client(stop, c, config_.rate_per_client, 0, false);
        });
    }
}

void LoadGenerator::add_spike(std::uint32_t clients, std::uint32_t rate_per_client,
                              std::uint32_t query_rows) {
    for (std::uint32_t i = 0; i < clients; ++i) {
        const std::uint32_t id = next_spike_client_++;
        spikes_.emplace_back([this, id, rate_per_client, query_rows](const std::stop_token& stop) {
            run_client(stop, id, rate_per_client, query_rows, true);
        });
    }
}

void LoadGenerator::stop_spike() {
    for (auto& t : spikes_) {
        t.request_stop();
    }
    spikes_.clear();  // joins
}

void LoadGenerator::stop() {
    stop_spike();
    for (auto& t : writers_) {
        t.request_stop();
    }
    writers_.clear();
}

std::vector<SecondStats> LoadGenerator::seconds() const {
    const std::lock_guard lock(mutex_);
    return seconds_;
}

AckLog LoadGenerator::acks() const {
    const std::lock_guard lock(mutex_);
    return acks_;
}

void LoadGenerator::run_client(const std::stop_token& stop, std::uint32_t client,
                               std::uint32_t rate, std::uint32_t query_rows, bool spike) {
    const auto interval =
        std::chrono::duration_cast<Clock::duration>(std::chrono::seconds{1}) / rate;
    // Clients are spread across the first interval so they do not fire in lock-step.
    const auto offset = (interval * (client % 16)) / 16;
    const auto begin = spike ? Clock::now() : t0_ + offset;
    std::unique_ptr<SqlSession> session;
    auto next_connect = Clock::now();
    std::uint64_t seq = 0;
    const bool writes = !spike || query_rows == 0;
    const std::string run_id = config_.run_id;
    const std::string client_text = std::to_string(client);
    for (std::uint64_t slot = 0;; ++slot) {
        const auto when = begin + (interval * static_cast<std::int64_t>(slot));
        if (!sleep_until(stop, when)) {
            return;
        }
        const auto second = static_cast<std::size_t>(
            std::chrono::duration_cast<std::chrono::seconds>(when - t0_).count());
        const auto now = Clock::now();
        if (now - when > interval) {
            // Still blocked on an earlier slot: this one was offered but not attempted.
            record(second, [spike](SecondStats& s) { count_skipped(s, spike, false); });
            continue;
        }
        if (!session && now >= next_connect) {
            session = connect_or_back_off(sessions_, config_.reconnect_backoff, next_connect);
        }
        if (!session) {
            record(second, [spike](SecondStats& s) { count_skipped(s, spike, true); });
            continue;
        }
        const auto started = Clock::now();
        const std::uint64_t this_seq = writes ? ++seq : 0;
        const auto outcome =
            writes ? session->query_params(
                         "INSERT INTO lab_app.chaos_writes (run_id, client, seq, payload) "
                         "VALUES ($1, $2, $3, $4)",
                         {run_id, client_text, std::to_string(this_seq),
                          payload(config_.seed, client, this_seq, config_.payload_bytes)})
                   : session->query_params("SELECT count(*) FROM generate_series(1, $1::integer)",
                                           {std::to_string(query_rows)});
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
        const auto* error = std::get_if<SqlError>(&outcome);
        const bool ok = error == nullptr;
        const bool in_doubt = !ok && connection_level(error->kind);
        if (in_doubt) {
            session.reset();
            next_connect = Clock::now() + config_.reconnect_backoff;
        }
        record(second, [&](SecondStats& s) { count_attempt(s, spike, ok, in_doubt, ms); });
        if (writes && !spike) {
            record_ack(client, this_seq, ok, in_doubt);
        }
    }
}

void LoadGenerator::record_ack(std::uint32_t client, std::uint64_t seq, bool ok, bool in_doubt) {
    const std::lock_guard lock(mutex_);
    if (client >= acks_.acked.size()) {
        return;
    }
    if (ok) {
        acks_.acked[client].push_back(seq);
    } else if (in_doubt) {
        acks_.in_doubt[client].push_back(seq);
    }
}

}  // namespace faulttwin::chaos
