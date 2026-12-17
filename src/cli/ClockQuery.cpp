#include "ClockQuery.hpp"
#include "QueryTime.hpp"

#include "smartwave/core/Error.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <limits>
#include <unordered_set>

namespace smartwave {
namespace {

[[noreturn]] void usage(const std::string& message) {
    throw SmartWaveError(ErrorCode::UsageError, message, "Run smartwave --help for clock query syntax.");
}

[[noreturn]] void invalid_condition(std::string_view text) {
    throw SmartWaveError(ErrorCode::UsageError, "invalid condition: " + std::string(text),
        "Join terms with &&. Example: --where 'valid && !ready && changed(data) && state == 0x3'.");
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}

Condition parse_term(std::string_view term) {
    auto name = term;
    Test test = Test::Equal;
    std::uint64_t target = 1;
    if ((term.starts_with("changed(") || term.starts_with("unknown(")) && term.ends_with(')')) {
        test = term.starts_with("changed(") ? Test::Changed : Test::Unknown;
        name = trim(term.substr(8, term.size() - 9));
    } else if (term.starts_with('!')) {
        name = trim(term.substr(1));
        target = 0;
    } else if (const auto pos = term.find_first_of("!="); pos != term.npos) {
        if (term.substr(pos, 2) == "!=") test = Test::NotEqual;
        else if (term.substr(pos, 2) != "==") invalid_condition(term);
        name = trim(term.substr(0, pos));
        auto literal = trim(term.substr(pos + 2));
        int base = 10;
        if (literal.starts_with("0x") || literal.starts_with("0X")) base = 16;
        if (literal.starts_with("0b") || literal.starts_with("0B")) base = 2;
        if (base != 10) literal.remove_prefix(2);
        const auto last = literal.data() + literal.size();
        const auto [end, ec] = std::from_chars(literal.data(), last, target, base);
        if (ec != std::errc{} || end != last) invalid_condition(term);
    }
    if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char c) {
            return std::isalnum(c) || std::string_view("_.$[]:").find(c) != std::string_view::npos;
        })) invalid_condition(term);
    return {std::string(name), test, target};
}

void parse_conditions(ClockQuery& query, std::string_view expression) {
    for (;;) {
        const auto split = expression.find("&&");
        query.conditions.push_back(parse_term(trim(expression.substr(0, split))));
        if (split == expression.npos) break;
        expression.remove_prefix(split + 2);
    }
}

// Each condition walks its selected changes once. Keep the previous sample
// even when an earlier term is false, so changed() always compares neighbors.
struct BoundCondition {
    const Condition& condition;
    const std::vector<Change>& events;
    std::size_t cursor = 0;
    const Value* previous = nullptr;

    bool evaluate(std::uint64_t time, bool before, bool continuous) {
        while (cursor < events.size() &&
               (before ? events[cursor].time < time : events[cursor].time <= time)) ++cursor;
        const auto* prior = previous;
        previous = cursor ? &events[cursor - 1].value : nullptr;
        if (!previous) return false;
        if (condition.test == Test::Changed) return continuous && prior && !values_equal(*previous, *prior);
        if (condition.test == Test::Unknown) return previous->has_unknown;
        if (previous->has_unknown) return false;
        const bool equal = previous->int_value == condition.target;
        return condition.test == Test::Equal ? equal : !equal;
    }
};

} // namespace

bool parse_phase(std::string_view phase) {
    if (phase == "before") return true;
    if (phase == "after") return false;
    usage("expected --phase before or after");
}

std::vector<Change>::const_iterator next_event(const std::vector<Change>& events, std::uint64_t time, bool before) {
    if (before) {
        return std::lower_bound(events.begin(), events.end(), time,
            [](const Change& change, std::uint64_t t) { return change.time < t; });
    }
    return std::upper_bound(events.begin(), events.end(), time,
        [](std::uint64_t t, const Change& change) { return t < change.time; });
}

ClockQuery parse_clock_query(ClockMode mode, int argc, char** argv) {
    ClockQuery query;
    query.mode = mode;
    const bool sample = mode == ClockMode::Sample;
    const bool find = mode == ClockMode::Find;
    std::string clock;
    std::unordered_set<std::string> options;
    for (int i = 3; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.empty()) usage("empty clock query argument");
        if (!arg.starts_with("--")) {
            query.selectors.push_back(arg);
            continue;
        }
        if (!options.insert(arg).second) usage("repeated option: " + arg);
        if (arg == "--compact") {
            query.compact = true;
            continue;
        }
        if (find && arg == "--first") continue;
        if (++i == argc || !*argv[i] || std::string_view(argv[i]).starts_with("--")) usage("missing value for " + arg);
        const std::string value = argv[i];
        if (arg == "--edge") query.edge = value;
        else if (arg == "--phase") query.before = parse_phase(value);
        else if (sample && arg == "--limit") query.limit = decimal_number(value);
        else if ((sample || find) && arg == "--begin") query.begin = value;
        else if ((sample || find) && arg == "--end") query.end = value;
        else if (!sample && arg == "--clock") clock = value;
        else if (!sample && arg == "--cycle-base") query.base = decimal_number(value);
        else if (!sample && arg == "--around-cycles") query.radius = decimal_number(value);
        else if (!sample && arg == "--after-reset") query.reset = value;
        else if (!sample && arg == "--reset-active") {
            if (value != "high" && value != "low") usage("expected --reset-active high or low");
            query.active_high = value == "high";
        } else if (mode == ClockMode::Context && arg == "--cycle") query.cycle = decimal_number(value);
        else if (find && arg == "--where") parse_conditions(query, value);
        else if (find && arg == "--unknown") query.conditions.push_back({value, Test::Unknown});
        else if (find && arg == "--consecutive") query.consecutive = decimal_number(value);
        else usage("unsupported clock query option: " + arg);
    }
    if (query.edge != "rising" && query.edge != "falling" && query.edge != "any") {
        usage("expected --edge rising, falling or any");
    }
    if (!sample && clock.empty()) usage("--clock is required");
    if (query.base > 1) usage("expected --cycle-base 0 or 1");
    if (query.reset.empty() && options.contains("--reset-active")) usage("--reset-active requires --after-reset");
    if (mode == ClockMode::Context && (!query.cycle || *query.cycle < query.base)) {
        usage("context requires --cycle N at or above the cycle base");
    }
    if (find && query.conditions.empty()) usage("find requires --where or --unknown");
    if (!query.limit || !query.consecutive) usage("counts for --limit and --consecutive must be positive");
    if (!sample) query.selectors.insert(query.selectors.begin(), clock);
    for (const auto& condition : query.conditions) {
        if (std::find(query.selectors.begin(), query.selectors.end(), condition.selector) == query.selectors.end()) {
            query.selectors.push_back(condition.selector);
        }
    }
    if (query.selectors.size() < 2) usage("select a clock and at least one target signal");
    if (!query.reset.empty()) query.selectors.push_back(query.reset);
    return query;
}

