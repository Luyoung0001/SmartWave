#include "ClockQuery.hpp"
#include "QueryTime.hpp"

#include "smartwave/core/Error.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <functional>
#include <limits>
#include <queue>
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

std::string signal_name(std::string_view name) {
    name = trim(name);
    if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char c) {
            return std::isalnum(c) || std::string_view("_.$[]:").find(c) != std::string_view::npos;
        })) invalid_condition(name);
    return std::string(name);
}

std::uint64_t positive_count(std::string_view text) {
    const auto count = decimal_number(trim(text));
    if (!count) usage("prev() and stable() require a positive cycle count");
    return count;
}

Operand parse_operand(std::string_view text) {
    text = trim(text);
    if (!text.starts_with("prev(") || !text.ends_with(')')) return {signal_name(text)};
    const auto args = text.substr(5, text.size() - 6);
    const auto comma = args.find(',');
    return {signal_name(args.substr(0, comma)),
            comma == args.npos ? 1 : positive_count(args.substr(comma + 1))};
}

Condition parse_term(std::string_view term) {
    const auto pos = term.find_first_of("!=");
    if (pos == term.npos) {
        const auto open = term.find('(');
        if (open == term.npos || term.starts_with("prev(")) return {parse_operand(term), Test::Equal, 1};
        if (!term.ends_with(')')) invalid_condition(term);
        const auto op = term.substr(0, open);
        const auto args = term.substr(open + 1, term.size() - open - 2);
        if (op == "stable") {
            const auto comma = args.find(',');
            if (comma == args.npos) invalid_condition(term);
            return {{signal_name(args.substr(0, comma))}, Test::Stable, positive_count(args.substr(comma + 1))};
        }
        const Operand input{signal_name(args)};
        if (op == "changed") return {input, Test::Changed};
        if (op == "unknown") return {input, Test::Unknown};
        if (op == "rose") return {input, Test::Rose};
        if (op == "fell") return {input, Test::Fell};
        invalid_condition(term);
    }
    if (term.starts_with('!')) return {parse_operand(term.substr(1)), Test::Equal, 0};
    const auto op = term.substr(pos, 2);
    if (op != "==" && op != "!=") invalid_condition(term);
    Condition result{parse_operand(term.substr(0, pos)), op == "==" ? Test::Equal : Test::NotEqual};
    auto rhs = trim(term.substr(pos + 2));
    if (rhs.empty()) invalid_condition(term);
    if (!std::isdigit(static_cast<unsigned char>(rhs.front()))) {
        result.right = parse_operand(rhs);
        return result;
    }
    int base = 10;
    if (rhs.starts_with("0x") || rhs.starts_with("0X")) base = 16;
    if (rhs.starts_with("0b") || rhs.starts_with("0B")) base = 2;
    if (base != 10) rhs.remove_prefix(2);
    const auto last = rhs.data() + rhs.size();
    const auto [end, ec] = std::from_chars(rhs.data(), last, result.target, base);
    if (ec != std::errc{} || end != last) invalid_condition(term);
    return result;
}

void parse_conditions(ClockQuery& query, std::string_view expression) {
    for (;;) {
        const auto split = expression.find("&&");
        query.conditions.push_back(parse_term(trim(expression.substr(0, split))));
        if (split == expression.npos) break;
        expression.remove_prefix(split + 2);
    }
}

const Signal& logic_signal(const Waveform& waveform, const Operand& operand) {
    const auto& signal = waveform.resolve_selector(operand.selector);
    if (signal.type == "string" || signal.type == "real" || signal.type == "realtime") {
        usage("find conditions require logic signals: " + signal.path);
    }
    return signal;
}

struct BoundCondition {
    const Condition& condition;
    SampleCursor left;
    std::optional<SampleCursor> right;
    const Value* previous = nullptr;
    std::uint64_t stable_count = 0;

