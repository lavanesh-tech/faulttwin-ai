#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "faulttwin/core/logger.hpp"

namespace faulttwin::faultctl {

struct FaultctlOptions {
    std::string listen_host{"127.0.0.1"};
    std::uint16_t listen_port{58475};
    std::string lab_config{"lab/faultctl/lab-targets.json"};
    std::string token_file{".lab/faultctl.token"};
    std::string audit_log{".lab/faultctl-audit.jsonl"};
    std::string docker{"docker"};
    std::chrono::milliseconds reap_interval{250};
    core::LogLevel log_level{core::LogLevel::kInfo};
    std::string environment;  ///< FAULTTWIN_ENV, required to be "lab"
};

struct HelpRequested {};
struct UsageError {
    std::string message;
};

using EnvLookup = std::function<std::optional<std::string>(std::string_view)>;

/// Parses ft-faultctl's command line. Refuses a non-loopback listen address and refuses to
/// start unless FAULTTWIN_ENV=lab (guard 1 is also evaluated on every request).
[[nodiscard]] std::variant<FaultctlOptions, HelpRequested, UsageError> parse_faultctl_options(
    const std::vector<std::string_view>& args, const EnvLookup& env);

[[nodiscard]] std::string faultctl_usage(std::string_view program);

}  // namespace faulttwin::faultctl
