#include "smartwave/cli/Cli.hpp"
#include "WaveformCache.hpp"

#include "smartwave/core/Error.hpp"
#include "smartwave/core/Waveform.hpp"
#include "smartwave/fst/FstParser.hpp"
#include "smartwave/sql/SqlEngine.hpp"
#include "smartwave/vcd/VcdParser.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace smartwave {
namespace {

void print_usage() {
    std::cout
        << "SmartWave 0.1.0\n"
        << "\n"
        << "Usage:\n"
        << "  smartwave <file.vcd> info\n"
        << "  smartwave <file.vcd|file.fst> context <tick> <path-or-suffix>... [--around N] [--compact]\n"
        << "    Decimal ticks. Include N events on either side of the active value (default 1).\n"
        << "  smartwave <file.vcd|file.fst> sample <clock> <signal>... [--edge rising|falling|any]\n"
        << "    [--begin T] [--end T] [--limit N] [--compact] (default rising, 32 rows)\n"
        << "    --compact renders known buses of 8+ bits as hex. Set SMARTWAVE_CACHE_DIR to reuse parsed traces.\n"
        << "  smartwave <file.vcd> list\n"
        << "  smartwave <file.vcd> value-at <signal.path> <time>\n"
        << "  smartwave <file.vcd> snapshot <time>\n"
        << "  smartwave <file.vcd> changes <signal.path> [begin] [end]\n"
        << "  smartwave <file.vcd> intervals <signal.path> [begin] [end]\n"
        << "  smartwave <file.vcd> intervals-where <signal.path> <value> [begin] [end]\n"
        << "  smartwave <file.vcd> first-change-after <signal.path> <time>\n"
        << "  smartwave <file.vcd> changed-between <begin> <end>\n"
        << "  smartwave <file.vcd> --schema\n"
        << "  smartwave <file.vcd> sql <query> [--limit N]\n";
}

std::uint64_t parse_time_arg(const std::string& text) {
    std::size_t pos = 0;
    const auto value = std::stoull(text, &pos, 0);
    if (pos != text.size()) {
        throw SmartWaveError(
            ErrorCode::UsageError,
            "invalid integer time: " + text,
            "Time arguments must be unsigned 64-bit integers in decimal, hex (0x...), or octal.");
    }
    return value;
}

std::optional<std::uint64_t> optional_time_arg(int argc, char** argv, int index) {
    if (index >= argc) {
        return std::nullopt;
    }
    const std::string text = argv[index];
    if (text == "NULL" || text == "null" || text == "-") {
        return std::nullopt;
    }
    return parse_time_arg(text);
}

std::string json_escape(const std::string& text) {
    std::ostringstream out;
    for (char ch : text) {
        switch (ch) {
        case '\\':
            out << "\\\\";
            break;
        case '"':
            out << "\\\"";
            break;
        case '\n':
            out << "\\n";
            break;
        case '\r':
            out << "\\r";
            break;
        case '\t':
            out << "\\t";
            break;
        default:
            if (static_cast<unsigned char>(ch) < 0x20) {
                constexpr char hex[] = "0123456789abcdef";
                out << "\\u00" << hex[ch >> 4] << hex[ch & 15];
            } else {
                out << ch;
            }
            break;
        }
    }
    return out.str();
}

void print_json_string_field(const char* name, const std::string& value, bool trailing = true) {
    std::cout << "\"" << name << "\":\"" << json_escape(value) << "\"";
    if (trailing) {
        std::cout << ",";
    }
}

void print_json_u64_field(const char* name, std::uint64_t value, bool trailing = true) {
    std::cout << "\"" << name << "\":" << value;
    if (trailing) {
        std::cout << ",";
    }
}

std::string display_value(const Value& value, bool compact) {
    if (!compact || value.width < 8 || value.has_unknown) {
        return text_of(value);
    }
    if (value.int_value) {
        std::ostringstream out;
        out << "0x" << std::hex << *value.int_value;
        return out.str();
    }
    if (value.width <= 64) return text_of(value); // Real and string literals.
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "0x";
    for (unsigned char byte : value.text) {
        if (out.size() > 2 || byte >= 16) out += hex[byte >> 4];
        if (out.size() > 2 || byte != 0) out += hex[byte & 15];
    }
    if (out.size() == 2) out += '0';
    return out;
}

void print_value_fields(const Value& value, bool trailing = false, bool compact = false) {
    print_json_string_field("value_text", display_value(value, compact));
    if (value.int_value.has_value()) {
        std::cout << "\"value_int\":" << *value.int_value << ",";
    } else {
        std::cout << "\"value_int\":null,";
    }
    std::cout << "\"has_unknown\":" << (value.has_unknown ? "true" : "false");
    if (trailing) {
        std::cout << ",";
    }
}

const Signal& require_signal(const Waveform& waveform, const std::string& path) {
    const auto* signal = waveform.find_signal(path);
    if (signal == nullptr) {
        throw SmartWaveError(
            ErrorCode::SignalNotFound,
            "signal not found: " + path,
            "List signals with: smartwave <file.vcd> sql \"SELECT path FROM signals ORDER BY path\".");
    }
    return *signal;
}

std::string int_to_bits(std::uint64_t value, std::uint32_t width) {
    std::string bits;
    bool started = false;
    for (int bit = 63; bit >= 0; --bit) {
        const bool one = ((value >> static_cast<unsigned>(bit)) & 1ULL) != 0;
        if (one || started || static_cast<std::uint32_t>(bit) < width) {
            bits.push_back(one ? '1' : '0');
            started = true;
        }
    }
    if (bits.empty()) {
        bits = "0";
    }
    return bits;
}

Value parse_target_value(const std::string& text, std::uint32_t width) {
    if (text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0) {
        return make_value(int_to_bits(parse_time_arg(text), width), width);
    }
    if (!text.empty() && (text[0] == 'b' || text[0] == 'B')) {
        return make_value(text.substr(1), width);
    }
    if (text == "x" || text == "z") {
        return make_value(text, width);
    }
    return make_value(int_to_bits(parse_time_arg(text), width), width);
}

void cmd_info(const Waveform& waveform) {
    std::cout << "{";
    print_json_string_field("timescale", waveform.timescale());
    print_json_u64_field("start_time", waveform.start_time());
    print_json_u64_field("end_time", waveform.end_time());
    print_json_u64_field("duration_ticks", waveform.duration_ticks());
    print_json_u64_field("signal_count", waveform.signals().size());
    print_json_u64_field("change_count", waveform.change_count(), false);
    std::cout << "}\n";
}

void cmd_list(const Waveform& waveform) {
    std::cout << "[";
    bool first = true;
    for (const auto& signal : waveform.signals()) {
        if (!first) {
            std::cout << ",";
        }
        first = false;
        std::cout << "{";
        print_json_u64_field("signal_id", signal.id);
        print_json_string_field("path", signal.path);
        print_json_string_field("name", signal.name);
        print_json_string_field("scope", signal.scope);
        print_json_u64_field("width", signal.width);
        print_json_string_field("type", signal.type, false);
        std::cout << "}";
    }
    std::cout << "]\n";
}

void cmd_value_at(const Waveform& waveform, const std::string& path, std::uint64_t time) {
    const auto& signal = require_signal(waveform, path);
    const auto value = waveform.value_at(signal.id, time);
    std::cout << "{";
    print_json_u64_field("time", time);
    print_json_u64_field("signal_id", signal.id);
    print_json_string_field("path", signal.path);
    if (value.has_value()) {
        print_value_fields(*value);
    } else {
        std::cout << "\"value_text\":null,\"value_int\":null,\"has_unknown\":true";
    }
    std::cout << "}\n";
}

void cmd_snapshot(const Waveform& waveform, std::uint64_t time) {
    std::cout << "[";
    bool first = true;
    for (const auto& [signal, value] : waveform.snapshot(time)) {
        if (!first) {
            std::cout << ",";
        }
        first = false;
        std::cout << "{";
        print_json_u64_field("time", time);
        print_json_u64_field("signal_id", signal->id);
        print_json_string_field("path", signal->path);
        print_value_fields(value);
        std::cout << "}";
    }
    std::cout << "]\n";
}

void cmd_changes(const Waveform& waveform, const std::string& path, std::optional<std::uint64_t> begin, std::optional<std::uint64_t> end) {
    const auto& signal = require_signal(waveform, path);
    std::cout << "[";
    bool first = true;
    for (const auto& change : waveform.changes_of(signal.id, begin, end)) {
        if (!first) {
            std::cout << ",";
        }
        first = false;
        std::cout << "{";
        print_json_u64_field("time", change.time);
        print_json_u64_field("signal_id", change.signal_id);
        print_json_string_field("path", signal.path);
        print_value_fields(change.value);
        std::cout << "}";
    }
    std::cout << "]\n";
}

void cmd_intervals(const Waveform& waveform, const std::string& path, std::optional<std::uint64_t> begin, std::optional<std::uint64_t> end) {
    const auto& signal = require_signal(waveform, path);
    std::cout << "[";
    bool first = true;
    for (const auto& interval : waveform.intervals(signal.id, begin, end)) {
        if (!first) {
            std::cout << ",";
        }
        first = false;
        std::cout << "{";
        print_json_u64_field("begin_time", interval.begin_time);
        print_json_u64_field("end_time", interval.end_time);
        print_json_u64_field("signal_id", interval.signal_id);
        print_json_string_field("path", signal.path);
        print_value_fields(interval.value);
        std::cout << "}";
    }
    std::cout << "]\n";
}

void cmd_intervals_where(const Waveform& waveform, const std::string& path, const std::string& target_text, std::optional<std::uint64_t> begin, std::optional<std::uint64_t> end) {
    const auto& signal = require_signal(waveform, path);
    const auto target = parse_target_value(target_text, signal.width);
    std::cout << "[";
    bool first = true;
    for (const auto& interval : waveform.intervals_where(signal.id, target, begin, end)) {
        if (!first) {
            std::cout << ",";
        }
        first = false;
        std::cout << "{";
        print_json_u64_field("begin_time", interval.begin_time);
        print_json_u64_field("end_time", interval.end_time);
        print_json_u64_field("signal_id", interval.signal_id);
        print_json_string_field("path", signal.path);
        print_value_fields(interval.value);
        std::cout << "}";
    }
    std::cout << "]\n";
}

void cmd_first_change_after(const Waveform& waveform, const std::string& path, std::uint64_t time) {
    const auto& signal = require_signal(waveform, path);
    const auto change = waveform.first_change_after(signal.id, time);
    if (!change.has_value()) {
        std::cout << "null\n";
        return;
    }
    std::cout << "{";
    print_json_u64_field("time", change->time);
    print_json_u64_field("signal_id", change->signal_id);
    print_json_string_field("path", signal.path);
    print_value_fields(change->value);
    std::cout << "}\n";
}

void cmd_changed_between(const Waveform& waveform, std::uint64_t begin, std::uint64_t end) {
    std::cout << "[";
    bool first = true;
    for (const auto* signal : waveform.changed_between(begin, end)) {
        if (!first) {
            std::cout << ",";
        }
        first = false;
        std::cout << "{";
        print_json_u64_field("signal_id", signal->id);
        print_json_string_field("path", signal->path);
        print_json_string_field("type", signal->type);
        print_json_u64_field("width", signal->width, false);
        std::cout << "}";
    }
    std::cout << "]\n";
}

Waveform parse_waveform(const std::filesystem::path& file, const std::vector<std::string>& selectors = {}) {
    WaveformCache cache(file, selectors);
    if (auto cached = cache.load()) return std::move(*cached);
    auto ext = file.extension().string();
    for (auto& ch : ext) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    auto waveform = ext == ".fst" ? FstParser{}.parse(file, selectors) : VcdParser{}.parse(file, selectors);
    cache.save(waveform);
    return waveform;
}

std::uint64_t decimal_number(std::string_view text) {
    std::uint64_t number = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error != std::errc{} || end != text.data() + text.size()) {
        throw SmartWaveError(ErrorCode::UsageError, "invalid number: " + std::string(text),
            "Use non-negative decimal integers for raw ticks and counts.");
    }
    return number;
}

