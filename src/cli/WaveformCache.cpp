#include "WaveformCache.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <new>
#include <string_view>
#include <unordered_set>

namespace smartwave {
namespace {

// Local, native-endian format. Bump the version if either parsing or storage changes.
constexpr std::string_view version = "smartwave-3";
constexpr std::string_view selector_prefix = "selector:";
constexpr std::size_t max_entry_size = 256ULL * 1024 * 1024;
constexpr std::size_t event_header = sizeof(std::uint64_t) + sizeof(std::uint8_t) + sizeof(std::uint32_t);

void trace(const char* status) {
    if (std::getenv("SMARTWAVE_CACHE_DEBUG")) std::cerr << "smartwave cache: " << status << '\n';
}

void trace_selection(std::size_t hits, std::size_t missing, bool cached_catalog) {
    if (!std::getenv("SMARTWAVE_CACHE_DEBUG")) return;
    const char* status = !missing ? "hit" : hits ? "partial miss" : "miss";
    std::cerr << "smartwave cache: " << status << " reused=" << hits << " parsed=" << missing
              << " catalog=" << (cached_catalog ? "cached" : "source") << '\n';
}

std::string source_stamp(const std::filesystem::path& source) {
    struct stat st {};
    if (::stat(source.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || ::access(source.c_str(), R_OK) != 0) {
        return {};
    }
    return std::to_string(st.st_dev) + ":" + std::to_string(st.st_ino) + ":" +
           std::to_string(st.st_size) + ":" + std::to_string(st.st_mtim.tv_sec) + ":" +
           std::to_string(st.st_mtim.tv_nsec) + ":" + std::to_string(st.st_ctim.tv_sec) + ":" +
           std::to_string(st.st_ctim.tv_nsec);
}

struct InvalidEntry {};

struct Mapping {
    void* data;
    std::size_t size;
    ~Mapping() {
        if (data != MAP_FAILED) ::munmap(data, size);
    }
};

struct Reader {
    std::string_view bytes;

    template<typename T>
    T number() {
        if (bytes.size() < sizeof(T)) throw InvalidEntry{};
        T n;
        std::memcpy(&n, bytes.data(), sizeof(T));
        bytes.remove_prefix(sizeof(T));
        return n;
    }

    std::string text() {
        const auto size = number<std::uint32_t>();
        if (size > bytes.size()) throw InvalidEntry{};
        std::string result(bytes.substr(0, size));
        bytes.remove_prefix(size);
        return result;
    }
};

struct Writer {
    std::string bytes;

    template<typename T>
    void number(T n) {
        bytes.append(reinterpret_cast<const char*>(&n), sizeof(T));
    }

    void text(const std::string& s) {
        if (bytes.size() + sizeof(std::uint32_t) + s.size() > max_entry_size) throw InvalidEntry{};
        number<std::uint32_t>(s.size());
        bytes.append(s);
    }
};

std::uint32_t checksum(std::string_view bytes) {
    return ::crc32(0, reinterpret_cast<const Bytef*>(bytes.data()), bytes.size());
}

bool publish(const std::filesystem::path& entry, std::string_view bytes) {
    auto tmp = entry.string() + ".XXXXXX";
    const int fd = ::mkstemp(tmp.data());
    if (fd < 0) return false;
    while (!bytes.empty()) {
        const auto written = ::write(fd, bytes.data(), bytes.size());
        if (written <= 0) break;
        bytes.remove_prefix(written);
    }
    if (::close(fd) == 0 && bytes.empty() && ::rename(tmp.c_str(), entry.c_str()) == 0) return true;
    ::unlink(tmp.c_str());
    return false;
}

} // namespace

WaveformCache::WaveformCache(const std::filesystem::path& source) {
    const auto* dir = std::getenv("SMARTWAVE_CACHE_DIR");
    if (!dir || !*dir) return;
    std::error_code ec;
    source_ = std::filesystem::absolute(source, ec);
    if (ec) return;
    stamp_ = source_stamp(source_);
    if (stamp_.empty()) return;
    ::mkdir(dir, 0700);
    struct stat st {};
    if (::lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 0077)) {
        trace("disabled (use a private directory with mode 0700)");
        return;
    }
    directory_ = dir;
    identity_ = version;
    identity_ += '\0';
    identity_ += source_.string();
}

std::string WaveformCache::signal_identity(const Signal& signal) const {
    return identity_ + '\0' + std::to_string(signal.width) + '\0' + signal.symbol;
}

std::string WaveformCache::selector_identity(const std::string& selector) const {
    return std::string(selector_prefix) + identity_ + '\0' + selector;
}

std::filesystem::path WaveformCache::entry_path(const std::string& identity) const {
    // Hash only for the filename. Compare the full identity before using the data.
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char ch : identity) hash = (hash ^ ch) * 1099511628211ULL;
    const auto suffix = identity.starts_with(selector_prefix) ? ".swi" : ".swc";
    return directory_ / ("smartwave-" + std::to_string(hash) + suffix);
}

