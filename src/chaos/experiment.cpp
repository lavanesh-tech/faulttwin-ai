#include "faulttwin/chaos/experiment.hpp"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#include "faulttwin/collectors/rates.hpp"
#include "faulttwin/core/json_writer.hpp"
#include "faulttwin/core/sha256.hpp"
#include "faulttwin/detection/online_detector.hpp"
#include "faulttwin/detection/report.hpp"
#include "faulttwin/features/adapters.hpp"
#include "faulttwin/features/feature_schema.hpp"

namespace faulttwin::chaos {
namespace {

using collectors::Availability;
using collectors::PgNodeSnapshot;
using collectors::SqlError;
using collectors::SqlErrorKind;
using collectors::SqlSession;
using std::chrono::milliseconds;
using Steady = std::chrono::steady_clock;

constexpr milliseconds kTick{1000};

bool sleep_until(const std::stop_token& stop, Steady::time_point when) {
    std::mutex m;
    std::condition_variable_any cv;
    std::unique_lock lock(m);
    return !cv.wait_until(lock, stop, when, [] { return false; }) && !stop.stop_requested();
}

void sleep_for(milliseconds d) {
    std::this_thread::sleep_for(d);
}

std::string num(std::optional<double> v) {
    return v ? core::json_number(v) : std::string();
}

std::string utc_compact(WallTime t) {
    // 2026-11-28T19:30:00.000Z -> 20261128T193000Z
    const std::string iso = core::iso8601(t);
    std::string out;
    for (const char c : iso.substr(0, 19)) {
        if (c != '-' && c != ':') {
            out += c;
        }
    }
    return out + "Z";
}

/// Snapshots per tick per node for one path, filled by sampler threads.
class TickTable {
  public:
    TickTable(std::size_t nodes, std::size_t ticks)
        : cells_(nodes, std::vector<std::optional<PgNodeSnapshot>>(ticks)) {}
    void put(std::size_t node, std::size_t tick, PgNodeSnapshot s) {
        const std::lock_guard lock(mutex_);
        if (node < cells_.size() && tick < cells_[node].size()) {
            cells_[node][tick] = std::move(s);
        }
    }
    [[nodiscard]] std::optional<PgNodeSnapshot> get(std::size_t node, std::size_t tick) const {
        const std::lock_guard lock(mutex_);
        if (node < cells_.size() && tick < cells_[node].size()) {
            return cells_[node][tick];
        }
        return std::nullopt;
    }
    [[nodiscard]] std::size_t ticks() const { return cells_.empty() ? 0 : cells_.front().size(); }

