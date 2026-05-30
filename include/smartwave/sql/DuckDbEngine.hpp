#pragma once

#include "smartwave/sql/SqlEngine.hpp"

#include <memory>

namespace smartwave {

std::unique_ptr<SqlEngine> make_duckdb_engine();

} // namespace smartwave
