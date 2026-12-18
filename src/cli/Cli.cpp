#include "smartwave/cli/Cli.hpp"
#include "ClockQuery.hpp"
#include "WaveformCache.hpp"
#include "WaveformDiff.hpp"
#include "QueryTime.hpp"

#include "smartwave/core/Error.hpp"
#include "smartwave/core/Waveform.hpp"
#include "smartwave/fst/FstParser.hpp"
#include "smartwave/sql/SqlEngine.hpp"
#include "smartwave/vcd/VcdParser.hpp"

#include <algorithm>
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
        << "SmartWave " << SMARTWAVE_VERSION << "\n"
        << "\n"
        << "Usage:\n"
        << "  smartwave <file.vcd> info\n"
        << "  smartwave <file.vcd|file.fst> context <time> <signal>... [--around N] (default 1 event per side)\n"
        << "  smartwave <file> context --clock CLK --cycle N <signal>... [--around-cycles N]\n"
        << "  smartwave <file> sample <clock> <signal>... [--begin T] [--end T] [--limit N] (default 32 rows)\n"
        << "  smartwave <file> find --clock CLK (--where EXPR | --unknown SIGNAL) [signals...]\n"
        << "    [--first] [--consecutive N] [--begin T] [--end T] [--around-cycles N]\n"
        << "    First match only. Join with &&, e.g. 'prev(valid) && !prev(ready) && changed(data)'.\n"
        << "    Use rose(req), fell(ack), stable(bus, 3), unknown(bus), state == 3 or data != prev(expected, 2).\n"
        << "  smartwave diff <left> <right> --clock CLK --signals <signal>... [--first] [--around-cycles N]\n"
        << "    Compare aligned cycles. Report the first value mismatch or missing edge with both timestamps.\n"
        << "  Cycle context, find and diff: [--cycle-base 0|1] [--after-reset RST [--reset-active low|high]]\n"
        << "    Default cycle 0, 2 edges per side, active-low reset. Rows: [cycle,tick,values...].\n"
        << "  Cycle context and find: --timeline groups signal changes by tick, including inter-edge pulses.\n"
        << "    Offsets are relative to the requested cycle or the edge confirming the match.\n"
        << "  Clock queries: [--edge rising|falling|any] (default rising). Sample rows: [tick,values...].\n"
        << "  context/sample/find/diff: [--phase before|after] (strictly earlier or final at tick, default after)\n"
        << "    [--compact] for hex buses. Signals accept unique suffixes. Times: decimal ticks or 1.5ns, 2us, etc.\n"
        << "    Set SMARTWAVE_CACHE_DIR to reuse parsed traces.\n"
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

