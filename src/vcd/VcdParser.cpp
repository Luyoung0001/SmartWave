#include "smartwave/vcd/VcdParser.hpp"

#include <cctype>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace smartwave {

namespace {

std::string join_scope(const std::vector<std::string>& scopes) {
    std::string out;
    for (const auto& scope : scopes) {
        if (!out.empty()) {
            out += ".";
        }
        out += scope;
    }
    return out;
}

std::string join_body(const std::vector<std::string>& body) {
    std::string out;
    for (const auto& item : body) {
        if (!out.empty()) {
            out += " ";
        }
        out += item;
    }
    return out;
}

std::uint64_t parse_u64(const std::string& text, const std::string& context) {
    std::size_t pos = 0;
    const auto value = std::stoull(text, &pos, 0);
    if (pos != text.size()) {
        throw std::runtime_error("invalid integer in " + context + ": " + text);
    }
    return value;
}

bool is_data_keyword(const std::string& token) {
    return token == "$dumpvars" || token == "$dumpall" || token == "$dumpon" ||
           token == "$dumpoff" || token == "$end";
}

} // namespace

Waveform VcdParser::parse(const std::filesystem::path& path) const {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("cannot open VCD file: " + path.string());
    }

    Waveform waveform;
    std::vector<std::string> scopes;
    std::string current_keyword;
    std::vector<std::string> body;
    bool in_header = true;
    std::uint64_t current_time = 0;

    auto finish_header_section = [&]() {
        if (current_keyword == "$timescale") {
            waveform.set_timescale(join_body(body));
        } else if (current_keyword == "$scope" && body.size() >= 2) {
            scopes.push_back(body[1]);
        } else if (current_keyword == "$upscope") {
            if (!scopes.empty()) {
                scopes.pop_back();
            }
        } else if (current_keyword == "$var" && body.size() >= 4) {
            Signal signal;
            signal.type = body[0];
            signal.width = static_cast<std::uint32_t>(parse_u64(body[1], "$var width"));
            signal.symbol = body[2];
            signal.name = body[3];
            signal.scope = join_scope(scopes);
            signal.path = signal.scope.empty() ? signal.name : signal.scope + "." + signal.name;
            waveform.add_signal(std::move(signal));
        } else if (current_keyword == "$enddefinitions") {
            in_header = false;
        }
        current_keyword.clear();
        body.clear();
    };

    auto consume_data_token = [&](const std::string& token, std::istream& stream) {
        if (token.empty() || is_data_keyword(token)) {
            return;
        }
        if (token[0] == '#') {
            current_time = parse_u64(token.substr(1), "timestamp");
            return;
        }
        const char first = token[0];
        if (first == '0' || first == '1' || first == 'x' || first == 'X' || first == 'z' || first == 'Z') {
            waveform.add_change(current_time, std::string_view(token).substr(1), std::string(1, first));
            return;
        }
        if (first == 'b' || first == 'B') {
            std::string symbol;
            if (!(stream >> symbol)) {
                return;
            }
            waveform.add_change(current_time, symbol, token.substr(1));
            return;
        }
    };

    std::string token;
    while (input >> token) {
        if (in_header) {
            if (current_keyword.empty()) {
                if (!token.empty() && token[0] == '$') {
                    current_keyword = token;
                    body.clear();
                }
                continue;
            }
            if (token == "$end") {
                finish_header_section();
            } else {
                body.push_back(token);
            }
            continue;
        }

        consume_data_token(token, input);
    }

    waveform.finalize();
    return waveform;
}

} // namespace smartwave
