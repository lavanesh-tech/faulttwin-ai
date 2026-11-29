#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "faulttwin/collectors/sql.hpp"

namespace faulttwin::chaos {

/// Opens one client session to the primary (through the client-path proxy in the lab).
using SessionFactory =
    std::function<std::variant<std::unique_ptr<collectors::SqlSession>, collectors::SqlError>()>;

/// The table the load generator writes. Created by prepare_workload_table.
inline constexpr std::string_view kWorkloadTable = "lab_app.chaos_writes";

/// Creates the workload table if it does not exist (needs the ft_workload role).
[[nodiscard]] std::optional<collectors::SqlError> prepare_workload_table(
    collectors::SqlSession& session);

/// Nearest-rank percentile of `values` (sorted copy); nullopt for an empty input.
[[nodiscard]] std::optional<double> percentile(std::vector<double> values, double p);

struct LoadgenConfig {
    std::string run_id;  ///< written into every row; selects the run's rows
    std::uint32_t clients{4};
    std::uint32_t rate_per_client{5};  ///< scheduled transactions per second per client
    std::uint32_t payload_bytes{64};
    std::uint64_t seed{1};
    std::chrono::seconds horizon{std::chrono::minutes{20}};  ///< bounds the per-second table
    std::chrono::milliseconds reconnect_backoff{500};
};

/// Per-second counters. "Offered" counts scheduled slots, including the ones a client could not
/// even attempt because it was still blocked on an earlier transaction; so offered - ok is the
/// work the application could not get done in that second.
struct SecondStats {
    std::uint64_t offered{0};
    std::uint64_t attempted{0};
    std::uint64_t ok{0};
    std::uint64_t failed{0};    ///< the server reported an error: not committed
    std::uint64_t in_doubt{0};  ///< connection lost or timed out mid-request: may have committed
    std::uint64_t connect_failures{0};
    std::vector<double> latency_ms;  ///< completed requests (ok or failed), bounded
    std::uint64_t spike_offered{0};
    std::uint64_t spike_ok{0};
};

/// What each writer client saw acknowledged, for the integrity check.
struct AckLog {
    /// acked[client] = sequence numbers whose INSERT returned success.
    std::vector<std::vector<std::uint64_t>> acked;
    /// in_doubt[client] = sequence numbers whose outcome is unknown.
    std::vector<std::vector<std::uint64_t>> in_doubt;
};

/// Open-loop-scheduled, closed-loop-executed writer clients: each client owns one connection
/// and has a fixed schedule of slots (1 / rate_per_client apart). A slot whose time has already
/// passed when the client is free again is skipped and counted as offered but not attempted.
/// Optional spike clients run the same way for a bounded time (workload_spike faults).
///
/// Thread-safety: start/stop/add_spike/stop_spike from one controlling thread; seconds() and
/// acks() from any thread. Every client thread is a std::jthread owned by this object.
class LoadGenerator {
  public:
    LoadGenerator(SessionFactory sessions, LoadgenConfig config);
    LoadGenerator(const LoadGenerator&) = delete;
    LoadGenerator& operator=(const LoadGenerator&) = delete;
    LoadGenerator(LoadGenerator&&) = delete;
    LoadGenerator& operator=(LoadGenerator&&) = delete;
    ~LoadGenerator();

    /// Starts the writer clients; second 0 begins at `t0`.
    void start(std::chrono::steady_clock::time_point t0);
    /// Extra clients until stop_spike(). With query_rows > 0 they run a CPU-heavy read
    /// (count over generate_series) instead of inserts; their rows never enter the integrity check.
    void add_spike(std::uint32_t clients, std::uint32_t rate_per_client, std::uint32_t query_rows);
    void stop_spike();
    void stop();

    [[nodiscard]] std::vector<SecondStats> seconds() const;
    [[nodiscard]] AckLog acks() const;
    [[nodiscard]] std::uint32_t writer_clients() const noexcept { return config_.clients; }

  private:
    struct ClientState;
    void run_client(const std::stop_token& stop, std::uint32_t client, std::uint32_t rate,
                    std::uint32_t query_rows, bool spike);
    void record(std::size_t second, const std::function<void(SecondStats&)>& update);
    void record_ack(std::uint32_t client, std::uint64_t seq, bool ok, bool in_doubt);

    SessionFactory sessions_;
    LoadgenConfig config_;
    std::chrono::steady_clock::time_point t0_;
    mutable std::mutex mutex_;
    std::vector<SecondStats> seconds_;
    AckLog acks_;
    std::vector<std::jthread> writers_;
    std::vector<std::jthread> spikes_;
    std::uint32_t next_spike_client_{1000};
};

}  // namespace faulttwin::chaos