    BoundCondition(const Waveform& waveform, const Condition& term, const Signal& signal, const Signal* other)
        : condition(term), left(waveform.changes_for_symbol(signal.symbol)) {
        if ((term.test == Test::Rose || term.test == Test::Fell) && signal.width != 1) {
            usage("rose() and fell() require a one-bit signal: " + signal.path);
        }
        if (other) {
            if (signal.width != other->width) usage("signal width mismatch: " + signal.path + " and " + other->path);
            right.emplace(waveform.changes_for_symbol(other->symbol));
        }
    }

    bool evaluate(const std::deque<ClockEdge>& history, bool before) {
        const auto& term = condition;
        if (term.left.delay >= history.size() || (term.right && term.right->delay >= history.size())) return false;
        const auto* current = left.sample(history[term.left.delay].time, before);
        const auto* prior = history.size() > 1 ? previous : nullptr;
        previous = current;
        if (!current) return false;
        switch (term.test) {
        case Test::Changed:
            return prior && !values_equal(*current, *prior);
        case Test::Unknown:
            return current->has_unknown;
        case Test::Rose:
            return prior && prior->int_value == 0 && current->int_value == 1;
        case Test::Fell:
            return prior && prior->int_value == 1 && current->int_value == 0;
        case Test::Stable:
            if (current->has_unknown) stable_count = 0;
            else if (prior && values_equal(*current, *prior)) ++stable_count;
            else stable_count = 1;
            return stable_count >= term.target;
        case Test::Equal:
        case Test::NotEqual:
            if (current->has_unknown) return false;
            bool equal = current->int_value == term.target;
            if (right) {
                const auto* other = right->sample(history[term.right->delay].time, before);
                if (!other || other->has_unknown) return false;
                equal = values_equal(*current, *other);
            }
            return term.test == Test::Equal ? equal : !equal;
        }
        return false;
    }
};

} // namespace

const Value* SampleCursor::sample(std::uint64_t time, bool before) {
    while (index_ < events_->size() &&
           (before ? (*events_)[index_].time < time : (*events_)[index_].time <= time)) ++index_;
    return index_ ? &(*events_)[index_ - 1].value : nullptr;
}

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
    const bool diff = mode == ClockMode::Diff;
    std::string clock;
    std::unordered_set<std::string> options;
    for (int i = diff ? 4 : 3; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.empty()) usage("empty clock query argument");
        if (!arg.starts_with("--")) {
            if (diff && !options.contains("--signals")) usage("list comparison targets after --signals");
            query.selectors.push_back(arg);
            continue;
        }
        if (!options.insert(arg).second) usage("repeated option: " + arg);
        if (arg == "--compact") {
            query.compact = true;
            continue;
        }
        if (arg == "--timeline" && (find || mode == ClockMode::Context)) {
            query.timeline = true;
            continue;
        }
        if ((find || diff) && arg == "--first") continue;
        if (diff && arg == "--signals") continue;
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
        else if (find && arg == "--unknown") query.conditions.push_back({{value}, Test::Unknown});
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
    if (diff) {
        if (query.selectors.empty()) usage("diff requires --signals followed by one or more targets");
        query.diff_signals = query.selectors;
    }
    if (!query.limit || !query.consecutive) usage("counts for --limit and --consecutive must be positive");
    if (!sample) query.selectors.insert(query.selectors.begin(), clock);
    auto select = [&](const std::string& name) {
        if (std::find(query.selectors.begin(), query.selectors.end(), name) == query.selectors.end()) {
            query.selectors.push_back(name);
        }
    };
    for (const auto& condition : query.conditions) {
        select(condition.left.selector);
        if (condition.right) select(condition.right->selector);
    }
    if (!find && query.selectors.size() < 2) usage("select a clock and at least one target signal");
    if (!query.reset.empty()) query.selectors.push_back(query.reset);
    return query;
}

