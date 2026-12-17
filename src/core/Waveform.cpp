#include "smartwave/core/Waveform.hpp"
#include "smartwave/core/Error.hpp"

#include <algorithm>
#include <charconv>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace smartwave {

namespace {

Value make_literal_value(std::string_view text, std::uint32_t width) {
    Value value;
    value.width = width;

    bool has_unknown = false;
    bool logic_only = !text.empty();
    for (char ch : text) {
        if (ch == 'x' || ch == 'X' || ch == 'z' || ch == 'Z') {
            has_unknown = true;
        } else if (ch != '0' && ch != '1') {
            logic_only = false;
        }
    }

    value.has_unknown = has_unknown;
    value.text.reserve(text.size());
    if (logic_only && text.size() < width) {
        const char msb = text.front();
        const char raw_pad = (msb == 'x' || msb == 'X' || msb == 'z' || msb == 'Z') ? msb : '0';
        const char pad = (raw_pad == 'X') ? 'x' : (raw_pad == 'Z') ? 'z' : raw_pad;
        value.text.assign(width - text.size(), pad);
    }
    for (char ch : text) {
        value.text.push_back((ch == 'X') ? 'x' : (ch == 'Z') ? 'z' : ch);
    }
    return value;
}

Value make_packed_value(std::string_view packed_value, std::uint32_t width) {
    Value value;
    value.width = width;

    const std::size_t n_bytes = static_cast<std::size_t>((width + 7U) / 8U);
    if (packed_value.size() < n_bytes) {
        throw std::invalid_argument("packed value is shorter than its declared width");
    }

    const auto* input = reinterpret_cast<const unsigned char*>(packed_value.data());
    const auto padding = static_cast<unsigned int>((8U - (width % 8U)) % 8U);
    if (width <= 64) {
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < n_bytes; ++i) {
            v = (v << 8U) | input[i];
        }
        value.int_value = padding == 0 ? v : v >> padding;
        return value;
    }

    value.text.resize(n_bytes);
    auto* output = reinterpret_cast<unsigned char*>(value.text.data());
    if (padding == 0) {
        std::copy_n(input, n_bytes, output);
    } else {
        output[0] = static_cast<unsigned char>(input[0] >> padding);
        for (std::size_t i = 1; i < n_bytes; ++i) {
            output[i] = static_cast<unsigned char>(
                (input[i - 1] << (8U - padding)) | (input[i] >> padding));
        }
    }

    bool fits_in_u64 = true;
    for (std::size_t i = 0; i + 8 < n_bytes; ++i) {
        if (output[i] != 0) {
            fits_in_u64 = false;
            break;
        }
    }
    if (fits_in_u64) {
        std::uint64_t v = 0;
        const std::size_t lo_start = n_bytes > 8 ? n_bytes - 8 : 0;
        for (std::size_t i = lo_start; i < n_bytes; ++i) {
            v = (v << 8U) | output[i];
        }
        value.int_value = v;
    }
    return value;
}

} // namespace

Value make_value(std::string_view text, std::uint32_t width) {
    Value value;
    value.width = width;

    if (text.empty()) {
        return make_literal_value(text, width);
    }

    if (width <= 64) {
        std::uint64_t v = 0;
        for (char ch : text) {
            if (ch != '0' && ch != '1') {
                return make_literal_value(text, width);
            }
            v = (v << 1U) | static_cast<std::uint64_t>(ch - '0');
        }
        value.int_value = v;
        return value;
    }

    const std::size_t n_bytes = static_cast<std::size_t>((width + 7U) / 8U);
    value.text.assign(n_bytes, '\0');
    auto* packed = reinterpret_cast<unsigned char*>(value.text.data());
    const std::uint32_t input_bits = static_cast<std::uint32_t>(text.size());
    bool fits_in_u64 = true;

    for (std::uint32_t i = 0; i < input_bits; ++i) {
        const char ch = text[i];
        if (ch != '0' && ch != '1') {
            return make_literal_value(text, width);
        }
        if (ch == '0') {
            continue;
        }

        const std::uint32_t bit_pos = input_bits - 1 - i;
        const std::size_t byte_idx = n_bytes - 1 - (bit_pos / 8);
        packed[byte_idx] |= static_cast<unsigned char>(1U << (bit_pos % 8));
        fits_in_u64 = fits_in_u64 && bit_pos < 64;
    }

    if (fits_in_u64) {
        std::uint64_t v = 0;
        const std::size_t lo_start = (n_bytes >= 8) ? n_bytes - 8 : 0;
        for (std::size_t i = lo_start; i < n_bytes; ++i) {
            v = (v << 8U) | packed[i];
        }
        value.int_value = v;
    }

    return value;
}

std::string text_of(const Value& value) {
    if (value.has_unknown) {
        return value.text;
    }
    const std::uint32_t width = value.width == 0
        ? static_cast<std::uint32_t>(value.text.size() * 8U)
        : value.width;

    if (width <= 64) {
        if (!value.int_value.has_value()) {
            return value.text; // legacy fallthrough
        }
        std::string out(width, '0');
        const std::uint64_t v = *value.int_value;
        for (std::uint32_t i = 0; i < width; ++i) {
            if ((v >> i) & 1U) {
                out[width - 1 - i] = '1';
            }
        }
        return out;
    }

    // Wide bus: unpack from packed bytes.
    const auto* packed = reinterpret_cast<const unsigned char*>(value.text.data());
    const std::size_t n_bytes = value.text.size();
    std::string out(width, '0');
    for (std::uint32_t i = 0; i < width; ++i) {
        const std::uint32_t bit_pos = width - 1 - i;
        const std::size_t byte_idx_from_low = bit_pos / 8;
        if (byte_idx_from_low >= n_bytes) {
            continue;
        }
        const std::size_t byte_idx = n_bytes - 1 - byte_idx_from_low;
        if ((packed[byte_idx] >> (bit_pos % 8)) & 1U) {
            out[i] = '1';
        }
    }
    return out;
}

