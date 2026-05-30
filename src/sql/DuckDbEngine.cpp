#include "smartwave/sql/DuckDbEngine.hpp"

#include <duckdb.hpp>

#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace smartwave {
namespace {

std::string json_escape(const std::string& text) {
    std::ostringstream out;
    for (char ch : text) {
        switch (ch) {
        case '\\':
            out << "\\\\";
            break;
        case '"':
            out << "\\\"";
            break;
        case '\n':
            out << "\\n";
            break;
        case '\r':
            out << "\\r";
            break;
        case '\t':
            out << "\\t";
            break;
        default:
            out << ch;
            break;
        }
    }
    return out.str();
}

std::string sql_quote(const std::string& text) {
    std::string out = "'";
    for (char ch : text) {
        if (ch == '\'') {
            out += "''";
        } else {
            out += ch;
        }
    }
    out += "'";
    return out;
}

void exec_checked(duckdb::Connection& connection, const std::string& sql) {
    auto result = connection.Query(sql);
    if (!result || result->HasError()) {
        throw std::runtime_error(result ? result->GetError() : "DuckDB query failed");
    }
}

void register_waveform_macros(duckdb::Connection& connection) {
    exec_checked(connection, R"sql(
CREATE OR REPLACE MACRO value_at(signal_name, query_time) AS TABLE
SELECT
    CAST(query_time AS UBIGINT) AS time,
    s.signal_id,
    s.path,
    c.value_text,
    c.value_int,
    c.has_unknown
FROM signals s
JOIN changes c ON c.signal_id = s.signal_id
WHERE s.path = signal_name
  AND c.time <= CAST(query_time AS UBIGINT)
ORDER BY c.time DESC
LIMIT 1
)sql");

    exec_checked(connection, R"sql(
CREATE OR REPLACE MACRO snapshot(query_time) AS TABLE
WITH ranked AS (
    SELECT
        CAST(query_time AS UBIGINT) AS time,
        s.signal_id,
        s.path,
        c.value_text,
        c.value_int,
        c.has_unknown,
        row_number() OVER (PARTITION BY s.signal_id ORDER BY c.time DESC) AS row_num
    FROM signals s
    JOIN changes c ON c.signal_id = s.signal_id
    WHERE c.time <= CAST(query_time AS UBIGINT)
)
SELECT time, signal_id, path, value_text, value_int, has_unknown
FROM ranked
WHERE row_num = 1
ORDER BY path
)sql");

    exec_checked(connection, R"sql(
CREATE OR REPLACE MACRO changes_of(signal_name, begin_time, end_time) AS TABLE
SELECT
    c.time,
    s.signal_id,
    s.path,
    c.value_text,
    c.value_int,
    c.has_unknown
FROM signals s
JOIN changes c ON c.signal_id = s.signal_id
WHERE s.path = signal_name
  AND (begin_time IS NULL OR c.time >= CAST(begin_time AS UBIGINT))
  AND (end_time IS NULL OR c.time <= CAST(end_time AS UBIGINT))
ORDER BY c.time
)sql");

    exec_checked(connection, R"sql(
CREATE OR REPLACE MACRO first_change_after(signal_name, query_time) AS TABLE
SELECT
    c.time,
    s.signal_id,
    s.path,
    c.value_text,
    c.value_int,
    c.has_unknown
FROM signals s
JOIN changes c ON c.signal_id = s.signal_id
WHERE s.path = signal_name
  AND c.time > CAST(query_time AS UBIGINT)
ORDER BY c.time
LIMIT 1
)sql");

    exec_checked(connection, R"sql(
CREATE OR REPLACE MACRO changed_between(begin_time, end_time) AS TABLE
SELECT
    s.signal_id,
    s.path,
    s.type,
    s.width
FROM signals s
WHERE EXISTS (
    SELECT 1
    FROM changes c
    WHERE c.signal_id = s.signal_id
      AND c.time >= CAST(begin_time AS UBIGINT)
      AND c.time <= CAST(end_time AS UBIGINT)
)
ORDER BY s.path
)sql");

    exec_checked(connection, R"sql(
CREATE OR REPLACE MACRO intervals(signal_name, begin_time_arg, end_time_arg) AS TABLE
WITH bounds AS (
    SELECT
        COALESCE(CAST(begin_time_arg AS UBIGINT), start_time) AS begin_time,
        COALESCE(CAST(end_time_arg AS UBIGINT), end_time) AS end_time
    FROM waveform_info
    LIMIT 1
),
target_signal AS (
    SELECT signal_id, path
    FROM signals
    WHERE path = signal_name
),
events AS (
    SELECT
        b.begin_time AS event_time,
        b.end_time AS query_end_time,
        s.signal_id,
        s.path,
        c.value_text,
        c.value_int,
        c.has_unknown
    FROM bounds b
    JOIN target_signal s ON true
    JOIN LATERAL (
        SELECT value_text, value_int, has_unknown
        FROM changes c
        WHERE c.signal_id = s.signal_id
          AND c.time <= b.begin_time
        ORDER BY c.time DESC
        LIMIT 1
    ) c ON true
    WHERE b.end_time >= b.begin_time

    UNION ALL

    SELECT
        c.time AS event_time,
        b.end_time AS query_end_time,
        s.signal_id,
        s.path,
        c.value_text,
        c.value_int,
        c.has_unknown
    FROM bounds b
    JOIN target_signal s ON true
    JOIN changes c ON c.signal_id = s.signal_id
    WHERE b.end_time >= b.begin_time
      AND c.time > b.begin_time
      AND c.time <= b.end_time
),
interval_rows AS (
    SELECT
        event_time AS begin_time,
        lead(event_time, 1, query_end_time) OVER (ORDER BY event_time) AS end_time,
        signal_id,
        path,
        value_text,
        value_int,
        has_unknown
    FROM events
)
SELECT begin_time, end_time, signal_id, path, value_text, value_int, has_unknown
FROM interval_rows
ORDER BY begin_time
)sql");

    exec_checked(connection, R"sql(
CREATE OR REPLACE MACRO intervals_where(signal_name_arg, target_value_arg, begin_time_arg, end_time_arg) AS TABLE
SELECT begin_time, end_time, signal_id, path, value_text, value_int, has_unknown
FROM intervals(signal_name_arg, begin_time_arg, end_time_arg)
WHERE (
        value_int IS NOT NULL
    AND try_cast(target_value_arg AS UBIGINT) IS NOT NULL
    AND value_int = try_cast(target_value_arg AS UBIGINT)
)
   OR lower(value_text) = lower(CAST(target_value_arg AS VARCHAR))
ORDER BY begin_time
)sql");

    exec_checked(connection, R"sql(
CREATE OR REPLACE MACRO edges(signal_name, edge_type, begin_time, end_time) AS TABLE
WITH signal_changes AS (
    SELECT
        c.time,
        s.signal_id,
        s.path,
        lag(c.value_text) OVER (ORDER BY c.time) AS previous_value_text,
        lag(c.value_int) OVER (ORDER BY c.time) AS previous_value_int,
        c.value_text,
        c.value_int,
        c.has_unknown
    FROM signals s
    JOIN changes c ON c.signal_id = s.signal_id
    WHERE s.path = signal_name
)
SELECT
    time,
    signal_id,
    path,
    previous_value_text,
    previous_value_int,
    value_text,
    value_int,
    has_unknown
FROM signal_changes
WHERE previous_value_text IS NOT NULL
  AND time >= CAST(begin_time AS UBIGINT)
  AND time <= CAST(end_time AS UBIGINT)
  AND (
      lower(edge_type) = 'any'
      OR (lower(edge_type) = 'rising' AND previous_value_int = 0 AND value_int = 1)
      OR (lower(edge_type) = 'falling' AND previous_value_int = 1 AND value_int = 0)
  )
  AND (
      previous_value_int IS DISTINCT FROM value_int
      OR previous_value_text IS DISTINCT FROM value_text
  )
ORDER BY time
)sql");
}

std::string result_to_json(duckdb::MaterializedQueryResult& result) {
    std::ostringstream out;
    out << "[";

    bool first_row = true;
    while (true) {
        auto chunk = result.Fetch();
        if (!chunk) {
            break;
        }
        for (duckdb::idx_t r = 0; r < chunk->size(); ++r) {
            if (!first_row) {
                out << ",";
            }
            first_row = false;
            out << "{";
            for (duckdb::idx_t c = 0; c < result.ColumnCount(); ++c) {
                if (c != 0) {
                    out << ",";
                }
                out << "\"" << json_escape(result.names[c]) << "\":";
                auto value = chunk->GetValue(c, r);
                if (value.IsNull()) {
                    out << "null";
                    continue;
                }
                const auto type_id = value.type().id();
                if (type_id == duckdb::LogicalTypeId::BOOLEAN) {
                    out << (value.GetValue<bool>() ? "true" : "false");
                } else if (type_id == duckdb::LogicalTypeId::TINYINT ||
                           type_id == duckdb::LogicalTypeId::SMALLINT ||
                           type_id == duckdb::LogicalTypeId::INTEGER ||
                           type_id == duckdb::LogicalTypeId::BIGINT ||
                           type_id == duckdb::LogicalTypeId::UTINYINT ||
                           type_id == duckdb::LogicalTypeId::USMALLINT ||
                           type_id == duckdb::LogicalTypeId::UINTEGER ||
                           type_id == duckdb::LogicalTypeId::UBIGINT ||
                           type_id == duckdb::LogicalTypeId::HUGEINT ||
                           type_id == duckdb::LogicalTypeId::UHUGEINT ||
                           type_id == duckdb::LogicalTypeId::FLOAT ||
                           type_id == duckdb::LogicalTypeId::DOUBLE ||
                           type_id == duckdb::LogicalTypeId::DECIMAL) {
                    out << value.ToString();
                } else {
                    out << "\"" << json_escape(value.ToString()) << "\"";
                }
            }
            out << "}";
        }
    }

    out << "]";
    return out.str();
}

class DuckDbEngine final : public SqlEngine {
public:
    DuckDbEngine()
        : database_(nullptr), connection_(database_) {}

