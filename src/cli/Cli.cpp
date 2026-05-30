#include "smartwave/cli/Cli.hpp"

#include "smartwave/core/Waveform.hpp"
#include "smartwave/sql/SqlEngine.hpp"
#include "smartwave/vcd/VcdParser.hpp"

#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

namespace smartwave {
namespace {

void print_usage() {
    std::cout
        << "SmartWave 0.1.0\n"
        << "\n"
        << "Usage:\n"
        << "  smartwave <file.vcd> info\n"
        << "  smartwave <file.vcd> list\n"
        << "  smartwave <file.vcd> value-at <signal.path> <time>\n"
        << "  smartwave <file.vcd> snapshot <time>\n"
        << "  smartwave <file.vcd> changes <signal.path> [begin] [end]\n"
        << "  smartwave <file.vcd> intervals <signal.path> [begin] [end]\n"
        << "  smartwave <file.vcd> intervals-where <signal.path> <value> [begin] [end]\n"
        << "  smartwave <file.vcd> first-change-after <signal.path> <time>\n"
        << "  smartwave <file.vcd> changed-between <begin> <end>\n"
        << "  smartwave <file.vcd> --schema\n"
        << "  smartwave <file.vcd> sql <query>\n";
}

std::uint64_t parse_time_arg(const std::string& text) {
    std::size_t pos = 0;
    const auto value = std::stoull(text, &pos, 0);
    if (pos != text.size()) {
        throw std::runtime_error("invalid integer time: " + text);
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
            out << ch;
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

void print_value_fields(const Value& value, bool trailing = false) {
    print_json_string_field("value_text", value.text);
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
        throw std::runtime_error("signal not found: " + path);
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

void cmd_sql(const Waveform& waveform, const std::string& sql) {
    auto engine = make_sql_engine();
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

        const auto waveform = VcdParser{}.parse(file);

        if (command == "info") {
            cmd_info(waveform);
        } else if (command == "list") {
            cmd_list(waveform);
        } else if (command == "value-at") {
            if (argc < 5) {
                throw std::runtime_error("value-at requires <signal.path> <time>");
            }
            cmd_value_at(waveform, argv[3], parse_time_arg(argv[4]));
        } else if (command == "snapshot") {
            if (argc < 4) {
                throw std::runtime_error("snapshot requires <time>");
            }
            cmd_snapshot(waveform, parse_time_arg(argv[3]));
        } else if (command == "changes") {
            if (argc < 4) {
                throw std::runtime_error("changes requires <signal.path> [begin] [end]");
            }
            cmd_changes(waveform, argv[3], optional_time_arg(argc, argv, 4), optional_time_arg(argc, argv, 5));
        } else if (command == "intervals") {
            if (argc < 4) {
                throw std::runtime_error("intervals requires <signal.path> [begin] [end]");
            }
            cmd_intervals(waveform, argv[3], optional_time_arg(argc, argv, 4), optional_time_arg(argc, argv, 5));
        } else if (command == "intervals-where") {
            if (argc < 5) {
                throw std::runtime_error("intervals-where requires <signal.path> <value> [begin] [end]");
            }
            cmd_intervals_where(waveform, argv[3], argv[4], optional_time_arg(argc, argv, 5), optional_time_arg(argc, argv, 6));
        } else if (command == "first-change-after") {
            if (argc < 5) {
                throw std::runtime_error("first-change-after requires <signal.path> <time>");
            }
            cmd_first_change_after(waveform, argv[3], parse_time_arg(argv[4]));
        } else if (command == "changed-between") {
            if (argc < 5) {
                throw std::runtime_error("changed-between requires <begin> <end>");
            }
            cmd_changed_between(waveform, parse_time_arg(argv[3]), parse_time_arg(argv[4]));
        } else if (command == "sql") {
            if (argc < 4) {
                throw std::runtime_error("sql requires <query>");
            }
            cmd_sql(waveform, argv[3]);
        } else {
            throw std::runtime_error("unknown command: " + command);
        }
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << "\n";
        return 1;
    }

    return 0;
}

} // namespace smartwave