  private:
    mutable std::mutex mutex_;
    std::vector<std::vector<std::optional<PgNodeSnapshot>>> cells_;
};

/// One sampler thread per (node, path): collects at each tick unless the previous collection
/// is still running, in which case the tick stays empty (a monitor that falls behind).
std::jthread start_sampler(SnapshotFn fn, TickTable& table, std::size_t node,
                           Steady::time_point t0) {
    return std::jthread([fn = std::move(fn), &table, node, t0](const std::stop_token& stop) {
        for (std::size_t k = 0; k < table.ticks(); ++k) {
            const auto slot = t0 + kTick * static_cast<std::int64_t>(k);
            if (!sleep_until(stop, slot)) {
                return;
            }
            if (Steady::now() - slot > kTick) {
                continue;  // overran: this tick is missing
            }
            table.put(node, k, fn());
        }
    });
}

std::optional<double> replica_lag_seconds(const PgNodeSnapshot& primary,
                                          const PgNodeSnapshot& replica,
                                          std::optional<double> lag_bytes) {
    for (const auto& link : primary.standbys) {
        if (link.application_name != replica.identity()) {
            continue;
        }
        if (link.replay_lag_seconds.is_ok()) {
            return link.replay_lag_seconds.value();
        }
        if (link.replay_lag_bytes.is_ok() && link.replay_lag_bytes.value().value_or(1.0) == 0.0) {
            return 0.0;
        }
    }
    // No usable link (disconnected): the replica's own replay age is the lag while WAL is
    // pending; when nothing is pending the replica is caught up.
    if (lag_bytes && *lag_bytes == 0.0) {
        return 0.0;
    }
    if (lag_bytes && replica.replica.last_replay_age_seconds.is_ok()) {
        return replica.replica.last_replay_age_seconds.value();
    }
    return std::nullopt;
}

std::string reasons_text(const std::vector<FailureReason>& reasons) {
    std::string out;
    for (const auto r : reasons) {
        out += out.empty() ? "" : ";";
        out += to_string(r);
    }
    return out;
}

std::string reasons_array(const std::vector<FailureReason>& reasons) {
    core::JsonArrayBuilder a;
    for (const auto r : reasons) {
        a.add_str(to_string(r));
    }
    return a.done();
}

struct FileRecord {
    std::string name;
    std::uint64_t rows{0};
};

/// Writes text to a file; returns false on failure.
bool write_file(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return static_cast<bool>(out);
}

std::variant<std::unique_ptr<SqlSession>, SqlError> open(const SessionFactory& f) {
    if (!f) {
        return SqlError{SqlErrorKind::kConnectionFailed, {}, "no session factory"};
    }
    return f();
}

/// Rows of the run on the primary: (client, seq), writers only.
std::variant<std::vector<std::pair<std::uint32_t, std::uint64_t>>, std::string> primary_rows(
    const SessionFactory& factory, const std::string& run_id, std::uint32_t writers) {
    auto opened = open(factory);
    if (auto* e = std::get_if<SqlError>(&opened)) {
        return "cannot connect for the integrity check: " + e->message;
    }
    auto& session = *std::get<std::unique_ptr<SqlSession>>(opened);
    auto r = session.query_params(
        "SELECT client, seq FROM lab_app.chaos_writes WHERE run_id = $1 AND client < $2::integer",
        {run_id, std::to_string(writers)});
    if (auto* e = std::get_if<SqlError>(&r)) {
        return "integrity query failed: " + e->message;
    }
    std::vector<std::pair<std::uint32_t, std::uint64_t>> rows;
    for (const auto& row : std::get<collectors::SqlTable>(r).rows) {
        if (row.size() != 2) {
            continue;
        }
        const auto& client = row[0];
        const auto& seq = row[1];
        if (client.has_value() && seq.has_value()) {
            rows.emplace_back(static_cast<std::uint32_t>(std::stoul(*client)),
                              static_cast<std::uint64_t>(std::stoull(*seq)));
        }
    }
    return rows;
}

std::optional<std::uint64_t> row_count(const SessionFactory& factory, const std::string& run_id,
                                       std::uint32_t writers) {
    auto opened = open(factory);
    if (std::holds_alternative<SqlError>(opened)) {
        return std::nullopt;
    }
    auto& session = *std::get<std::unique_ptr<SqlSession>>(opened);
    auto r = session.query_params(
        "SELECT count(*) FROM lab_app.chaos_writes WHERE run_id = $1 AND client < $2::integer",
        {run_id, std::to_string(writers)});
    const auto* t = std::get_if<collectors::SqlTable>(&r);
    if (t == nullptr || t->rows.size() != 1 || t->rows[0].size() != 1) {
        return std::nullopt;
    }
    const auto& cell = t->rows[0][0];
    if (!cell.has_value()) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(std::stoull(*cell));
}

struct Health {
    bool ok{false};
    std::string reason;
};

/// Healthy = every node reachable, the primary out of recovery, every replica within 1 MiB.
Health check_health(ExperimentIo& io) {
    std::optional<PgNodeSnapshot> primary;
    std::vector<std::pair<std::string, std::optional<PgNodeSnapshot>>> replicas;
    for (std::size_t i = 0; i < io.nodes.size(); ++i) {
        auto s = io.nodes[i].oracle();
        if (i == 0) {
            primary = std::move(s);
        } else {
            replicas.emplace_back(io.nodes[i].node, std::move(s));
        }
    }
    const auto tick = oracle_tick(core::WallClock::now(), primary, replicas, nullptr);
    if (!tick.primary_is_primary) {
        return {false, "primary not reachable or in recovery"};
    }
    for (const auto& r : tick.replicas) {
        if (!r.up) {
            return {false, r.node + " not reachable"};
        }
        if (!r.lag_bytes || *r.lag_bytes > 1024.0 * 1024.0) {
            return {false, r.node + " is not caught up"};
        }
    }
    return {true, {}};
}

}  // namespace

std::string csv_field(std::string_view text) {
    if (text.find_first_of(",\"\n\r") == std::string_view::npos) {
        return std::string(text);
    }
    std::string out = "\"";
    for (const char c : text) {
        out += c;
        if (c == '"') {
            out += '"';
        }
    }
    return out + "\"";
}

OracleTick oracle_tick(
    WallTime at, const std::optional<PgNodeSnapshot>& primary,
    const std::vector<std::pair<std::string, std::optional<PgNodeSnapshot>>>& replicas,
    const SecondStats* stats) {
    OracleTick t;
    t.at = at;
    const PgNodeSnapshot* p =
        primary.has_value() && primary->availability != Availability::kDown ? &*primary : nullptr;
    t.primary_up = p != nullptr;
    t.primary_is_primary = p != nullptr && p->role == telemetry::NodeRole::kPrimary;
    for (const auto& [node, snapshot] : replicas) {
        OracleTick::Replica r;
        r.node = node;
        const PgNodeSnapshot* s =
            snapshot.has_value() && snapshot->availability != Availability::kDown ? &*snapshot
                                                                                  : nullptr;
        r.up = s != nullptr;
        if (p != nullptr && s != nullptr) {
            const auto& primary_lsn = p->current_wal_lsn.value();
            const auto& replay_lsn = s->replica.replay_lsn.value();
            if (p->current_wal_lsn.is_ok() && s->replica.replay_lsn.is_ok() && primary_lsn &&
                replay_lsn) {
                // Sampled a moment apart: a replica can appear slightly ahead; that is zero lag.
                r.lag_bytes = *replay_lsn >= *primary_lsn
                                  ? 0.0
                                  : static_cast<double>(primary_lsn->value - replay_lsn->value);
            }
            r.lag_seconds = replica_lag_seconds(*p, *s, r.lag_bytes);
        }
        t.replicas.push_back(std::move(r));
    }
    if (stats != nullptr) {
        t.offered = stats->offered;
        t.ok = stats->ok;
        t.failed = stats->failed;
        t.in_doubt = stats->in_doubt;
        fill_latency(t, *stats);
    }
    return t;
}

namespace {

std::string two_digits(std::uint32_t n) {
    std::string text = std::to_string(n);
    if (text.size() < 2) {
        text.insert(0, 2 - text.size(), '0');
    }
    return text;
}

WallTime tick_time(WallTime t0_wall, std::size_t k) {
    return t0_wall + kTick * static_cast<std::int64_t>(k);
}

// The structs below are short-lived views over a run's locals, passed to helper functions;
// reference members are intended.
// NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)

/// Ground-truth event lines, keeping only the event types the scenario asks to record.
class EventLog {
  public:
    explicit EventLog(const std::vector<std::string>& wanted) : wanted_(wanted) {}
    void add(std::string_view type, WallTime at, core::JsonObjectBuilder fields) {
        if (std::ranges::find(wanted_, type) == wanted_.end()) {
            return;
        }
        fields.str("type", type).str("at", core::iso8601(at));
        lines_.push_back(fields.done());
    }
    /// Sorted by time; ties keep insertion order.
    [[nodiscard]] std::vector<std::string> sorted() const {
        auto out = lines_;
        std::ranges::stable_sort(out, [](const std::string& a, const std::string& b) {
            const auto at = [](const std::string& s) { return s.substr(s.rfind("\"at\":")); };
            return at(a) < at(b);
        });
        return out;
    }

  private:
    const std::vector<std::string>& wanted_;
    std::vector<std::string> lines_;
};

std::string preflight(const ScenarioSpec& spec, ExperimentIo& io, const RunOptions& options) {
    if (io.faults == nullptr || io.nodes.size() != 1 + spec.topology.replicas.size()) {
        return "runner misconfigured: nodes do not match the scenario topology";
    }
    auto active = io.faults->active();
    if (auto* e = std::get_if<std::string>(&active)) {
        return "cannot reach ft-faultctl: " + *e;
    }
    if (!std::get<std::vector<std::string>>(active).empty()) {
        return "faults are still active before the run";
    }
    auto opened = open(io.nodes.front().verify);
    if (auto* e = std::get_if<SqlError>(&opened)) {
        return "cannot connect to the primary as the workload role: " + e->message;
    }
    if (auto err = prepare_workload_table(*std::get<std::unique_ptr<SqlSession>>(opened))) {
        return "cannot create the workload table: " + err->message;
    }
    const auto deadline = Steady::now() + options.preflight_timeout;
    Health h = check_health(io);
    while (!h.ok && Steady::now() < deadline) {
        sleep_for(milliseconds{2000});
        h = check_health(io);
    }
    if (!h.ok) {
        return "cluster not healthy before the run: " + h.reason;
    }
    return {};
}

struct Scheduled {
    milliseconds at;
    bool apply;
    std::size_t step;
};

std::vector<Scheduled> make_schedule(const ScenarioSpec& spec, milliseconds baseline) {
    std::vector<Scheduled> schedule;
    for (std::size_t i = 0; i < spec.faults.size(); ++i) {
        schedule.push_back({baseline + spec.faults[i].start, true, i});
        schedule.push_back({baseline + spec.faults[i].start + spec.faults[i].duration, false, i});
    }
    std::ranges::stable_sort(schedule, [](const Scheduled& a, const Scheduled& b) {
        return a.at < b.at || (a.at == b.at && !a.apply && b.apply);  // reverts first on ties
    });
    return schedule;
}

/// What happened to each fault step.
struct StepLog {
    explicit StepLog(std::size_t n) : fault_ids(n), applied_at(n), reverted_at(n) {}
    std::vector<std::optional<std::string>> fault_ids;
    std::vector<std::optional<WallTime>> applied_at;
    std::vector<std::optional<WallTime>> reverted_at;
    std::string run_error;

