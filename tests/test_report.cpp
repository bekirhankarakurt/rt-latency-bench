#include <algorithm>
#include <cstdint>
#include <sstream>
#include <string>

#include "rtlb/report.hpp"
#include "test.hpp"

using namespace rtlb;

namespace {
Report simulated(Policy policy, unsigned threads = 2) {
    Config c;
    c.simulate = true;
    c.policy = policy;
    c.threads = threads;
    c.duration_s = 2.0;
    c.loads = {LoadKind::Cpu};
    return run(c);
}
std::size_t count(const std::string& text, char c) {
    return static_cast<std::size_t>(std::count(text.begin(), text.end(), c));
}
}  // namespace

TEST(table_lists_threads_aggregate_and_mode) {
    std::ostringstream out;
    print_report(out, simulated(Policy::Fifo));
    const std::string text = out.str();
    CHECK(text.find("mode=simulate") != std::string::npos);
    CHECK(text.find("p99.9_us") != std::string::npos);
    CHECK(text.find("all") != std::string::npos);
    CHECK(text.find("fifo/80") != std::string::npos);
}

TEST(table_shows_warnings) {
    Report r = simulated(Policy::Fifo, 1);
    r.warnings.push_back("memory not locked: test");
    std::ostringstream out;
    print_report(out, r);
    CHECK(out.str().find("warning: memory not locked: test") != std::string::npos);
}

TEST(csv_has_header_thread_rows_and_total) {
    std::ostringstream out;
    write_csv(out, simulated(Policy::Rr, 3));
    const std::string text = out.str();
    CHECK_EQ(count(text, '\n'), 5u);
    CHECK(text.rfind("thread,cpu,policy,samples,min_us", 0) == 0);
    CHECK(text.find("\nall,-1,rr/80,6000,") != std::string::npos);
}

TEST(json_is_balanced_and_complete) {
    Report r = simulated(Policy::Fifo);
    r.warnings.push_back("quote \" and \\ slash");
    std::ostringstream out;
    write_json(out, r);
    const std::string text = out.str();
    CHECK_EQ(count(text, '{'), count(text, '}'));
    CHECK_EQ(count(text, '['), count(text, ']'));
    CHECK(text.find("\"mode\": \"simulate\"") != std::string::npos);
    CHECK(text.find("\"p999_us\"") != std::string::npos);
    CHECK(text.find("\"policy\": \"fifo\", \"priority\": 80") != std::string::npos);
    CHECK(text.find("\"bins\": [[") != std::string::npos);
    CHECK(text.find("quote \\\" and \\\\ slash") != std::string::npos);
}

TEST(json_has_a_histogram_per_thread_and_a_merged_one) {
    Report r;
    r.config.threads = 3;
    r.config.bucket_us = 2;
    r.config.max_us = 10;
    for (unsigned id = 0; id < 3; ++id) r.threads.emplace_back(id, Histogram(2000, 10000));
    for (const std::int64_t ns : {1000, 3000, 3500}) r.threads[0].hist.record(ns);
    for (const std::int64_t ns : {2000, 9999, 10000}) r.threads[1].hist.record(ns);
    std::ostringstream out;
    write_json(out, r);
    const std::string text = out.str();
    const auto has = [&text](const char* part) { return text.find(part) != std::string::npos; };
    // Bin edges, the first overflowing value and a thread that recorded nothing.
    CHECK(has(R"("overruns": 0, "histogram": {"bucket_us": 2, "overflow": 0, "bins": [[0.000, 1], [2.000, 2]]}},)"
              "\n    {\"id\": 1,"));
    CHECK(has(R"("overruns": 0, "histogram": {"bucket_us": 2, "overflow": 1, "bins": [[2.000, 1], [8.000, 1]]}},)"
              "\n    {\"id\": 2,"));
    CHECK(has(R"("overruns": 0, "histogram": {"bucket_us": 2, "overflow": 0, "bins": []}})"
              "\n  ],"));
    CHECK(has("\n  \"histogram\": {\"bucket_us\": 2, \"overflow\": 1, "
              "\"bins\": [[0.000, 1], [2.000, 3], [8.000, 1]]}\n}\n"));
    CHECK_EQ(parse_export(text).threads, 3u);
}

TEST(ascii_histogram_draws_bars) {
    std::ostringstream out;
    print_histogram(out, simulated(Policy::Other));
    CHECK(out.str().find('#') != std::string::npos);
    CHECK(out.str().find(" us ") != std::string::npos);
}

TEST(comparison_shows_every_metric) {
    std::ostringstream out;
    print_comparison(out, simulated(Policy::Fifo), simulated(Policy::Other));
    const std::string text = out.str();
    for (const char* metric : {"min", "avg", "p50", "p99 ", "p99.9", "max", "overruns"}) {
        CHECK(text.find(metric) != std::string::npos);
    }
    CHECK(text.find("A = fifo/80") != std::string::npos);
    CHECK(text.find("B = other") != std::string::npos);
}

TEST(exported_comparison_shows_absolute_and_relative_change) {
    ExportedRun a;
    a.threads = 1;
    a.interval_us = 1000;
    a.policy = Policy::Fifo;
    a.priority = 80;
    a.total = {100, 0, 20000.0, 80000, 10000, 40000, 50000};
    ExportedRun b = a;
    b.policy = Policy::Other;
    b.interval_us = 500;
    b.total = {100, 5000, 30000.0, 60000, 10000, 40000, 100000};
    b.warnings = {"memory not locked: test"};
    std::ostringstream out;
    print_comparison(out, a, b);
    const std::string text = out.str();
    const auto has = [&text](const char* part) { return text.find(part) != std::string::npos; };
    CHECK(has("A = fifo/80"));
    CHECK(has("B = other"));
    CHECK(has("min                0.0         5.0         5.0         -          -\n"));
    CHECK(has("avg               20.0        30.0        10.0     1.50x      50.0%\n"));
    CHECK(has("p99               40.0        40.0         0.0     1.00x       0.0%\n"));
    CHECK(has("p99.9             50.0       100.0        50.0     2.00x     100.0%\n"));
    CHECK(has("max               80.0        60.0       -20.0     0.75x     -25.0%\n"));
    CHECK(has("note: the runs also differ in interval\n"));
    CHECK(has("warning (B): memory not locked: test"));
}

RTLB_TEST_MAIN()
