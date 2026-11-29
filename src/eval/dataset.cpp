#include "faulttwin/eval/dataset.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "faulttwin/chaos/scenario.hpp"
#include "faulttwin/core/json.hpp"
#include "faulttwin/detection/rule.hpp"
#include "faulttwin/faults/fault.hpp"

namespace faulttwin::eval {

namespace {

namespace fs = std::filesystem;
using core::JsonValue;

constexpr core::JsonLimits kRunJsonLimits{
    .max_bytes = 4UL * 1024UL * 1024UL,
    .max_depth = 32,
    .max_string_bytes = 64UL * 1024UL,
    .max_elements = 1UL << 20U,
};

std::optional<std::string> read_file(const fs::path& path) {
    const std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return std::move(ss).str();
}

std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const auto nl = text.find('\n');
        auto line = text.substr(0, nl);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        out.push_back(line);
        if (nl == std::string_view::npos) {
            break;
        }
        text.remove_prefix(nl + 1);
    }
    return out;
}

template <typename T>
std::optional<T> parse_uint(std::string_view text) {
    T out{};
    const char* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(text.data(), end, out);
    if (ec != std::errc{} || ptr != end || text.empty()) {
        return std::nullopt;
    }
    return out;
}

std::optional<double> parse_double(std::string_view text) {
    // std::from_chars for double is available in libstdc++ 11+ and libc++ 17+, but older
    // Apple SDKs lack it; strtod on a NUL-terminated copy is portable and exact.
    const std::string copy(text);
    char* end = nullptr;
    const double v = std::strtod(copy.c_str(), &end);
    if (copy.empty() || end != copy.c_str() + copy.size() || !std::isfinite(v)) {
        return std::nullopt;
    }
    return v;
}

/// Column index by header name, so the loader does not depend on column order.
class Header {
  public:
    explicit Header(std::string_view line) : names_(split_csv_line(line)) {}
    [[nodiscard]] std::optional<std::size_t> at(std::string_view name) const {
        const auto it = std::ranges::find(names_, name);
        if (it == names_.end()) {
            return std::nullopt;
        }
        return static_cast<std::size_t>(std::distance(names_.begin(), it));
    }

  private:
    std::vector<std::string> names_;
};

struct Columns {
    std::vector<std::size_t> idx;
    [[nodiscard]] const std::string& get(const std::vector<std::string>& row, std::size_t i) const {
        return row[idx[i]];
    }
};

std::variant<Columns, std::string> columns(const Header& h,
                                           std::initializer_list<std::string_view> names) {
    Columns c;
    for (const auto name : names) {
        auto i = h.at(name);
        if (!i) {
            return "missing column " + std::string{name};
        }
        c.idx.push_back(*i);
    }
    return c;
}

std::optional<std::string> load_labels(std::string_view text, RunData& run) {
    const auto lines = lines_of(text);
    if (lines.empty()) {
        return "labels.csv is empty";
    }
    auto cols = columns(Header{lines[0]}, {"tick", "time", "active_steps", "failure"});
    if (auto* err = std::get_if<std::string>(&cols)) {
        return "labels.csv: " + *err;
    }
    const auto& c = std::get<Columns>(cols);
    for (std::size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].empty()) {
            continue;
        }
        const auto row = split_csv_line(lines[i]);
        if (row.size() <= *std::ranges::max_element(c.idx)) {
            return "labels.csv: short row " + std::to_string(i);
        }
        auto tick = parse_uint<std::size_t>(c.get(row, 0));
        auto at = core::parse_iso8601(c.get(row, 1));
        if (!tick || !at || *tick != run.ticks.size()) {
            return "labels.csv: bad tick or time on row " + std::to_string(i);
        }
        run.ticks.push_back({*tick, *at, !c.get(row, 2).empty(), c.get(row, 3) == "1"});
    }
    return std::nullopt;
}

std::optional<std::uint64_t> count_field(const std::string& text) {
    return parse_uint<std::uint64_t>(text);
}

std::optional<std::string> load_oracle(std::string_view text, RunData& run) {
    const auto lines = lines_of(text);
    if (lines.empty()) {
        return "oracle.csv is empty";
    }
    auto cols = columns(Header{lines[0]},
                        {"time", "primary_up", "offered", "ok", "failed", "in_doubt", "p99_ms"});
    if (auto* err = std::get_if<std::string>(&cols)) {
        return "oracle.csv: " + *err;
    }
    const auto& c = std::get<Columns>(cols);
    for (std::size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].empty()) {
            continue;
        }
        const auto row = split_csv_line(lines[i]);
        if (row.size() <= *std::ranges::max_element(c.idx)) {
            return "oracle.csv: short row " + std::to_string(i);
        }
        auto at = core::parse_iso8601(c.get(row, 0));
        auto offered = count_field(c.get(row, 2));
        auto ok = count_field(c.get(row, 3));
        auto failed = count_field(c.get(row, 4));
        auto in_doubt = count_field(c.get(row, 5));
        if (!at || !offered || !ok || !failed || !in_doubt) {
            return "oracle.csv: bad row " + std::to_string(i);
        }
        OracleRow r{*at, *offered, *ok, *failed, *in_doubt, std::nullopt, c.get(row, 1) == "1"};
        if (!c.get(row, 6).empty()) {
            r.p99_ms = parse_double(c.get(row, 6));
        }
        run.oracle.push_back(r);
    }
    return std::nullopt;
}

