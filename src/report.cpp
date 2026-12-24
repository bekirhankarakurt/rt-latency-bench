#include "rtlb/report.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <string>

namespace rtlb {
namespace {

std::string fixed(double value, int digits) {
    std::array<char, 48> buffer{};
    static_cast<void>(std::snprintf(buffer.data(), buffer.size(), "%.*f", digits, value));
    return buffer.data();
}

std::string us1(double ns) { return fixed(ns / 1000.0, 1); }
std::string us3(double ns) { return fixed(ns / 1000.0, 3); }

std::string describe_policy(Policy policy, int priority) {
    return policy == Policy::Other ? std::string("other")
                                   : std::string(to_string(policy)) + "/" + std::to_string(priority);
}

std::string load_text(const std::vector<LoadKind>& loads) {
    if (loads.empty()) return "none";
    std::string text;
    for (const LoadKind kind : loads) {
        text += (text.empty() ? "" : ",") + std::string(to_string(kind));
    }
    return text;
}

std::string json_escape(const std::string& text) {
    std::string out;
    for (const char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    std::array<char, 8> escape{};
                    static_cast<void>(std::snprintf(escape.data(), escape.size(), "\\u%04x",
                                                    static_cast<unsigned>(c)));
                    out += escape.data();
                } else {
                    out += c;
                }
        }
    }
    return out;
}

struct Row {
    std::string thread, cpu, policy;
    std::string policy_name;
    int priority;
    Summary stats;
    std::uint64_t overruns;
};

std::vector<Row> rows_of(const Report& report) {
    std::vector<Row> rows;
    rows.reserve(report.threads.size() + 1);
    for (const ThreadResult& t : report.threads) {
        rows.push_back({std::to_string(t.id), t.cpu < 0 ? "-1" : std::to_string(t.cpu),
                        describe_policy(t.policy, t.priority), to_string(t.policy), t.priority,
                        summarize(t.hist), t.overruns});
    }
    const ThreadResult& first = report.threads.front();
    rows.push_back({"all", "-1", describe_policy(first.policy, first.priority),
                    to_string(first.policy), first.priority, summarize(merged_histogram(report)), total_overruns(report)});
    return rows;
}

void json_stats(std::ostream& out, const Summary& s, std::uint64_t overruns) {
    out << "\"samples\": " << s.samples << ", \"min_us\": " << us3(static_cast<double>(s.min_ns))
        << ", \"avg_us\": " << us3(s.avg_ns) << ", \"max_us\": " << us3(static_cast<double>(s.max_ns))
        << ", \"p50_us\": " << us3(static_cast<double>(s.p50_ns))
        << ", \"p99_us\": " << us3(static_cast<double>(s.p99_ns))
        << ", \"p999_us\": " << us3(static_cast<double>(s.p999_ns)) << ", \"overruns\": " << overruns;
}

/// Only non-empty bins are written, so the size follows the data and not the histogram range.
void json_histogram(std::ostream& out, const Histogram& histogram) {
    out << R"("histogram": {"bucket_us": )" << histogram.bucket_ns() / 1000 << R"(, "overflow": )"
        << histogram.overflow() << R"(, "bins": [)";
    bool first = true;
    for (std::size_t i = 0; i < histogram.bins().size(); ++i) {
        if (histogram.bins()[i] == 0) continue;
        out << (first ? "" : ", ") << '['
            << us3(static_cast<double>(i) * static_cast<double>(histogram.bucket_ns())) << ", "
            << histogram.bins()[i] << ']';
        first = false;
    }
    out << "]}";
}

struct Totals {
    Summary stats;
    std::uint64_t overruns = 0;
};

enum class Change : std::uint8_t { Hide, Show };

std::string percent_change(double from, double to) {
    if (from <= 0.0) return "-";
    const std::string text = fixed((to - from) / from * 100.0, 1);
    return (text == "-0.0" ? std::string("0.0") : text) + "%";
}

void print_metrics(std::ostream& out, const Totals& a, const Totals& b, Change change) {
    out << std::left << std::setw(10) << "metric" << std::right << std::setw(12) << "A (us)"
        << std::setw(12) << "B (us)" << std::setw(12) << "B - A" << std::setw(10) << "B / A";
    if (change == Change::Show) out << std::setw(11) << "change";
    out << "\n";

    const auto line = [&out, change](const char* name, double va, double vb) {
        out << std::left << std::setw(10) << name << std::right << std::setw(12) << us1(va)
            << std::setw(12) << us1(vb) << std::setw(12) << us1(vb - va) << std::setw(10)
            << (va > 0.0 ? fixed(vb / va, 2) + "x" : std::string("-"));
        if (change == Change::Show) out << std::setw(11) << percent_change(va, vb);
        out << "\n";
    };
    const Summary& sa = a.stats;
    const Summary& sb = b.stats;
    line("min", static_cast<double>(sa.min_ns), static_cast<double>(sb.min_ns));
    line("avg", sa.avg_ns, sb.avg_ns);
    line("p50", static_cast<double>(sa.p50_ns), static_cast<double>(sb.p50_ns));
    line("p99", static_cast<double>(sa.p99_ns), static_cast<double>(sb.p99_ns));
    line("p99.9", static_cast<double>(sa.p999_ns), static_cast<double>(sb.p999_ns));
    line("max", static_cast<double>(sa.max_ns), static_cast<double>(sb.max_ns));
    out << std::left << std::setw(10) << "overruns" << std::right << std::setw(12) << a.overruns
        << std::setw(12) << b.overruns << "\n";
}

