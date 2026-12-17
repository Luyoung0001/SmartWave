#pragma once

#include "ClockQuery.hpp"

namespace smartwave {

struct DiffSignal {
    std::string selector;
    const Signal* left;
    const Signal* right;
};

struct DiffRow {
    std::uint64_t cycle;
    std::optional<std::uint64_t> left_time;
    std::optional<std::uint64_t> right_time;
    std::vector<const Value*> left;
    std::vector<const Value*> right;
};

// Signal and value pointers borrow the two input waveforms.
struct DiffResult {
    std::vector<DiffSignal> signals;
    std::uint64_t compared_cycles = 0;
    std::optional<std::uint64_t> left_release;
    std::optional<std::uint64_t> right_release;
    std::optional<std::uint64_t> first_cycle;
    std::vector<std::size_t> differences;
    std::deque<DiffRow> rows;
    bool missing_samples = false;
};

DiffResult compare_waveforms(const Waveform& left, const Waveform& right, const ClockQuery& query);

} // namespace smartwave