std::optional<std::uint64_t> optional_time_arg(const Waveform& waveform, int argc, char** argv, int index) {
    if (index >= argc) {
        return std::nullopt;
    }
    const std::string text = argv[index];
    if (text == "NULL" || text == "null" || text == "-") {
        return std::nullopt;
    }
    return query_time(waveform, text, true);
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
    WaveformCache cache(file);
    if (auto cached = cache.load(selectors)) return std::move(*cached);
    auto ext = file.extension().string();
    for (auto& ch : ext) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    auto parse = [&](const Waveform::RestoreSignal& restore) {
        return ext == ".fst" ? FstParser{}.parse(file, selectors, restore) : VcdParser{}.parse(file, selectors, restore);
    };
    auto waveform = parse([&](Waveform& selected, const Signal& signal) { return cache.restore(selected, signal); });
    // A writer may have replaced the trace while cached and fresh events were being combined.
    if (!cache.unchanged()) {
        waveform = Waveform{};
        return parse({});
    }
    cache.save(waveform);
    return waveform;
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
    bool compact = false;
    std::optional<bool> before;
    std::vector<std::string> selectors;
    std::optional<std::uint64_t> around;
    for (int i = 4; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--around") {
            if (around || i + 1 >= argc) {
                throw SmartWaveError(ErrorCode::UsageError, "expected one --around count", usage);
            }
            around = decimal_number(argv[++i]);
        } else if (arg == "--phase") {
            if (before || ++i == argc) throw SmartWaveError(ErrorCode::UsageError, "expected one --phase value", usage);
            before = parse_phase(argv[i]);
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
    const auto time = query_time(waveform, argv[3]);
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
    if (before) print_json_string_field("phase", *before ? "before" : "after");
    print_json_u64_field("time", time);
    std::cout << "\"signals\":[";
    for (const auto& signal : waveform.signals()) {
        const auto& changes = waveform.changes_for_symbol(signal.symbol);
        const auto next = next_event(changes, time, before.value_or(false));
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

void print_timeline(const Waveform& waveform, const ClockQuery& query, const ClockEdges& edges,
                    const ClockResult& result) {
    std::cout << ",\"timeline\":";
    if (!result.match) {
        std::cout << "null";
        return;
    }
    const auto anchor = result.match->confirmed;
    std::cout << "{";
    print_json_u64_field("anchor_cycle", anchor.cycle);
    print_json_u64_field("anchor_time", anchor.time);
    std::cout << "\"events\":[";
    auto print_delta = [](const char* key, std::uint64_t value, std::uint64_t origin) {
        std::cout << "\"" << key << "\":";
        if (value < origin) std::cout << "-" << (origin - value);
        else std::cout << (value - origin);
        std::cout << ",";
    };
    std::optional<std::uint64_t> tick;
    visit_timeline(waveform, query, edges, result,
        [&](ClockEdge row, const Signal& signal, const Value* prior, const Change& change) {
            if (tick != change.time) {
                if (tick) std::cout << "]},";
                tick = change.time;
                std::cout << "{";
                print_json_u64_field("time", change.time);
                print_delta("delta_ticks", change.time, anchor.time);
                print_json_u64_field("sample_cycle", row.cycle);
                print_delta("delta_cycles", row.cycle, anchor.cycle);
                std::cout << "\"changes\":[";
            } else {
                std::cout << ",";
            }
            std::cout << "{";
            print_json_string_field("path", signal.path);
            if (prior) print_json_string_field("from", display_value(*prior, query.compact));
            else std::cout << "\"from\":null,";
            print_json_string_field("to", display_value(change.value, query.compact), false);
            std::cout << "}";
        });
    if (tick) std::cout << "]}";
    std::cout << "]}";
}

void cmd_clock(const std::string& file, ClockMode mode, int argc, char** argv) {
    const auto query = parse_clock_query(mode, argc, argv);
    const auto waveform = parse_waveform(file, query.selectors);
    ClockEdges edges(waveform, query);
    const auto result = mode == ClockMode::Sample ? ClockResult{} : find_window(waveform, query, edges);
    const auto& signals = waveform.signals();
    std::vector<const std::vector<Change>*> targets;
    std::cout << "{";
    print_json_string_field("timescale", waveform.timescale());
    print_json_string_field("clock", signals.front().path);
    print_json_string_field("edge", query.edge);
    if (mode != ClockMode::Sample || query.before) {
        print_json_string_field("phase", query.before ? "before" : "after");
    }
    if (mode != ClockMode::Sample) print_json_u64_field("cycle_base", query.base);
    if (edges.release) {
        print_json_string_field("reset", waveform.resolve_selector(query.reset).path);
        print_json_string_field("reset_active", query.active_high ? "high" : "low");
        print_json_u64_field("release_time", *edges.release);
    }
    if (mode == ClockMode::Context) {
        print_json_u64_field("cycle", result.match->start.cycle);
        print_json_u64_field("time", result.match->start.time);
    } else if (mode == ClockMode::Find) {
        if (result.match) {
            std::cout << "\"match\":{";
            print_json_u64_field("cycle", result.match->start.cycle);
            print_json_u64_field("time", result.match->start.time);
            print_json_u64_field("confirmed_cycle", result.match->confirmed.cycle);
            print_json_u64_field("confirmed_time", result.match->confirmed.time, false);
            std::cout << "},";
        } else {
            std::cout << "\"match\":null,";
        }
    }
    std::cout << "\"signals\":[";
    for (std::size_t i = result.include_clock ? 0 : 1; i < signals.size(); ++i) {
        const auto& signal = signals[i];
        if (!targets.empty()) std::cout << ",";
        targets.push_back(&waveform.changes_for_symbol(signal.symbol));
        std::cout << "{";
        print_json_string_field("path", signal.path);
        print_json_u64_field("width", signal.width, false);
        std::cout << "}";
    }
    std::cout << "],\"rows\":[";
    std::uint64_t count = 0;
    auto print_row = [&](const ClockEdge& row) {
        if (count++) std::cout << ",";
        std::cout << "[";
        if (mode != ClockMode::Sample) std::cout << row.cycle << ",";
        std::cout << row.time;
        for (const auto* changes : targets) {
            const auto next = next_event(*changes, row.time, query.before);
            if (next == changes->begin()) {
                std::cout << ",null";
            } else {
                std::cout << ",\"" << json_escape(display_value((next - 1)->value, query.compact)) << "\"";
            }
        }
        std::cout << "]";
    };
    bool truncated = false;
    if (mode == ClockMode::Sample) {
        while (const auto edge = edges.next()) {
            if (count == query.limit) {
                truncated = true;
                break;
            }
            print_row(*edge);
        }
    } else {
        for (const auto& row : result.rows) print_row(row);
    }
    std::cout << "],\"row_count\":" << count
              << ",\"truncated\":" << (truncated ? "true" : "false");
    if (!result.evidence.empty()) {
        std::cout << ",\"evidence\":[";
        count = 0;
        for (const auto& row : result.evidence) print_row(row);
        std::cout << "]";
    }
    if (query.timeline) print_timeline(waveform, query, edges, result);
    std::cout << "}\n";
}

void print_diff_side(const std::optional<std::uint64_t>& time, const std::vector<const Value*>& values, bool compact) {
    if (!time) {
        std::cout << "null";
        return;
    }
    std::cout << "{\"time\":" << *time << ",\"values\":[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) std::cout << ",";
        if (values[i]) std::cout << "\"" << json_escape(display_value(*values[i], compact)) << "\"";
        else std::cout << "null";
    }
    std::cout << "]}";
}

void cmd_diff(int argc, char** argv) {
    const auto query = parse_clock_query(ClockMode::Diff, argc, argv);
    auto load = [&](const std::string& file) {
        try {
            return parse_waveform(file, query.selectors);
        } catch (const SmartWaveError& error) {
            throw SmartWaveError(error.code(), file + ": " + error.message(), error.hint());
        }
    };
    const auto left = load(argv[2]);
    const auto right = load(argv[3]);
    const auto result = compare_waveforms(left, right, query);
    const auto status = result.first_cycle ? "different" : !result.compared_cycles ? "no_edges"
        : result.missing_samples ? "incomplete" : "equal";
    std::cout << "{";
    print_json_string_field("status", status);
    print_json_string_field("alignment", "cycle");
    print_json_string_field("edge", query.edge);
    print_json_string_field("phase", query.before ? "before" : "after");
    print_json_u64_field("cycle_base", query.base);
    print_json_u64_field("compared_cycles", result.compared_cycles);
    std::cout << "\"missing_samples\":" << (result.missing_samples ? "true" : "false") << ",";
    auto print_trace = [&](const Waveform& wave, const std::string& file, std::optional<std::uint64_t> release) {
        std::cout << "{";
        print_json_string_field("file", file);
        print_json_string_field("clock", wave.signals().front().path);
        if (release) {
            print_json_string_field("reset", wave.resolve_selector(query.reset).path);
            print_json_string_field("reset_active", query.active_high ? "high" : "low");
            print_json_u64_field("release_time", *release);
        }
        if (wave.has_timescale()) print_json_string_field("timescale", wave.timescale(), false);
        else std::cout << "\"timescale\":null";
        std::cout << "}";
    };
    std::cout << "\"left\":";
    print_trace(left, argv[2], result.left_release);
    std::cout << ",\"right\":";
    print_trace(right, argv[3], result.right_release);
    std::cout << ",\"signals\":[";
    for (std::size_t i = 0; i < result.signals.size(); ++i) {
        if (i) std::cout << ",";
        const auto& signal = result.signals[i];
        std::cout << "{";
        print_json_string_field("selector", signal.selector);
        print_json_string_field("left", signal.left->path);
        print_json_string_field("right", signal.right->path);
        print_json_u64_field("width", signal.left->width, false);
        std::cout << "}";
    }
    std::cout << "],\"first_difference\":";
    if (result.first_cycle) {
        const auto& first = result.rows[*result.first_cycle - result.rows.front().cycle];
        std::cout << "{";
        print_json_u64_field("cycle", first.cycle);
        print_json_string_field("reason", !first.left_time ? "left_ended" : !first.right_time ? "right_ended" : "value");
        std::cout << "\"signals\":[";
        for (std::size_t i = 0; i < result.differences.size(); ++i) {
            if (i) std::cout << ",";
            std::cout << "\"" << json_escape(result.signals[result.differences[i]].selector) << "\"";
        }
        std::cout << "]}";
    } else {
        std::cout << "null";
    }
    std::cout << ",\"rows\":[";
    bool comma = false;
    for (const auto& row : result.rows) {
        if (comma) std::cout << ",";
        comma = true;
        std::cout << "{\"cycle\":" << row.cycle << ",\"left\":";
        print_diff_side(row.left_time, row.left, query.compact);
        std::cout << ",\"right\":";
        print_diff_side(row.right_time, row.right, query.compact);
        std::cout << "}";
    }
    std::cout << "],\"row_count\":" << result.rows.size() << "}\n";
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
        if (file == "diff") {
            // Keep malformed comparisons in the diff parser even without --signals.
            // Only file-first find and context also accept --clock.
            std::error_code ec;
            const std::string_view command = argc > 2 ? argv[2] : "";
            const auto has_option = [&](std::string_view option) {
                return argc > 4 && std::find(argv + 4, argv + argc, option) != argv + argc;
            };
            const bool no_arguments = command == "info" || command == "list" ||
                command == "schema" || command == "--schema";
            const bool comparison = (no_arguments && argc > 3) || has_option("--signals") ||
                (command != "find" && command != "context" && has_option("--clock"));
            if (comparison || !std::filesystem::is_regular_file(file, ec)) {
                cmd_diff(argc, argv);
                return 0;
            }
        }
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
            if (argc > 3 && std::string_view(argv[3]).starts_with("--")) {
                cmd_clock(file, ClockMode::Context, argc, argv);
            } else {
                cmd_context(file, argc, argv);
            }
            return 0;
        }
        if (command == "sample" || command == "find") {
            cmd_clock(file, command == "sample" ? ClockMode::Sample : ClockMode::Find, argc, argv);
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
            cmd_value_at(waveform, argv[3], query_time(waveform, argv[4], true));
        } else if (command == "snapshot") {
            if (argc < 4) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "snapshot requires <time>",
                    "Example: smartwave file.vcd snapshot 100");
            }
            cmd_snapshot(waveform, query_time(waveform, argv[3], true));
        } else if (command == "changes") {
            if (argc < 4) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "changes requires <signal.path> [begin] [end]",
                    "Example: smartwave file.vcd changes tb.state 0 1000");
            }
            cmd_changes(waveform, argv[3], optional_time_arg(waveform, argc, argv, 4), optional_time_arg(waveform, argc, argv, 5));
        } else if (command == "intervals") {
            if (argc < 4) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "intervals requires <signal.path> [begin] [end]",
                    "Example: smartwave file.vcd intervals tb.state 0 1000");
            }
            cmd_intervals(waveform, argv[3], optional_time_arg(waveform, argc, argv, 4), optional_time_arg(waveform, argc, argv, 5));
        } else if (command == "intervals-where") {
            if (argc < 5) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "intervals-where requires <signal.path> <value> [begin] [end]",
                    "Example: smartwave file.vcd intervals-where tb.state 5 0 1000");
            }
            cmd_intervals_where(waveform, argv[3], argv[4], optional_time_arg(waveform, argc, argv, 5), optional_time_arg(waveform, argc, argv, 6));
        } else if (command == "first-change-after") {
            if (argc < 5) {
                throw SmartWaveError(ErrorCode::UsageError,
                    "first-change-after requires <signal.path> <time>",
                    "Example: smartwave file.vcd first-change-after tb.state 100");
            }
            cmd_first_change_after(waveform, argv[3], query_time(waveform, argv[4], true));
        } else if (command == "changed-between") {
            if (argc < 5) {
                throw std::runtime_error("changed-between requires <begin> <end>");
            }
            cmd_changed_between(waveform, query_time(waveform, argv[3], true), query_time(waveform, argv[4], true));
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