std::optional<core::WallTime> time_member(const JsonValue& object, std::string_view key) {
    const JsonValue* v = object.find(key);
    if (v == nullptr || v->as_string() == nullptr) {
        return std::nullopt;
    }
    return core::parse_iso8601(*v->as_string());
}

std::string string_member(const JsonValue& object, std::string_view key) {
    const JsonValue* v = object.find(key);
    return v != nullptr && v->as_string() != nullptr ? *v->as_string() : std::string{};
}

std::optional<std::string> load_fault_windows(const JsonValue& truth, RunData& run) {
    const JsonValue* faults = truth.find("faults");
    if (faults == nullptr || faults->as_array() == nullptr) {
        return "outcome.json: ground_truth.faults is missing";
    }
    const core::WallTime run_end =
        run.ticks.empty() ? core::WallTime{} : run.ticks.back().at + std::chrono::seconds{1};
    for (const auto& f : *faults->as_array()) {
        auto applied = time_member(f, "applied_at");
        if (!applied) {
            continue;  // a step that was never applied has no window (as in Phase 6)
        }
        chaos::FaultWindow w;
        w.step_id = string_member(f, "step");
        w.kind = faults::fault_kind_from_string(string_member(f, "kind"))
                     .value_or(faults::FaultKind::kNetworkLatency);
        w.target = string_member(f, "target");
        w.applied_at = *applied;
        w.reverted_at = time_member(f, "reverted_at").value_or(run_end);
        run.faults.push_back(std::move(w));
    }
    return std::nullopt;
}

std::optional<std::string> load_episodes(const JsonValue& truth, RunData& run) {
    const JsonValue* episodes = truth.find("failure_episodes");
    if (episodes == nullptr || episodes->as_array() == nullptr) {
        return "outcome.json: ground_truth.failure_episodes is missing";
    }
    for (const auto& e : *episodes->as_array()) {
        auto onset = time_member(e, "onset");
        auto end = time_member(e, "end");
        if (!onset || !end) {
            return std::string{"outcome.json: episode without onset or end"};
        }
        chaos::FailureEpisode ep;
        ep.onset = *onset;
        ep.end = *end;
        run.episodes.push_back(std::move(ep));
    }
    return std::nullopt;
}

bool passed(const JsonValue& invariants, std::string_view name) {
    const JsonValue* inv = invariants.find(name);
    const JsonValue* p = inv != nullptr ? inv->find("passed") : nullptr;
    return p != nullptr && p->as_bool() != nullptr && *p->as_bool();
}

std::optional<std::string> load_actual_outcome(const JsonValue& root, OutcomeFacts& facts) {
    const JsonValue* actual = root.find("actual_outcome");
    const JsonValue* recovery = actual != nullptr ? actual->find("recovery") : nullptr;
    const JsonValue* invariants = actual != nullptr ? actual->find("invariants") : nullptr;
    if (recovery == nullptr || invariants == nullptr) {
        return std::string{"outcome.json: actual_outcome.recovery or invariants is missing"};
    }
    auto flag = [](const JsonValue& v, std::string_view key) {
        const JsonValue* b = v.find(key);
        return b != nullptr && b->as_bool() != nullptr && *b->as_bool();
    };
    facts.recovery_evaluated = flag(*recovery, "evaluated");
    facts.recovered = flag(*recovery, "recovered");
    facts.recovered_at = time_member(*recovery, "recovered_at");
    if (const JsonValue* s = recovery->find("recovery_seconds");
        s != nullptr && s->as_number() != nullptr) {
        facts.recovery_seconds = *s->as_number();
    }
    facts.no_acknowledged_write_lost = passed(*invariants, "no_acknowledged_write_lost");
    facts.replicas_converge = passed(*invariants, "replicas_converge");
    facts.single_primary = passed(*invariants, "single_primary");
    facts.all_faults_reverted = passed(*invariants, "all_faults_reverted");
    return std::nullopt;
}

std::optional<std::string> load_outcome(std::string_view text, RunData& run) {
    auto parsed = core::parse_json(text, kRunJsonLimits);
    if (std::holds_alternative<core::JsonError>(parsed)) {
        return std::string{"outcome.json is not valid JSON"};
    }
    const JsonValue* truth = std::get<JsonValue>(parsed).find("ground_truth");
    if (truth == nullptr) {
        return std::string{"outcome.json: ground_truth is missing"};
    }
    if (auto err = load_fault_windows(*truth, run)) {
        return err;
    }
    if (auto err = load_episodes(*truth, run)) {
        return err;
    }
    return load_actual_outcome(std::get<JsonValue>(parsed), run.outcome);
}