void print_events(const std::vector<Change>& changes, std::size_t begin, std::size_t end, bool compact) {
    std::cout << "[";
    for (auto i = begin; i < end; ++i) {
        if (i != begin) std::cout << ",";
        std::cout << "[" << changes[i].time << ",\"" << json_escape(display_value(changes[i].value, compact)) << "\"]";
    }
    std::cout << "]";
}

void cmd_context(const std::string& file, int argc, char** argv) {
    constexpr auto usage = "Example: smartwave trace.fst context 20 clk valid ready state --around 2";
    if (argc < 5) {
        throw SmartWaveError(ErrorCode::UsageError, "context requires a tick and signals", usage);
    }
    const auto time = decimal_number(argv[3]);
    bool compact = false;
    std::vector<std::string> selectors;
    std::optional<std::uint64_t> around;
    for (int i = 4; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--around") {
            if (around || i + 1 >= argc) {
                throw SmartWaveError(ErrorCode::UsageError, "expected one --around count", usage);
            }
            around = decimal_number(argv[++i]);
        } else if (arg == "--compact") {
            compact = true;
        } else if (arg.empty() || arg.starts_with("--")) {
            throw SmartWaveError(ErrorCode::UsageError, "invalid context argument: " + arg, usage);
        } else {
            selectors.push_back(arg);
        }
    }
    if (selectors.empty()) {
        throw SmartWaveError(ErrorCode::UsageError, "context requires at least one signal", usage);
    }

    const auto waveform = parse_waveform(file, selectors);
    if (time < waveform.start_time() || time > waveform.end_time()) {
        throw SmartWaveError(ErrorCode::UsageError, "tick outside the trace: " + std::to_string(time),
            "Use ticks in [" + std::to_string(waveform.start_time()) + ", " +
            std::to_string(waveform.end_time()) + "] at " + waveform.timescale() + " per tick.");
    }
    const std::size_t radius = around.value_or(1);
    std::cout << "{";
    print_json_string_field("timescale", waveform.timescale());
    print_json_u64_field("start_time", waveform.start_time());
    print_json_u64_field("end_time", waveform.end_time());
    print_json_u64_field("time", time);
    std::cout << "\"signals\":[";
    for (const auto& signal : waveform.signals()) {
        const auto& changes = waveform.changes_for_symbol(signal.symbol);
        const auto next = std::upper_bound(changes.begin(), changes.end(), time,
            [](std::uint64_t t, const Change& change) { return t < change.time; });
        const auto after = static_cast<std::size_t>(next - changes.begin());
        const auto current = after ? after - 1 : 0;
        const auto begin = current - std::min(current, radius);
        const auto end = after + std::min(changes.size() - after, radius);

        if (signal.id != 0) std::cout << ",";
        std::cout << "{";
        print_json_string_field("path", signal.path);
        print_json_u64_field("width", signal.width);
        if (after) {
            print_json_u64_field("event_time", changes[current].time);
            print_value_fields(changes[current].value, true, compact);
        } else {
            std::cout << "\"event_time\":null,\"value_text\":null,\"value_int\":null,\"has_unknown\":true,";
        }
        std::cout << "\"before\":";
        print_events(changes, begin, current, compact);
        std::cout << ",\"after\":";
        print_events(changes, after, end, compact);
        std::cout << ",";
        print_json_u64_field("omitted_before", begin);
        print_json_u64_field("omitted_after", changes.size() - end, false);
        std::cout << "}";
    }
    std::cout << "]}\n";
}

