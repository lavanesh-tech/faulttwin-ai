#pragma once

#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "faulttwin/core/time.hpp"
#include "faulttwin/faults/backend.hpp"
#include "faulttwin/faults/fault.hpp"
#include "faulttwin/faults/guards.hpp"
#include "faulttwin/faults/lab_config.hpp"

namespace faulttwin::faults {

/// Append-only audit trail: one JSON object per line. Every guard evaluation, application,
/// revert and failure is written, before the caller gets an answer.
class AuditSink {
  public:
    AuditSink() = default;
    AuditSink(const AuditSink&) = delete;
    AuditSink& operator=(const AuditSink&) = delete;
    AuditSink(AuditSink&&) = delete;
    AuditSink& operator=(AuditSink&&) = delete;
    virtual ~AuditSink() = default;
    /// Returns false if the record could not be stored.
    virtual bool write(std::string_view json_line) = 0;
};

/// Appends to a file and flushes every line. Thread-safe.
class FileAuditSink final : public AuditSink {
  public:
    explicit FileAuditSink(const std::string& path);
    [[nodiscard]] bool is_open() const { return out_.is_open(); }
    bool write(std::string_view json_line) override;

  private:
    std::mutex mutex_;
    std::ofstream out_;
};

/// Keeps lines in memory (tests). Thread-safe.
class MemoryAuditSink final : public AuditSink {
  public:
    bool write(std::string_view json_line) override;
    [[nodiscard]] std::vector<std::string> lines() const;

  private:
    mutable std::mutex mutex_;
    std::vector<std::string> lines_;
};

enum class FaultStatus : std::uint8_t {
    kApplying,      ///< registered with its revert plan; the action is running
    kActive,        ///< applied; reverts at its deadline at the latest
    kRevertFailed,  ///< revert failed; retried by every reap()
};
[[nodiscard]] std::string_view to_string(FaultStatus status) noexcept;

struct ActiveFault {
    std::string id;
    FaultRequest request;
    RevertPlan plan;
    FaultStatus status{FaultStatus::kApplying};
    core::WallTime registered_at;
    std::optional<core::WallTime> applied_at;
    core::WallTime deadline;
    std::uint32_t revert_attempts{0};
    std::string last_error;
};

[[nodiscard]] std::string active_fault_json(const ActiveFault& fault);

struct Refused {
    std::vector<GuardResult> guards;
};
struct ApplyFailed {
    std::string message;
    bool reverted{false};  ///< the best-effort revert after the failure succeeded
};
using ApplyOutcome = std::variant<ActiveFault, Refused, ApplyFailed>;

struct RevertResult {
    bool found{false};
    bool reverted{false};
    std::string error;
    std::optional<ActiveFault> fault;
    std::optional<core::WallTime> reverted_at;
};

/// Reads the lab token file (exists, regular, mode, owner, contents).
using TokenReader = std::function<TokenFacts()>;
[[nodiscard]] TokenReader file_token_reader(std::string path);

/// Decides whether a fault may run (guards), registers its revert, applies it through the
/// backend, and reverts it on request, at its deadline (reap) or on shutdown (revert_all).
///
/// Thread-safety: all public members may be called from any thread. Mutating operations
/// (apply, revert, reap, revert_all) are serialised by one mutex, so the guard check "no
/// other fault on this target" and the registration are atomic. active() only takes the
/// table lock and never waits for a running Docker command.
class FaultController {
  public:
    using ClockFn = std::function<core::WallTime()>;
    using IdFn = std::function<std::string()>;

    FaultController(
        LabConfig config, FaultBackend& backend, AuditSink& audit, TokenReader token,
        std::optional<std::string> environment,
        ClockFn clock = [] { return core::WallClock::now(); }, IdFn ids = {});

    [[nodiscard]] ApplyOutcome apply(const FaultRequest& request, std::string_view presented_token,
                                     std::string_view request_id);
    [[nodiscard]] RevertResult revert(std::string_view id, std::string_view reason,
                                      std::string_view request_id = {});
    /// Reverts every fault whose deadline has passed and retries failed reverts. Returns the
    /// number of faults that were reverted.
    std::size_t reap();
    /// Reverts everything (shutdown). Returns the number still active afterwards.
    std::size_t revert_all(std::string_view reason);
    [[nodiscard]] std::vector<ActiveFault> active() const;
    [[nodiscard]] const LabConfig& config() const noexcept { return config_; }
    /// True when the presented token matches the lab token file (for read-only routes).
    [[nodiscard]] bool token_ok(std::string_view presented_token) const;

  private:
    std::string new_id();
    void audit(std::string_view event, const std::string& body);
    RevertResult revert_locked(std::size_t index, std::string_view reason,
                               std::string_view request_id);

    LabConfig config_;
    FaultBackend& backend_;
    AuditSink& audit_;
    TokenReader token_;
    std::optional<std::string> environment_;
    ClockFn clock_;
    IdFn ids_;
    std::uint64_t counter_{0};

    std::mutex operation_mutex_;  ///< serialises apply/revert/reap
    mutable std::mutex table_mutex_;
    std::vector<ActiveFault> faults_;
};

}  // namespace faulttwin::faults
