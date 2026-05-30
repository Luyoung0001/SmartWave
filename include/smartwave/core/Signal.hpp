#pragma once

#include <cstdint>
#include <string>

namespace smartwave {

struct Signal {
    std::uint32_t id = 0;
    std::string symbol;
    std::string path;
    std::string name;
    std::string scope;
    std::uint32_t width = 1;
    std::string type = "wire";
};

} // namespace smartwave