std::string format_value(const Value& value) {
    if (value.has_unknown || !value.int_value.has_value()) {
        return text_of(value);
    }
    return std::to_string(*value.int_value);
}

bool values_equal(const Value& left, const Value& right) {
    if (left.has_unknown != right.has_unknown) {
        return false;
    }
    if (left.int_value.has_value() && right.int_value.has_value()) {
        return *left.int_value == *right.int_value;
    }
    if (left.int_value.has_value() != right.int_value.has_value()) {
        return false;
    }
    return left.text == right.text;
}

bool edge_matches(const std::string& edge_type, const Value& previous, const Value& current) {
    if (values_equal(previous, current)) {
        return false;
    }
    if (edge_type == "any") {
        return true;
    }
    if (!previous.int_value.has_value() || !current.int_value.has_value()) {
        return false;
    }
    if (edge_type == "rising") {
        return *previous.int_value == 0 && *current.int_value == 1;
    }
    if (edge_type == "falling") {
        return *previous.int_value == 1 && *current.int_value == 0;
    }
    return false;
}

void Waveform::set_timescale(std::string text) {
    has_timescale_ = true;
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

const Signal& Waveform::resolve_selector(const std::string& selector) const {
    const bool exact = find_signal(selector) != nullptr;
    const auto suffix = "." + selector;
    const Signal* match = nullptr;
    std::size_t count = 0;
    std::string candidates;
    for (const auto& signal : signals_) {
        if (exact ? signal.path != selector : !signal.path.ends_with(suffix)) {
            continue;
        }
        match = &signal;
        if (++count <= 5) {
            if (count > 1) candidates += ", ";
            candidates += signal.path;
        }
    }
    if (!match) {
        const auto leaf = selector.substr(selector.rfind('.') + 1);
        std::string suggestions;
        std::size_t suggested = 0;
        for (const auto& signal : signals_) {
            if (leaf.empty() || signal.name.find(leaf) == std::string::npos) continue;
            if (!suggestions.empty()) suggestions += ", ";
            suggestions += signal.path;
            if (++suggested == 5) break;
        }
        throw SmartWaveError(ErrorCode::SignalNotFound, "signal not found: " + selector,
            suggestions.empty() ? "Check spelling and case, or query the signals table with LIKE and LIMIT."
                                : "Check these possible paths: " + suggestions);
    }
    if (count > 1) {
        throw SmartWaveError(ErrorCode::SignalAmbiguous,
            selector + " matches " + std::to_string(count) + " signals",
            (exact ? "Duplicate paths in the trace: " : "Use a full path: ") +
            candidates + (count > 5 ? ", ..." : ""));
    }
    return *match;
}

Waveform Waveform::selected_catalog(const std::vector<std::string>& selectors) const {
    Waveform selected;
    if (has_timescale_) selected.set_timescale(timescale_);
    for (const auto& selector : selectors) {
        const auto& match = resolve_selector(selector);
        if (!selected.find_signal(match.path)) {
            selected.add_signal(match);
        }
    }
    return selected;
}

std::vector<std::uint32_t> Waveform::pending_signals(const RestoreSignal& restore) {
    std::vector<std::uint32_t> pending;
    // The last selected alias owns the events. All aliases read them through changes_for_symbol.
    for (const auto& signal : signals_) {
        if (symbol_to_id_.at(signal.symbol) != signal.id) continue;
        if (!restore || !restore(*this, signal)) pending.push_back(signal.id);
    }
    return pending;
}

void Waveform::add_change(std::uint64_t time, std::string_view symbol, std::string_view value_text) {
    const auto it = symbol_to_id_.find(std::string(symbol));
    if (it == symbol_to_id_.end()) {
        return;
    }
    add_change_by_id(time, it->second, value_text);
}

void Waveform::add_change_by_id(std::uint64_t time, std::uint32_t signal_id, std::string_view value_text) {
    if (signal_id >= signals_.size()) {
        return;
    }
    add_change_value_by_id(time, signal_id, make_value(value_text, signals_[signal_id].width));
}

void Waveform::add_packed_change_by_id(std::uint64_t time, std::uint32_t signal_id, std::string_view packed_value) {
    if (signal_id >= signals_.size()) {
        return;
    }
    add_change_value_by_id(time, signal_id, make_packed_value(packed_value, signals_[signal_id].width));
}

void Waveform::add_change_value_by_id(std::uint64_t time, std::uint32_t signal_id, Value value) {
    Change change;
    change.time = time;
    change.signal_id = signal_id;
    change.value = std::move(value);
    auto& changes = changes_by_signal_[signal_id];
    if (!changes.empty() && changes.back().time > time) {
        changes_are_sorted_ = false;
    }
    changes.push_back(std::move(change));

    note_time(time);
    ++change_count_;
}

void Waveform::note_time(std::uint64_t time) {
    if (!saw_time_) {
        start_time_ = time;
        end_time_ = time;
        saw_time_ = true;
    } else {
        start_time_ = std::min(start_time_, time);
        end_time_ = std::max(end_time_, time);
    }
}

void Waveform::finalize() {
    if (changes_are_sorted_) {
        return;
    }
    for (auto& changes : changes_by_signal_) {
        std::stable_sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) {
            return a.time < b.time;
        });
    }
    changes_are_sorted_ = true;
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
