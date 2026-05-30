#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace smartwave {

struct Value {
    std::string text;
    std::optional<std::uint64_t> int_value;
    bool has_unknown = false;
};

Value make_value(std::string text, std::uint32_t width);
std::string format_value(const Value& value);

} // namespace smartwave
