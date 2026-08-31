#include "smartwave/vcd/VcdParser.hpp"

#include <cassert>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <utility>

namespace {

const smartwave::Signal& require_signal(const smartwave::Waveform& waveform, const char* path) {
    const auto* signal = waveform.find_signal(path);
    assert(signal != nullptr);
    return *signal;
}

std::uint64_t require_int(const std::optional<smartwave::Value>& value) {
    assert(value.has_value());
    assert(value->int_value.has_value());
    return *value->int_value;
}

} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);

    const auto wide_low = smartwave::make_value("101", 65);
    assert(wide_low.text.size() == 9);
    assert(wide_low.int_value == 5);
    assert(smartwave::text_of(wide_low) == std::string(62, '0') + "101");

    const std::string high_bit = "1" + std::string(64, '0');
    const auto wide_high = smartwave::make_value(high_bit, 65);
    assert(!wide_high.int_value.has_value());
    assert(smartwave::text_of(wide_high) == high_bit);

    const auto wide_unknown = smartwave::make_value("X1", 65);
    assert(wide_unknown.has_unknown);
    assert(wide_unknown.text == std::string(64, 'x') + "1");

    smartwave::Waveform packed_waveform;
    smartwave::Signal packed_signal;
    packed_signal.symbol = "p";
    packed_signal.name = "packed";
    packed_signal.path = "packed";
    packed_signal.width = 65;
    packed_waveform.add_signal(std::move(packed_signal));
    std::string fst_packed_low(9, '\0');
    fst_packed_low[7] = static_cast<char>(0x02);
    fst_packed_low[8] = static_cast<char>(0x80); // FST left-aligns the 65-bit stream across bytes.
    packed_waveform.add_packed_change_by_id(0, 0, fst_packed_low);
    packed_waveform.finalize();
    const auto packed_low = packed_waveform.value_at(0, 0);
    assert(require_int(packed_low) == 5);
    assert(smartwave::text_of(*packed_low) == std::string(62, '0') + "101");

    smartwave::Waveform out_of_order;
    smartwave::Signal unordered_signal;
    unordered_signal.symbol = "!";
    unordered_signal.name = "unordered";
    unordered_signal.path = "unordered";
    out_of_order.add_signal(std::move(unordered_signal));
    out_of_order.add_change_by_id(20, 0, "1");
    out_of_order.add_change_by_id(10, 0, "0");
    out_of_order.finalize();
    const auto sorted_changes = out_of_order.changes_of(0, 0, 30);
    assert(sorted_changes.size() == 2);
    assert(sorted_changes[0].time == 10);
    assert(sorted_changes[1].time == 20);

    const auto waveform = smartwave::VcdParser{}.parse(std::filesystem::path(argv[1]));

    assert(waveform.timescale() == "1ns");
    assert(waveform.start_time() == 0);
    assert(waveform.end_time() == 30);
    assert(waveform.duration_ticks() == 30);
    assert(waveform.signals().size() == 5);
    assert(waveform.change_count() == 17);

    const auto& state = require_signal(waveform, "tb.state");
    const auto& data = require_signal(waveform, "tb.data");
    const auto& ready = require_signal(waveform, "tb.ready");

    assert(state.width == 4);
    assert(data.width == 8);

    assert(require_int(waveform.value_at(state.id, 12)) == 5);
    assert(require_int(waveform.value_at(data.id, 15)) == 17);
    assert(require_int(waveform.value_at(ready.id, 14)) == 0);
    assert(require_int(waveform.value_at(ready.id, 15)) == 1);

    const auto snapshot = waveform.snapshot(15);
    assert(snapshot.size() == 5);

    const auto state_changes = waveform.changes_of(state.id, 0, 30);
    assert(state_changes.size() == 4);
    assert(state_changes[1].time == 10);
    assert(state_changes[1].value.int_value == 5);

    const auto state_intervals = waveform.intervals(state.id, 0, 30);
    assert(state_intervals.size() == 4);
    assert(state_intervals[1].begin_time == 10);
    assert(state_intervals[1].end_time == 20);
    assert(state_intervals[1].value.int_value == 5);

    const auto target = smartwave::make_value("0101", state.width);
    const auto state_is_five = waveform.intervals_where(state.id, target, 0, 30);
    assert(state_is_five.size() == 2);
    assert(state_is_five[0].begin_time == 10);
    assert(state_is_five[0].end_time == 20);
    assert(state_is_five[1].begin_time == 25);
    assert(state_is_five[1].end_time == 30);

    const auto first_after_20 = waveform.first_change_after(state.id, 20);
    assert(first_after_20.has_value());
    assert(first_after_20->time == 25);
    assert(first_after_20->value.int_value == 5);

    const auto changed = waveform.changed_between(11, 16);
    assert(changed.size() == 1);
    assert(changed[0]->path == "tb.ready");

    std::cout << "core waveform queries passed\n";
    return 0;
}
