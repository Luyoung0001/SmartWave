#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace smartwave {

// Storage layout:
//   has_unknown == true:
//     text holds the literal logic string (with x/z chars).
//     int_value is empty.
//   has_unknown == false, width <= 64:
//     int_value holds the value, text is empty (reconstructable on demand).
//   has_unknown == false, width > 64:
//     text holds packed bytes (big-endian, ceil(width/8) bytes).
//     int_value is set when the value fits in 64 bits, otherwise empty.
struct Value {
    std::string text;
    std::optional<std::uint64_t> int_value;
    bool has_unknown = false;
    std::uint32_t width = 0;
};

Value make_value(std::string_view text, std::uint32_t width);
std::string format_value(const Value& value);
std::string text_of(const Value& value);

} // namespace smartwave
