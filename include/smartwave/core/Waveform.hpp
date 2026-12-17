#pragma once

#include "smartwave/core/Signal.hpp"
#include "smartwave/core/Value.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace smartwave {

struct Change {
    std::uint64_t time = 0;
    std::uint32_t signal_id = 0;
    Value value;
};

struct Interval {
    std::uint64_t begin_time = 0;
    std::uint64_t end_time = 0;
    std::uint32_t signal_id = 0;
    Value value;
};

class Waveform {
public:
    // Called once per selected symbol. Return true if its events and bounds were restored.
    using RestoreSignal = std::function<bool(Waveform&, const Signal&)>;
    void set_timescale(std::string text);
    void add_signal(Signal signal);
    const Signal& resolve_selector(const std::string& selector) const;
    // Build a fresh catalog before reading events, in selector order.
    Waveform selected_catalog(const std::vector<std::string>& selectors) const;
    std::vector<std::uint32_t> pending_signals(const RestoreSignal& restore);
    void note_time(std::uint64_t time);
    void add_change(std::uint64_t time, std::string_view symbol, std::string_view value_text);
    // Same semantics as add_change but skips the symbol → id lookup. Used by
    // parsers that already track signal ids natively (e.g. FST handles).
    void add_change_by_id(std::uint64_t time, std::uint32_t signal_id, std::string_view value_text);
    // Adds an MSB-first packed bit stream such as libfst's binary value form.
    void add_packed_change_by_id(std::uint64_t time, std::uint32_t signal_id, std::string_view packed_value);
    void finalize();

    const std::string& timescale() const { return timescale_; }
    bool has_timescale() const { return has_timescale_; }
    std::uint64_t start_time() const { return start_time_; }
    std::uint64_t end_time() const { return end_time_; }
    std::uint64_t duration_ticks() const { return end_time_ >= start_time_ ? end_time_ - start_time_ : 0; }
    std::size_t change_count() const { return change_count_; }

    const std::vector<Signal>& signals() const { return signals_; }
    const std::vector<std::vector<Change>>& changes_by_signal() const { return changes_by_signal_; }
    const std::vector<Change>& changes_for_symbol(const std::string& symbol) const {
        return changes_by_signal_.at(symbol_to_id_.at(symbol));
    }

    const Signal* find_signal(std::string_view path) const;
    const Signal* signal_by_id(std::uint32_t signal_id) const;

    std::optional<Value> value_at(std::uint32_t signal_id, std::uint64_t time) const;
    std::vector<std::pair<const Signal*, Value>> snapshot(std::uint64_t time) const;
    std::vector<Change> changes_of(std::uint32_t signal_id, std::optional<std::uint64_t> begin, std::optional<std::uint64_t> end) const;
    std::optional<Change> first_change_after(std::uint32_t signal_id, std::uint64_t time) const;
    std::vector<Interval> intervals(std::uint32_t signal_id, std::optional<std::uint64_t> begin, std::optional<std::uint64_t> end) const;
    std::vector<Interval> intervals_where(std::uint32_t signal_id, const Value& target, std::optional<std::uint64_t> begin, std::optional<std::uint64_t> end) const;
    std::vector<const Signal*> changed_between(std::uint64_t begin, std::uint64_t end) const;

private:
    friend class WaveformCache;
    void add_change_value_by_id(std::uint64_t time, std::uint32_t signal_id, Value value);

    std::string timescale_ = "1ps";
    bool has_timescale_ = false;
    std::uint64_t start_time_ = 0;
    std::uint64_t end_time_ = 0;
    bool saw_time_ = false;
    bool changes_are_sorted_ = true;
    std::size_t change_count_ = 0;

    std::vector<Signal> signals_;
    std::vector<std::vector<Change>> changes_by_signal_;
    std::unordered_map<std::string, std::uint32_t> symbol_to_id_;
    std::unordered_map<std::string, std::uint32_t> path_to_id_;
};

bool edge_matches(const std::string& edge_type, const Value& previous, const Value& current);
bool values_equal(const Value& left, const Value& right);

} // namespace smartwave