std::optional<detection::DetectionKind> detection_kind(std::string_view text) {
    using detection::DetectionKind;
    for (const DetectionKind k :
         {DetectionKind::kFired, DetectionKind::kEscalated, DetectionKind::kResolved}) {
        if (detection::to_string(k) == text) {
            return k;
        }
    }
    return std::nullopt;
}

std::optional<std::string> load_detections(std::string_view text, RunData& run) {
    std::size_t n = 0;
    for (const auto line : lines_of(text)) {
        ++n;
        if (line.empty()) {
            continue;
        }
        auto parsed = core::parse_json(line, kRunJsonLimits);
        if (std::holds_alternative<core::JsonError>(parsed)) {
            return "detections.jsonl: line " + std::to_string(n) + " is not valid JSON";
        }
        const auto& v = std::get<JsonValue>(parsed);
        auto kind = detection_kind(string_member(v, "kind"));
        auto at = time_member(v, "at");
        if (!kind || !at) {
            return "detections.jsonl: line " + std::to_string(n) + " lacks kind or at";
        }
        detection::Detection d;
        d.kind = *kind;
        d.rule_set_version = string_member(v, "rule_set");
        d.rule_id = string_member(v, "rule");
        d.node = string_member(v, "node");
        d.severity = string_member(v, "severity") == "critical" ? detection::Severity::kCritical
                                                                : detection::Severity::kWarning;
        d.at = *at;
        d.violation_since = time_member(v, "violation_since").value_or(*at);
        run.rule_detections.push_back(std::move(d));
    }
    return std::nullopt;
}

}  // namespace

std::vector<std::string> split_csv_line(std::string_view line) {
    std::vector<std::string> out(1);
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (quoted) {
            if (ch == '"' && i + 1 < line.size() && line[i + 1] == '"') {
                out.back().push_back('"');
                ++i;
            } else if (ch == '"') {
                quoted = false;
            } else {
                out.back().push_back(ch);
            }
        } else if (ch == '"') {
            quoted = true;
        } else if (ch == ',') {
            out.emplace_back();
        } else {
            out.back().push_back(ch);
        }
    }
    return out;
}

std::variant<std::vector<IndexEntry>, std::string> read_index(const fs::path& datasets_dir) {
    auto text = read_file(datasets_dir / "index.csv");
    if (!text) {
        return "cannot read " + (datasets_dir / "index.csv").string();
    }
    const auto lines = lines_of(*text);
    if (lines.empty()) {
        return std::string{"index.csv is empty"};
    }
    auto cols = columns(Header{lines[0]},
                        {"run_id", "scenario_id", "category", "run_index", "directory", "valid"});
    if (auto* err = std::get_if<std::string>(&cols)) {
        return "index.csv: " + *err;
    }
    const auto& c = std::get<Columns>(cols);
    std::vector<IndexEntry> out;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].empty()) {
            continue;
        }
        const auto row = split_csv_line(lines[i]);
        if (row.size() <= *std::ranges::max_element(c.idx)) {
            return "index.csv: short row " + std::to_string(i);
        }
        auto run_index = parse_uint<std::uint32_t>(c.get(row, 3));
        if (!run_index) {
            return "index.csv: bad run_index on row " + std::to_string(i);
        }
        out.push_back({c.get(row, 0), c.get(row, 1), c.get(row, 2), *run_index, c.get(row, 4),
                       c.get(row, 5) == "1"});
    }
    return out;
}

std::variant<RunData, std::string> load_run(const fs::path& datasets_dir, const IndexEntry& entry) {
    const fs::path dir = datasets_dir / entry.directory;
    RunData run;
    run.entry = entry;
    auto scenario_text = read_file(dir / "scenario.json");
    if (!scenario_text) {
        return entry.run_id + ": cannot read scenario.json";
    }
    auto spec = chaos::scenario_from_json(*scenario_text);
    if (auto* err = std::get_if<std::string>(&spec)) {
        return entry.run_id + ": scenario.json: " + *err;
    }
    run.spec = std::move(std::get<chaos::ScenarioSpec>(spec));
    const auto& topology = run.spec.topology;
    run.nodes.push_back(topology.primary);
    run.nodes.insert(run.nodes.end(), topology.replicas.begin(), topology.replicas.end());

    using Loader = std::optional<std::string> (*)(std::string_view, RunData&);
    const std::array<std::pair<const char*, Loader>, 4> steps{{
        {"labels.csv", load_labels},
        {"oracle.csv", load_oracle},
        {"outcome.json", load_outcome},
        {"detections.jsonl", load_detections},
    }};
    for (const auto& [file, loader] : steps) {
        auto text = read_file(dir / file);
        if (!text) {
            return entry.run_id + ": cannot read " + file;
        }
        if (auto err = loader(*text, run)) {
            return entry.run_id + ": " + *err;
        }
    }
    return run;
}

}  // namespace faulttwin::eval
