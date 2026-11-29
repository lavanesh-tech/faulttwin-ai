#include "faulttwin/chaos/catalog.hpp"

#include <algorithm>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>

namespace faulttwin::chaos {
namespace {

constexpr std::uintmax_t kMaxScenarioBytes = 256UL * 1024UL;

void load_file(const std::filesystem::path& file, Catalog& catalog) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) {
        catalog.errors.push_back({file, "cannot read: " + ec.message()});
        return;
    }
    if (size > kMaxScenarioBytes) {
        catalog.errors.push_back({file, "file is larger than 256 KiB"});
        return;
    }
    const std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    if (!in && !in.eof()) {
        catalog.errors.push_back({file, "cannot read the file"});
        return;
    }
    auto parsed = scenario_from_json(text.str());
    if (auto* error = std::get_if<std::string>(&parsed)) {
        catalog.errors.push_back({file, *error});
        return;
    }
    auto& spec = std::get<ScenarioSpec>(parsed);
    if (file.filename().string() != spec.id + ".json") {
        catalog.errors.push_back({file, "file name must be " + spec.id + ".json"});
        return;
    }
    catalog.entries.push_back({file, std::move(spec)});
}

}  // namespace

Catalog load_catalog(const std::vector<std::filesystem::path>& paths) {
    Catalog catalog;
    for (const auto& path : paths) {
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec)) {
            std::vector<std::filesystem::path> files;
            for (const auto& entry : std::filesystem::directory_iterator(path, ec)) {
                if (entry.is_regular_file() && entry.path().extension() == ".json") {
                    files.push_back(entry.path());
                }
            }
            if (ec) {
                catalog.errors.push_back({path, "cannot list the directory: " + ec.message()});
            }
            std::ranges::sort(files);
            for (const auto& f : files) {
                load_file(f, catalog);
            }
        } else {
            load_file(path, catalog);
        }
    }
    std::map<std::string, std::filesystem::path> ids;
    std::set<std::string> configs;
    std::vector<CatalogEntry> unique;
    for (auto& e : catalog.entries) {
        if (const auto it = ids.find(e.spec.id); it != ids.end()) {
            catalog.errors.push_back({e.file, "duplicate scenario id " + e.spec.id + " (also " +
                                                  it->second.string() + ")"});
            continue;
        }
        ids.emplace(e.spec.id, e.file);
        configs.insert(configuration_hash(e.spec));
        catalog.categories.insert(e.spec.category);
        for (const auto& f : e.spec.faults) {
            catalog.kinds.insert(f.kind);
        }
        if (e.spec.faults.size() > 1) {
            ++catalog.multi_fault_scenarios;
        }
        unique.push_back(std::move(e));
    }
    catalog.entries = std::move(unique);
    catalog.distinct_configurations = configs.size();
    return catalog;
}

std::string catalog_report(const Catalog& catalog) {
    std::ostringstream out;
    out << "scenarios: " << catalog.entries.size() << " valid, " << catalog.errors.size()
        << " invalid\n";
    out << "distinct configurations: " << catalog.distinct_configurations << "\n";
    out << "multi-fault scenarios: " << catalog.multi_fault_scenarios << "\n";
    out << "categories:";
    for (const auto& c : catalog.categories) {
        out << ' ' << c;
    }
    out << "\nfault kinds covered (" << catalog.kinds.size() << "/" << faults::kFaultKindCount
        << "):";
    for (const auto k : faults::kAllFaultKinds) {
        out << ' ' << faults::to_string(k) << (catalog.kinds.contains(k) ? "" : "(missing)");
    }
    out << '\n';
    for (const auto& e : catalog.errors) {
        out << "error: " << e.file.string() << ": " << e.message << '\n';
    }
    return out.str();
}

}  // namespace faulttwin::chaos