ClockEdges::ClockEdges(const Waveform& waveform, const ClockQuery& query)
    : begin(query_time(waveform, query.begin)),
      ticks_(waveform.changes_for_symbol(waveform.signals().front().symbol)), query_(query),
      end_(query.end ? query_time(waveform, *query.end) : std::numeric_limits<std::uint64_t>::max()),
      cycle_(query.base) {
    if (query.mode != ClockMode::Find && waveform.signals().size() < 2) usage("select a target other than the clock");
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
    std::vector<std::uint64_t> delays;
    for (const auto& condition : query.conditions) {
        const auto& left = logic_signal(waveform, condition.left);
        const auto* right = condition.right ? &logic_signal(waveform, *condition.right) : nullptr;
        if (left.id == 0 || (right && right->id == 0)) result.include_clock = true;
        conditions.emplace_back(waveform, condition, left, right);
        if (condition.left.delay) delays.push_back(condition.left.delay);
        if (condition.right && condition.right->delay) delays.push_back(condition.right->delay);
    }
    std::sort(delays.begin(), delays.end(), std::greater<>());
    delays.erase(std::unique(delays.begin(), delays.end()), delays.end());
    const auto max_delay = delays.empty() ? 1 : delays.front();
    std::deque<ClockEdge> history;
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
        if (!conditions.empty()) {
            if (!continuous) history.clear();
            if (history.size() > max_delay) history.pop_back();
            history.push_front(current);
        }
        // Every term must advance, even when an earlier term failed on this edge.
        for (auto& condition : conditions) {
            if (!condition.evaluate(history, query.before)) match = false;
        }
        if (!match || !continuous) streak = 0;
        if (match) {
            if (streak == 0) {
                start = current;
                result.evidence.clear();
                for (auto delay : delays) result.evidence.push_back(history[delay]);
                if (!delays.empty()) result.evidence.push_back(current);
            }
            if (++streak == query.consecutive) {
                result.match = ClockMatch{start, current};
                if (!query.radius) break;
                continue;
            }
        }
        if (result.rows.size() > query.radius) {
            result.previous_edge_time = result.rows.front().time;
            result.rows.pop_front();
        }
    }
    if (!result.match) {
        if (query.cycle) usage("cycle outside the trace: " + std::to_string(*query.cycle));
        result.rows.clear();
        result.evidence.clear();
    }
    return result;
}

void visit_timeline(const Waveform& waveform, const ClockQuery& query, const ClockEdges& edges,
                    const ClockResult& result, const ChangeVisitor& visit) {
    if (result.rows.empty()) return;
    // Merge one cursor per path. Equal ticks retain per-signal order, with paths in column order.
    struct Cursor {
        const Signal* signal;
        const std::vector<Change>* events;
        std::size_t index;
        const Change& current() const { return (*events)[index]; }
    };
    auto later = [](const Cursor& a, const Cursor& b) {
        if (a.current().time != b.current().time) return a.current().time > b.current().time;
        return a.signal->id > b.signal->id;
    };
    std::priority_queue<Cursor, std::vector<Cursor>, decltype(later)> pending(later);
    for (const auto& signal : waveform.signals()) {
        if (signal.id == 0 && !result.include_clock) continue;
        const auto& changes = waveform.changes_for_symbol(signal.symbol);
        // Include the interval leading into the first displayed sample, even at radius zero.
        const auto first = result.previous_edge_time
            ? next_event(changes, *result.previous_edge_time, query.before)
            : next_event(changes, std::max(edges.begin, edges.release.value_or(0)), true);
        if (first != changes.end()) {
            pending.push({&signal, &changes, static_cast<std::size_t>(first - changes.begin())});
        }
    }
    for (const auto& row : result.rows) {
        while (!pending.empty()) {
            auto cursor = pending.top();
            const auto& change = cursor.current();
            if (query.before ? change.time >= row.time : change.time > row.time) break;
            pending.pop();
            const auto* prior = cursor.index ? &(*cursor.events)[cursor.index - 1].value : nullptr;
            if (!prior || !values_equal(*prior, change.value)) visit(row, *cursor.signal, prior, change);
            if (++cursor.index < cursor.events->size()) pending.push(cursor);
        }
    }
}

} // namespace smartwave
