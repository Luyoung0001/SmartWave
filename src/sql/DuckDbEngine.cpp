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