    [[nodiscard]] std::optional<WallTime> last_revert() const {
        std::optional<WallTime> last;
        for (const auto& r : reverted_at) {
            if (r) {
                last = last ? std::max(*last, *r) : *r;
            }
        }
        return last;
    }
};

struct RunContext {
    const ScenarioSpec& spec;
    ExperimentIo& io;
    const RunOptions& options;
    core::Logger& logger;
    const std::string& run_id;
    LoadGenerator& load;
};
// NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)

void apply_step(RunContext& c, std::size_t i, StepLog& log) {
    const auto& step = c.spec.faults[i];
    if (step.kind == faults::FaultKind::kWorkloadSpike) {
        c.load.add_spike(step.params.clients.value_or(1), step.params.rate_per_client.value_or(1),
                         step.params.query_rows.value_or(0));
        log.applied_at[i] = core::WallClock::now();
        return;
    }
    faults::FaultRequest request;
    request.kind = step.kind;
    request.target = step.target;
    request.path = step.path;
    request.params = step.params;
    request.duration = step.duration + c.options.controller_margin;
    request.experiment_id = c.run_id.substr(0, 64);
    auto result = c.io.faults->apply(request);
    if (auto* e = std::get_if<std::string>(&result)) {
        log.run_error = "fault " + step.id + " was not applied: " + *e;
        return;
    }
    const auto& applied = std::get<AppliedFault>(result);
    log.fault_ids[i] = applied.id;
    log.applied_at[i] = applied.applied_at;
    c.logger.info("chaos", "fault applied", {{"step", step.id}, {"fault_id", applied.id}});
}

void revert_step(RunContext& c, std::size_t i, StepLog& log) {
    const auto& step = c.spec.faults[i];
    if (step.kind == faults::FaultKind::kWorkloadSpike) {
        c.load.stop_spike();
        log.reverted_at[i] = core::WallClock::now();
        return;
    }
    const auto& fault_id = log.fault_ids[i];
    if (!fault_id) {
        return;
    }
    std::string last_error;
    for (int attempt = 0; attempt < 3; ++attempt) {
        auto result = c.io.faults->revert(*fault_id);
        if (auto* ok = std::get_if<RevertOutcome>(&result)) {
            log.reverted_at[i] = ok->reverted_at;
            if (!ok->found) {
                c.logger.warn("chaos", "fault already reverted by the controller deadline",
                              {{"step", step.id}});
            }
            return;
        }
        last_error = std::get<std::string>(result);
        sleep_for(milliseconds{1000});
    }
    log.run_error = "fault " + step.id + " could not be reverted: " + last_error;
}

/// Runs the schedule; stops at the first error (whatever was applied is reverted afterwards).
void run_schedule(RunContext& c, const std::vector<Scheduled>& schedule, Steady::time_point t0,
                  StepLog& log) {
    const std::stop_source never;
    for (const auto& s : schedule) {
        if (!log.run_error.empty()) {
            return;
        }
        (void)sleep_until(never.get_token(), t0 + s.at);
        if (s.apply) {
            apply_step(c, s.step, log);
        } else {
            revert_step(c, s.step, log);
        }
    }
}

/// Reverts anything still applied after a run error.
void revert_leftovers(RunContext& c, StepLog& log) {
    for (std::size_t i = 0; i < c.spec.faults.size(); ++i) {
        const auto& fault_id = log.fault_ids[i];
        if (!fault_id || log.reverted_at[i]) {
            continue;
        }
        const auto result = c.io.faults->revert(*fault_id);
        if (const auto* ok = std::get_if<RevertOutcome>(&result)) {
            log.reverted_at[i] = ok->reverted_at;
        }
    }
    c.load.stop_spike();
}

/// The sampled snapshots of one run and its clock origin.
struct Samples {
    Samples(std::size_t nodes, std::size_t ticks, Steady::time_point start, WallTime start_wall)
        : monitor(nodes, ticks),
          oracle(nodes, ticks),
          t0(start),
          t0_wall(start_wall),
          max_ticks(ticks) {}
    TickTable monitor;
    TickTable oracle;
    Steady::time_point t0;
    WallTime t0_wall;
    std::size_t max_ticks;
};

std::vector<OracleTick> build_ticks(const ExperimentIo& io, const Samples& samples,
                                    const LoadGenerator& load, std::size_t upto) {
    const auto stats = load.seconds();
    std::vector<OracleTick> out;
    for (std::size_t k = 0; k < upto; ++k) {
        std::vector<std::pair<std::string, std::optional<PgNodeSnapshot>>> replicas;
        for (std::size_t i = 1; i < io.nodes.size(); ++i) {
            replicas.emplace_back(io.nodes[i].node, samples.oracle.get(i, k));
        }
        out.push_back(oracle_tick(tick_time(samples.t0_wall, k), samples.oracle.get(0, k), replicas,
                                  k < stats.size() ? &stats[k] : nullptr));
    }
    return out;
}

/// Observes until recovery holds (plus the tail) or the maximum recovery time passes.
void watch_recovery(const RunContext& c, const Samples& samples, WallTime last_revert,
                    Steady::time_point stop_at) {
    while (Steady::now() < stop_at) {
        sleep_for(kTick);
        const auto elapsed = std::chrono::duration_cast<milliseconds>(Steady::now() - samples.t0);
        const auto complete =
            static_cast<std::size_t>(std::max<std::int64_t>(0, elapsed.count() / 1000 - 2));
        const auto ticks =
            build_ticks(c.io, samples, c.load, std::min(complete, samples.max_ticks));
        const auto r = evaluate_recovery(ticks, c.spec.recovery, last_revert, kTick);
        if (r.recovered_at) {
            const auto recovered_steady = samples.t0 + std::chrono::duration_cast<Steady::duration>(
                                                           *r.recovered_at - samples.t0_wall);
            stop_at =
                std::min(stop_at, recovered_steady + c.spec.recovery.hold + c.spec.timeline.tail);
        }
    }
}

bool replicas_replayed_past(const ExperimentIo& io, const collectors::Lsn& target) {
    for (std::size_t i = 1; i < io.nodes.size(); ++i) {
        const auto s = io.nodes[i].oracle();
        if (!s.replica.replay_lsn.is_ok()) {
            return false;
        }
        const auto replay = s.replica.replay_lsn.value();
        if (!replay || *replay < target) {
            return false;
        }
    }
    return true;
}

/// Waits until the cluster is healthy and every replica has replayed past the primary's
/// position after the last write. (Lag within 1 MiB is "caught up" for health; row counts
/// need the exact position.)
void wait_for_convergence(ExperimentIo& io, const RunOptions& options) {
    const auto deadline = Steady::now() + options.converge_timeout;
    bool healthy = check_health(io).ok;
    while (!healthy && Steady::now() < deadline) {
        sleep_for(milliseconds{1000});
        healthy = check_health(io).ok;
    }
    if (!healthy) {
        return;
    }
    const auto primary = io.nodes.front().oracle();
    const auto lsn = primary.current_wal_lsn.value();
    if (!primary.current_wal_lsn.is_ok() || !lsn.has_value()) {
        return;
    }
    const auto target = *lsn;
    const auto deadline2 = Steady::now() + options.converge_timeout;
    while (Steady::now() < deadline2 && !replicas_replayed_past(io, target)) {
        sleep_for(milliseconds{500});
    }
}

struct InvariantFacts {
    IntegrityResult integrity;
    bool integrity_checked{false};
    std::string integrity_error;
    std::vector<std::pair<std::string, std::optional<std::uint64_t>>> replica_counts;
    bool replicas_converged{false};
    std::size_t primaries{0};
    bool all_reverted{false};
};

InvariantFacts check_invariants(ExperimentIo& io, const std::string& run_id,
                                const LoadGenerator& load) {
    InvariantFacts f;
    const auto writers = load.writer_clients();
    auto rows = primary_rows(io.nodes.front().verify, run_id, writers);
    if (auto* e = std::get_if<std::string>(&rows)) {
        f.integrity_error = *e;
    } else {
        f.integrity = check_integrity(load.acks(), std::get<0>(rows));
        f.integrity_checked = true;
    }
    f.replicas_converged = f.integrity_checked;
    for (std::size_t i = 1; i < io.nodes.size(); ++i) {
        const auto count = row_count(io.nodes[i].verify, run_id, writers);
        f.replica_counts.emplace_back(io.nodes[i].node, count);
        f.replicas_converged =
            f.replicas_converged && count.has_value() && count == f.integrity.primary_rows;
    }
    for (const auto& node : io.nodes) {
        const auto s = node.oracle();
        if (s.availability != Availability::kDown && s.role == telemetry::NodeRole::kPrimary) {
            ++f.primaries;
        }
    }
    auto still_active = io.faults->active();
    f.all_reverted = std::holds_alternative<std::vector<std::string>>(still_active) &&
                     std::get<std::vector<std::string>>(still_active).empty();
    return f;
}

/// The detector's view: the monitored snapshots replayed tick by tick.
struct Replay {
    std::string observations_csv = "tick,event_time,node,metric,quality,value\n";
    std::uint64_t observation_rows{0};
    std::vector<detection::Detection> detections;
    std::string rule_set_version;
};

/// The monitored snapshot of node i at tick k, or an "unreachable" one when the sampler
/// skipped the tick. Times stay strictly increasing per node.
PgNodeSnapshot monitored_snapshot(const ExperimentIo& io, const Samples& samples, std::size_t i,
                                  std::size_t k, std::optional<WallTime>& last_seen) {
    auto s = samples.monitor.get(i, k);
    if (s) {
        return std::move(*s);
    }
    auto at = tick_time(samples.t0_wall, k);
    if (last_seen && at <= *last_seen) {
        at = *last_seen + milliseconds{1};
    }
    auto skipped = collectors::unreachable_snapshot(
        io.nodes[i].node, at,
        SqlError{SqlErrorKind::kTimeout,
                 {},
                 "collection skipped: the previous collection was still running"},
        collectors::CollectorClock::system());
    skipped.collected_at = at;
    return skipped;
}

void append_observations(Replay& out, std::size_t k,
                         const std::vector<features::Observation>& observations) {
    for (const auto& o : observations) {
        if (o.quality == collectors::Quality::kNotApplicable) {
            continue;
        }
        const bool has_value =
            o.quality == collectors::Quality::kOk || o.quality == collectors::Quality::kStale;
        auto& csv = out.observations_csv;
        csv.append(std::to_string(k)).append(",").append(core::iso8601(o.at)).append(",");
        csv.append(csv_field(o.node)).append(",").append(features::to_string(o.metric));
        csv.append(",").append(collectors::to_string(o.quality)).append(",");
        csv.append(has_value ? core::json_number(o.value) : std::string()).append("\n");
        ++out.observation_rows;
    }
}

Replay replay_detection(const ExperimentIo& io, const Samples& samples, std::size_t n_ticks) {
    Replay out;
    detection::OnlineDetector detector;
    out.rule_set_version = detector.engine().rules().version;
    const std::size_t n_nodes = io.nodes.size();
    std::vector<std::optional<PgNodeSnapshot>> previous(n_nodes);
    std::vector<std::optional<WallTime>> last_seen(n_nodes);
    for (std::size_t k = 0; k < n_ticks; ++k) {
        std::vector<PgNodeSnapshot> nodes;
        std::vector<std::optional<collectors::PgRates>> rates;
        for (std::size_t i = 0; i < n_nodes; ++i) {
            auto s = monitored_snapshot(io, samples, i, k, last_seen[i]);
            const bool down = s.availability == Availability::kDown;
            last_seen[i] = down ? s.attempted_at : s.collected_at;
            const auto& prev = previous[i];
            const bool both = prev && prev->availability != Availability::kDown && !down;
            rates.push_back(both ? std::optional{collectors::compute_rates(*prev, s)}
                                 : std::nullopt);
            previous[i] = s;
            nodes.push_back(std::move(s));
        }
        append_observations(out, k, features::observations_from_cycle(nodes, rates));
        for (auto& d : detector.on_cycle(nodes, rates)) {
            out.detections.push_back(std::move(d));
        }
    }
    return out;
}

RecoveryResult final_recovery(const std::vector<OracleTick>& ticks, const ScenarioSpec& spec,
                              const std::optional<WallTime>& last_revert, bool run_ok) {
    if (!run_ok || !last_revert.has_value()) {
        return {};
    }
    return evaluate_recovery(ticks, spec.recovery, *last_revert, kTick);
}

std::vector<FaultWindow> fault_windows(const ScenarioSpec& spec, const StepLog& log, WallTime end) {
    std::vector<FaultWindow> windows;
    for (std::size_t i = 0; i < spec.faults.size(); ++i) {
        if (const auto& applied = log.applied_at[i]) {
            windows.push_back({spec.faults[i].id, spec.faults[i].kind, spec.faults[i].target,
                               *applied, log.reverted_at[i].value_or(end)});
        }
    }
    return windows;
}

std::optional<WallTime> first_applied(const std::vector<FaultWindow>& windows) {
    std::optional<WallTime> first;
    for (const auto& w : windows) {
        first = first ? std::min(*first, w.applied_at) : w.applied_at;
    }
    return first;
}

void record_events(EventLog& events, const ScenarioSpec& spec, const StepLog& log,
                   const LabelResult& labels, const RecoveryResult& recovery,
                   const std::vector<detection::Detection>& detections) {
    for (std::size_t i = 0; i < spec.faults.size(); ++i) {
        const auto& step = spec.faults[i];
        const auto fault_id = log.fault_ids[i].value_or("runner");
        if (const auto& at = log.applied_at[i]) {
            events.add("fault_applied", *at,
                       core::JsonObjectBuilder()
                           .str("step", step.id)
                           .str("kind", faults::to_string(step.kind))
                           .str("target", step.target)
                           .str("fault_id", fault_id));
        }
        if (const auto& at = log.reverted_at[i]) {
            events.add("fault_reverted", *at,
                       core::JsonObjectBuilder().str("step", step.id).str("fault_id", fault_id));
        }
    }
    for (std::size_t e = 0; e < labels.episodes.size(); ++e) {
        const auto& ep = labels.episodes[e];
        events.add("failure_onset", ep.onset,
                   core::JsonObjectBuilder()
                       .uinteger("episode", e)
                       .raw("reasons", reasons_array(ep.reasons)));
        events.add("failure_end", ep.end, core::JsonObjectBuilder().uinteger("episode", e));
    }
    if (recovery.recovered_at) {
        events.add("recovered", *recovery.recovered_at,
                   core::JsonObjectBuilder().num("recovery_seconds", recovery.recovery_seconds));
    }
    for (const auto& d : detections) {
        if (d.kind == detection::DetectionKind::kFired) {
            events.add("detection_fired", d.at,
                       core::JsonObjectBuilder().str("rule", d.rule_id).str("node", d.node));
        } else if (d.kind == detection::DetectionKind::kResolved) {
            events.add("detection_resolved", d.at,
                       core::JsonObjectBuilder().str("rule", d.rule_id).str("node", d.node));
        }
    }
}

void fill_summary(RunSummary& summary, const ScenarioSpec& spec, const StepLog& log,
                  const LabelResult& labels, const CoverageResult& coverage,
                  const RecoveryResult& recovery, const InvariantFacts& inv) {
    summary.valid = log.run_error.empty();
    summary.invalid_reason = log.run_error;
    summary.observed_failure = !labels.episodes.empty();
    summary.observed_reasons = labels.observed_reasons;
    const bool reasons_match = std::ranges::all_of(spec.expected.reasons, [&](FailureReason r) {
        return std::ranges::find(labels.observed_reasons, r) != labels.observed_reasons.end();
    });
    summary.reproduced =
        summary.valid && summary.observed_failure == spec.expected.failure && reasons_match;
    summary.steps_detected = static_cast<std::size_t>(
        std::ranges::count_if(coverage.steps, [](const StepCoverage& s) { return s.detected; }));
    summary.episodes = labels.episodes.size();
    summary.episodes_detected = static_cast<std::size_t>(std::ranges::count_if(
        coverage.episodes, [](const EpisodeCoverage& e) { return e.detected; }));
    summary.baseline_alerts = coverage.fired_in_baseline;
    summary.recovery_evaluated = recovery.evaluated;
    summary.recovered = recovery.recovered;
    summary.recovery_seconds = recovery.recovery_seconds;
    summary.integrity_checked = inv.integrity_checked;
    summary.no_acknowledged_write_lost =
        inv.integrity_checked && inv.integrity.no_acknowledged_write_lost;
    summary.replicas_converged = inv.replicas_converged;
    summary.single_primary = inv.primaries == 1;
    summary.all_faults_reverted = inv.all_reverted;
    summary.acked = inv.integrity.acked;
    summary.in_doubt = inv.integrity.in_doubt;
}

std::string flag(bool b) {
    return b ? "1" : "0";
}

std::string oracle_csv(const ExperimentIo& io, const std::vector<OracleTick>& ticks) {
    std::string csv =
        "tick,time,primary_up,primary_is_primary,offered,ok,failed,in_doubt,"
        "write_availability,p50_ms,p95_ms,p99_ms";
    for (std::size_t i = 1; i < io.nodes.size(); ++i) {
        const auto& n = io.nodes[i].node;
        csv.append(",").append(n).append("_up,").append(n).append("_lag_bytes,");
        csv.append(n).append("_lag_seconds");
    }
    csv += "\n";
    for (std::size_t k = 0; k < ticks.size(); ++k) {
        const auto& t = ticks[k];
        csv.append(std::to_string(k)).append(",").append(core::iso8601(t.at)).append(",");
        csv.append(flag(t.primary_up)).append(",").append(flag(t.primary_is_primary));
        for (const auto count : {t.offered, t.ok, t.failed, t.in_doubt}) {
            csv.append(",").append(std::to_string(count));
        }
        for (const auto& value : {t.write_availability(), t.p50_ms, t.p95_ms, t.p99_ms}) {
            csv.append(",").append(num(value));
        }
        for (const auto& r : t.replicas) {
            csv.append(",").append(flag(r.up)).append(",").append(num(r.lag_bytes));
            csv.append(",").append(num(r.lag_seconds));
        }
        csv += "\n";
    }
    return csv;
}

std::string labels_csv(const LabelResult& labels, const std::string& horizon_column) {
    std::string csv = "tick,time,phase,failure,reasons,active_steps," + horizon_column + "\n";
    for (const auto& l : labels.ticks) {
        std::string steps;
        for (const auto& s : l.active_steps) {
            steps.append(steps.empty() ? "" : ";").append(s);
        }
        csv.append(std::to_string(l.tick)).append(",").append(core::iso8601(l.at)).append(",");
        csv.append(to_string(l.phase)).append(",").append(flag(l.failure)).append(",");
        csv.append(reasons_text(l.reasons)).append(",").append(steps).append(",");
        csv.append(flag(l.onset_within_horizon)).append("\n");
    }
    return csv;
}

std::string lines(const std::vector<std::string>& items) {
    std::string text;
    for (const auto& item : items) {
        text.append(item).append("\n");
    }
    return text;
}

void time_or_null(core::JsonObjectBuilder& o, std::string_view key,
                  const std::optional<WallTime>& at) {
    if (at) {
        o.str(key, core::iso8601(*at));
    } else {
        o.null(key);
    }
}

std::string windows_json(const ScenarioSpec& spec, const StepLog& log) {
    core::JsonArrayBuilder out;
    for (std::size_t i = 0; i < spec.faults.size(); ++i) {
        core::JsonObjectBuilder w;
        w.str("step", spec.faults[i].id)
            .str("kind", faults::to_string(spec.faults[i].kind))
            .str("target", spec.faults[i].target);
        if (const auto& id = log.fault_ids[i]) {
            w.str("fault_id", *id);
        }
        time_or_null(w, "applied_at", log.applied_at[i]);
        time_or_null(w, "reverted_at", log.reverted_at[i]);
        out.add(w.done());
    }
    return out.done();
}

std::string episodes_json(const LabelResult& labels, const CoverageResult& coverage) {
    core::JsonArrayBuilder out;
    for (std::size_t e = 0; e < labels.episodes.size(); ++e) {
        const auto& ep = labels.episodes[e];
        const bool covered = e < coverage.episodes.size();
        core::JsonObjectBuilder o;
        o.str("onset", core::iso8601(ep.onset))
            .str("end", core::iso8601(ep.end))
            .num("duration_s", std::chrono::duration<double>(ep.end - ep.onset).count())
            .raw("reasons", reasons_array(ep.reasons))
            .boolean("detected", covered && coverage.episodes[e].detected);
        if (covered) {
            o.num("detection_lead_s", coverage.episodes[e].lead_seconds);
        }
        out.add(o.done());
    }
    return out.done();
}

std::string steps_json(const CoverageResult& coverage) {
    core::JsonArrayBuilder out;
    for (const auto& s : coverage.steps) {
        out.add(core::JsonObjectBuilder()
                    .str("step", s.step_id)
                    .boolean("detected", s.detected)
                    .str("first_rule", s.first_rule)
                    .str("first_node", s.first_node)
                    .num("latency_s", s.latency_seconds)
                    .done());
    }
    return out.done();
}

std::pair<bool, std::string> invariant_result(Invariant inv, const RunSummary& summary,
                                              const InvariantFacts& f) {
    switch (inv) {
        case Invariant::kNoAcknowledgedWriteLost: {
            if (!f.integrity_checked) {
                return {false, f.integrity_error};
            }
            const auto& i = f.integrity;
            return {summary.no_acknowledged_write_lost,
                    std::to_string(i.acked) + " acknowledged, " + std::to_string(i.missing_acked) +
                        " missing, " + std::to_string(i.in_doubt) + " in doubt (" +
                        std::to_string(i.in_doubt_committed) + " committed), " +
                        std::to_string(i.unexplained_rows) + " unexplained rows"};
        }
        case Invariant::kReplicasConverge: {
            std::string detail = "primary " + std::to_string(f.integrity.primary_rows) + " rows";
            for (const auto& [node, count] : f.replica_counts) {
                detail.append(", ").append(node).append(" ");
                detail.append(count ? std::to_string(*count) : std::string("unreachable"));
            }
            return {f.replicas_converged, detail};
        }
        case Invariant::kSinglePrimary:
            return {summary.single_primary,
                    std::to_string(f.primaries) + " node(s) out of recovery"};
        case Invariant::kAllFaultsReverted:
            return {f.all_reverted, f.all_reverted ? "controller reports no active fault"
                                                   : "controller still reports active faults or is "
                                                     "unreachable"};
    }
    return {false, "unknown invariant"};
}

std::string invariants_json(const ScenarioSpec& spec, const RunSummary& summary,
                            const InvariantFacts& f) {
    core::JsonObjectBuilder out;
    for (const auto inv : spec.invariants) {
        const auto [passed, detail] = invariant_result(inv, summary, f);
        out.raw(to_string(inv),
                core::JsonObjectBuilder().boolean("passed", passed).str("detail", detail).done());
    }
    return out.done();
}

std::string workload_totals_json(const std::vector<OracleTick>& ticks) {
    std::uint64_t offered = 0;
    std::uint64_t ok = 0;
    std::uint64_t failed = 0;
    std::uint64_t doubt = 0;
    for (const auto& t : ticks) {
        offered += t.offered;
        ok += t.ok;
        failed += t.failed;
        doubt += t.in_doubt;
    }
    return core::JsonObjectBuilder()
        .uinteger("offered", offered)
        .uinteger("ok", ok)
        .uinteger("failed", failed)
        .uinteger("in_doubt", doubt)
        .done();
}

std::string recovery_result_json(const RecoveryResult& recovery) {
    core::JsonObjectBuilder o;
    o.boolean("evaluated", recovery.evaluated).boolean("recovered", recovery.recovered);
    time_or_null(o, "recovered_at", recovery.recovered_at);
    o.num("recovery_seconds", recovery.recovery_seconds);
    return o.done();
}

// NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members): a view, see above
/// Everything the output files are built from.
struct RunRecord {
    const ScenarioSpec& spec;
    const RunOptions& options;
    const RunSummary& summary;
    const StepLog& log;
    const LabelResult& labels;
    const CoverageResult& coverage;
    const RecoveryResult& recovery;
    const InvariantFacts& invariants;
    const Replay& replay;
    const std::vector<OracleTick>& ticks;
    WallTime t0_wall;
    const ExperimentIo& io;
};
// NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)

std::string outcome_json(const RunRecord& r) {
    return core::JsonObjectBuilder()
        .str("schema", "faulttwin.outcome.v1")
        .str("run_id", r.summary.run_id)
        .str("scenario_id", r.spec.id)
        .uinteger("run_index", r.options.run_index)
        .boolean("valid", r.summary.valid)
        .str("invalid_reason", r.summary.invalid_reason)
        .raw("scenario", scenario_json(r.spec))
        .raw("ground_truth", core::JsonObjectBuilder()
                                 .str("t0", core::iso8601(r.t0_wall))
                                 .raw("faults", windows_json(r.spec, r.log))
                                 .raw("failure_episodes", episodes_json(r.labels, r.coverage))
                                 .done())
        .raw("actual_outcome",
             core::JsonObjectBuilder()
                 .boolean("failure", r.summary.observed_failure)
                 .raw("reasons", reasons_array(r.labels.observed_reasons))
                 .boolean("matches_expected", r.summary.reproduced)
                 .raw("recovery", recovery_result_json(r.recovery))
                 .raw("invariants", invariants_json(r.spec, r.summary, r.invariants))
                 .raw("detection", core::JsonObjectBuilder()
                                       .str("rule_set_version", r.replay.rule_set_version)
                                       .uinteger("alerts_fired", r.coverage.fired_total)
                                       .uinteger("alerts_in_baseline", r.coverage.fired_in_baseline)
                                       .raw("steps", steps_json(r.coverage))
                                       .done())
                 .raw("workload", workload_totals_json(r.ticks))
                 .done())
        .done();
}

std::string files_json(const std::filesystem::path& dir, const std::vector<FileRecord>& files) {
    core::JsonArrayBuilder out;
    for (const auto& f : files) {
        const auto path = dir / f.name;
        std::error_code ec;
        const auto bytes = std::filesystem::file_size(path, ec);
        out.add(core::JsonObjectBuilder()
                    .str("name", f.name)
                    .str("sha256", core::sha256_file_hex(path).value_or(""))
                    .uinteger("bytes", ec ? 0 : static_cast<std::uint64_t>(bytes))
                    .uinteger("rows", f.rows)
                    .done());
    }
    return out.done();
}

std::string label_definition_json(const ScenarioSpec& spec, const RunOptions& options,
                                  const std::string& horizon_column) {
    const auto& f = spec.failure;
    return core::JsonObjectBuilder()
        .str("source", "oracle (direct connections) + load generator; not the monitored path")
        .raw("failure_definition",
             core::JsonObjectBuilder()
                 .num("write_availability_below", f.write_availability_below)
                 .num("p99_latency_ms_above", f.p99_latency_ms_above)
                 .num("replica_lag_seconds_above", f.replica_lag_seconds_above)
                 .num("replica_lag_bytes_above", f.replica_lag_bytes_above)
                 .integer("node_unavailable_s", f.node_unavailable_for.count())
                 .integer("sustain_s", f.sustain.count())
                 .done())
        .integer("horizon_s", options.horizon.count())
        .str("horizon_column", horizon_column)
        .done();
}

struct ManifestFacts {
    std::uint64_t run_seed{0};
    WallTime created;
    std::string horizon_column;
    std::string files;
};

std::string manifest_json(const RunRecord& r, const ManifestFacts& m) {
    return core::JsonObjectBuilder()
        .str("schema", "faulttwin.dataset.v1")
        .str("run_id", r.summary.run_id)
        .str("scenario_id", r.spec.id)
        .str("category", r.spec.category)
        .uinteger("run_index", r.options.run_index)
        .str("scenario_sha256", core::sha256_hex(scenario_json(r.spec)))
        .str("configuration_hash", r.summary.configuration_hash)
        .uinteger("scenario_seed", r.spec.seed)
        .uinteger("run_seed", m.run_seed)
        .str("git_commit", r.options.git_commit)
        .str("environment", r.options.environment)
        .str("created_at", core::iso8601(m.created))
        .str("t0", core::iso8601(r.t0_wall))
        .integer("tick_ms", kTick.count())
        .uinteger("ticks", r.summary.ticks)
        .str("feature_schema_version", features::default_feature_schema().version())
        .str("rule_set_version", r.replay.rule_set_version)
        .raw("label_definition", label_definition_json(r.spec, r.options, m.horizon_column))
        .str("split_unit", "run_id (never split one run across train/validation/test)")
        .boolean("valid", r.summary.valid)
        .raw("files", m.files)
        .done();
}

void write_run_files(const std::filesystem::path& dir, const RunRecord& r,
                     const std::vector<std::string>& events, ManifestFacts manifest) {
    std::vector<FileRecord> files;
    const auto put = [&](const std::string& name, const std::string& text, std::uint64_t rows) {
        if (write_file(dir / name, text)) {
            files.push_back({name, rows});
        }
    };
    put("scenario.json", scenario_json(r.spec) + "\n", 1);
    put("observations.csv", r.replay.observations_csv, r.replay.observation_rows);
    put("oracle.csv", oracle_csv(r.io, r.ticks), r.ticks.size());
    put("labels.csv", labels_csv(r.labels, manifest.horizon_column), r.labels.ticks.size());
    put("events.jsonl", lines(events), events.size());
    std::vector<std::string> detections;
    detections.reserve(r.replay.detections.size());
    for (const auto& d : r.replay.detections) {
        detections.push_back(detection::detection_json(d));
    }
    put("detections.jsonl", lines(detections), detections.size());
    put("outcome.json", outcome_json(r) + "\n", 1);
    manifest.files = files_json(dir, files);
    (void)write_file(dir / "manifest.json", manifest_json(r, manifest) + "\n");
}

}  // namespace

RunSummary run_experiment(const ScenarioSpec& spec, ExperimentIo& io, const RunOptions& options,
                          core::Logger& logger) {
    RunSummary summary;
    summary.scenario_id = spec.id;
    summary.category = spec.category;
    summary.configuration_hash = configuration_hash(spec);
    summary.run_index = options.run_index;
    summary.expected_failure = spec.expected.failure;
    summary.steps = spec.faults.size();
    const auto created = core::WallClock::now();
    const std::string index_text = two_digits(options.run_index);
    summary.run_id = spec.id + ".r" + index_text + "." + utc_compact(created);
    summary.directory = options.out_dir / spec.id / ("run-" + index_text);
    std::error_code ec;
    std::filesystem::create_directories(summary.directory, ec);
    const auto& dir = summary.directory;
    logger.info("chaos", "run starting", {{"run_id", summary.run_id}, {"scenario", spec.id}});

    if (auto error = preflight(spec, io, options); !error.empty()) {
        summary.valid = false;
        summary.invalid_reason = std::move(error);
        logger.warn("chaos", "run invalid",
                    {{"run_id", summary.run_id}, {"reason", summary.invalid_reason}});
        (void)write_file(dir / "outcome.json",
                         core::JsonObjectBuilder()
                                 .str("schema", "faulttwin.outcome.v1")
                                 .str("run_id", summary.run_id)
                                 .str("scenario_id", spec.id)
                                 .boolean("valid", false)
                                 .str("invalid_reason", summary.invalid_reason)
                                 .done() +
                             "\n");
        return summary;
    }

    // ---- timeline: sampling, workload and the fault schedule -------------------------------
    const auto baseline = std::chrono::duration_cast<milliseconds>(spec.timeline.baseline);
    const auto phase = fault_phase_length(spec);
    const auto max_ticks = static_cast<std::size_t>(
        (baseline + phase + spec.timeline.max_recovery + spec.timeline.tail).count() / 1000 + 5);
    const std::size_t n_nodes = io.nodes.size();
    Samples samples(n_nodes, max_ticks, Steady::now() + milliseconds{1000},
                    core::WallClock::now() + milliseconds{1000});
    LoadgenConfig lg;
    lg.run_id = summary.run_id;
    lg.clients = spec.workload.clients;
    lg.rate_per_client = spec.workload.rate_per_client;
    lg.payload_bytes = spec.workload.payload_bytes;
    lg.seed = run_seed(spec.seed, options.run_index);
    lg.horizon = std::chrono::seconds{static_cast<std::int64_t>(max_ticks) + 5};
    LoadGenerator load(io.workload, lg);
    std::vector<std::jthread> samplers;
    for (std::size_t i = 0; i < n_nodes; ++i) {
        samplers.push_back(start_sampler(io.nodes[i].monitor, samples.monitor, i, samples.t0));
        samplers.push_back(start_sampler(io.nodes[i].oracle, samples.oracle, i, samples.t0));
    }
    load.start(samples.t0);

    RunContext context{spec, io, options, logger, summary.run_id, load};
    StepLog log(spec.faults.size());
    run_schedule(context, make_schedule(spec, baseline), samples.t0, log);

    // ---- recovery watch (or clean-up after an error) ----------------------------------------
    const auto last_revert = log.last_revert();
    if (log.run_error.empty() && last_revert) {
        watch_recovery(context, samples, *last_revert,
                       samples.t0 + baseline + phase + spec.timeline.max_recovery);
    } else if (!log.run_error.empty()) {
        revert_leftovers(context, log);
        sleep_for(milliseconds{5000});
    }
    const auto elapsed = std::chrono::duration_cast<milliseconds>(Steady::now() - samples.t0);
    const std::size_t n_ticks = std::min(
        max_ticks, static_cast<std::size_t>(std::max<std::int64_t>(1, elapsed.count() / 1000)));
    load.stop();
    for (auto& s : samplers) {
        s.request_stop();
    }
    samplers.clear();

    // ---- convergence and invariants ----------------------------------------------------------
    wait_for_convergence(io, options);
    const auto invariants = check_invariants(io, summary.run_id, load);

    // ---- labels, detections, coverage, events ------------------------------------------------
    const auto ticks = build_ticks(io, samples, load, n_ticks);
    const auto windows = fault_windows(spec, log, tick_time(samples.t0_wall, n_ticks));
    const auto labels = label_ticks(ticks, spec.failure, windows, kTick, options.horizon);
    const auto recovery = final_recovery(ticks, spec, last_revert, log.run_error.empty());
    const auto replay = replay_detection(io, samples, n_ticks);
    const auto coverage = detection_coverage(replay.detections, windows, labels.episodes,
                                             first_applied(windows), options.detection_grace);
    EventLog events(spec.ground_truth_events);
    record_events(events, spec, log, labels, recovery, replay.detections);

    summary.ticks = n_ticks;
    fill_summary(summary, spec, log, labels, coverage, recovery, invariants);

    const RunRecord record{spec,     options,    summary, log,   labels,          coverage,
                           recovery, invariants, replay,  ticks, samples.t0_wall, io};
    write_run_files(
        dir, record, events.sorted(),
        ManifestFacts{
            lg.seed, created, "onset_within_" + std::to_string(options.horizon.count()) + "s", {}});
    logger.info("chaos", "run finished",
                {{"run_id", summary.run_id},
                 {"valid", summary.valid},
                 {"failure", summary.observed_failure},
                 {"matches_expected", summary.reproduced}});
    return summary;
}

namespace {

std::string index_header() {
    return "run_id,scenario_id,category,configuration_hash,run_index,directory,valid,"
           "invalid_reason,expected_failure,observed_failure,observed_reasons,matches_expected,"
           "steps,steps_detected,episodes,episodes_detected,baseline_alerts,recovered,"
           "recovery_seconds,no_acknowledged_write_lost,replicas_converged,single_primary,"
           "all_faults_reverted,acked,in_doubt,ticks\n";
}

std::string index_row(const RunSummary& r, const std::filesystem::path& out_dir) {
    const std::vector<std::string> fields{
        csv_field(r.run_id),
        r.scenario_id,
        r.category,
        r.configuration_hash,
        std::to_string(r.run_index),
        csv_field(std::filesystem::relative(r.directory, out_dir).generic_string()),
        flag(r.valid),
        csv_field(r.invalid_reason),
        flag(r.expected_failure),
        flag(r.observed_failure),
        reasons_text(r.observed_reasons),
        flag(r.reproduced),
        std::to_string(r.steps),
        std::to_string(r.steps_detected),
        std::to_string(r.episodes),
        std::to_string(r.episodes_detected),
        std::to_string(r.baseline_alerts),
        flag(r.recovered),
        num(r.recovery_seconds),
        flag(r.no_acknowledged_write_lost),
        flag(r.replicas_converged),
        flag(r.single_primary),
        flag(r.all_faults_reverted),
        std::to_string(r.acked),
        std::to_string(r.in_doubt),
        std::to_string(r.ticks)};
    std::string row;
    for (const auto& f : fields) {
        row.append(row.empty() ? "" : ",").append(f);
    }
    return row + "\n";
}

struct CategoryCounts {
    std::size_t runs{0};
    std::size_t valid{0};
    std::size_t matched{0};
};

struct CampaignTotals {
    std::size_t valid{0};
    std::size_t matched{0};
    std::size_t failure_runs{0};
    std::size_t steps{0};
    std::size_t steps_detected{0};
    std::size_t episodes{0};
    std::size_t episodes_detected{0};
    std::size_t recovery_runs{0};
    std::size_t recovered{0};
    std::size_t integrity_runs{0};
    std::size_t no_loss{0};
    std::size_t converged{0};
    std::uint64_t baseline_alerts{0};
    std::map<std::string, std::pair<std::size_t, std::size_t>> by_scenario;  // valid, matched
    std::map<std::string, CategoryCounts> by_category;
    std::set<std::string> configs_run;

