#include "rtlb/exported_run.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "rtlb/report.hpp"
#include "test.hpp"

using namespace rtlb;

namespace {

Report simulated() {
    Config c;
    c.simulate = true;
    c.policy = Policy::Rr;
    c.priority = 42;
    c.threads = 3;
    c.interval_us = 500;
    c.duration_s = 1.5;
    c.loads = {LoadKind::Cpu, LoadKind::Io};
    c.bucket_us = 2;
    return run(c);
}

std::string exported(const Report& report) {
    std::ostringstream out;
    write_json(out, report);
    return out.str();
}

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    const std::size_t at = text.find(from);
    CHECK(at != std::string::npos);
    return at == std::string::npos ? text : text.replace(at, from.size(), to);
}

/// Returns the error message, or an empty string when the text is accepted.
std::string error_of(const std::string& text) {
    try {
        static_cast<void>(parse_export(text));
    } catch (const std::runtime_error& error) {
        return error.what();
    }
    return {};
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

/// A hand-written export with easily replaceable values.
const std::string kMinimal =
    std::string(R"({"tool": "rt-latency-bench", "version": ")") + RTLB_VERSION + R"(", "mode": "live",
"config": {"interval_us": 1000, "duration_s": 5.000, "loads": [], "bucket_us": 1},
"warnings": [],
"threads": [{"policy": "fifo", "priority": 80}],
"total": {"samples": 10, "min_us": 1.000, "avg_us": 2.500, "max_us": 9.000,
"p50_us": 2.000, "p99_us": 8.000, "p999_us": 9.000, "overruns": 1}})";

}  // namespace

TEST(export_round_trips) {
    Report report = simulated();
    report.warnings = {"quote \" and \\ slash", "tab\tnewline\nbell\x07"};
    const ExportedRun run = parse_export(exported(report));
    const Summary expected = summarize(merged_histogram(report));

    CHECK(run.mode == Mode::Simulate);
    CHECK_EQ(run.interval_us, 500);
    CHECK_NEAR(run.duration_s, 1.5, 1e-9);
    CHECK(run.loads == report.config.loads);
    CHECK_EQ(run.bucket_us, 2);
    CHECK_EQ(run.threads, 3u);
    CHECK(run.policy == Policy::Rr);
    CHECK_EQ(run.priority, 42);
    CHECK(run.warnings == report.warnings);
    CHECK_EQ(run.overruns, total_overruns(report));
    CHECK_EQ(run.total.samples, expected.samples);
    CHECK_EQ(run.total.min_ns, expected.min_ns);
    CHECK_NEAR(run.total.avg_ns, expected.avg_ns, 0.51);
    CHECK_EQ(run.total.max_ns, expected.max_ns);
    CHECK_EQ(run.total.p50_ns, expected.p50_ns);
    CHECK_EQ(run.total.p99_ns, expected.p99_ns);
    CHECK_EQ(run.total.p999_ns, expected.p999_ns);
}

TEST(minimal_export_is_accepted) {
    const ExportedRun run = parse_export(kMinimal);
    CHECK_EQ(run.total.p99_ns, 8000);
    CHECK_EQ(run.overruns, 1u);
    CHECK(run.loads.empty());
}

TEST(every_truncation_is_rejected) {
    for (std::size_t length = 0; length < kMinimal.size(); ++length) {
        CHECK(!error_of(kMinimal.substr(0, length)).empty());
    }
}

TEST(malformed_json_is_rejected) {
    CHECK(contains(error_of(""), "unexpected end of file"));
    CHECK(contains(error_of(kMinimal + "x"), "unexpected text after"));
    CHECK(contains(error_of(replaced(kMinimal, "\"warnings\": []", "\"warnings\" []")),
                   "line 3: expected ':'"));
    CHECK(contains(error_of(replaced(kMinimal, "[],\n", "[,],\n")), "invalid value"));
    CHECK(contains(error_of(replaced(kMinimal, "\"mode\"", "\"tool\"")), "duplicate key 'tool'"));
    CHECK(contains(error_of(replaced(kMinimal, "\"live\"", "\"li\nve\"")), "control character"));
    CHECK(contains(error_of(replaced(kMinimal, "\"live\"", "\"\\x\"")), "unsupported escape"));
    CHECK(contains(error_of(replaced(kMinimal, "\"live\"", "\"\\u00\"")), "unsupported escape"));
    CHECK(contains(error_of(std::string(1000, '[')), "too deep"));
    for (const char* const number : {"01", "1.", ".5", "+1", "1e", "0x10", "nan", "--1"}) {
        CHECK(contains(error_of(replaced(kMinimal, "2.500", number)), "invalid value"));
    }
}

