#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "faulttwin/collectors/endpoint.hpp"
#include "faulttwin/core/logger.hpp"
#include "faulttwin/faults/http_client.hpp"

namespace faulttwin::chaos_cli {

enum class Command : std::uint8_t { kValidate, kRun };

struct LabAccess {
    std::vector<collectors::PgEndpoint> oracle_nodes;   ///< direct, ground truth
    std::vector<collectors::PgEndpoint> monitor_nodes;  ///< through the monitor proxies
    collectors::PgEndpoint client;                      ///< primary through the client proxy
    std::string monitor_user;
    std::string monitor_password;
    std::string workload_user;
    std::string workload_password;
    std::string dbname{"postgres"};
    faults::LoopbackEndpoint faultctl{"127.0.0.1", 58475};
    std::filesystem::path token_file{".lab/faultctl.token"};
};

struct ChaosOptions {
    Command command{Command::kValidate};
    std::vector<std::filesystem::path> paths;  ///< scenario files or directories
    std::filesystem::path out_dir{"results/phase-06/datasets"};
    std::uint32_t repeat{1};
    std::vector<std::string> only;  ///< scenario ids to run (empty = all)
    std::string environment{"local-lab"};
    std::string git_commit{"unknown"};
    std::chrono::seconds horizon{60};
    core::LogLevel log_level{core::LogLevel::kInfo};
    LabAccess lab;  ///< filled for kRun only
};

struct HelpRequested {};
struct UsageError {
    std::string message;
};

using EnvLookup = std::function<std::optional<std::string>(std::string_view)>;

/// Parses faulttwin-chaos's command line and, for `run`, the lab access settings from the
/// environment (passwords are only ever read from the environment).
[[nodiscard]] std::variant<ChaosOptions, HelpRequested, UsageError> parse_chaos_options(
    const std::vector<std::string_view>& args, const EnvLookup& env);

[[nodiscard]] std::string chaos_usage(std::string_view program);

}  // namespace faulttwin::chaos_cli