    void add(const RunSummary& r) {
        auto& cat = by_category[r.category];
        ++cat.runs;
        if (!r.valid) {
            return;
        }
        configs_run.insert(r.configuration_hash);
        ++valid;
        ++cat.valid;
        auto& sc = by_scenario[r.scenario_id];
        ++sc.first;
        if (r.reproduced) {
            ++matched;
            ++cat.matched;
            ++sc.second;
        }
        failure_runs += r.observed_failure ? 1 : 0;
        steps += r.steps;
        steps_detected += r.steps_detected;
        episodes += r.episodes;
        episodes_detected += r.episodes_detected;
        baseline_alerts += r.baseline_alerts;
        if (r.recovery_evaluated) {
            ++recovery_runs;
            recovered += r.recovered ? 1 : 0;
        }
        if (r.integrity_checked) {
            ++integrity_runs;
            no_loss += r.no_acknowledged_write_lost ? 1 : 0;
            converged += r.replicas_converged ? 1 : 0;
        }
    }
};

std::optional<double> ratio(std::size_t a, std::size_t b) {
    if (b == 0) {
        return std::nullopt;
    }
    return static_cast<double>(a) / static_cast<double>(b);
}

std::string categories_json(const CampaignTotals& t) {
    core::JsonObjectBuilder out;
    for (const auto& [name, c] : t.by_category) {
        out.raw(name, core::JsonObjectBuilder()
                          .uinteger("runs", c.runs)
                          .uinteger("valid", c.valid)
                          .uinteger("matches_expected", c.matched)
                          .done());
    }
    return out.done();
}

struct RepeatCounts {
    std::size_t all_matched{0};
    std::size_t repeated{0};
    std::size_t consistent{0};
};

RepeatCounts repeat_counts(const CampaignTotals& t) {
    RepeatCounts out;
    for (const auto& [id, counts] : t.by_scenario) {
        const auto [valid, matched] = counts;
        out.all_matched += valid > 0 && matched == valid ? 1 : 0;
        if (valid >= 2) {
            ++out.repeated;
            out.consistent += (matched == valid || matched == 0) ? 1 : 0;
        }
    }
    return out;
}

}  // namespace

void write_campaign_files(const std::filesystem::path& out_dir, const std::vector<RunSummary>& runs,
                          std::size_t scenarios, std::size_t distinct_configurations,
                          const std::string& git_commit, const std::string& environment) {
    std::string index = index_header();
    CampaignTotals t;
    for (const auto& r : runs) {
        index += index_row(r, out_dir);
        t.add(r);
    }
    (void)write_file(out_dir / "index.csv", index);
    const auto repeats = repeat_counts(t);
    const std::string text =
        core::JsonObjectBuilder()
            .str("schema", "faulttwin.campaign.v1")
            .str("git_commit", git_commit)
            .str("environment", environment)
            .str("written_at", core::iso8601(core::WallClock::now()))
            .uinteger("scenario_files", scenarios)
            .uinteger("distinct_configurations", distinct_configurations)
            .uinteger("distinct_configurations_run", t.configs_run.size())
            .uinteger("runs", runs.size())
            .uinteger("valid_runs", t.valid)
            .uinteger("runs_matching_expected", t.matched)
            .num("match_rate", ratio(t.matched, t.valid))
            .uinteger("scenarios_matching_in_every_run", repeats.all_matched)
            .uinteger("scenarios_with_repeats", repeats.repeated)
            .uinteger("scenarios_with_consistent_repeats", repeats.consistent)
            .uinteger("runs_with_failure", t.failure_runs)
            .uinteger("fault_steps", t.steps)
            .uinteger("fault_steps_detected", t.steps_detected)
            .num("step_detection_coverage", ratio(t.steps_detected, t.steps))
            .uinteger("failure_episodes", t.episodes)
            .uinteger("failure_episodes_detected", t.episodes_detected)
            .num("episode_detection_coverage", ratio(t.episodes_detected, t.episodes))
            .uinteger("alerts_in_baseline", t.baseline_alerts)
            .uinteger("recovery_evaluated_runs", t.recovery_runs)
            .uinteger("recovered_runs", t.recovered)
            .num("recovery_success_rate", ratio(t.recovered, t.recovery_runs))
            .uinteger("integrity_checked_runs", t.integrity_runs)
            .uinteger("runs_without_acknowledged_write_loss", t.no_loss)
            .uinteger("runs_with_converged_replicas", t.converged)
            .raw("by_category", categories_json(t))
            .done();
    (void)write_file(out_dir / "campaign.json", text + "\n");
}

}  // namespace faulttwin::chaos
