#include "rtlb/exported_run.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "rtlb/parse.hpp"

namespace rtlb {
namespace {

constexpr std::string_view kToolName = "rt-latency-bench";
constexpr int kMaxDepth = 16;
constexpr double kMaxTimeUs = 9.0e12;  // keeps nanoseconds within std::int64_t

enum class Kind : std::uint8_t { Object, Array, String, Number, Literal };

struct JsonValue {
    Kind kind = Kind::Literal;
    std::string text;               // decoded string, number or literal
    std::vector<std::string> keys;  // object member names, parallel to items
    std::vector<JsonValue> items;
};

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool is_scalar_char(char c) {
    return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '+' ||
           c == '-' || c == '.';
}

std::size_t skip_digits(std::string_view text, std::size_t& i) {
    const std::size_t start = i;
    while (i < text.size() && is_digit(text[i])) ++i;
    return i - start;
}

bool is_json_number(std::string_view text) {
    std::size_t i = !text.empty() && text[0] == '-' ? 1 : 0;
    const bool leading_zero = i < text.size() && text[i] == '0';
    const std::size_t integer_digits = skip_digits(text, i);
    if (integer_digits == 0 || (leading_zero && integer_digits > 1)) return false;
    if (i < text.size() && text[i] == '.') {
        ++i;
        if (skip_digits(text, i) == 0) return false;
    }
    if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
        ++i;
        if (i < text.size() && (text[i] == '+' || text[i] == '-')) ++i;
        if (skip_digits(text, i) == 0) return false;
    }
    return i == text.size();
}

/// Recursive-descent JSON reader that rejects duplicate keys and deep nesting.
class JsonReader {
public:
    explicit JsonReader(std::string_view text) : text_(text) {}

    [[nodiscard]] JsonValue read_document() {
        JsonValue value = read_value(0);
        skip_space();
        if (!at_end()) fail("unexpected text after the JSON document");
        return value;
    }

private:
    [[nodiscard]] bool at_end() const { return pos_ == text_.size(); }

    [[noreturn]] void fail(const std::string& message) const {
        const std::string_view consumed = text_.substr(0, pos_);
        const auto line = 1 + std::count(consumed.begin(), consumed.end(), '\n');
        throw std::runtime_error("line " + std::to_string(line) + ": " +
                                 (at_end() ? std::string("unexpected end of file") : message));
    }

    void skip_space() {
        pos_ = std::min(text_.find_first_not_of(" \t\r\n", pos_), text_.size());
    }

    [[nodiscard]] bool accept(char expected) {
        skip_space();
        if (at_end() || text_[pos_] != expected) return false;
        ++pos_;
        return true;
    }

    void expect(char expected) {
        if (!accept(expected)) fail(std::string("expected '") + expected + "'");
    }

    JsonValue read_value(int depth) {
        if (depth > kMaxDepth) fail("nesting is too deep");
        skip_space();
        if (at_end()) fail("expected a value");
        if (text_[pos_] == '{') return read_object(depth);
        if (text_[pos_] == '[') return read_array(depth);
        if (text_[pos_] == '"') {
            JsonValue value;
            value.kind = Kind::String;
            value.text = read_string();
            return value;
        }
        return read_scalar();
    }

    JsonValue read_object(int depth) {
        JsonValue object;
        object.kind = Kind::Object;
        expect('{');
        if (accept('}')) return object;
        while (true) {
            std::string key = read_string();
            if (std::find(object.keys.begin(), object.keys.end(), key) != object.keys.end()) {
                fail("duplicate key '" + key + "'");
            }
            expect(':');
            object.keys.push_back(std::move(key));
            object.items.push_back(read_value(depth + 1));
            if (accept('}')) return object;
            expect(',');
        }
    }

    JsonValue read_array(int depth) {
        JsonValue array;
        array.kind = Kind::Array;
        expect('[');
        if (accept(']')) return array;
        while (true) {
            array.items.push_back(read_value(depth + 1));
            if (accept(']')) return array;
            expect(',');
        }
    }

    JsonValue read_scalar() {
        std::size_t end = pos_;
        while (end < text_.size() && is_scalar_char(text_[end])) ++end;
        JsonValue value;
        value.text = std::string(text_.substr(pos_, end - pos_));
        if (is_json_number(value.text)) {
            value.kind = Kind::Number;
        } else if (value.text != "true" && value.text != "false" && value.text != "null") {
            fail("invalid value");
        }
        pos_ = end;
        return value;
    }

