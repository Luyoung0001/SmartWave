#include "smartwave/sql/SqlEngine.hpp"

#if SMARTWAVE_WITH_DUCKDB
#include "smartwave/sql/DuckDbEngine.hpp"
#endif

#include <stdexcept>
#include <string>

namespace smartwave {
namespace {

class UnavailableSqlEngine final : public SqlEngine {
public:
    void attach_waveform(const Waveform& waveform) override {
        waveform_ = &waveform;
    }

    std::string execute_json(const std::string& sql) override {
        (void)sql;
        if (waveform_ == nullptr) {
            throw std::runtime_error("SQL engine has no waveform attached");
        }
        throw std::runtime_error("DuckDB SQL adapter is not built yet; use --schema to inspect the planned SQL interface");
    }

private:
    const Waveform* waveform_ = nullptr;
};

} // namespace

std::string sql_schema_json() {
    return R"json({"tables":[{"name":"signals","columns":[{"name":"signal_id","type":"INTEGER"},{"name":"path","type":"TEXT"},{"name":"name","type":"TEXT"},{"name":"scope","type":"TEXT"},{"name":"width","type":"INTEGER"},{"name":"type","type":"TEXT"}]},{"name":"changes","columns":[{"name":"signal_id","type":"INTEGER"},{"name":"time","type":"INTEGER"},{"name":"value_text","type":"TEXT"},{"name":"value_int","type":"BIGINT"},{"name":"has_unknown","type":"BOOLEAN"}]},{"name":"waveform_info","columns":[{"name":"timescale","type":"TEXT"},{"name":"start_time","type":"INTEGER"},{"name":"end_time","type":"INTEGER"},{"name":"duration_ticks","type":"INTEGER"},{"name":"signal_count","type":"INTEGER"},{"name":"change_count","type":"INTEGER"}]}],"functions":[{"name":"value_at","signature":"value_at(signal TEXT, time INTEGER)"},{"name":"snapshot","signature":"snapshot(time INTEGER)"},{"name":"changes_of","signature":"changes_of(signal TEXT, begin_time INTEGER, end_time INTEGER)"},{"name":"intervals","signature":"intervals(signal TEXT, begin_time INTEGER, end_time INTEGER)"},{"name":"intervals_where","signature":"intervals_where(signal TEXT, value ANY, begin_time INTEGER, end_time INTEGER)"},{"name":"first_change_after","signature":"first_change_after(signal TEXT, time INTEGER)"},{"name":"edges","signature":"edges(signal TEXT, edge_type TEXT, begin_time INTEGER, end_time INTEGER)"},{"name":"changed_between","signature":"changed_between(begin_time INTEGER, end_time INTEGER)"}]})json";
}

std::unique_ptr<SqlEngine> make_sql_engine() {
#if SMARTWAVE_WITH_DUCKDB
    return make_duckdb_engine();
#else
    return std::make_unique<UnavailableSqlEngine>();
#endif
}

} // namespace smartwave
