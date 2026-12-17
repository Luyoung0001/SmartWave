#include "QueryTime.hpp"

#include "smartwave/core/Error.hpp"

#include <charconv>

namespace smartwave {
namespace {

int unit_exponent(std::string_view unit) {
    constexpr std::string_view units[] = {"s", "ms", "us", "ns", "ps", "fs", "as", "zs"};
    int exponent = 0;
    for (const auto candidate : units) {
        if (unit == candidate) return exponent;
        exponent -= 3;
    }
    throw SmartWaveError(ErrorCode::UsageError, "invalid time unit: " + std::string(unit),
        "Use a raw tick or a decimal time such as 1.5ns, 20ps or 2us.");
}

int tick_exponent(std::string_view scale) {
    // Non-SI powers of ten from FST are rendered as e.g. 1e-11s.
    if (scale.starts_with("1e") && scale.ends_with('s')) {
        const auto* last = scale.data() + scale.size() - 1;
        int exponent = 0;
        const auto [end, error] = std::from_chars(scale.data() + 2, last, exponent);
        if (error == std::errc{} && end == last && exponent >= -128 && exponent <= 127) return exponent;
    }
    const auto digits = scale.find_first_not_of("0123456789");
    const auto multiplier = scale.substr(0, digits);
    if (digits == scale.npos || (multiplier != "1" && multiplier != "10" && multiplier != "100")) {
        throw SmartWaveError(ErrorCode::UsageError, "unsupported timescale: " + std::string(scale),
            "Use raw ticks or a trace with a valid timescale.");
    }
    scale.remove_prefix(digits);
    while (scale.starts_with(' ')) scale.remove_prefix(1);
    return unit_exponent(scale) + static_cast<int>(digits) - 1;
}

std::uint64_t number(std::string_view text, int base) {
    std::uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (error != std::errc{} || end != text.data() + text.size()) {
        throw SmartWaveError(ErrorCode::UsageError, "invalid number: " + std::string(text),
            "Use non-negative 64-bit integers for raw ticks and counts.");
    }
    return value;
}

} // namespace

std::uint64_t decimal_number(std::string_view text) {
    return number(text, 10);
}

std::uint64_t query_time(const Waveform& waveform, std::string_view text, bool legacy_bases) {
    if (legacy_bases && (text.starts_with("0x") || text.starts_with("0X"))) return number(text.substr(2), 16);
    if (!text.ends_with('s')) {
        return number(text, legacy_bases && text.starts_with('0') ? 8 : 10);
    }
    if (!waveform.has_timescale()) {
        throw SmartWaveError(ErrorCode::UsageError, "trace has no declared timescale", "Use raw ticks.");
    }
    const auto split = text.find_first_not_of("0123456789.");
    std::string digits(text.substr(0, split));
    auto unit = text.substr(split);
    while (unit.starts_with(' ')) unit.remove_prefix(1);
    int shift = unit_exponent(unit) - tick_exponent(waveform.timescale());
    // Shift the decimal point before parsing to avoid overflow or rounding.
    const auto point = digits.find('.');
    if (digits.empty() || point == 0 || point == digits.size() - 1 ||
        (point != digits.npos && digits.find('.', point + 1) != digits.npos)) {
        throw SmartWaveError(ErrorCode::UsageError, "invalid physical time: " + std::string(text),
            "Use a decimal time such as 5ns or 0.25us.");
    }
    if (point != digits.npos) {
        shift -= static_cast<int>(digits.size() - point - 1);
        digits.erase(point, 1);
    }
    if (digits.find_first_not_of('0') == digits.npos) return 0;
    if (shift < 0) {
        const auto trim = static_cast<std::size_t>(-shift);
        if (trim >= digits.size() || digits.find_first_not_of('0', digits.size() - trim) != digits.npos) {
            throw SmartWaveError(ErrorCode::UsageError, "time is not an exact tick: " + std::string(text),
                "Use a multiple of " + waveform.timescale() + " or a raw tick.");
        }
        digits.resize(digits.size() - trim);
    } else {
        digits.append(shift, '0');
    }
    return decimal_number(digits);
}

} // namespace smartwave
