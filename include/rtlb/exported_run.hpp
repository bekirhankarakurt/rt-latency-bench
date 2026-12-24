#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "rtlb/config.hpp"
#include "rtlb/histogram.hpp"

namespace rtlb {

/// The parts of a `--json` export needed to compare two runs offline.
struct ExportedRun {
    Mode mode = Mode::Live;
    std::int64_t interval_us = 0;
    double duration_s = 0.0;
    std::vector<LoadKind> loads;
    std::int64_t bucket_us = 0;
    std::size_t threads = 0;
    Policy policy = Policy::Other;  ///< effective policy of the first thread
    int priority = 0;               ///< effective priority of the first thread
    Summary total;
    std::uint64_t overruns = 0;
    std::vector<std::string> warnings;
};

/// Parses the text written by write_json(). Throws std::runtime_error when it is not
/// valid JSON, not an export of a compatible version, inconsistent, or has no samples.
[[nodiscard]] ExportedRun parse_export(std::string_view text);
/// Same as parse_export() for a file; error messages are prefixed with the path.
[[nodiscard]] ExportedRun load_export_file(const std::string& path);

/// Throws std::runtime_error when the runs come from different modes, because
/// simulated or replayed latencies say nothing about live ones.
void require_comparable(const ExportedRun& a, const ExportedRun& b);
/// Names of the settings, other than the policy, that differ between the runs.
[[nodiscard]] std::vector<std::string> differing_settings(const ExportedRun& a,
                                                          const ExportedRun& b);

}  // namespace rtlb
