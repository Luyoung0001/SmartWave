#include "WaveformDiff.hpp"

#include "smartwave/core/Error.hpp"

#include <set>

namespace smartwave {
namespace {

[[noreturn]] void invalid_diff(const std::string& message) {
    throw SmartWaveError(ErrorCode::UsageError, message,
        "Use a one-bit clock and matching logic signal widths in both traces.");
}

bool is_logic(const Signal& signal) {
    return signal.type != "string" && signal.type != "real" && signal.type != "realtime";
}

struct PairCursors {
    SampleCursor left;
    SampleCursor right;
};

} // namespace

DiffResult compare_waveforms(const Waveform& left, const Waveform& right, const ClockQuery& query) {
    ClockEdges left_edges(left, query);
    ClockEdges right_edges(right, query);
    for (const auto* clock : {&left.signals().front(), &right.signals().front()}) {
        if (clock->width != 1 || !is_logic(*clock)) invalid_diff("invalid diff clock: " + clock->path);
    }
    DiffResult result;
    result.left_release = left_edges.release;
    result.right_release = right_edges.release;
    std::vector<PairCursors> cursors;
    std::set<std::pair<std::uint32_t, std::uint32_t>> selected;
    // Resolve independently. Full paths and de-duplication can differ between catalogs.
    for (const auto& name : query.diff_signals) {
        const auto& a = left.resolve_selector(name);
        const auto& b = right.resolve_selector(name);
        if (!selected.emplace(a.id, b.id).second) continue;
        if (!is_logic(a) || !is_logic(b)) invalid_diff("expected a logic signal: " + name);
        if (a.width != b.width) {
            invalid_diff("width mismatch for " + name + ": " + std::to_string(a.width) +
                         " vs " + std::to_string(b.width));
        }
        result.signals.push_back({name, &a, &b});
        cursors.push_back({SampleCursor(left.changes_for_symbol(a.symbol)),
                           SampleCursor(right.changes_for_symbol(b.symbol))});
    }

    // Recycle rows so a long matching prefix uses only window-sized storage.
    for (;;) {
        const auto a = left_edges.next();
        const auto b = right_edges.next();
        if (!a && !b) break;
        result.rows.emplace_back();
        if (!result.first_cycle && result.rows.size() - 1 > query.radius) {
            std::swap(result.rows.front(), result.rows.back());
            result.rows.pop_front();
        }
        auto& row = result.rows.back();
        row.cycle = a ? a->cycle : b->cycle;
        row.left_time = a ? std::optional(a->time) : std::nullopt;
        row.right_time = b ? std::optional(b->time) : std::nullopt;
        row.left.resize(cursors.size());
        row.right.resize(cursors.size());
        for (std::size_t i = 0; i < cursors.size(); ++i) {
            const auto* x = a ? cursors[i].left.sample(a->time, query.before) : nullptr;
            const auto* y = b ? cursors[i].right.sample(b->time, query.before) : nullptr;
            row.left[i] = x;
            row.right[i] = y;
            if (result.first_cycle || !a || !b) continue;
            if (!x || !y) result.missing_samples = true;
            if (x && y ? !values_equal(*x, *y) : x != y) result.differences.push_back(i);
        }
        if (!result.first_cycle) {
            if (a && b) ++result.compared_cycles;
            if (!a || !b || !result.differences.empty()) result.first_cycle = row.cycle;
        }
        if (result.first_cycle && row.cycle - *result.first_cycle >= query.radius) break;
    }
    if (!result.first_cycle) result.rows.clear();
    return result;
}

} // namespace smartwave
