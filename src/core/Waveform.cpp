#include "smartwave/core/Waveform.hpp"

#include <algorithm>
#include <charconv>
#include <sstream>
#include <stdexcept>

namespace smartwave {

namespace {

bool is_logic_bits(std::string_view text) {
    if (text.empty()) {
        return false;
    }
    for (char ch : text) {
        if (ch != '0' && ch != '1' && ch != 'x' && ch != 'X' && ch != 'z' && ch != 'Z') {
            return false;
        }
    }
    return true;
}

std::string normalize_logic(std::string text) {
    for (char& ch : text) {
        if (ch == 'X') {
            ch = 'x';
        } else if (ch == 'Z') {
            ch = 'z';
        }
    }
    return text;
}

std::optional<std::uint64_t> parse_binary(std::string_view text) {
    if (text.empty() || text.size() > 64) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (char ch : text) {
        if (ch != '0' && ch != '1') {
            return std::nullopt;
        }
        value = (value << 1U) | static_cast<std::uint64_t>(ch == '1');
    }
    return value;
}

} // namespace

Value make_value(std::string text, std::uint32_t width) {
    text = normalize_logic(std::move(text));

    Value value;
    value.text = std::move(text);
    value.has_unknown = value.text.find('x') != std::string::npos || value.text.find('z') != std::string::npos;

    if (is_logic_bits(value.text)) {
        if (value.text.size() < width && !value.text.empty()) {
            const char msb = value.text.front();
            const char pad = (msb == 'x' || msb == 'z') ? msb : '0';
            value.text.insert(value.text.begin(), width - value.text.size(), pad);
        }
        if (value.text.size() <= width && !value.has_unknown) {
            value.int_value = parse_binary(value.text);
        }
    }

    return value;
}

std::string format_value(const Value& value) {
    if (value.has_unknown || !value.int_value.has_value()) {
        return value.text;
    }
    return std::to_string(*value.int_value);
}

bool values_equal(const Value& left, const Value& right) {
    if (left.int_value.has_value() && right.int_value.has_value()) {
        return left.int_value == right.int_value;
    }
    return left.text == right.text;
}

void Waveform::set_timescale(std::string text) {
    timescale_ = std::move(text);
}

void Waveform::add_signal(Signal signal) {
    signal.id = static_cast<std::uint32_t>(signals_.size());
    const auto id = signal.id;
    symbol_to_id_[signal.symbol] = id;
    path_to_id_[signal.path] = id;
    signals_.push_back(std::move(signal));
    changes_by_signal_.emplace_back();
}

void Waveform::add_change(std::uint64_t time, std::string_view symbol, std::string value_text) {
    const auto it = symbol_to_id_.find(std::string(symbol));
    if (it == symbol_to_id_.end()) {
        return;
    }

    const auto signal_id = it->second;
    const auto& signal = signals_.at(signal_id);
    Change change;
    change.time = time;
    change.signal_id = signal_id;
    change.value = make_value(std::move(value_text), signal.width);
    changes_by_signal_.at(signal_id).push_back(std::move(change));

    if (!saw_change_) {
        start_time_ = time;
        end_time_ = time;
        saw_change_ = true;
    } else {
        start_time_ = std::min(start_time_, time);
        end_time_ = std::max(end_time_, time);
    }
    ++change_count_;
}

void Waveform::finalize() {
    for (auto& changes : changes_by_signal_) {
        std::stable_sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) {
            return a.time < b.time;
        });
    }
}

const Signal* Waveform::find_signal(std::string_view path) const {
    const auto it = path_to_id_.find(std::string(path));
    if (it == path_to_id_.end()) {
        return nullptr;
    }
    return &signals_.at(it->second);
}

const Signal* Waveform::signal_by_id(std::uint32_t signal_id) const {
    if (signal_id >= signals_.size()) {
        return nullptr;
    }
    return &signals_.at(signal_id);
}

