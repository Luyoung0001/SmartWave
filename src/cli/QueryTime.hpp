#pragma once

#include "smartwave/core/Waveform.hpp"

namespace smartwave {

std::uint64_t decimal_number(std::string_view text);
std::uint64_t query_time(const Waveform& waveform, std::string_view text, bool legacy_bases = false);

} // namespace smartwave
