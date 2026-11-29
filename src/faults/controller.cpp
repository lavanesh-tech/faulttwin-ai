#include "faulttwin/faults/controller.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <random>
#include <sstream>
#include <utility>

#include "faulttwin/core/json_writer.hpp"

namespace faulttwin::faults {
namespace {

std::string guards_json(const std::vector<GuardResult>& guards) {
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

/// Random 64-bit id prefix, so ids from different controller runs do not collide.
std::string random_hex() {
    std::random_device rd;
    const std::uint64_t v = (static_cast<std::uint64_t>(rd()) << 32U) ^ rd();
    std::array<char, 17> buffer{};
    static constexpr std::string_view kHex = "0123456789abcdef";
    for (std::size_t i = 0; i < 16; ++i) {
        buffer.at(i) = kHex.at((v >> (60U - (4U * i))) & 0xFU);
    }
    return {buffer.data(), 16};
}

}  // namespace

FileAuditSink::FileAuditSink(const std::string& path) : out_(path, std::ios::app) {}

bool FileAuditSink::write(std::string_view json_line) {
    const std::lock_guard lock(mutex_);
    out_ << json_line << '\n';
    out_.flush();
    return static_cast<bool>(out_);
}

bool MemoryAuditSink::write(std::string_view json_line) {
    const std::lock_guard lock(mutex_);
    lines_.emplace_back(json_line);
    return true;
}

std::vector<std::string> MemoryAuditSink::lines() const {
    const std::lock_guard lock(mutex_);
    return lines_;
}

std::string_view to_string(FaultStatus status) noexcept {
    switch (status) {
        case FaultStatus::kApplying:
            return "applying";
        case FaultStatus::kActive:
            return "active";
        case FaultStatus::kRevertFailed:
            return "revert_failed";
    }
    return "unknown";
}

std::string active_fault_json(const ActiveFault& fault) {
    core::JsonObjectBuilder o;
    o.str("id", fault.id)
        .raw("request", fault_request_json(fault.request))
        .str("status", to_string(fault.status))
        .str("registered_at", core::iso8601(fault.registered_at));
    if (fault.applied_at) {
        o.str("applied_at", core::iso8601(*fault.applied_at));
    } else {
        o.null("applied_at");
    }
    o.str("deadline", core::iso8601(fault.deadline))
        .uinteger("revert_attempts", fault.revert_attempts)
        .str("last_error", fault.last_error);
    return o.done();
}

TokenReader file_token_reader(std::string path) {
    return [path = std::move(path)]() {
        TokenFacts facts;
        struct stat st {};
        if (::lstat(path.c_str(), &st) != 0) {
            return facts;
        }
        facts.exists = true;
        facts.regular_file = S_ISREG(st.st_mode);
        facts.private_mode = (st.st_mode & (S_IRWXG | S_IRWXO)) == 0;
        facts.owned_by_us = st.st_uid == ::geteuid();
        if (!facts.regular_file || st.st_size > 4096) {
            facts.regular_file = facts.regular_file && st.st_size <= 4096;
            return facts;
        }
        const std::ifstream in(path);
        std::stringstream text;
        text << in.rdbuf();
        std::string contents = text.str();
        while (!contents.empty() && (contents.back() == '\n' || contents.back() == '\r' ||
                                     contents.back() == ' ' || contents.back() == '\t')) {
            contents.pop_back();
        }
        facts.contents = std::move(contents);
        return facts;
    };
}

FaultController::FaultController(LabConfig config, FaultBackend& backend, AuditSink& audit,
                                 TokenReader token, std::optional<std::string> environment,
                                 ClockFn clock, IdFn ids)
    : config_(std::move(config)),
      backend_(backend),
      audit_(audit),
      token_(std::move(token)),
      environment_(std::move(environment)),
      clock_(std::move(clock)),
      ids_(std::move(ids)) {}

std::string FaultController::new_id() {
    if (ids_) {
        return ids_();
    }
    static const std::string prefix = random_hex();
    return prefix.substr(0, 8) + "-" + std::to_string(++counter_);
}

void FaultController::audit(std::string_view event, const std::string& body) {
    core::JsonObjectBuilder o;
    o.str("ts", core::iso8601(clock_())).str("event", event).raw("data", body);
    (void)audit_.write(o.done());
}

bool FaultController::token_ok(std::string_view presented_token) const {
    const auto facts = token_();
    GuardInput input;
    input.environment = environment_;
    input.token = facts;
    input.presented_token = std::string(presented_token);
    const auto results = evaluate_guards(config_, input, FaultRequest{});
    for (const auto& r : results) {
        if (r.id == GuardId::kLabToken) {
            return r.passed;
        }
    }
    return false;
}

ApplyOutcome FaultController::apply(const FaultRequest& request, std::string_view presented_token,
                                    std::string_view request_id) {
    const std::lock_guard op(operation_mutex_);

    GuardInput input;
    input.environment = environment_;
    input.token = token_();
    input.presented_token = std::string(presented_token);
    input.node = config_.find(request.target);
    input.duration = request.duration;
    {
        const std::lock_guard table(table_mutex_);
        input.active_total = faults_.size();
        input.active_on_target = static_cast<std::size_t>(std::ranges::count_if(
            faults_, [&](const ActiveFault& f) { return f.request.target == request.target; }));
    }
    bool env_and_token_ok = input.environment == "lab";
    for (const auto& g : evaluate_guards(config_, input, request)) {
        if (g.id == GuardId::kLabToken) {
            env_and_token_ok = env_and_token_ok && g.passed;
        }
    }
    TargetFacts facts;
    // Facts are gathered only for an authenticated, known, lab-environment request: a caller
    // without the token cannot make the controller even run docker inspect.
    if (env_and_token_ok && input.node != nullptr && is_controller_kind(request.kind)) {
        facts = backend_.gather(*input.node, request);
        input.container = facts.container;
        input.guc = facts.guc;
        input.proxy_container = facts.proxy_container;
        input.proxy = facts.proxy;
    } else if (effective_path(request)) {
        input.proxy_container = ContainerFacts{};
        input.proxy = ProxyFacts{};
    }
    auto guards = evaluate_guards(config_, input, request);
    const bool allowed = all_passed(guards);
    audit("guard_evaluation", core::JsonObjectBuilder()
                                  .str("request_id", request_id)
                                  .raw("request", fault_request_json(request))
                                  .boolean("allowed", allowed)
                                  .raw("guards", guards_json(guards))
                                  .done());
    if (!allowed) {
        return Refused{std::move(guards)};
    }

    ActiveFault fault;
    fault.id = new_id();
    fault.request = request;
    fault.plan = backend_.plan(*input.node, request, facts, fault.id);
    fault.registered_at = clock_();
    fault.deadline = fault.registered_at + request.duration;
    fault.status = FaultStatus::kApplying;
    {
        // Registered with its revert plan and deadline before anything is changed.
        const std::lock_guard table(table_mutex_);
        faults_.push_back(fault);
    }
    audit("revert_registered", core::JsonObjectBuilder()
                                   .str("request_id", request_id)
                                   .str("fault_id", fault.id)
                                   .str("deadline", core::iso8601(fault.deadline))
                                   .done());

    const std::string error = backend_.apply(*input.node, request, fault.plan);
    if (!error.empty()) {
        const std::string revert_error = backend_.revert(fault.plan);
        {
            const std::lock_guard table(table_mutex_);
            std::erase_if(faults_, [&](const ActiveFault& f) { return f.id == fault.id; });
        }
        audit("apply_failed", core::JsonObjectBuilder()
                                  .str("request_id", request_id)
                                  .str("fault_id", fault.id)
                                  .str("error", error)
                                  .boolean("reverted", revert_error.empty())
                                  .str("revert_error", revert_error)
                                  .done());
        return ApplyFailed{error, revert_error.empty()};
    }
    const auto applied_at = clock_();
    fault.applied_at = applied_at;
    fault.status = FaultStatus::kActive;
    {
        const std::lock_guard table(table_mutex_);
        for (auto& f : faults_) {
            if (f.id == fault.id) {
                f = fault;
            }
        }
    }
    audit("applied", core::JsonObjectBuilder()
                         .str("request_id", request_id)
                         .str("fault_id", fault.id)
                         .str("applied_at", core::iso8601(applied_at))
                         .done());
    return fault;
}

RevertResult FaultController::revert_locked(std::size_t index, std::string_view reason,
                                            std::string_view request_id) {
    ActiveFault fault;
    {
        const std::lock_guard table(table_mutex_);
        fault = faults_.at(index);
    }
    RevertResult result;
    result.found = true;
    const std::string error = backend_.revert(fault.plan);
    ++fault.revert_attempts;
    {
        const std::lock_guard table(table_mutex_);
        if (error.empty()) {
            std::erase_if(faults_, [&](const ActiveFault& f) { return f.id == fault.id; });
        } else {
            fault.status = FaultStatus::kRevertFailed;
            fault.last_error = error;
            for (auto& f : faults_) {
                if (f.id == fault.id) {
                    f = fault;
                }
            }
        }
    }
    result.reverted = error.empty();
    result.error = error;
    if (result.reverted) {
        result.reverted_at = clock_();
    }
    result.fault = fault;
    audit(result.reverted ? "reverted" : "revert_failed",
          core::JsonObjectBuilder()
              .str("request_id", request_id)
              .str("fault_id", fault.id)
              .str("reason", reason)
              .uinteger("attempt", fault.revert_attempts)
              .str("error", error)
              .done());
    return result;
}

RevertResult FaultController::revert(std::string_view id, std::string_view reason,
                                     std::string_view request_id) {
    const std::lock_guard op(operation_mutex_);
    std::optional<std::size_t> index;
    {
        const std::lock_guard table(table_mutex_);
        for (std::size_t i = 0; i < faults_.size(); ++i) {
            if (faults_[i].id == id) {
                index = i;
            }
        }
    }
    if (!index) {
        return RevertResult{};
    }
    return revert_locked(*index, reason, request_id);
}

std::size_t FaultController::reap() {
    const std::lock_guard op(operation_mutex_);
    const auto now = clock_();
    std::vector<std::string> due;
    {
        const std::lock_guard table(table_mutex_);
        for (const auto& f : faults_) {
            if (f.deadline <= now || f.status == FaultStatus::kRevertFailed) {
                due.push_back(f.id);
            }
        }
    }
    std::size_t reverted = 0;
    for (const auto& id : due) {
        constexpr auto kNone = static_cast<std::size_t>(-1);
        std::size_t index = kNone;
        {
            const std::lock_guard table(table_mutex_);
            for (std::size_t i = 0; i < faults_.size(); ++i) {
                if (faults_[i].id == id) {
                    index = i;
                }
            }
        }
        if (index != kNone && revert_locked(index, "deadline", "").reverted) {
            ++reverted;
        }
    }
    return reverted;
}

std::size_t FaultController::revert_all(std::string_view reason) {
    const std::lock_guard op(operation_mutex_);
    for (int round = 0; round < 3; ++round) {
        std::size_t count = 0;
        {
            const std::lock_guard table(table_mutex_);
            count = faults_.size();
        }
        if (count == 0) {
            return 0;
        }
        // Newest first: undo overlapping faults in reverse order of application.
        for (std::size_t i = count; i-- > 0;) {
            (void)revert_locked(i, reason, "");
        }
    }
    const std::lock_guard table(table_mutex_);
    return faults_.size();
}

std::vector<ActiveFault> FaultController::active() const {
    const std::lock_guard table(table_mutex_);
    return faults_;
}

}  // namespace faulttwin::faults
