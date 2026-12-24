#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "rtlb/config.hpp"

namespace rtlb {

enum class Command : std::uint8_t { Run, Compare, CompareFiles, Help, Version };

struct ParseResult {
    Command command = Command::Run;
    Config config;
    std::vector<std::string> files;  ///< the two JSON exports of Command::CompareFiles
    std::string error;  ///< non-empty when the arguments are invalid
};

/// `args` excludes the program name. A leading `run` or `compare` selects the command;
/// `compare` followed by file names instead of options compares two JSON exports.
[[nodiscard]] ParseResult parse_args(const std::vector<std::string>& args);
[[nodiscard]] std::string usage();

}  // namespace rtlb
