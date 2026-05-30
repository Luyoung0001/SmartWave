---
name: smartwave
description: Query VCD or FST simulation waveforms (RTL traces) via SQL using the SmartWave CLI. Apply whenever the user is debugging a hardware simulation trace, mentions a .vcd / .fst file, asks about signal values, clock edges, valid/ready handshakes, state-machine transitions, when a signal first equalled a value, or any question that would normally be answered by opening GTKWave. Prefer SmartWave over reading the trace as plain text — VCD/FST files are dense binary or sparse-event formats that are not human-readable, but SmartWave answers structured queries on them in one CLI call.
---

# SmartWave: query VCD/FST waveforms via SQL

## When to use this skill

Activate this skill when:
- The working directory or user message references a `.vcd` or `.fst` file.
- The user asks any question about a hardware simulation trace: signal value at time T, when a signal first reached value V, edge counts, handshake windows, state-machine entries, etc.
- The user mentions Verilator, iverilog, GTKWave, FSDB, or RTL debug.

**Do not** open the file as text and grep through it — VCD is line-based but has 471k+ lines for typical traces, and FST is binary. Always go through `smartwave`.

## Bootstrap — run these two commands first

Every session starts the same way:

```bash
# 1. Get the canonical schema: tables, table_functions, error codes,
#    response shape. This is the single source of truth — never guess
#    function names or column types.
smartwave --schema

# 2. Get the trace's basic facts.
smartwave path/to/trace.vcd info
# Or for FST input (auto-detected by extension):
smartwave path/to/trace.fst info
```

`info` returns timescale, start/end time, signal count, change count. Always run it before any analytical query so you know the time window.

## Response envelope

Every successful SQL query returns:
```json
{
  "columns": [{"name":"...", "type":"..."}],
  "rows": [...],
  "row_count": N,
  "truncated": false
}
```

Every failure returns (with exit code 1):
```json
{
  "error": {
    "code": "SIGNAL_NOT_FOUND" | "SQL_PREDICATE_ERROR" | ... ,
    "message": "...",
    "hint": "..."
  }
}
```

Always parse the JSON; never try to scrape stderr. The `truncated` flag means you hit the row cap (`--limit N`, default 10000).

## SQL building blocks

Two tables (small, full-featured SELECT works):

| Table | Purpose |
|---|---|
| `signals(signal_id, path, name, scope, width, type)` | Hierarchy of every signal |
| `waveform_info(timescale, start_time, end_time, duration_ticks, signal_count, change_count)` | Trace metadata |

Ten C++ table functions (parameters are **literals only** — see Gotchas):

| Function | What it returns |
|---|---|
| `value_at(signal, time)` | One row: signal's value at `time` |
| `first_change_after(signal, time)` | One row: next change strictly after `time` |
| `changes_of(signal, begin, end)` | All raw change events in window |
| `snapshot(time)` | All signals' values at `time` |
| `intervals(signal, begin, end)` | Hold-stable intervals as `[begin_time, end_time)` |
| `intervals_where(signal, target, begin, end)` | Intervals where `signal == target` |
| `changed_between(begin, end)` | Signals that changed at least once in window |
| `edges(signal, edge_type, begin, end)` | `'rising'/'falling'/'any'` edges for width-1 / 0-1 ints |
| `sample_on(trigger, edge_type, target, begin, end)` | `target`'s value at every edge of `trigger` |
| `search_intervals(predicate, begin, end)` | Time windows where predicate holds |

`predicate` grammar (the only sub-language SmartWave parses): `PATH op LITERAL [AND PATH op LITERAL]*`, op ∈ `{=, !=}`, literals are decimal / `0x...` / `0b...` / `x` / `z`. No `OR`, no `>`/`<`, no parens.

End times accept `NULL` to mean "to the end of the trace". Times are **BIGINT**, signal paths are exact-match VARCHAR.

## Canonical query patterns

### List signals matching a pattern
```sql
SELECT path, width FROM signals WHERE path LIKE '%cpu%' ORDER BY path
```

### Value at a specific moment
```sql
SELECT value_int FROM value_at('cpu.pc', 1000)
```

### When did a signal first equal a value?
Two flavours, pick by intent:
```sql
-- "First moment X had value V" (includes t=0 if X started at V)
SELECT begin_time
FROM   intervals_where('cpu.state', 0xF, 0, NULL)
ORDER BY begin_time LIMIT 1;

-- "First transition into V" (skips t=0 even if X started at V)
SELECT time
FROM   changes_of('cpu.state', 0, NULL)
WHERE  value_int = 0xF
ORDER BY time LIMIT 1;
```

