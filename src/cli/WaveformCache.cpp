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

namespace smartwave {
namespace {

// Local, native-endian format. Bump the version if either parsing or storage changes.
constexpr std::string_view version = "smartwave-2";
constexpr std::size_t max_entry_size = 256ULL * 1024 * 1024;
constexpr std::size_t event_header = sizeof(std::uint64_t) + sizeof(std::uint8_t) + sizeof(std::uint32_t);

void trace(const char* status) {
    if (std::getenv("SMARTWAVE_CACHE_DEBUG")) std::cerr << "smartwave cache: " << status << '\n';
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

WaveformCache::WaveformCache(const std::filesystem::path& source, const std::vector<std::string>& selectors) {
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
    identity_ = version;
    identity_ += '\0';
    identity_ += source_.string();
    for (const auto& selector : selectors) {
        identity_ += '\0';
        identity_ += selector;
    }
    // Hash only for the filename. Compare the full identity before using the data.
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char ch : identity_) hash = (hash ^ ch) * 1099511628211ULL;
    entry_ = std::filesystem::path(dir) / ("smartwave-" + std::to_string(hash) + ".swc");
}

std::optional<Waveform> WaveformCache::load() const {
    if (entry_.empty()) return std::nullopt;
    const int fd = ::open(entry_.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        trace("miss");
        return std::nullopt;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() ||
        st.st_size < 4 || static_cast<std::uint64_t>(st.st_size) > max_entry_size) {
        ::close(fd);
        trace("miss (invalid entry)");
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
        if (input.text() != identity_ || input.text() != stamp_ ||
            checksum(bytes.substr(4)) != expected) throw InvalidEntry{};

        Waveform waveform;
        auto scale = input.text();
        if (!scale.empty()) waveform.set_timescale(std::move(scale));
        waveform.note_time(input.number<std::uint64_t>());
        waveform.note_time(input.number<std::uint64_t>());
        const auto count = input.number<std::uint32_t>();
        for (std::uint32_t i = 0; i < count; ++i) {
            Signal signal;
            signal.symbol = input.text();
            signal.path = input.text();
            signal.name = input.text();
            signal.scope = input.text();
            signal.type = input.text();
            const auto width = input.number<std::uint32_t>();
            signal.width = width;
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
                events.push_back({time, i, std::move(value)});
            }
            waveform.change_count_ += events.size();
        }
        if (!input.bytes.empty() || source_stamp(source_) != stamp_) throw InvalidEntry{};
        trace("hit");
        return waveform;
    } catch (const InvalidEntry&) {
        trace("miss (stale or damaged entry)");
        return std::nullopt;
    }
}

void WaveformCache::save(const Waveform& waveform) const {
    if (entry_.empty() || source_stamp(source_) != stamp_) return;
    // Avoid growing a second copy of a large trace only to discard it at the cap.
    // Checksum, three length-prefixed strings, two timestamps and a signal count.
    std::size_t estimate = 5 * sizeof(std::uint32_t) + 2 * sizeof(std::uint64_t)
        + identity_.size() + stamp_.size() + waveform.timescale().size();
    for (const auto& signal : waveform.signals()) {
        estimate += 6 * sizeof(std::uint32_t) + sizeof(std::uint64_t) + signal.symbol.size()
            + signal.path.size() + signal.name.size() + signal.scope.size() + signal.type.size();
        for (const auto& event : waveform.changes_by_signal()[signal.id]) {
            estimate += event_header + (event.value.int_value ? sizeof(std::uint64_t) : 0) + event.value.text.size();
            if (estimate > max_entry_size) break;
        }
        if (estimate > max_entry_size) {
            trace("skipped (entry too large)");
            return;
        }
    }
    Writer output;
    try {
        output.bytes.reserve(estimate);
        output.number<std::uint32_t>(0);
        output.text(identity_);
        output.text(stamp_);
        output.text(waveform.has_timescale() ? waveform.timescale() : "");
        output.number(waveform.start_time());
        output.number(waveform.end_time());
        output.number<std::uint32_t>(waveform.signals().size());
        for (const auto& signal : waveform.signals()) {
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
        return;
    } catch (const std::bad_alloc&) {
        trace("skipped (insufficient memory for cache)");
        return;
    }
    const auto crc = checksum(std::string_view(output.bytes).substr(4));
    std::memcpy(output.bytes.data(), &crc, sizeof(crc));
    trace(publish(entry_, output.bytes) ? "stored" : "write failed");
}

} // namespace smartwave
