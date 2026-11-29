// faulttwin-recovery (ADR-0025): incident timelines from the Phase 6 chaos datasets. For every
// run and every fault kind it reports time to detect, time to impact, impact duration, the
// part of the impact no alert covered, time to recover, write downtime, unserved writes and
// RTO / RPO compliance, all from recorded ground truth.
//
//   faulttwin-recovery <datasets-dir> <out-dir> [--grace-seconds S]
//
// Writes runs.csv, by-fault.csv, by-category.csv, summary.json and summary.md. Numbers are
// printed with millisecond precision so that the output is byte-identical across platforms.

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "faulttwin/core/json_writer.hpp"
#include "faulttwin/eval/dataset.hpp"
#include "faulttwin/eval/recovery.hpp"

namespace {

namespace fs = std::filesystem;
namespace ev = faulttwin::eval;
namespace core = faulttwin::core;

constexpr int kExitOk = 0;
constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;

constexpr std::string_view kUsage =
    "usage: faulttwin-recovery <datasets-dir> <out-dir> [--grace-seconds S]\n";

/// `v` rounded to `decimals` places (at most 3), without locale or printf: the text is the
/// same on every platform.
std::string fixed(double v, int decimals) {
    std::int64_t scale = 1000;
    if (decimals == 1) {
        scale = 10;
    } else if (decimals == 2) {
        scale = 100;
    }
    const std::int64_t scaled = std::llround(v * static_cast<double>(scale));
    const std::int64_t whole = std::llabs(scaled) / scale;
    std::string frac = std::to_string(std::llabs(scaled) % scale);
    frac.insert(0, static_cast<std::size_t>(decimals) - frac.size(), '0');
    return (scaled < 0 ? "-" : "") + std::to_string(whole) + "." + frac;
}

/// Fixed three decimals (milliseconds); empty for nullopt.
std::string ms(const std::optional<double>& v) {
    return v ? fixed(*v, 3) : std::string{};
}

/// JSON number with millisecond precision, or null.
std::string json_ms(const std::optional<double>& v) {
    return v ? ms(v) : std::string{"null"};
}

std::string pct_of(double part, double whole) {
    if (whole <= 0.0) {
        return "n/a";
    }
    return fixed(100.0 * part / whole, 1) + "%";
}

std::string pct(std::uint64_t part, std::uint64_t whole) {
    return pct_of(static_cast<double>(part), static_cast<double>(whole));
}

std::string flag(bool b) {
    return b ? "1" : "0";
}

bool write_file(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return static_cast<bool>(out);
}

std::variant<std::vector<ev::RunData>, std::string> load_runs(const fs::path& datasets) {
    auto index = ev::read_index(datasets);
    if (auto* err = std::get_if<std::string>(&index)) {
        return std::move(*err);
    }
    std::vector<ev::RunData> out;
    for (const auto& entry : std::get<std::vector<ev::IndexEntry>>(index)) {
        if (!entry.valid) {
            continue;
        }
        auto run = ev::load_run(datasets, entry);
        if (auto* err = std::get_if<std::string>(&run)) {
            return std::move(*err);
        }
        out.push_back(std::move(std::get<ev::RunData>(run)));
    }
    return out;
}

std::string runs_csv(const ev::Evaluation& e) {
    std::string csv =
        "run_id,scenario_id,category,fault_group,run_index,fault_s,impact,impact_s,"
        "time_to_impact_s,detected,time_to_detect_s,impact_detected,undetected_impact_s,"
        "write_downtime_s,recovered,time_to_recover_s,time_to_restore_s,rto_met,rpo_met,"
        "integrity_ok,offered,unserved,failed,worst_p99_ms\n";
    for (const auto& t : e.runs) {
        csv += t.run_id + "," + t.scenario_id + "," + t.category + "," + t.fault_group + "," +
               std::to_string(t.run_index) + "," + ms(t.fault_s) + "," + flag(t.impact) + "," +
               ms(t.impact_s) + "," + ms(t.time_to_impact_s) + "," + flag(t.detected) + "," +
               ms(t.time_to_detect_s) + "," + flag(t.impact_detected) + "," +
               ms(t.undetected_impact_s) + "," + ms(t.write_downtime_s) + "," + flag(t.recovered) +
               "," + ms(t.time_to_recover_s) + "," + ms(t.time_to_restore_s) + "," +
               flag(t.rto_met) + "," + flag(t.rpo_met) + "," + flag(t.integrity_ok) + "," +
               std::to_string(t.offered) + "," + std::to_string(t.unserved) + "," +
               std::to_string(t.failed) + "," + ms(t.worst_p99_ms) + "\n";
    }
    return csv;
}

std::string groups_csv(const std::map<std::string, ev::GroupStats>& groups,
                       std::string_view key_name) {
    std::string csv = std::string{key_name} +
                      ",runs,impact_runs,impact_detected_runs,detected_runs,median_ttd_s,"
                      "max_ttd_s,median_time_to_impact_s,impact_s,undetected_impact_s,"
                      "write_downtime_s,recovered_runs,median_ttr_s,max_ttr_s,"
                      "median_time_to_restore_s,rto_met_runs,rpo_met_runs,offered,unserved\n";
    for (const auto& [name, g] : groups) {
        csv += name + "," + std::to_string(g.runs) + "," + std::to_string(g.impact_runs) + "," +
               std::to_string(g.impact_detected_runs) + "," + std::to_string(g.detected_runs) +
               "," + ms(ev::median(g.time_to_detect_s)) + "," +
               ms(ev::maximum(g.time_to_detect_s)) + "," + ms(ev::median(g.time_to_impact_s)) +
               "," + ms(g.impact_s) + "," + ms(g.undetected_impact_s) + "," +
               ms(g.write_downtime_s) + "," + std::to_string(g.recovered_runs) + "," +
               ms(ev::median(g.time_to_recover_s)) + "," + ms(ev::maximum(g.time_to_recover_s)) +
               "," + ms(ev::median(g.time_to_restore_s)) + "," + std::to_string(g.rto_met_runs) +
               "," + std::to_string(g.rpo_met_runs) + "," + std::to_string(g.offered) + "," +
               std::to_string(g.unserved) + "\n";
    }
    return csv;
}

std::string group_json(const ev::GroupStats& g) {
    return core::JsonObjectBuilder{}
        .uinteger("runs", g.runs)
        .uinteger("impact_runs", g.impact_runs)
        .uinteger("impact_detected_runs", g.impact_detected_runs)
        .uinteger("detected_runs", g.detected_runs)
        .raw("mean_ttd_s", json_ms(ev::mean(g.time_to_detect_s)))
        .raw("median_ttd_s", json_ms(ev::median(g.time_to_detect_s)))
        .raw("median_time_to_impact_s", json_ms(ev::median(g.time_to_impact_s)))
        .raw("impact_s", json_ms(g.impact_s))
        .raw("undetected_impact_s", json_ms(g.undetected_impact_s))
        .raw("write_downtime_s", json_ms(g.write_downtime_s))
        .uinteger("recovered_runs", g.recovered_runs)
        .raw("mean_ttr_s", json_ms(ev::mean(g.time_to_recover_s)))
        .raw("median_ttr_s", json_ms(ev::median(g.time_to_recover_s)))
        .raw("max_ttr_s", json_ms(ev::maximum(g.time_to_recover_s)))
        .raw("median_time_to_restore_s", json_ms(ev::median(g.time_to_restore_s)))
        .uinteger("rto_met_runs", g.rto_met_runs)
        .uinteger("rpo_met_runs", g.rpo_met_runs)
        .uinteger("integrity_ok_runs", g.integrity_ok_runs)
        .uinteger("offered", g.offered)
        .uinteger("unserved", g.unserved)
        .done();
}

std::string summary_json(const ev::Evaluation& e, std::chrono::seconds grace) {
    core::JsonObjectBuilder faults;
    for (const auto& [name, g] : e.by_fault) {
        faults.raw(name, group_json(g));
    }
    core::JsonObjectBuilder cats;
    for (const auto& [name, g] : e.by_category) {
        cats.raw(name, group_json(g));
    }
    return core::JsonObjectBuilder{}
               .str("schema", "faulttwin.recovery-evaluation.v1")
               .str("detector", "faulttwin.rules.v1 (live alerts recorded in Phase 6)")
               .integer("grace_seconds", grace.count())
               .raw("total", group_json(e.total))
               .raw("by_fault", faults.done())
               .raw("by_category", cats.done())
               .done() +
           "\n";
}

std::string cell(const std::optional<double>& v) {
    return v ? fixed(*v, 1) : std::string{"-"};
}

std::string summary_md(const ev::Evaluation& e) {
    const auto& t = e.total;
    std::string md = "# Recovery evaluation (generated by faulttwin-recovery)\n\n";
    md += "Source: Phase 6 chaos datasets, " + std::to_string(t.runs) +
          " runs. Detection = the live Phase 4 rules. Times in seconds.\n\n";
    md += "| | value |\n|---|---|\n";
    md += "| runs with user impact | " + std::to_string(t.impact_runs) + " / " +
          std::to_string(t.runs) + " |\n";
    md += "| impact runs with an alert | " + std::to_string(t.impact_detected_runs) + " / " +
          std::to_string(t.impact_runs) + " |\n";
    md += "| user-impact seconds | " + cell(t.impact_s) + " |\n";
    md += "| user-impact seconds with no alert yet | " + cell(t.undetected_impact_s) + " (" +
          pct_of(t.undetected_impact_s, t.impact_s) + ") |\n";
    md += "| mean / median time to detect (detected runs) | " + cell(ev::mean(t.time_to_detect_s)) +
          " / " + cell(ev::median(t.time_to_detect_s)) + " |\n";
    md += "| mean / median / max time to recover after revert | " +
          cell(ev::mean(t.time_to_recover_s)) + " / " + cell(ev::median(t.time_to_recover_s)) +
          " / " + cell(ev::maximum(t.time_to_recover_s)) + " |\n";
    md += "| recovered within RTO (60 s) | " + std::to_string(t.rto_met_runs) + " / " +
          std::to_string(t.runs) + " |\n";
    md += "| RPO = 0 met (no acknowledged write lost) | " + std::to_string(t.rpo_met_runs) + " / " +
          std::to_string(t.runs) + " |\n";
    md += "| writes offered after the first fault / not served | " + std::to_string(t.offered) +
          " / " + std::to_string(t.unserved) + " (" + pct(t.unserved, t.offered) + ") |\n\n";
    md += "## By fault\n\n";
    md +=
        "| fault | runs | impact | alerted | median TTD | impact s | no-alert impact | "
        "median TTR | max TTR | write downtime s | unserved writes |\n";
    md += "|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (const auto& [name, g] : e.by_fault) {
        md += "| " + name + " | " + std::to_string(g.runs) + " | " + std::to_string(g.impact_runs) +
              " | " + std::to_string(g.impact_detected_runs) + " | " +
              cell(ev::median(g.time_to_detect_s)) + " | " + cell(g.impact_s) + " | " +
              pct_of(g.undetected_impact_s, g.impact_s) + " | " +
              cell(ev::median(g.time_to_recover_s)) + " | " +
              cell(ev::maximum(g.time_to_recover_s)) + " | " + cell(g.write_downtime_s) + " | " +
              std::to_string(g.unserved) + " |\n";
    }
    return md;
}