bool WaveformCache::unchanged() const {
    return directory_.empty() || source_stamp(source_) == stamp_;
}

std::optional<Waveform> WaveformCache::load(const std::vector<std::string>& selectors) {
    if (directory_.empty()) return std::nullopt;
    if (selectors.empty()) {
        auto cached = read_entry(identity_);
        if (!unchanged()) return std::nullopt;
        trace(cached ? "hit" : "miss");
        return cached;
    }

    // Only trust spellings previously resolved against this exact source revision.
    // Resolving a new suffix against the cached subset could hide an ambiguity.
    Waveform selected;
    for (const auto& selector : selectors) {
        auto index = read_entry(selector_identity(selector));
        if (!index || index->signals().size() != 1) {
            unresolved_.push_back(selector);
            continue;
        }
        const auto& signal = index->signals().front();
        if (!selected.find_signal(signal.path)) selected.add_signal(signal);
        if (index->has_timescale()) selected.set_timescale(index->timescale());
    }
    if (!unresolved_.empty()) return std::nullopt;

    std::size_t hits = 0;
    const auto pending = selected.pending_signals([&](Waveform& wave, const Signal& signal) {
        if (!load_signal(wave, signal)) return false;
        ++hits;
        return true;
    });
    if (!pending.empty() || !unchanged()) return std::nullopt;
    trace_selection(hits, 0, true);
    return selected;
}

bool WaveformCache::restore(Waveform& waveform, const Signal& signal) {
    if (directory_.empty()) return false;
    if (!load_signal(waveform, signal)) {
        missing_.push_back(signal.id);
        return false;
    }
    ++hits_;
    return true;
}

bool WaveformCache::load_signal(Waveform& waveform, const Signal& signal) const {
    auto cached = read_entry(signal_identity(signal), &signal);
    if (!cached) return false;
    waveform.note_time(cached->start_time());
    waveform.note_time(cached->end_time());
    waveform.change_count_ += cached->change_count();
    waveform.changes_by_signal_[signal.id] = std::move(cached->changes_by_signal_[0]);
    return true;
}

std::optional<Waveform> WaveformCache::read_entry(const std::string& identity, const Signal* target) const {
    const int fd = ::open(entry_path(identity).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return std::nullopt;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() ||
        st.st_size < 4 || static_cast<std::uint64_t>(st.st_size) > max_entry_size) {
        ::close(fd);
        return std::nullopt;
    }
    const auto size = static_cast<std::size_t>(st.st_size);
    Mapping mapping{::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0), size};
    ::close(fd);
    if (mapping.data == MAP_FAILED) return std::nullopt;
    try {
        std::string_view bytes(static_cast<const char*>(mapping.data), size);
        Reader input{bytes};
        const auto expected = input.number<std::uint32_t>();
        if (input.text() != identity || input.text() != stamp_ ||
            checksum(bytes.substr(4)) != expected) throw InvalidEntry{};

        Waveform waveform;
        auto scale = input.text();
        if (!scale.empty()) waveform.set_timescale(std::move(scale));
        waveform.note_time(input.number<std::uint64_t>());
        waveform.note_time(input.number<std::uint64_t>());
        const auto count = input.number<std::uint32_t>();
        if (target && count != 1) throw InvalidEntry{};
        for (std::uint32_t i = 0; i < count; ++i) {
            Signal signal;
            signal.symbol = input.text();
            signal.path = input.text();
            signal.name = input.text();
            signal.scope = input.text();
            signal.type = input.text();
            const auto width = input.number<std::uint32_t>();
            signal.width = width;
            if (target && (target->symbol != signal.symbol || target->width != width)) throw InvalidEntry{};
            waveform.add_signal(std::move(signal));
            auto n = input.number<std::uint64_t>();
            if (n > input.bytes.size() / event_header) throw InvalidEntry{};
            auto& events = waveform.changes_by_signal_[i];
            events.reserve(n);
            while (n--) {
                const auto time = input.number<std::uint64_t>();
                const auto flags = input.number<std::uint8_t>();
                Value value;
                value.width = width;
                value.has_unknown = flags & 1;
                if (flags & 2) value.int_value = input.number<std::uint64_t>();
                value.text = input.text();
                events.push_back({time, target ? target->id : i, std::move(value)});
            }
            waveform.change_count_ += events.size();
        }
        if (!input.bytes.empty()) throw InvalidEntry{};
        return waveform;
    } catch (const InvalidEntry&) {
        return std::nullopt;
    }
}