void cmd_sample(const std::string& file, int argc, char** argv) {
    constexpr auto usage = "Example: smartwave trace.fst sample clk valid ready data --begin 10 --end 50 --limit 8";
    std::vector<std::string> selectors;
    std::string edge = "rising";
    std::uint64_t begin = 0;
    std::optional<std::uint64_t> end;
    std::uint64_t limit = 32;
    bool compact = false;
    for (int i = 3; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--compact") {
            compact = true;
        } else if (arg == "--edge" || arg == "--begin" || arg == "--end" || arg == "--limit") {
            if (++i == argc) throw SmartWaveError(ErrorCode::UsageError, "missing value for " + arg, usage);
            if (arg == "--edge") edge = argv[i];
            if (arg == "--begin") begin = decimal_number(argv[i]);
            if (arg == "--end") end = decimal_number(argv[i]);
            if (arg == "--limit") limit = decimal_number(argv[i]);
        } else if (arg.empty() || arg.starts_with("--")) {
            throw SmartWaveError(ErrorCode::UsageError, "invalid sample argument: " + arg, usage);
        } else {
            selectors.push_back(arg);
        }
    }
    if (selectors.size() < 2 || limit == 0 || (end && *end < begin)) {
        throw SmartWaveError(ErrorCode::UsageError,
            "sample requires a clock, targets, begin <= end and a positive limit", usage);
    }
    if (edge != "rising" && edge != "falling" && edge != "any") {
        throw SmartWaveError(ErrorCode::UsageError, "expected --edge rising, falling or any", usage);
    }
    const auto waveform = parse_waveform(file, selectors);
    const auto& signals = waveform.signals();
    if (signals.size() < 2) {
        throw SmartWaveError(ErrorCode::UsageError, "select a target other than the clock", usage);
    }
    const auto& clock = signals.front();
    const auto& ticks = waveform.changes_for_symbol(clock.symbol);
    std::vector<const std::vector<Change>*> targets;
    std::cout << "{";
    print_json_string_field("timescale", waveform.timescale());
    print_json_string_field("clock", clock.path);
    print_json_string_field("edge", edge);
    std::cout << "\"signals\":[";
    for (std::size_t i = 1; i < signals.size(); ++i) {
        const auto& signal = signals[i];
        targets.push_back(&waveform.changes_for_symbol(signal.symbol));
        if (i > 1) std::cout << ",";
        std::cout << "{";
        print_json_string_field("path", signal.path);
        print_json_u64_field("width", signal.width, false);
        std::cout << "}";
    }
    std::cout << "],\"rows\":[";
    std::uint64_t count = 0;
    bool truncated = false;
    auto it = std::lower_bound(ticks.begin(), ticks.end(), begin,
        [](const Change& change, std::uint64_t t) { return change.time < t; });
    if (it == ticks.begin() && it != ticks.end()) ++it;
    for (; it != ticks.end() && (!end || it->time <= *end); ++it) {
        if (!edge_matches(edge, (it - 1)->value, it->value)) continue;
        if (count == limit) {
            truncated = true;
            break;
        }
        if (count++) std::cout << ",";
        std::cout << "[" << it->time;
        for (const auto* changes : targets) {
            const auto next = std::upper_bound(changes->begin(), changes->end(), it->time,
                [](std::uint64_t t, const Change& change) { return t < change.time; });
            if (next == changes->begin()) {
                std::cout << ",null";
            } else {
                std::cout << ",\"" << json_escape(display_value((next - 1)->value, compact)) << "\"";
            }
        }
        std::cout << "]";
    }
    std::cout << "],\"row_count\":" << count
              << ",\"truncated\":" << (truncated ? "true" : "false") << "}\n";
}