int run(const fs::path& datasets, const fs::path& out_dir, std::chrono::seconds grace) {
    auto loaded = load_runs(datasets);
    if (auto* err = std::get_if<std::string>(&loaded)) {
        std::cerr << "faulttwin-recovery: " << *err << "\n";
        return kExitFailure;
    }
    const auto e = ev::evaluate(std::get<std::vector<ev::RunData>>(loaded), grace);
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    const bool ok =
        write_file(out_dir / "runs.csv", runs_csv(e)) &&
        write_file(out_dir / "by-fault.csv", groups_csv(e.by_fault, "fault")) &&
        write_file(out_dir / "by-category.csv", groups_csv(e.by_category, "category")) &&
        write_file(out_dir / "summary.json", summary_json(e, grace)) &&
        write_file(out_dir / "summary.md", summary_md(e));
    if (!ok) {
        std::cerr << "faulttwin-recovery: cannot write to " << out_dir << "\n";
        return kExitFailure;
    }
    std::cout << summary_md(e);
    return kExitOk;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::vector<std::string_view> args(argv + 1, argv + argc);
        std::chrono::seconds grace{30};
        if (args.size() == 4 && args[2] == "--grace-seconds") {
            grace = std::chrono::seconds{std::stol(std::string{args[3]})};
        } else if (args.size() != 2) {
            std::cerr << kUsage;
            return kExitUsage;
        }
        return run(fs::path{args[0]}, fs::path{args[1]}, grace);
    } catch (const std::exception& e) {
        std::cerr << "faulttwin-recovery: " << e.what() << "\n";
        return kExitFailure;
    }
}