TEST(foreign_and_incompatible_files_are_rejected) {
    CHECK(contains(error_of("[]"), "not an rt-latency-bench"));
    CHECK(contains(error_of("{}"), "not an rt-latency-bench"));
    CHECK(contains(error_of(R"({"tool": "cyclictest"})"), "not an rt-latency-bench"));
    CHECK(contains(error_of(replaced(kMinimal, RTLB_VERSION, "999.0.0")),
                   "incompatible export version '999.0.0'"));
}

TEST(invalid_fields_are_named) {
    CHECK(contains(error_of(replaced(kMinimal, "p99_us", "p98_us")), "missing field 'total.p99_us'"));
    CHECK(contains(error_of(replaced(kMinimal, "8.000", "\"8\"")), "'total.p99_us' has the wrong type"));
    CHECK(contains(error_of(replaced(kMinimal, "1.000", "-1.0")), "'total.min_us' is out of range"));
    CHECK(contains(error_of(replaced(kMinimal, "9.000", "1e300")), "'total.max_us' is out of range"));
    CHECK(contains(error_of(replaced(kMinimal, "1000", "0")), "'config.interval_us' must be"));
    CHECK(contains(error_of(replaced(kMinimal, "\"overruns\": 1", "\"overruns\": -1")),
                   "'total.overruns' must be"));
    CHECK(contains(error_of(replaced(kMinimal, "2.500", "20.0")), "inconsistent statistics"));
    CHECK(contains(error_of(replaced(kMinimal, "\"samples\": 10", "\"samples\": 0")), "no samples"));
    CHECK(contains(error_of(replaced(kMinimal, "\"live\"", "\"dream\"")), "unknown mode 'dream'"));
    CHECK(contains(error_of(replaced(kMinimal, "\"fifo\"", "\"edf\"")), "unknown policy 'edf'"));
    CHECK(contains(error_of(replaced(kMinimal, "\"loads\": []", "\"loads\": [\"gpu\"]")),
                   "unknown load 'gpu'"));
    CHECK(contains(error_of(replaced(kMinimal, "\"warnings\": []", "\"warnings\": [1]")),
                   "only strings"));
    CHECK(contains(error_of(replaced(kMinimal, R"([{"policy": "fifo", "priority": 80}])", "[]")),
                   "at least one thread"));
}

TEST(files_are_loaded_and_errors_name_the_path) {
    const std::string path = "rtlb_test_exported_run.json";
    std::ofstream(path) << exported(simulated());
    CHECK_EQ(load_export_file(path).threads, 3u);

    std::ofstream(path) << "{";
    std::string message;
    try {
        static_cast<void>(load_export_file(path));
    } catch (const std::runtime_error& error) {
        message = error.what();
    }
    CHECK(contains(message, path + ": line 1"));
    CHECK_EQ(std::remove(path.c_str()), 0);
    CHECK_THROWS(load_export_file(path));
    CHECK_THROWS(load_export_file("."));
}

TEST(only_runs_of_the_same_mode_are_comparable) {
    const ExportedRun live = parse_export(kMinimal);
    const ExportedRun other = parse_export(replaced(kMinimal, "\"live\"", "\"simulate\""));
    require_comparable(live, live);
    bool rejected = false;
    try {
        require_comparable(live, other);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    CHECK(rejected);
}

TEST(differing_settings_are_listed) {
    const ExportedRun a = parse_export(kMinimal);
    CHECK(differing_settings(a, a).empty());
    ExportedRun b = a;
    b.threads = 2;
    b.interval_us = 500;
    b.duration_s = 6.0;
    b.loads = {LoadKind::Io};
    b.bucket_us = 5;
    CHECK_EQ(differing_settings(a, b).size(), 5u);
}

RTLB_TEST_MAIN()
