#include "faulttwin/faults/process.hpp"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <system_error>
#include <utility>

// POSIX declares environ but no header has to.
// NOLINTBEGIN(readability-redundant-declaration)
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
extern char** environ;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// NOLINTEND(readability-redundant-declaration)

namespace faulttwin::faults {
namespace {

/// Closes a file descriptor once, on scope exit.
class Fd {
  public:
    Fd() = default;
    explicit Fd(int fd) : fd_(fd) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : fd_(other.release()) {}
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }
    ~Fd() { reset(); }

    [[nodiscard]] int get() const noexcept { return fd_; }
    int release() noexcept {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }
    void reset(int fd = -1) noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = fd;
    }

  private:
    int fd_{-1};
};

bool make_pipe(Fd& read_end, Fd& write_end) {
    std::array<int, 2> fds{-1, -1};
    if (::pipe(fds.data()) != 0) {
        return false;
    }
    read_end.reset(fds[0]);
    write_end.reset(fds[1]);
    // The parent's ends must not leak into other children spawned concurrently. (pipe2 would
    // be atomic but macOS does not have it.)
    (void)::fcntl(read_end.get(), F_SETFD, FD_CLOEXEC);   // NOLINT(*-pro-type-vararg): POSIX API
    (void)::fcntl(write_end.get(), F_SETFD, FD_CLOEXEC);  // NOLINT(*-pro-type-vararg): POSIX API
    return true;
}

/// Owns posix_spawn_file_actions_t.
class FileActions {
  public:
    FileActions() : ok_(posix_spawn_file_actions_init(&actions_) == 0) {}
    FileActions(const FileActions&) = delete;
    FileActions& operator=(const FileActions&) = delete;
    FileActions(FileActions&&) = delete;
    FileActions& operator=(FileActions&&) = delete;
    ~FileActions() {
        if (ok_) {
            posix_spawn_file_actions_destroy(&actions_);
        }
    }
    [[nodiscard]] bool ok() const noexcept { return ok_; }
    posix_spawn_file_actions_t* get() noexcept { return &actions_; }

  private:
    posix_spawn_file_actions_t actions_{};
    bool ok_{false};
};

void append_bounded(std::string& to, const char* data, std::size_t size, std::size_t limit,
                    bool& truncated) {
    if (to.size() >= limit) {
        truncated = truncated || size > 0;
        return;
    }
    const std::size_t take = std::min(size, limit - to.size());
    to.append(data, take);
    if (take < size) {
        truncated = true;
    }
}

/// Owns posix_spawnattr_t, set up so that the child starts with an empty signal mask and
/// default dispositions: callers (ft-faultctl) block SIGTERM/SIGINT in every thread to take them
/// with sigwait, and a child must not inherit that.
class SpawnAttr {
  public:
    SpawnAttr() : ok_(posix_spawnattr_init(&attr_) == 0) {
        if (!ok_) {
            return;
        }
        sigset_t empty;
        sigemptyset(&empty);
        sigset_t defaults;
        sigemptyset(&defaults);
        sigaddset(&defaults, SIGTERM);
        sigaddset(&defaults, SIGINT);
        sigaddset(&defaults, SIGPIPE);
        (void)posix_spawnattr_setsigmask(&attr_, &empty);
        (void)posix_spawnattr_setsigdefault(&attr_, &defaults);
        (void)posix_spawnattr_setflags(&attr_, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    }
    SpawnAttr(const SpawnAttr&) = delete;
    SpawnAttr& operator=(const SpawnAttr&) = delete;
    SpawnAttr(SpawnAttr&&) = delete;
    SpawnAttr& operator=(SpawnAttr&&) = delete;
    ~SpawnAttr() {
        if (ok_) {
            posix_spawnattr_destroy(&attr_);
        }
    }
    [[nodiscard]] bool ok() const noexcept { return ok_; }
    posix_spawnattr_t* get() noexcept { return &attr_; }

  private:
    posix_spawnattr_t attr_{};
    bool ok_{false};
};

ProcessResult spawn_failure(std::string message) {
    ProcessResult result;
    result.spawn_failed = true;
    result.err = std::move(message);
    return result;
}

/// Reads both pipes until EOF or the deadline. Returns false on timeout.
bool pump(Fd& out, Fd& err, std::chrono::steady_clock::time_point deadline, std::size_t limit,
          ProcessResult& result) {
    std::array<pollfd, 2> fds{pollfd{out.get(), POLLIN, 0}, pollfd{err.get(), POLLIN, 0}};
    std::array<char, 4096> buffer{};
    int open_streams = 2;
    while (open_streams > 0) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            return false;
        }
        const int ready = ::poll(fds.data(), fds.size(), static_cast<int>(left.count()));
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready < 0) {
            return true;
        }
        for (std::size_t i = 0; i < fds.size(); ++i) {
            auto& p = fds.at(i);
            if (p.fd < 0 || (p.revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
                continue;
            }
            const auto n = ::read(p.fd, buffer.data(), buffer.size());
            if (n > 0) {
                append_bounded(i == 0 ? result.out : result.err, buffer.data(),
                               static_cast<std::size_t>(n), limit, result.output_truncated);
            } else if (n == 0 || errno != EINTR) {
                p.fd = -1;  // EOF or error: stop polling this stream
                --open_streams;
            }
        }
    }
    return true;
}

}  // namespace

ProcessResult PosixProcessRunner::run(const std::vector<std::string>& argv,
                                      std::chrono::milliseconds timeout) {
    if (argv.empty() || argv.front().empty()) {
        return spawn_failure("empty argument vector");
    }
    Fd out_read;
    Fd out_write;
    Fd err_read;
    Fd err_write;
    if (!make_pipe(out_read, out_write) || !make_pipe(err_read, err_write)) {
        return spawn_failure("pipe() failed");
    }
    FileActions actions;
    const bool actions_ok =
        actions.ok() &&
        posix_spawn_file_actions_addopen(actions.get(), STDIN_FILENO, "/dev/null", O_RDONLY, 0) ==
            0 &&
        posix_spawn_file_actions_adddup2(actions.get(), out_write.get(), STDOUT_FILENO) == 0 &&
        posix_spawn_file_actions_adddup2(actions.get(), err_write.get(), STDERR_FILENO) == 0;
    if (!actions_ok) {
        return spawn_failure("posix_spawn_file_actions failed");
    }

    std::vector<char*> args;
    args.reserve(argv.size() + 1);
    for (const auto& a : argv) {
        args.push_back(
            const_cast<char*>(a.c_str()));  // NOLINT(cppcoreguidelines-pro-type-const-cast)
    }
    args.push_back(nullptr);

    SpawnAttr attr;
    if (!attr.ok()) {
        return spawn_failure("posix_spawnattr_init failed");
    }
    pid_t pid = -1;
    const int rc =
        posix_spawnp(&pid, args.front(), actions.get(), attr.get(), args.data(), environ);
    out_write.reset();
    err_write.reset();
    if (rc != 0) {
        return spawn_failure("cannot start " + argv.front() + ": " +
                             std::system_category().message(rc));
    }

    ProcessResult result;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    result.timed_out = !pump(out_read, err_read, deadline, max_output_bytes_, result);
    if (result.timed_out) {
        (void)::kill(pid, SIGKILL);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return result;
        }
    }
    if (WIFEXITED(status)) {
        result.exit_code = WEXITSTATUS(status);
    }
    return result;
}

}  // namespace faulttwin::faults