void WaveformCache::save(const Waveform& waveform) const {
    if (directory_.empty()) return;
    const std::span<const Signal> signals(waveform.signals());
    if (hits_ == 0 && missing_.empty()) {
        write_entry(identity_, waveform, signals);
        return;
    }
    trace_selection(hits_, missing_.size(), false);
    // An oversized signal should never send every follow-up through a failed fast path.
    std::unordered_set<std::string_view> unavailable;
    for (auto id : missing_) {
        if (!write_entry(signal_identity(signals[id]), waveform, signals.subspan(id, 1))) {
            unavailable.insert(signals[id].symbol);
        }
    }

    // A successful lookup proves the exact path as well, but no shorter suffix.
    // Reuse the checked entry format with just one declaration and no events.
    std::unordered_set<std::string_view> written;
    for (const auto& selector : unresolved_) {
        if (!written.insert(selector).second) continue;
        const auto& signal = waveform.resolve_selector(selector);
        if (unavailable.contains(signal.symbol)) continue;
        Waveform index;
        if (waveform.has_timescale()) index.set_timescale(waveform.timescale());
        index.add_signal(signal);
        write_entry(selector_identity(selector), index, index.signals());
        if (written.insert(signal.path).second) {
            const auto key = selector_identity(signal.path);
            if (!read_entry(key)) write_entry(key, index, index.signals());
        }
    }
}

bool WaveformCache::write_entry(const std::string& identity, const Waveform& waveform,
                                std::span<const Signal> signals) const {
    // Avoid growing a second copy of a large trace only to discard it at the cap.
    // Checksum, three length-prefixed strings, two timestamps and a signal count.
    std::size_t estimate = 5 * sizeof(std::uint32_t) + 2 * sizeof(std::uint64_t)
        + identity.size() + stamp_.size() + waveform.timescale().size();
    for (const auto& signal : signals) {
        estimate += 6 * sizeof(std::uint32_t) + sizeof(std::uint64_t) + signal.symbol.size()
            + signal.path.size() + signal.name.size() + signal.scope.size() + signal.type.size();
        for (const auto& event : waveform.changes_by_signal()[signal.id]) {
            estimate += event_header + (event.value.int_value ? sizeof(std::uint64_t) : 0) + event.value.text.size();
            if (estimate > max_entry_size) break;
        }
        if (estimate > max_entry_size) {
            trace("skipped (entry too large)");
            return false;
        }
    }
    Writer output;
    try {
        output.bytes.reserve(estimate);
        output.number<std::uint32_t>(0);
        output.text(identity);
        output.text(stamp_);
        output.text(waveform.has_timescale() ? waveform.timescale() : "");
        output.number(waveform.start_time());
        output.number(waveform.end_time());
        output.number<std::uint32_t>(signals.size());
        for (const auto& signal : signals) {
            output.text(signal.symbol);
            output.text(signal.path);
            output.text(signal.name);
            output.text(signal.scope);
            output.text(signal.type);
            output.number(signal.width);
            const auto& events = waveform.changes_by_signal()[signal.id];
            output.number<std::uint64_t>(events.size());
            for (const auto& event : events) {
                const auto& value = event.value;
                output.number(event.time);
                output.number<std::uint8_t>((value.has_unknown ? 1 : 0) | (value.int_value ? 2 : 0));
                if (value.int_value) output.number(*value.int_value);
                output.text(value.text);
            }
        }
    } catch (const InvalidEntry&) {
        trace("skipped (entry too large)");
        return false;
    } catch (const std::bad_alloc&) {
        trace("skipped (insufficient memory for cache)");
        return false;
    }
    const auto crc = checksum(std::string_view(output.bytes).substr(4));
    std::memcpy(output.bytes.data(), &crc, sizeof(crc));
    if (!publish(entry_path(identity), output.bytes)) {
        trace("write failed");
        return false;
    }
    if (!identity.starts_with(selector_prefix)) trace("stored");
    return true;
}

} // namespace smartwave