    std::string read_string() {
        expect('"');
        std::string out;
        while (true) {
            if (at_end()) fail("unterminated string");
            const char c = text_[pos_];
            if (static_cast<unsigned char>(c) < 0x20) fail("control character in string");
            ++pos_;
            if (c == '"') return out;
            out += c == '\\' ? read_escape() : c;
        }
    }

    char read_escape() {
        constexpr std::string_view kNames = "\"\\/bfnrt";
        constexpr std::string_view kValues = "\"\\/\b\f\n\r\t";
        if (at_end()) fail("unterminated string");
        const char name = text_[pos_];
        const std::size_t index = kNames.find(name);
        if (index != std::string_view::npos) {
            ++pos_;
            return kValues[index];
        }
        // The exporter only escapes ASCII control characters; other text is raw UTF-8.
        const std::string digits(text_.substr(pos_ + 1, 4));
        const char* const end = digits.data() + digits.size();
        unsigned code = 0;
        const auto result = std::from_chars(digits.data(), end, code, 16);
        if (name != 'u' || digits.size() != 4 || result.ec != std::errc{} || result.ptr != end ||
            code >= 0x80) {
            fail("unsupported escape sequence");
        }
        pos_ += 5;
        return static_cast<char>(code);
    }

    std::string_view text_;
    std::size_t pos_ = 0;
};

/// An object together with its path, so errors can name the offending field.
struct Section {
    const JsonValue* object;
    std::string path;
};

std::string path_of(const Section& section, const std::string& key) {
    return "'" + (section.path.empty() ? key : section.path + "." + key) + "'";
}

const JsonValue& field(const Section& section, const std::string& key, Kind kind) {
    const std::vector<std::string>& keys = section.object->keys;
    const auto found = std::find(keys.begin(), keys.end(), key);
    if (found == keys.end()) throw std::runtime_error("missing field " + path_of(section, key));
    const auto index = static_cast<std::size_t>(found - keys.begin());
    const JsonValue& value = section.object->items[index];
    if (value.kind != kind) {
        throw std::runtime_error("field " + path_of(section, key) + " has the wrong type");
    }
    return value;
}

template <class T>
T integer_field(const Section& section, const std::string& key, T minimum) {
    T value{};
    if (!parse_integer(field(section, key, Kind::Number).text, value) || value < minimum) {
        throw std::runtime_error("field " + path_of(section, key) + " must be an integer of at least " +
                                 std::to_string(minimum));
    }
    return value;
}

double real_field(const Section& section, const std::string& key) {
    double value = 0.0;
    if (!parse_double(field(section, key, Kind::Number).text, value) || value < 0.0 ||
        value > kMaxTimeUs) {
        throw std::runtime_error("field " + path_of(section, key) + " is out of range");
    }
    return value;
}

/// Finds the enumerator whose to_string() name equals `name`.
template <class Enum, std::size_t N>
Enum enumerator(const std::array<Enum, N>& all, const std::string& name, const std::string& what) {
    const auto* const found =
        std::find_if(all.begin(), all.end(), [&name](Enum item) { return name == to_string(item); });
    if (found == all.end()) throw std::runtime_error("unknown " + what + " '" + name + "'");
    return *found;
}

std::string major_of(const std::string& version) { return version.substr(0, version.find('.')); }

void check_producer(const Section& root) {
    const std::vector<std::string>& keys = root.object->keys;
    if (root.object->kind != Kind::Object ||
        std::find(keys.begin(), keys.end(), "tool") == keys.end() ||
        field(root, "tool", Kind::String).text != kToolName) {
        throw std::runtime_error("not an rt-latency-bench JSON export");
    }
    const std::string& version = field(root, "version", Kind::String).text;
    if (major_of(version) != major_of(RTLB_VERSION)) {
        throw std::runtime_error("incompatible export version '" + version + "' (this is " +
                                 RTLB_VERSION + ")");
    }
}

Summary read_summary(const Section& total) {
    const double min_us = real_field(total, "min_us");
    const double avg_us = real_field(total, "avg_us");
    const double max_us = real_field(total, "max_us");
    const double p50_us = real_field(total, "p50_us");
    const double p99_us = real_field(total, "p99_us");
    const double p999_us = real_field(total, "p999_us");
    if (min_us > avg_us || avg_us > max_us || p50_us > p99_us || p99_us > p999_us ||
        p999_us > max_us) {
        throw std::runtime_error("inconsistent statistics in 'total'");
    }
    const auto to_ns = [](double us) { return static_cast<std::int64_t>(std::llround(us * 1000.0)); };
    Summary summary;
    summary.samples = integer_field<std::uint64_t>(total, "samples", 0);
    summary.min_ns = to_ns(min_us);
    summary.avg_ns = avg_us * 1000.0;
    summary.max_ns = to_ns(max_us);
    summary.p50_ns = to_ns(p50_us);
    summary.p99_ns = to_ns(p99_us);
    summary.p999_ns = to_ns(p999_us);
    if (summary.samples == 0) throw std::runtime_error("the export contains no samples");
    return summary;
}

const std::string& string_item(const JsonValue& item, const std::string& array_name) {
    if (item.kind != Kind::String) {
        throw std::runtime_error("'" + array_name + "' must contain only strings");
    }
    return item.text;
}

}  // namespace