void cmd_sql(const Waveform& waveform, const std::string& sql, std::uint64_t row_limit) {
    auto engine = make_sql_engine();
    engine->set_row_limit(row_limit);
    engine->attach_waveform(waveform);
    std::cout << engine->execute_json(sql) << "\n";
}

} // namespace

int run_cli(int argc, char** argv) {
    try {
        if (argc < 2 || std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h") {
            print_usage();
            return argc < 2 ? 1 : 0;
        }

        if (std::string(argv[1]) == "--schema") {
            std::cout << sql_schema_json() << "\n";
            return 0;
        }

        const std::string file = argv[1];
        if (argc < 3) {
            print_usage();
            return 1;
        }
        const std::string command = argv[2];
        if (command == "--schema" || command == "schema") {
            std::cout << sql_schema_json() << "\n";
            return 0;
        }

        if (command == "context") {
            cmd_context(file, argc, argv);
            return 0;
        }
        if (command == "sample") {
            cmd_sample(file, argc, argv);
            return 0;
        }

        const auto waveform = parse_waveform(file);

        if (command == "info") {
            cmd_info(waveform);
        } else if (command == "list") {
            cmd_list(waveform);
        } else if (command == "value-at") {
            if (argc < 5) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "value-at requires <signal.path> <time>",
                    "Example: smartwave file.vcd value-at tb.state 100");
            }
            cmd_value_at(waveform, argv[3], parse_time_arg(argv[4]));
        } else if (command == "snapshot") {
            if (argc < 4) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "snapshot requires <time>",
                    "Example: smartwave file.vcd snapshot 100");
            }
            cmd_snapshot(waveform, parse_time_arg(argv[3]));
        } else if (command == "changes") {
            if (argc < 4) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "changes requires <signal.path> [begin] [end]",
                    "Example: smartwave file.vcd changes tb.state 0 1000");
            }
            cmd_changes(waveform, argv[3], optional_time_arg(argc, argv, 4), optional_time_arg(argc, argv, 5));
        } else if (command == "intervals") {
            if (argc < 4) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "intervals requires <signal.path> [begin] [end]",
                    "Example: smartwave file.vcd intervals tb.state 0 1000");
            }
            cmd_intervals(waveform, argv[3], optional_time_arg(argc, argv, 4), optional_time_arg(argc, argv, 5));
        } else if (command == "intervals-where") {
            if (argc < 5) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "intervals-where requires <signal.path> <value> [begin] [end]",
                    "Example: smartwave file.vcd intervals-where tb.state 5 0 1000");
            }
            cmd_intervals_where(waveform, argv[3], argv[4], optional_time_arg(argc, argv, 5), optional_time_arg(argc, argv, 6));
        } else if (command == "first-change-after") {
            if (argc < 5) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "first-change-after requires <signal.path> <time>",
                    "Example: smartwave file.vcd first-change-after tb.state 100");
            }
            cmd_first_change_after(waveform, argv[3], parse_time_arg(argv[4]));
        } else if (command == "changed-between") {
            if (argc < 5) {
                throw std::runtime_error("changed-between requires <begin> <end>");
            }
            cmd_changed_between(waveform, parse_time_arg(argv[3]), parse_time_arg(argv[4]));
        } else if (command == "sql") {
            if (argc < 4) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "sql requires <query>",
                    "Example: smartwave file.vcd sql \"SELECT path FROM signals\"");
            }
            std::uint64_t row_limit = kDefaultSqlRowLimit;
            for (int i = 4; i < argc; ++i) {
                const std::string flag = argv[i];
                if (flag == "--limit") {
                    if (i + 1 >= argc) {
                        throw SmartWaveError(ErrorCode::UsageError,
                            "--limit requires a numeric value",
                            "Example: --limit 5000");
                    }
                    row_limit = static_cast<std::uint64_t>(parse_time_arg(argv[i + 1]));
                    ++i;
                } else {
                    throw SmartWaveError(ErrorCode::UsageError,
                        "unknown sql option: " + flag,
                        "Supported flags: --limit N");
                }
            }
            if (const char* env = std::getenv("SMARTWAVE_ROW_LIMIT")) {
                if (row_limit == kDefaultSqlRowLimit) {
                    row_limit = static_cast<std::uint64_t>(parse_time_arg(env));
                }
            }
            cmd_sql(waveform, argv[3], row_limit);
        } else {
            throw SmartWaveError(ErrorCode::UsageError,
                "unknown command: " + command,
                "Run smartwave --help for the list of commands.");
        }
    } catch (const SmartWaveError& error) {
        std::cout << "{\"error\":{\"code\":\""
                  << error_code_name(error.code()) << "\","
                  << "\"message\":\"" << json_escape(error.message()) << "\","
                  << "\"hint\":\"" << json_escape(error.hint()) << "\"}}\n";
        return 1;
    } catch (const std::exception& error) {
        std::cout << "{\"error\":{\"code\":\"INTERNAL_ERROR\","
                  << "\"message\":\"" << json_escape(error.what()) << "\","
                  << "\"hint\":\"This is unexpected; please file a bug with the failing command.\"}}\n";
        return 1;
    }

    return 0;
}

} // namespace smartwave
