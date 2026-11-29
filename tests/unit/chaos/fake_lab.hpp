#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "faulttwin/chaos/fault_client.hpp"
#include "faulttwin/chaos/loadgen.hpp"
#include "faulttwin/collectors/pg_snapshot.hpp"
#include "faulttwin/collectors/sql.hpp"

namespace faulttwin::chaos::testing {

using collectors::SqlError;
using collectors::SqlErrorKind;
using collectors::SqlOutcome;
using collectors::SqlTable;

/// An in-memory lab_app.chaos_writes shared by every fake session.
struct FakeDb {
    std::mutex mutex;
    std::set<std::tuple<std::string, std::uint32_t, std::uint64_t>> rows;
    std::atomic<bool> down{false};       ///< connections and queries fail at connection level
    std::atomic<bool> rejecting{false};  ///< queries fail with a server error
    std::atomic<int> sessions_opened{0};
};

class FakeSession final : public collectors::SqlSession {
  public:
    explicit FakeSession(std::shared_ptr<FakeDb> db) : db_(std::move(db)) {}

    SqlOutcome query(std::string_view sql) override { return query_params(sql, {}); }

    SqlOutcome query_params(std::string_view sql,
                            const std::vector<std::optional<std::string>>& params) override {
        if (db_->down) {
            return SqlError{SqlErrorKind::kConnectionFailed, {}, "server closed the connection"};
        }
        if (db_->rejecting) {
            return SqlError{SqlErrorKind::kQueryFailed, "53300", "too many connections"};
        }
        const std::lock_guard lock(db_->mutex);
        if (sql.find("CREATE TABLE") != std::string_view::npos) {
            return SqlTable{};
        }
        if (sql.find("INSERT INTO lab_app.chaos_writes") != std::string_view::npos) {
            db_->rows.emplace(*params.at(0), static_cast<std::uint32_t>(std::stoul(*params.at(1))),
                              static_cast<std::uint64_t>(std::stoull(*params.at(2))));
            return SqlTable{};
        }
        const auto limit = params.size() > 1 && params[1] ? std::stoul(*params[1]) : 0UL;
        if (sql.find("SELECT client, seq") != std::string_view::npos) {
            SqlTable t;
            t.columns = {"client", "seq"};
            for (const auto& [run, client, seq] : db_->rows) {
                if (run == *params.at(0) && client < limit) {
                    t.rows.push_back({std::to_string(client), std::to_string(seq)});
                }
            }
            return t;
        }
        if (sql.find("SELECT count(*) FROM lab_app.chaos_writes") != std::string_view::npos) {
            std::uint64_t n = 0;
            for (const auto& [run, client, seq] : db_->rows) {
                if (run == *params.at(0) && client < limit) {
                    ++n;
                }
            }
            SqlTable t;
            t.columns = {"count"};
            t.rows.push_back({std::to_string(n)});
            return t;
        }
        if (sql.find("generate_series") != std::string_view::npos) {
            SqlTable t;
            t.rows.push_back({std::string("1")});
            return t;
        }
        return SqlError{SqlErrorKind::kQueryFailed, "XX000", "fake: unexpected SQL"};
    }

  private:
    std::shared_ptr<FakeDb> db_;
};

inline SessionFactory fake_factory(const std::shared_ptr<FakeDb>& db) {
    return [db]() -> std::variant<std::unique_ptr<collectors::SqlSession>, SqlError> {
        if (db->down) {
            return SqlError{SqlErrorKind::kConnectionFailed, {}, "connection refused"};
        }
        ++db->sessions_opened;
        return std::unique_ptr<collectors::SqlSession>(std::make_unique<FakeSession>(db));
    };
}

/// A healthy snapshot of a node; replicas report the primary's LSN as replayed.
inline collectors::PgNodeSnapshot fake_snapshot(const std::string& node, bool primary,
                                                bool up = true) {
    using collectors::Lsn;
    using collectors::Reading;
    collectors::PgNodeSnapshot s;
    s.node = node;
    s.cluster_name = node;
    s.attempted_at = std::chrono::system_clock::now();
    s.collected_at = s.attempted_at;
    s.collected_steady = std::chrono::steady_clock::now();
    s.availability = up ? collectors::Availability::kUp : collectors::Availability::kDown;
    if (!up) {
        s.errors.push_back(SqlError{SqlErrorKind::kConnectionFailed, {}, "down"});
        return s;
    }
    s.role = primary ? telemetry::NodeRole::kPrimary : telemetry::NodeRole::kReplica;
    s.probe_latency_ms = Reading<double>::ok(1.0);
    if (primary) {
        s.current_wal_lsn = Reading<Lsn>::ok(Lsn{1000});
        for (const auto* r : {"pg-replica-1", "pg-replica-2"}) {
            collectors::StandbyLink link;
            link.application_name = r;
            link.state = "streaming";
            link.replay_lsn = Reading<Lsn>::ok(Lsn{1000});
            link.replay_lag_bytes = Reading<double>::ok(0.0);
            link.replay_lag_seconds = Reading<double>::ok(0.01);
            s.standbys.push_back(link);
        }
    } else {
        s.current_wal_lsn = Reading<Lsn>::not_applicable();
        s.replica.replay_lsn = Reading<Lsn>::ok(Lsn{1000});
        s.replica.last_replay_age_seconds = Reading<double>::ok(0.5);
    }
    return s;
}

/// Records what the runner asks of ft-faultctl.
class FakeFaultControl final : public FaultControl {
  public:
    std::variant<AppliedFault, std::string> apply(const faults::FaultRequest& request) override {
        const std::lock_guard lock(mutex);
        requests.push_back(request);
        if (!apply_error.empty()) {
            return apply_error;
        }
        const std::string id = "fake-" + std::to_string(requests.size());
        active_ids.push_back(id);
        if (on_apply) {
            on_apply(request);
        }
        return AppliedFault{id, std::chrono::system_clock::now()};
    }
    std::variant<RevertOutcome, std::string> revert(const std::string& id) override {
        const std::lock_guard lock(mutex);
        reverts.push_back(id);
        const auto before = active_ids.size();
        std::erase(active_ids, id);
        if (on_revert) {
            on_revert(id);
        }
        return RevertOutcome{before != active_ids.size(), std::chrono::system_clock::now()};
    }
    std::variant<std::vector<std::string>, std::string> active() override {
        const std::lock_guard lock(mutex);
        return active_ids;
    }

    std::mutex mutex;
    std::vector<faults::FaultRequest> requests;
    std::vector<std::string> reverts;
    std::vector<std::string> active_ids;
    std::string apply_error;
    std::function<void(const faults::FaultRequest&)> on_apply;
    std::function<void(const std::string&)> on_revert;
};

}  // namespace faulttwin::chaos::testing
