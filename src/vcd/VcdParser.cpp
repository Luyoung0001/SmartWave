#include "smartwave/vcd/VcdParser.hpp"

#include "smartwave/core/Error.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <charconv>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace smartwave {

namespace {

class MappedFile {
public:
    explicit MappedFile(const std::filesystem::path& path) {
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) {
            throw SmartWaveError(
                ErrorCode::FileNotFound,
                "cannot open VCD file: " + path.string(),
                "Check the path and read permissions; only local files are supported.");
        }
        struct stat st {};
        if (::fstat(fd_, &st) != 0) {
            ::close(fd_);
            throw SmartWaveError(
                ErrorCode::FileNotFound,
                "cannot stat VCD file: " + path.string(),
                "Check the path and read permissions; only local files are supported.");
        }
        size_ = static_cast<std::size_t>(st.st_size);
        page_size_ = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
        if (size_ == 0) {
            data_ = nullptr;
            return;
        }
        void* p = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd_, 0);
        if (p == MAP_FAILED) {
            ::close(fd_);
            throw SmartWaveError(
                ErrorCode::FileNotFound,
                "cannot mmap VCD file: " + path.string(),
                "Check the file is a regular file and the system has enough virtual memory.");
        }
        data_ = static_cast<const char*>(p);
        released_end_ = data_;
        ::madvise(const_cast<char*>(data_), size_, MADV_SEQUENTIAL);
    }

    ~MappedFile() {
        if (data_ != nullptr) {
            ::munmap(const_cast<char*>(data_), size_);
        }
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    const char* data() const { return data_; }
    const char* end() const { return data_ + size_; }
    std::size_t size() const { return size_; }
    std::size_t page_size() const { return page_size_; }

    // Advise the kernel that pages strictly before `keep_after` are no longer needed,
    // so they can be evicted from the resident set. Only acts on full-page ranges
    // so unmap stays aligned.
    void release_before(const char* keep_after) {
        if (data_ == nullptr || keep_after <= released_end_) {
            return;
        }
        const std::uintptr_t target = reinterpret_cast<std::uintptr_t>(keep_after);
        const std::uintptr_t aligned_end = target & ~(page_size_ - 1);
        const char* new_end = reinterpret_cast<const char*>(aligned_end);
        // Batch page releases to avoid a system call for every 4 KiB of data.
        if (new_end - released_end_ < 1024 * 1024) {
            return;
        }
        const std::size_t len = static_cast<std::size_t>(new_end - released_end_);
        ::madvise(const_cast<char*>(released_end_), len, MADV_DONTNEED);
        released_end_ = new_end;
    }

private:
    int fd_ = -1;
    const char* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t page_size_ = 4096;
    const char* released_end_ = nullptr; // initialised to data_ on first release
};

inline bool is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

class Tokenizer {
public:
    Tokenizer(const char* begin, const char* end) : cursor_(begin), end_(end) {}

    // Returns next non-empty token as a view into the mapped buffer.
    // Returns an empty view at EOF.
    std::string_view next() {
        while (cursor_ < end_ && is_ws(*cursor_)) {
            ++cursor_;
        }
        if (cursor_ >= end_) {
            return {};
        }
        const char* token_begin = cursor_;
        if (*cursor_ == 'b' || *cursor_ == 'B') {
            ++cursor_;
            // Skip eight ASCII binary digits at a time, including on unaligned input.
            // Only the low bit differs between '0' and '1'. Fall back for X/Z and whitespace.
            while (end_ - cursor_ >= 8) {
                std::uint64_t word;
                std::memcpy(&word, cursor_, sizeof(word));
                if ((word & 0xfefefefefefefefeULL) != 0x3030303030303030ULL) break;
                cursor_ += sizeof(word);
            }
        }
        while (cursor_ < end_ && !is_ws(*cursor_)) {
            ++cursor_;
        }
        return std::string_view(token_begin, static_cast<std::size_t>(cursor_ - token_begin));
    }

    bool eof() const {
        const char* p = cursor_;
        while (p < end_ && is_ws(*p)) {
            ++p;
        }
        return p >= end_;
    }

    const char* cursor() const { return cursor_; }

private:
    const char* cursor_;
    const char* end_;
};

std::uint64_t parse_u64(std::string_view text, const char* context) {
    std::uint64_t value = 0;
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size()) {
        throw SmartWaveError(
            ErrorCode::VcdParseError,
            std::string("invalid integer in ") + context + ": " + std::string(text),
            "Check that the VCD was written by a compliant simulator; SmartWave expects standard IEEE 1364 syntax.");
    }
    return value;
}

std::string join_with_space(const std::vector<std::string_view>& parts) {
    std::size_t total = 0;
    for (const auto& p : parts) {
        if (total > 0) ++total;
        total += p.size();
    }
    std::string out;
    out.reserve(total);
    for (const auto& p : parts) {
        if (!out.empty()) out.push_back(' ');
        out.append(p.data(), p.size());
    }
    return out;
}

std::string join_scope(const std::vector<std::string>& scopes) {
    std::size_t total = 0;
    for (const auto& s : scopes) {
        if (total > 0) ++total;
        total += s.size();
    }
    std::string out;
    out.reserve(total);
    for (const auto& s : scopes) {
        if (!out.empty()) out.push_back('.');
        out.append(s);
    }
    return out;
}

inline bool sv_equal(std::string_view a, const char* b) {
    return a.size() == std::strlen(b) && std::memcmp(a.data(), b, a.size()) == 0;
}

