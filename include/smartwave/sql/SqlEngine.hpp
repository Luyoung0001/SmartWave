#pragma once

#include "smartwave/core/Waveform.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace smartwave {

class SqlEngine {
public:
    virtual ~SqlEngine() = default;
    virtual void attach_waveform(const Waveform& waveform) = 0;
    virtual std::string execute_json(const std::string& sql) = 0;
    virtual void set_row_limit(std::uint64_t row_limit) = 0;
};

constexpr std::uint64_t kDefaultSqlRowLimit = 10000;

std::string sql_schema_json();
std::unique_ptr<SqlEngine> make_sql_engine();

} // namespace smartwave
