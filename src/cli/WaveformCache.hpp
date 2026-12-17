#pragma once

#include "smartwave/core/Waveform.hpp"

#include <filesystem>

namespace smartwave {

class WaveformCache {
public:
    WaveformCache(const std::filesystem::path& source, const std::vector<std::string>& selectors);
    std::optional<Waveform> load() const;
    void save(const Waveform& waveform) const;

private:
    std::filesystem::path source_;
    std::filesystem::path entry_;
    std::string identity_;
    std::string stamp_;
};

} // namespace smartwave
