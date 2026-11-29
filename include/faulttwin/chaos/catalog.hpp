#pragma once

#include <cstddef>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "faulttwin/chaos/scenario.hpp"

namespace faulttwin::chaos {

struct CatalogEntry {
    std::filesystem::path file;
    ScenarioSpec spec;
};

struct CatalogError {
    std::filesystem::path file;
    std::string message;
};

/// The scenarios found under some paths (files, or directories whose *.json files are read in
/// name order), with what is wrong with the ones that are not valid.
struct Catalog {
    std::vector<CatalogEntry> entries;
    std::vector<CatalogError> errors;
    std::size_t distinct_configurations{0};
    std::set<faults::FaultKind> kinds;
    std::set<std::string> categories;
    std::size_t multi_fault_scenarios{0};
};

/// Loads and validates scenario files. Besides each file's own validation, a file's name must be
/// "<id>.json" and ids must be unique, so a run directory always names its scenario file.
[[nodiscard]] Catalog load_catalog(const std::vector<std::filesystem::path>& paths);

/// Human-readable summary: counts, distinct configurations, fault kinds, and every error.
[[nodiscard]] std::string catalog_report(const Catalog& catalog);

}  // namespace faulttwin::chaos
