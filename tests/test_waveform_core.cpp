#include "smartwave/vcd/VcdParser.hpp"

#include <cassert>
#include <cstdint>
#include <filesystem>
#include <iostream>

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
