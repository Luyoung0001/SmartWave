#pragma once

#include "smartwave/core/Waveform.hpp"

#include <deque>
#include <functional>

namespace smartwave {

enum class ClockMode { Sample, Context, Find, Diff };
enum class Test { Equal, NotEqual, Changed, Unknown, Rose, Fell, Stable };

struct Operand {
    std::string selector;
    std::uint64_t delay = 0;
};

struct Condition {
    Operand left;
    Test test;
    std::uint64_t target = 0;
    std::optional<Operand> right = std::nullopt;
};

struct ClockQuery {
    ClockMode mode = ClockMode::Sample;
    std::vector<std::string> selectors;
    std::vector<std::string> diff_signals;
    std::string edge = "rising";
    bool before = false;
    bool compact = false;
    bool timeline = false;
    std::string begin = "0";
    std::optional<std::string> end;
    std::uint64_t limit = 32;
    std::optional<std::uint64_t> cycle;
    std::uint64_t base = 0;
    std::uint64_t radius = 2;
    std::string reset;
    bool active_high = false;
    std::vector<Condition> conditions;
    std::uint64_t consecutive = 1;
};

struct ClockEdge {
    std::uint64_t cycle;
    std::uint64_t time;
};

class ClockEdges {
public:
    ClockEdges(const Waveform& waveform, const ClockQuery& query);
    std::optional<ClockEdge> next();

    std::uint64_t begin;
    std::optional<std::uint64_t> release;

private:
    const std::vector<Change>& ticks_;
    const ClockQuery& query_;
    std::uint64_t end_;
    std::uint64_t cycle_;
    std::size_t index_;
};

// Advance monotonically through an immutable signal, including same-tick updates.
class SampleCursor {
public:
    explicit SampleCursor(const std::vector<Change>& events) : events_(&events) {}
    const Value* sample(std::uint64_t time, bool before);

private:
    const std::vector<Change>* events_;
    std::size_t index_ = 0;
};

struct ClockMatch {
    ClockEdge start;
    ClockEdge confirmed;
};

struct ClockResult {
    bool include_clock = false;
    std::optional<ClockMatch> match;
    std::optional<std::uint64_t> previous_edge_time;
    std::deque<ClockEdge> rows;
    std::vector<ClockEdge> evidence;
};

bool parse_phase(std::string_view phase);
std::vector<Change>::const_iterator next_event(const std::vector<Change>& events, std::uint64_t time, bool before);
ClockQuery parse_clock_query(ClockMode mode, int argc, char** argv);
ClockResult find_window(const Waveform& waveform, const ClockQuery& query, ClockEdges& edges);
using ChangeVisitor = std::function<void(ClockEdge, const Signal&, const Value*, const Change&)>;
void visit_timeline(const Waveform& waveform, const ClockQuery& query, const ClockEdges& edges,
                    const ClockResult& result, const ChangeVisitor& visit);

} // namespace smartwave
