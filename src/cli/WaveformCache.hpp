#pragma once

#include "smartwave/core/Waveform.hpp"

#include <filesystem>
#include <span>

namespace smartwave {

class WaveformCache {
public:
    explicit WaveformCache(const std::filesystem::path& source);
    std::optional<Waveform> load(const std::vector<std::string>& selectors);
    bool restore(Waveform& waveform, const Signal& signal);
    bool unchanged() const;
    void save(const Waveform& waveform) const;

private:
    std::filesystem::path entry_path(const std::string& identity) const;
    std::string signal_identity(const Signal& signal) const;
    std::string selector_identity(const std::string& selector) const;
    bool load_signal(Waveform& waveform, const Signal& signal) const;
    std::optional<Waveform> read_entry(const std::string& identity, const Signal* target = nullptr) const;
    bool write_entry(const std::string& identity, const Waveform& waveform, std::span<const Signal> signals) const;

    std::filesystem::path source_;
    std::filesystem::path directory_;
    std::string identity_;
    std::string stamp_;
    std::vector<std::string> unresolved_;
    std::vector<std::uint32_t> missing_;
    std::size_t hits_ = 0;
};

} // namespace smartwave