ExportedRun parse_export(std::string_view text) {
    constexpr std::array<Mode, 3> kModes{Mode::Live, Mode::Simulate, Mode::Replay};
    constexpr std::array<Policy, 3> kPolicies{Policy::Fifo, Policy::Rr, Policy::Other};
    constexpr std::array<LoadKind, 3> kLoads{LoadKind::Cpu, LoadKind::Memory, LoadKind::Io};

    const JsonValue document = JsonReader(text).read_document();
    const Section root{&document, ""};
    check_producer(root);

    ExportedRun run;
    run.mode = enumerator(kModes, field(root, "mode", Kind::String).text, "mode");

    const Section config{&field(root, "config", Kind::Object), "config"};
    run.interval_us = integer_field<std::int64_t>(config, "interval_us", 1);
    run.duration_s = real_field(config, "duration_s");
    run.bucket_us = integer_field<std::int64_t>(config, "bucket_us", 1);
    const std::vector<JsonValue>& loads = field(config, "loads", Kind::Array).items;
    std::transform(loads.begin(), loads.end(), std::back_inserter(run.loads),
                   [&kLoads](const JsonValue& item) {
                       return enumerator(kLoads, string_item(item, "config.loads"), "load");
                   });

    const std::vector<JsonValue>& warnings = field(root, "warnings", Kind::Array).items;
    std::transform(warnings.begin(), warnings.end(), std::back_inserter(run.warnings),
                   [](const JsonValue& item) { return string_item(item, "warnings"); });

    const std::vector<JsonValue>& threads = field(root, "threads", Kind::Array).items;
    if (threads.empty() || threads.front().kind != Kind::Object) {
        throw std::runtime_error("'threads' must contain at least one thread object");
    }
    const Section first_thread{&threads.front(), "threads[0]"};
    run.threads = threads.size();
    run.policy = enumerator(kPolicies, field(first_thread, "policy", Kind::String).text, "policy");
    run.priority = integer_field<int>(first_thread, "priority", 0);

    const Section total{&field(root, "total", Kind::Object), "total"};
    run.total = read_summary(total);
    run.overruns = integer_field<std::uint64_t>(total, "overruns", 0);
    return run;
}

ExportedRun load_export_file(const std::string& path) {
    const std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open " + path);
    std::ostringstream content;
    content << file.rdbuf();
    if (content.bad()) throw std::runtime_error("cannot read " + path);
    try {
        return parse_export(content.str());
    } catch (const std::runtime_error& error) {
        throw std::runtime_error(path + ": " + error.what());
    }
}

void require_comparable(const ExportedRun& a, const ExportedRun& b) {
    if (a.mode != b.mode) {
        throw std::runtime_error(std::string("cannot compare a ") + to_string(a.mode) +
                                 " run with a " + to_string(b.mode) + " run");
    }
}

std::vector<std::string> differing_settings(const ExportedRun& a, const ExportedRun& b) {
    std::vector<std::string> names;
    if (a.threads != b.threads) names.emplace_back("threads");
    if (a.interval_us != b.interval_us) names.emplace_back("interval");
    if (std::fabs(a.duration_s - b.duration_s) > 0.0) names.emplace_back("duration");
    if (a.loads != b.loads) names.emplace_back("load");
    if (a.bucket_us != b.bucket_us) names.emplace_back("histogram bucket width");
    return names;
}

}  // namespace rtlb
