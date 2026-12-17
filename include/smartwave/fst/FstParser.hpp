#pragma once

#include "smartwave/core/Waveform.hpp"

#include <filesystem>

namespace smartwave {

class FstParser {
public:
    Waveform parse(const std::filesystem::path& path, const std::vector<std::string>& selectors = {},
                   const Waveform::RestoreSignal& restore = {}) const;
};

} // namespace smartwave