### Sample one signal at every edge of another
```sql
-- Read PC at every clk posedge
SELECT time AS cycle, value_int AS pc
FROM   sample_on('cpu.clk', 'rising', 'cpu.pc', 0, NULL)
ORDER BY time
```

### Multi-signal predicate search (handshakes, error states)
```sql
-- AXI handshake windows
SELECT begin_time, end_time
FROM   search_intervals('axi.valid = 1 AND axi.ready = 1', 0, NULL)

-- State-machine error windows
SELECT begin_time, end_time - begin_time AS duration
FROM   search_intervals('cpu.state = 0xF AND cpu.exc_pending = 1', 0, NULL)
ORDER BY duration DESC
```

### Count clock cycles in a window
```sql
SELECT count(*) AS cycles
FROM   edges('cpu.clk', 'rising', 0, 1000000)
```

### Activity ranking (bounded window)
```sql
-- Which signals changed in [a,b]?
SELECT path FROM changed_between(1000, 2000) ORDER BY path
```

## Always-applicable shortcuts

DuckDB SQL works on top of every table function. The AI agent can:
- `WHERE`, `ORDER BY`, `LIMIT`, `GROUP BY`, `HAVING`
- `count(*)`, `min`, `max`, `avg`, `sum`
- CTEs (`WITH foo AS (SELECT ...)`)
- `JOIN` between table-function outputs
- Subqueries

For wide buses use `length(value_text)` to confirm width, `value_text` for the bit-string, `value_int` for the integer (NULL when value > 2^64 or contains x/z).

## Error recovery

When a query fails, look at `error.code`:

| Code | Recovery |
|---|---|
| `SIGNAL_NOT_FOUND` | Run `SELECT path FROM signals WHERE path LIKE '%hint%'` to find the actual path. Paths are case-sensitive and exact-match. |
| `SQL_PREDICATE_ERROR` | The predicate string is malformed; check grammar (`PATH op LIT [AND ...]`, op is `=` or `!=`). |
| `SQL_WRITE_REJECTED` / `SQL_MULTI_STATEMENT` | SmartWave is read-only single-statement; submit one `SELECT` or `EXPLAIN` at a time. |
| `SQL_EXECUTION_ERROR` with "lateral join column parameters" | Stop trying to pass column refs to a table function. Use `sample_on(...)` for "value of X at every edge of Y", or `search_intervals(...)` for multi-signal time-window search. |
| `SQL_EXECUTION_ERROR` with "No function matches" | Run `smartwave --schema` again to re-confirm function names and types. |
| `FILE_NOT_FOUND` | Check the path exists and is readable. SmartWave only reads local files. |

The `hint` field always contains a recovery suggestion — read it before retrying.

## Gotchas

1. **Table-function arguments are literals only.** DuckDB does not allow column references as table-function parameters. If you find yourself wanting `value_at(s.path, e.time)` inside a `JOIN`, you need `sample_on()` or `search_intervals()` instead.
2. **Signal paths are exact match.** `tb.state` is not the same as `TOP.tb.state` (Verilator wraps everything under a `TOP` scope; iverilog does not). Always confirm against `SELECT path FROM signals` for the specific trace.
3. **End time `NULL` means "to end of trace".** Begin time defaults to 0 if `NULL`. Both are BIGINT.
4. **`x` and `z` are unknown bits, not strings.** Use bare `x` / `z` in `search_intervals` predicates: `'cpu.flag = x'`. For `intervals_where`, pass the string `'x'`.
5. **`edges()` only fires for width-1 or 0/1 integer values.** For multi-bit buses use `changes_of()` and filter by value transitions yourself, or use `sample_on()` for synchronous sampling.
6. **`value_int` is NULL when** the value contains x/z, or when width > 64 and the integer doesn't fit in 64 bits. Always check `has_unknown` before treating `value_int` as authoritative.
7. **Default row limit is 10000.** Pass `--limit N` (or set `SMARTWAVE_ROW_LIMIT`) for larger result sets, but prefer aggregations over dumping raw events.
8. **Wide-bus `value_text` is reconstructed on demand** from packed storage. Selecting `value_text` for a 8192-bit signal is cheap per row but produces 8192-char strings — use `value_int` (with `has_unknown=false`) when you only need the integer.