ClockEdges::ClockEdges(const Waveform& waveform, const ClockQuery& query)
    : begin(query_time(waveform, query.begin)),
      ticks_(waveform.changes_for_symbol(waveform.signals().front().symbol)), query_(query),
      end_(query.end ? query_time(waveform, *query.end) : std::numeric_limits<std::uint64_t>::max()),
      cycle_(query.base) {
    if (waveform.signals().size() < 2) usage("select a target other than the clock");
    if (begin > end_) usage("expected --begin <= --end");
    if (!query.reset.empty()) {
        const auto& signal = waveform.resolve_selector(query.reset);
        if (signal.width != 1 || signal.symbol == waveform.signals().front().symbol) {
            usage("expected a separate one-bit reset");
        }
        const auto& reset = waveform.changes_for_symbol(signal.symbol);
        const std::string direction = query.active_high ? "falling" : "rising";
        for (std::size_t i = 1; i < reset.size(); ++i) {
            if (edge_matches(direction, reset[i - 1].value, reset[i].value)) {
                release = reset[i].time;
                break;
            }
        }
        if (!release) usage("no reset release recorded; check --reset-active or omit --after-reset");
    }
    // Only sample can seek directly to begin. find preserves absolute cycle numbers.
    const auto origin = query.mode == ClockMode::Sample ? begin : release.value_or(0);
    const auto first = next_event(ticks_, origin, !(release && query.before));
    index_ = std::max<std::size_t>(1, first - ticks_.begin());
}

std::optional<ClockEdge> ClockEdges::next() {
    while (index_ < ticks_.size() && ticks_[index_].time <= end_) {
        const auto i = index_++;
        if (edge_matches(query_.edge, ticks_[i - 1].value, ticks_[i].value)) {
            return ClockEdge{cycle_++, ticks_[i].time};
        }
    }
    return std::nullopt;
}

ClockResult find_window(const Waveform& waveform, const ClockQuery& query, ClockEdges& edges) {
    ClockResult result;
    std::vector<BoundCondition> conditions;
    for (const auto& condition : query.conditions) {
        const auto& signal = waveform.resolve_selector(condition.selector);
        if (signal.type == "string" || signal.type == "real" || signal.type == "realtime") {
            usage("find conditions require logic signals: " + signal.path);
        }
        conditions.push_back({condition, waveform.changes_for_symbol(signal.symbol)});
    }

    const auto* reset = edges.release ? &waveform.changes_for_symbol(waveform.resolve_selector(query.reset).symbol)
                                      : nullptr;
    std::size_t reset_cursor = 0;
    bool enabled = false;
    std::uint64_t streak = 0;
    ClockEdge start{};
    while (const auto edge = edges.next()) {
        const auto current = *edge;
        if (current.time >= edges.begin) result.rows.push_back(current);
        if (result.match) {
            if (current.cycle - result.match->confirmed.cycle >= query.radius) break;
            continue;
        }

        // Suppress changes across reset, even for pulses between adjacent samples.
        bool continuous = enabled;
        if (reset) {
            const auto released_level = query.active_high ? 0u : 1u;
            while (reset_cursor < reset->size()) {
                const auto& event = (*reset)[reset_cursor];
                if (query.before ? event.time >= current.time : event.time > current.time) break;
                if (event.value.int_value != released_level) continuous = false;
                ++reset_cursor;
            }
            enabled = reset_cursor && (*reset)[reset_cursor - 1].value.int_value == released_level;
        } else {
            enabled = true;
        }
        bool match = query.cycle ? current.cycle == *query.cycle : enabled && current.time >= edges.begin;
        for (auto& condition : conditions) {
            if (!condition.evaluate(current.time, query.before, continuous)) match = false;
        }
        if (!match || !continuous) streak = 0;
        if (match) {
            if (streak == 0) start = current;
            if (++streak == query.consecutive) {
                result.match = ClockMatch{start, current};
                if (!query.radius) break;
                continue;
            }
        }
        if (result.rows.size() > query.radius) result.rows.pop_front();
    }
    if (!result.match) {
        if (query.cycle) usage("cycle outside the trace: " + std::to_string(*query.cycle));
        result.rows.clear();
    }
    return result;
}

} // namespace smartwave
