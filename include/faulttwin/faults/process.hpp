#pragma once

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

namespace faulttwin::faults {

/// Result of running one external program.
struct ProcessResult {
    int exit_code{-1};         ///< -1 when the program did not exit normally
    bool spawn_failed{false};  ///< the program could not be started (not found, ...)
    bool timed_out{false};     ///< killed with SIGKILL at the deadline
    bool output_truncated{false};
    std::string out;
    std::string err;

    [[nodiscard]] bool ok() const noexcept { return !spawn_failed && !timed_out && exit_code == 0; }
};

/// Runs a program from an argument vector. There is never a shell between the caller and the
/// program, so an argument is always one argument: nothing in it is split, expanded or
/// interpreted. The fault controller uses this for the docker CLI; tests substitute a fake.
class ProcessRunner {
  public:
    ProcessRunner() = default;
    ProcessRunner(const ProcessRunner&) = delete;
    ProcessRunner& operator=(const ProcessRunner&) = delete;
    ProcessRunner(ProcessRunner&&) = delete;
    ProcessRunner& operator=(ProcessRunner&&) = delete;
    virtual ~ProcessRunner() = default;

    /// argv[0] is looked up on PATH. Blocks until the program exits or `timeout` passes.
    [[nodiscard]] virtual ProcessResult run(const std::vector<std::string>& argv,
                                            std::chrono::milliseconds timeout) = 0;
};

/// posix_spawnp + pipes + poll. stdout and stderr are each captured up to `max_output_bytes`
/// (the rest is read and discarded so the child never blocks on a full pipe). stdin is
/// /dev/null. Thread-safe: each call owns its pipes and child.
class PosixProcessRunner final : public ProcessRunner {
  public:
    explicit PosixProcessRunner(std::size_t max_output_bytes = 1024UL * 1024UL)
        : max_output_bytes_(max_output_bytes) {}

    [[nodiscard]] ProcessResult run(const std::vector<std::string>& argv,
                                    std::chrono::milliseconds timeout) override;

  private:
    std::size_t max_output_bytes_;
};

}  // namespace faulttwin::faults