    void attach_waveform(const Waveform& waveform) override {
        exec_checked(connection_, "DROP TABLE IF EXISTS signals");
        exec_checked(connection_, "DROP TABLE IF EXISTS changes");
        exec_checked(connection_, "DROP TABLE IF EXISTS waveform_info");

        exec_checked(connection_,
            "CREATE TABLE signals("
            "signal_id INTEGER,"
            "path TEXT,"
            "name TEXT,"
            "scope TEXT,"
            "width INTEGER,"
            "type TEXT"
            ")");

        exec_checked(connection_,
            "CREATE TABLE changes("
            "signal_id INTEGER,"
            "time UBIGINT,"
            "value_text TEXT,"
            "value_int UBIGINT,"
            "has_unknown BOOLEAN"
            ")");

        exec_checked(connection_,
            "CREATE TABLE waveform_info("
            "timescale TEXT,"
            "start_time UBIGINT,"
            "end_time UBIGINT,"
            "duration_ticks UBIGINT,"
            "signal_count UBIGINT,"
            "change_count UBIGINT"
            ")");

        connection_.BeginTransaction();
        try {
            auto signal_stmt = connection_.Prepare(
                "INSERT INTO signals VALUES (?, ?, ?, ?, ?, ?)");
            if (!signal_stmt || signal_stmt->HasError()) {
                throw std::runtime_error(signal_stmt ? signal_stmt->GetError() : "failed to prepare signals insert");
            }
            for (const auto& signal : waveform.signals()) {
                auto result = signal_stmt->Execute(
                    signal.id,
                    signal.path,
                    signal.name,
                    signal.scope,
                    signal.width,
                    signal.type);
                if (!result || result->HasError()) {
                    throw std::runtime_error(result ? result->GetError() : "failed to insert signal");
                }
            }

            auto change_stmt = connection_.Prepare(
                "INSERT INTO changes VALUES (?, ?, ?, ?, ?)");
            if (!change_stmt || change_stmt->HasError()) {
                throw std::runtime_error(change_stmt ? change_stmt->GetError() : "failed to prepare changes insert");
            }
            for (const auto& per_signal : waveform.changes_by_signal()) {
                for (const auto& change : per_signal) {
                    duckdb::vector<duckdb::Value> values;
                    values.emplace_back(duckdb::Value::UINTEGER(change.signal_id));
                    values.emplace_back(duckdb::Value::UBIGINT(change.time));
                    values.emplace_back(change.value.text);
                    if (change.value.int_value.has_value()) {
                        values.emplace_back(duckdb::Value::UBIGINT(*change.value.int_value));
                    } else {
                        values.emplace_back(duckdb::Value(nullptr));
                    }
                    values.emplace_back(duckdb::Value::BOOLEAN(change.value.has_unknown));
                    auto result = change_stmt->Execute(values);
                    if (!result || result->HasError()) {
                        throw std::runtime_error(result ? result->GetError() : "failed to insert change");
                    }
                }
            }

            exec_checked(connection_,
                "INSERT INTO waveform_info VALUES ("
                + sql_quote(waveform.timescale()) + ","
                + std::to_string(waveform.start_time()) + ","
                + std::to_string(waveform.end_time()) + ","
                + std::to_string(waveform.duration_ticks()) + ","
                + std::to_string(waveform.signals().size()) + ","
                + std::to_string(waveform.change_count()) + ")");

            connection_.Commit();
        } catch (...) {
            connection_.Rollback();
            throw;
        }

        register_waveform_macros(connection_);
    }

    std::string execute_json(const std::string& sql) override {
        auto result = connection_.Query(sql);
        if (!result || result->HasError()) {
            throw std::runtime_error(result ? result->GetError() : "DuckDB query failed");
        }
        return result_to_json(*result);
    }

private:
    duckdb::DuckDB database_;
    duckdb::Connection connection_;
};

} // namespace

std::unique_ptr<SqlEngine> make_duckdb_engine() {
    return std::make_unique<DuckDbEngine>();
}

} // namespace smartwave