std::optional<Value> Waveform::value_at(std::uint32_t signal_id, std::uint64_t time) const {
    if (signal_id >= changes_by_signal_.size()) {
        return std::nullopt;
    }
    const auto& changes = changes_by_signal_[signal_id];
    const auto it = std::upper_bound(
        changes.begin(), changes.end(), time,
        [](std::uint64_t t, const Change& change) {
            return t < change.time;
        });
    if (it == changes.begin()) {
        return std::nullopt;
    }
    return std::prev(it)->value;
}

std::vector<std::pair<const Signal*, Value>> Waveform::snapshot(std::uint64_t time) const {
    std::vector<std::pair<const Signal*, Value>> rows;
    rows.reserve(signals_.size());
    for (const auto& signal : signals_) {
        auto value = value_at(signal.id, time);
        if (value.has_value()) {
            rows.emplace_back(&signal, std::move(*value));
        }
    }
    return rows;
}

std::vector<Change> Waveform::changes_of(std::uint32_t signal_id, std::optional<std::uint64_t> begin, std::optional<std::uint64_t> end) const {
    std::vector<Change> rows;
    if (signal_id >= changes_by_signal_.size()) {
        return rows;
    }
    const auto& changes = changes_by_signal_[signal_id];
    const auto first = begin.has_value()
        ? std::lower_bound(changes.begin(), changes.end(), *begin, [](const Change& change, std::uint64_t t) {
              return change.time < t;
          })
        : changes.begin();
    for (auto it = first; it != changes.end(); ++it) {
        if (end.has_value() && it->time > *end) {
            break;
        }
        rows.push_back(*it);
    }
    return rows;
}

std::optional<Change> Waveform::first_change_after(std::uint32_t signal_id, std::uint64_t time) const {
    if (signal_id >= changes_by_signal_.size()) {
        return std::nullopt;
    }
    const auto& changes = changes_by_signal_[signal_id];
    const auto it = std::upper_bound(
        changes.begin(), changes.end(), time,
        [](std::uint64_t t, const Change& change) {
            return t < change.time;
        });
    if (it == changes.end()) {
        return std::nullopt;
    }
    return *it;
}

std::vector<Interval> Waveform::intervals(std::uint32_t signal_id, std::optional<std::uint64_t> begin, std::optional<std::uint64_t> end) const {
    std::vector<Interval> rows;
    if (signal_id >= changes_by_signal_.size()) {
        return rows;
    }

    const auto begin_time = begin.value_or(start_time_);
    const auto end_time = end.value_or(end_time_);
    if (end_time < begin_time) {
        return rows;
    }

    auto current = value_at(signal_id, begin_time);
    auto cursor = begin_time;
    const auto& changes = changes_by_signal_[signal_id];
    const auto first = std::upper_bound(
        changes.begin(), changes.end(), begin_time,
        [](std::uint64_t t, const Change& change) {
            return t < change.time;
        });

    for (auto it = first; it != changes.end() && it->time <= end_time; ++it) {
        if (current.has_value() && it->time > cursor) {
            rows.push_back(Interval{cursor, it->time, signal_id, *current});
        }
        current = it->value;
        cursor = it->time;
    }

    if (current.has_value() && cursor <= end_time) {
        rows.push_back(Interval{cursor, end_time, signal_id, *current});
    }

    return rows;
}

std::vector<Interval> Waveform::intervals_where(std::uint32_t signal_id, const Value& target, std::optional<std::uint64_t> begin, std::optional<std::uint64_t> end) const {
    std::vector<Interval> rows;
    for (auto interval : intervals(signal_id, begin, end)) {
        if (values_equal(interval.value, target)) {
            rows.push_back(std::move(interval));
        }
    }
    return rows;
}

std::vector<const Signal*> Waveform::changed_between(std::uint64_t begin, std::uint64_t end) const {
    std::vector<const Signal*> rows;
    if (end < begin) {
        return rows;
    }
    for (const auto& signal : signals_) {
        const auto& changes = changes_by_signal_[signal.id];
        const auto it = std::lower_bound(changes.begin(), changes.end(), begin, [](const Change& change, std::uint64_t t) {
            return change.time < t;
        });
        if (it != changes.end() && it->time <= end) {
            rows.push_back(&signal);
        }
    }
    return rows;
}

} // namespace smartwave
