#pragma once

#include "smartwave/core/Waveform.hpp"

#include <memory>
#include <string>

namespace smartwave {

class SqlEngine {
public:
    virtual ~SqlEngine() = default;
    virtual void attach_waveform(const Waveform& waveform) = 0;
    virtual std::string execute_json(const std::string& sql) = 0;
};

std::string sql_schema_json();
std::unique_ptr<SqlEngine> make_sql_engine();

} // namespace smartwave
