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

    void set_row_limit(std::uint64_t) override {}

private:
    const Waveform* waveform_ = nullptr;
};

} // namespace

std::string sql_schema_json() {
    return R"json({
"tables":[
  {"name":"signals","columns":[
    {"name":"signal_id","type":"INTEGER"},
    {"name":"path","type":"TEXT"},
    {"name":"name","type":"TEXT"},
    {"name":"scope","type":"TEXT"},
    {"name":"width","type":"INTEGER"},
    {"name":"type","type":"TEXT"}
  ]},
  {"name":"waveform_info","columns":[
    {"name":"timescale","type":"TEXT"},
    {"name":"start_time","type":"UBIGINT"},
    {"name":"end_time","type":"UBIGINT"},
    {"name":"duration_ticks","type":"UBIGINT"},
    {"name":"signal_count","type":"UBIGINT"},
    {"name":"change_count","type":"UBIGINT"}
  ]}
],
"table_functions":[
  {"name":"value_at","signature":"value_at(signal VARCHAR, time BIGINT)","returns":[
    {"name":"time","type":"UBIGINT"},
    {"name":"signal_id","type":"UINTEGER"},
    {"name":"path","type":"VARCHAR"},
    {"name":"value_text","type":"VARCHAR"},
    {"name":"value_int","type":"UBIGINT"},
    {"name":"has_unknown","type":"BOOLEAN"}
  ]},
  {"name":"first_change_after","signature":"first_change_after(signal VARCHAR, time BIGINT)","returns":[
    {"name":"time","type":"UBIGINT"},
    {"name":"signal_id","type":"UINTEGER"},
    {"name":"path","type":"VARCHAR"},
    {"name":"value_text","type":"VARCHAR"},
    {"name":"value_int","type":"UBIGINT"},
    {"name":"has_unknown","type":"BOOLEAN"}
  ]},
  {"name":"changes_of","signature":"changes_of(signal VARCHAR, begin_time BIGINT, end_time BIGINT)","returns":[
    {"name":"time","type":"UBIGINT"},
    {"name":"signal_id","type":"UINTEGER"},
    {"name":"path","type":"VARCHAR"},
    {"name":"value_text","type":"VARCHAR"},
    {"name":"value_int","type":"UBIGINT"},
    {"name":"has_unknown","type":"BOOLEAN"}
  ]},
  {"name":"snapshot","signature":"snapshot(time BIGINT)","returns":[
    {"name":"time","type":"UBIGINT"},
    {"name":"signal_id","type":"UINTEGER"},
    {"name":"path","type":"VARCHAR"},
    {"name":"value_text","type":"VARCHAR"},
    {"name":"value_int","type":"UBIGINT"},
    {"name":"has_unknown","type":"BOOLEAN"}
  ]},
  {"name":"intervals","signature":"intervals(signal VARCHAR, begin_time BIGINT, end_time BIGINT)","returns":[
    {"name":"begin_time","type":"UBIGINT"},
    {"name":"end_time","type":"UBIGINT"},
    {"name":"signal_id","type":"UINTEGER"},
    {"name":"path","type":"VARCHAR"},
    {"name":"value_text","type":"VARCHAR"},
    {"name":"value_int","type":"UBIGINT"},
    {"name":"has_unknown","type":"BOOLEAN"}
  ]},
  {"name":"intervals_where","signature":"intervals_where(signal VARCHAR, target ANY, begin_time BIGINT, end_time BIGINT)","returns":[
    {"name":"begin_time","type":"UBIGINT"},
    {"name":"end_time","type":"UBIGINT"},
    {"name":"signal_id","type":"UINTEGER"},
    {"name":"path","type":"VARCHAR"},
    {"name":"value_text","type":"VARCHAR"},
    {"name":"value_int","type":"UBIGINT"},
    {"name":"has_unknown","type":"BOOLEAN"}
  ]},
  {"name":"changed_between","signature":"changed_between(begin_time BIGINT, end_time BIGINT)","returns":[
    {"name":"signal_id","type":"UINTEGER"},
    {"name":"path","type":"VARCHAR"},
    {"name":"type","type":"VARCHAR"},
    {"name":"width","type":"UINTEGER"}
  ]},
  {"name":"edges","signature":"edges(signal VARCHAR, edge_type VARCHAR, begin_time BIGINT, end_time BIGINT)","returns":[
    {"name":"time","type":"UBIGINT"},
    {"name":"signal_id","type":"UINTEGER"},
    {"name":"path","type":"VARCHAR"},
    {"name":"previous_value_text","type":"VARCHAR"},
    {"name":"previous_value_int","type":"UBIGINT"},
    {"name":"value_text","type":"VARCHAR"},
    {"name":"value_int","type":"UBIGINT"},
    {"name":"has_unknown","type":"BOOLEAN"}
  ]},
  {"name":"sample_on","signature":"sample_on(trigger VARCHAR, edge_type VARCHAR, target VARCHAR, begin_time BIGINT, end_time BIGINT)","returns":[
    {"name":"time","type":"UBIGINT"},
    {"name":"signal_id","type":"UINTEGER"},
    {"name":"path","type":"VARCHAR"},
    {"name":"value_text","type":"VARCHAR"},
    {"name":"value_int","type":"UBIGINT"},
    {"name":"has_unknown","type":"BOOLEAN"}
  ],"description":"For every rising/falling/any edge of `trigger` in [begin_time,end_time], emit the value of `target` at that time. Use this when you would otherwise want value_at(target, edge.time) inside a LATERAL join (which DuckDB does not allow with table functions)."},
  {"name":"search_intervals","signature":"search_intervals(predicate VARCHAR, begin_time BIGINT, end_time BIGINT)","returns":[
    {"name":"begin_time","type":"UBIGINT"},
    {"name":"end_time","type":"UBIGINT"}
  ],"description":"Find every time window in [begin_time,end_time] where the predicate holds. Predicate grammar (case-insensitive AND, no OR/parens): PATH ('=' | '!=') LITERAL ['AND' PATH ('=' | '!=') LITERAL]*. Literals are decimal, 0x... (hex), 0b... (binary), or 'x'/'z' (single bit). Example: search_intervals('tb.valid = 1 AND tb.ready = 1', 0, NULL)."}
],
"context":{
  "usage":"smartwave <file.vcd|file.fst> context <tick> <signal>... [--around N] [--compact]",
  "selectors":"Case-sensitive exact paths first, then unique dot-separated suffixes. Repeated paths are returned once.",
  "time":"Decimal raw tick within the trace bounds. event_time is the last recorded update at or before the tick, or null.",
  "response":"timescale, start_time, end_time, time, signals[{path,width,event_time,value_text,value_int,has_unknown,before,after,omitted_before,omitted_after}]",
  "neighbors":"Up to N [tick,value_text] pairs per side of the active event, oldest first. Default 1, use 0 for current values only."
},
"sample":{
  "usage":"smartwave <file> sample <clock> <signal>... [--edge rising|falling|any] [--begin T] [--end T] [--limit N] [--compact]",
  "defaults":"Rising edges, inclusive decimal tick bounds, positive limit (default 32). Same selectors as context.",
  "response":"timescale, clock, edge, signals[{path,width}], rows[[tick,...values]], row_count, truncated. Values follow signals order. Null before first update, last value at each tick wins."
},
"timeline":{
  "usage":["smartwave <file> context --clock CLK --cycle N <signal>... --timeline [--around-cycles N]","smartwave <file> find --clock CLK --where EXPR [signals...] --timeline [--around-cycles N]"],
  "response":"timeline is null on a miss, otherwise {anchor_cycle,anchor_time,events:[{time,delta_ticks,sample_cycle,delta_cycles,changes:[{path,from,to}]}]}. Offsets are signed relative to the requested edge or confirmation of the first matching run.",
  "window":"Each displayed cycle includes changes since the preceding selected edge, clipped at --begin and reset release. --phase after includes that sample tick, before excludes it. Pulses may disappear before sampling. A null from marks the first assignment. Equal-tick paths are in column order with no implied causal order."
},
"compact":"For context, sample, find and diff, --compact renders known buses of 8+ bits as 0x hex. X/Z remain bit strings.",
"cache":"Set SMARTWAVE_CACHE_DIR to a private local directory to reuse signals across context, sample, find and diff queries in any order. A missing signal requires another VCD scan. Full-trace queries share a separate entry. SMARTWAVE_CACHE_DEBUG=1 reports reuse on stderr. Disabled by default.",
"response_format":{
  "shape":"{\"columns\":[{name,type}],\"rows\":[...],\"row_count\":N,\"truncated\":bool}",
  "default_row_limit":10000,
  "row_limit_flag":"--limit N (CLI)"
},
"constraints":[
  "read-only: only SELECT and EXPLAIN statements are accepted",
  "single statement per request: multi-statement input is rejected",
  "rows beyond the row limit are dropped and truncated=true is reported",
  "SQL signal paths are exact match; case-sensitive",
  "value_int is null when has_unknown=true or width > 64 with non-fitting value"
],
"notes":[
  "value_text is reconstructed on demand from packed storage; emitting full bus values for every change can be expensive — prefer aggregations",
  "edges treats two values as different by their bit pattern (rising/falling require width=1 or 0/1 int values)",
  "intervals_where matches by integer when both sides have value_int, otherwise by literal text"
],
"errors":{
  "shape":"On failure the CLI returns {\"error\":{\"code\":...,\"message\":...,\"hint\":...}} on stdout with exit code 1. Successful SQL queries return the response_format object with exit code 0.",
  "codes":[
    {"code":"USAGE_ERROR","when":"argv shape is wrong (missing arg, unknown flag)"},
    {"code":"FILE_NOT_FOUND","when":"VCD file cannot be opened, stat'd, or mmap'd"},
    {"code":"VCD_PARSE_ERROR","when":"VCD content is malformed (e.g. non-numeric width)"},
    {"code":"SIGNAL_NOT_FOUND","when":"a referenced signal path does not exist; emitted from both native CLI and SQL paths"},
    {"code":"SIGNAL_AMBIGUOUS","when":"a context or sample selector matches multiple declarations. The hint lists up to five paths."},
    {"code":"SQL_PARSE_ERROR","when":"DuckDB could not parse the SQL text"},
    {"code":"SQL_MULTI_STATEMENT","when":"SQL guard: more than one statement was submitted"},
    {"code":"SQL_WRITE_REJECTED","when":"SQL guard: a non-SELECT/EXPLAIN statement (DROP, INSERT, ALTER, …) was submitted"},
    {"code":"SQL_PREDICATE_ERROR","when":"search_intervals(): the predicate string was malformed"},
    {"code":"SQL_EXECUTION_ERROR","when":"DuckDB raised an error while running an otherwise-valid SELECT/EXPLAIN"},
    {"code":"INTERNAL_ERROR","when":"unexpected exception; please report"}
  ]
}
})json";
}

std::unique_ptr<SqlEngine> make_sql_engine() {
#if SMARTWAVE_WITH_DUCKDB
    return make_duckdb_engine();
#else
    return std::make_unique<UnavailableSqlEngine>();
#endif
}

} // namespace smartwave
