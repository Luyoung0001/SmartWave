#pragma once

#include "smartwave/core/Waveform.hpp"

#include <filesystem>

namespace smartwave {

class VcdParser {
public:
    Waveform parse(const std::filesystem::path& path) const;
};

} // namespace smartwave