void print_exported_side(std::ostream& out, const char* name, const ExportedRun& run) {
    out << name << " = " << describe_policy(run.policy, run.priority) << " | threads=" << run.threads
        << " | interval=" << run.interval_us << " us | duration=" << fixed(run.duration_s, 1)
        << " s | load=" << load_text(run.loads) << " | samples=" << run.total.samples << "\n";
}

}  // namespace

void print_report(std::ostream& out, const Report& report) {
    const Config& c = report.config;
    out << "rt-latency-bench " << RTLB_VERSION << " | mode=" << to_string(report.mode)
        << " | policy=" << describe_policy(c.policy, c.priority) << " | interval=" << c.interval_us
        << " us | duration=" << fixed(c.duration_s, 1) << " s | load=" << load_text(c.loads) << "\n\n";

    static constexpr int kWidths[] = {6, 4, 9, 9, 9, 9, 9, 9, 9, 9};
    const char* const heads[] = {"thread", "cpu", "policy", "samples", "min_us", "avg_us",
                                 "max_us", "p50_us", "p99_us", "p99.9_us"};
    const auto cell = [&out](int index, const std::string& text) {
        out << (index == 2 ? std::left : std::right) << std::setw(kWidths[index]) << text << "  ";
    };
    for (int i = 0; i < 10; ++i) cell(i, heads[i]);
    out << std::right << std::setw(8) << "overruns" << "\n";
    for (const Row& row : rows_of(report)) {
        const Summary& s = row.stats;
        cell(0, row.thread);
        cell(1, row.cpu == "-1" ? "-" : row.cpu);
        cell(2, row.policy);
        cell(3, std::to_string(s.samples));
        cell(4, us1(static_cast<double>(s.min_ns)));
        cell(5, us1(s.avg_ns));
        cell(6, us1(static_cast<double>(s.max_ns)));
        cell(7, us1(static_cast<double>(s.p50_ns)));
        cell(8, us1(static_cast<double>(s.p99_ns)));
        cell(9, us1(static_cast<double>(s.p999_ns)));
        out << std::right << std::setw(8) << row.overruns << "\n";
    }
    for (const std::string& warning : report.warnings) {
        out << "warning: " << warning << "\n";
    }
}

void print_histogram(std::ostream& out, const Report& report) {
    constexpr std::array<double, 13> kEdgesUs{1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000};
    constexpr int kBarWidth = 40;
    const Histogram total = merged_histogram(report);
    std::array<std::uint64_t, kEdgesUs.size() + 1> rows{};
    const auto row_of = [&kEdgesUs](double low_us) {
        return static_cast<std::size_t>(std::upper_bound(kEdgesUs.begin(), kEdgesUs.end(), low_us) -
                                        kEdgesUs.begin());
    };
    for (std::size_t i = 0; i < total.bins().size(); ++i) {
        const double low_us = static_cast<double>(i) * static_cast<double>(total.bucket_ns()) / 1000.0;
        rows[row_of(low_us)] += total.bins()[i];
    }
    rows.back() += total.overflow();

    std::size_t first = rows.size();
    std::size_t last = 0;
    std::uint64_t peak = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i] > 0) {
            first = std::min(first, i);
            last = i;
            peak = std::max(peak, rows[i]);
        }
    }
    out << "\nlatency histogram (bar length is log-scaled)\n";
    if (peak == 0) {
        out << "  no samples\n";
        return;
    }
    for (std::size_t i = first; i <= last; ++i) {
        const auto edge = [&kEdgesUs](std::size_t index) {
            return std::to_string(static_cast<int>(kEdgesUs[index]));
        };
        std::string label;
        if (i == 0) {
            label = "0 - " + edge(0);
        } else if (i == kEdgesUs.size()) {
            label = ">= " + edge(i - 1);
        } else {
            label = edge(i - 1) + " - " + edge(i);
        }
        const double scale = std::log10(1.0 + static_cast<double>(rows[i])) /
                             std::log10(1.0 + static_cast<double>(peak));
        const auto length = rows[i] == 0 ? 0 : std::max(1, static_cast<int>(std::lround(scale * kBarWidth)));
        out << "  " << std::left << std::setw(14) << label << " us " << std::right << std::setw(10)
            << rows[i] << "  " << std::string(static_cast<std::size_t>(length), '#') << "\n";
    }
}