inline bool is_data_keyword(std::string_view token) {
    return sv_equal(token, "$dumpvars") || sv_equal(token, "$dumpall") ||
           sv_equal(token, "$dumpon") || sv_equal(token, "$dumpoff") ||
           sv_equal(token, "$end");
}

} // namespace

Waveform VcdParser::parse(const std::filesystem::path& path, const std::vector<std::string>& selectors,
                          const Waveform::RestoreSignal& restore) const {
    MappedFile file(path);
    Tokenizer tok(file.data(), file.end());

    Waveform waveform;
    std::vector<std::string> scopes;
    std::string current_keyword;
    std::vector<std::string_view> body;
    bool in_header = true;
    std::uint64_t current_time = 0;
    bool saw_timestamp = false;
    constexpr auto ignored = std::numeric_limits<std::uint32_t>::max();
    std::array<std::uint32_t, 256> short_ids;
    short_ids.fill(ignored);
    std::unordered_map<std::string_view, std::uint32_t> long_ids;

    auto record = [&](std::string_view symbol, std::string_view value) {
        if (selectors.empty()) {
            waveform.add_change(current_time, symbol, value);
        } else if (symbol.size() == 1) {
            const auto id = short_ids[static_cast<unsigned char>(symbol.front())];
            if (id != ignored) waveform.add_change_by_id(current_time, id, value);
        } else if (auto it = long_ids.find(symbol); it != long_ids.end()) {
            waveform.add_change_by_id(current_time, it->second, value);
        }
    };

    auto finish_header_section = [&]() {
        if (current_keyword == "$timescale") {
            waveform.set_timescale(join_with_space(body));
        } else if (current_keyword == "$scope" && body.size() >= 2) {
            scopes.emplace_back(body[1]);
        } else if (current_keyword == "$upscope") {
            if (!scopes.empty()) {
                scopes.pop_back();
            }
        } else if (current_keyword == "$var" && body.size() >= 4) {
            Signal signal;
            signal.type.assign(body[0]);
            signal.width = static_cast<std::uint32_t>(parse_u64(body[1], "$var width"));
            signal.symbol.assign(body[2]);
            signal.name.assign(body[3]);
            signal.scope = join_scope(scopes);
            signal.path = signal.scope.empty() ? signal.name : signal.scope + "." + signal.name;
            waveform.add_signal(std::move(signal));
        } else if (current_keyword == "$enddefinitions") {
            in_header = false;
        }
        current_keyword.clear();
        body.clear();
    };

    while (true) {
        // Release pages well behind the current cursor so resident set stays small.
        constexpr std::size_t kKeepResident = 16 * 1024 * 1024;
        const char* cur = tok.cursor();
        if (cur - file.data() > static_cast<std::ptrdiff_t>(kKeepResident)) {
            file.release_before(cur - kKeepResident);
        }

        std::string_view token = tok.next();
        if (token.empty()) {
            break;
        }

        if (in_header) {
            if (current_keyword.empty()) {
                if (token.front() == '$') {
                    current_keyword.assign(token);
                    body.clear();
                }
                continue;
            }
            if (sv_equal(token, "$end")) {
                finish_header_section();
                if (!in_header && !selectors.empty()) {
                    waveform = waveform.selected_catalog(selectors);
                    const auto pending = waveform.pending_signals(restore);
                    if (pending.empty()) return waveform;
                    for (const auto id : pending) {
                        const auto& symbol = waveform.signals()[id].symbol;
                        if (symbol.size() == 1) short_ids[static_cast<unsigned char>(symbol.front())] = id;
                        else long_ids.emplace(symbol, id);
                    }
                }
            } else {
                body.push_back(token);
            }
            continue;
        }

        // Data section.
        if (sv_equal(token, "$comment")) {
            // Skip everything up to and including the next $end. Comment bodies
            // are arbitrary text and may include byte sequences that would
            // otherwise be parsed as value changes.
            while (true) {
                std::string_view t = tok.next();
                if (t.empty() || sv_equal(t, "$end")) {
                    break;
                }
            }
            continue;
        }
        if (is_data_keyword(token)) {
            continue;
        }
        const char first = token.front();
        if (first == '#') {
            current_time = parse_u64(token.substr(1), "timestamp");
            if (!selectors.empty()) {
                waveform.note_time(current_time);
                saw_timestamp = true;
            }
            continue;
        }
        // Initial dump values can precede the first explicit timestamp, even
        // when none of those values belong to a selected signal.
        if (!selectors.empty() && !saw_timestamp) {
            waveform.note_time(0);
            saw_timestamp = true;
        }
        if (first == '0' || first == '1' || first == 'x' || first == 'X' ||
            first == 'z' || first == 'Z') {
            // Scalar change: <value><symbol>
            record(token.substr(1), token.substr(0, 1));
            continue;
        }
        if (first == 'b' || first == 'B' || first == 'r' || first == 'R' || first == 's' || first == 'S') {
            // Binary, real and string values all have the form <prefix><text> <symbol>.
            std::string_view value_text = token.substr(1);
            std::string_view symbol = tok.next();
            if (symbol.empty()) {
                break;
            }
            record(symbol, value_text);
            continue;
        }
        // Unknown leading character — fall through silently to mirror the previous parser.
    }

    if (in_header && !selectors.empty()) {
        throw SmartWaveError(ErrorCode::VcdParseError, "missing $enddefinitions",
            "Check that the VCD contains a complete signal catalog.");
    }
    waveform.finalize();
    return waveform;
}

} // namespace smartwave