void print_comparison(std::ostream& out, const Report& a, const Report& b) {
    const Config& c = a.config;
    const ThreadResult& ta = a.threads.front();
    const ThreadResult& tb = b.threads.front();
    out << "rt-latency-bench " << RTLB_VERSION << " compare | mode=" << to_string(a.mode)
        << " | threads=" << c.threads << " | interval=" << c.interval_us
        << " us | load=" << load_text(c.loads) << "\n";
    out << "A = " << describe_policy(ta.policy, ta.priority) << "   B = "
        << describe_policy(tb.policy, tb.priority) << "\n\n";
    print_metrics(out, {summarize(merged_histogram(a)), total_overruns(a)},
                  {summarize(merged_histogram(b)), total_overruns(b)}, Change::Hide);
    for (const Report* report : {&a, &b}) {
        for (const std::string& warning : report->warnings) out << "warning: " << warning << "\n";
    }
}

void print_comparison(std::ostream& out, const ExportedRun& a, const ExportedRun& b) {
    out << "rt-latency-bench " << RTLB_VERSION << " compare | exported runs | mode="
        << to_string(a.mode) << "\n";
    print_exported_side(out, "A", a);
    print_exported_side(out, "B", b);
    out << "\n";
    print_metrics(out, {a.total, a.overruns}, {b.total, b.overruns}, Change::Show);

    const std::vector<std::string> differences = differing_settings(a, b);
    if (!differences.empty()) {
        out << "note: the runs also differ in";
        const char* separator = " ";
        for (const std::string& name : differences) {
            out << separator << name;
            separator = ", ";
        }
        out << "\n";
    }
    for (const std::string& warning : a.warnings) out << "warning (A): " << warning << "\n";
    for (const std::string& warning : b.warnings) out << "warning (B): " << warning << "\n";
}

void write_csv(std::ostream& out, const Report& report) {
    out << "thread,cpu,policy,samples,min_us,avg_us,max_us,p50_us,p99_us,p999_us,overruns\n";
    for (const Row& row : rows_of(report)) {
        const Summary& s = row.stats;
        out << row.thread << ',' << row.cpu << ',' << row.policy << ',' << s.samples << ','
            << us3(static_cast<double>(s.min_ns)) << ',' << us3(s.avg_ns) << ','
            << us3(static_cast<double>(s.max_ns)) << ',' << us3(static_cast<double>(s.p50_ns)) << ','
            << us3(static_cast<double>(s.p99_ns)) << ',' << us3(static_cast<double>(s.p999_ns)) << ','
            << row.overruns << '\n';
    }
}

void write_json(std::ostream& out, const Report& report) {
    const Config& c = report.config;
    out << "{\n"
        << R"(  "tool": "rt-latency-bench",)" << "\n"
        << R"(  "version": ")" << RTLB_VERSION << R"(",)" << "\n"
        << R"(  "mode": ")" << to_string(report.mode) << R"(",)" << "\n"
        << R"(  "config": {"threads": )" << c.threads << R"(, "interval_us": )" << c.interval_us
        << R"(, "duration_s": )" << fixed(c.duration_s, 3) << R"(, "policy": ")" << to_string(c.policy)
        << R"(", "priority": )" << c.priority << R"(, "mlock": )" << (c.mlock ? "true" : "false")
        << R"(, "loads": [)";
    for (std::size_t i = 0; i < c.loads.size(); ++i) {
        out << (i != 0 ? ", " : "") << '"' << to_string(c.loads[i]) << '"';
    }
    out << R"(], "bucket_us": )" << c.bucket_us << R"(, "max_us": )" << c.max_us << R"(, "seed": )"
        << c.seed << "},\n"
        << R"(  "warnings": [)";
    for (std::size_t i = 0; i < report.warnings.size(); ++i) {
        out << (i != 0 ? ", " : "") << '"' << json_escape(report.warnings[i]) << '"';
    }
    out << "],\n  \"threads\": [\n";
    const std::vector<Row> rows = rows_of(report);
    for (std::size_t i = 0; i + 1 < rows.size(); ++i) {
        out << R"(    {"id": )" << rows[i].thread << R"(, "cpu": )" << rows[i].cpu << R"(, "policy": ")"
            << rows[i].policy_name << R"(", "priority": )" << rows[i].priority << ", ";
        json_stats(out, rows[i].stats, rows[i].overruns);
        out << ", ";
        json_histogram(out, report.threads[i].hist);
        out << (i + 2 < rows.size() ? "},\n" : "}\n");
    }
    out << "  ],\n"
        << R"(  "total": {)";
    json_stats(out, rows.back().stats, rows.back().overruns);
    out << "},\n  ";
    json_histogram(out, merged_histogram(report));
    out << "\n}\n";
}

}  // namespace rtlb
