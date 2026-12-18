---
name: smartwave
description: Debug VCD or FST waveforms with SmartWave. Inspect a failure time or cycle, check cross-cycle conditions, and compare passing and failing traces.
---

# SmartWave for VCD/FST debug

## When to use this skill

Activate this skill when:
- The working directory or user message references a `.vcd` or `.fst` file.
- The user asks any question about a hardware simulation trace: signal value at time T, when a signal first reached value V, edge counts, handshake windows, state-machine entries, etc.
- The user mentions Verilator, iverilog, GTKWave, FSDB, or RTL debug.

Use SmartWave to interpret sparse VCD changes and binary FST data.

## Choose the first query

If a log or assertion gives a time and names, go straight to `context`.
Use `./build/smartwave` from the source checkout if the CLI is not on PATH.

```bash
smartwave trace.fst context 20000 clk valid ready u_inner.state
```

This returns the time bounds, timescale and one entry per selected path.
Check the resolved paths. Exact names win, then unique dot-separated suffixes.
Read `event_time` as the last update at or before the requested tick. Null
means there is no recorded value yet. X/Z bits remain visible in `value_text`.
`before` and `after` list [tick, value_text] pairs around that update, oldest
first. The default is one per side. Use `--around 0` for current values only,
or `--around 3` for more history. Check `omitted_before` and `omitted_after`.
For changes at the same tick, the last update wins. Do not infer simulator
scheduling order across signals.

For several cycles of a handshake or pipeline, use one bounded query.

```bash
smartwave trace.fst sample clk valid ready u_inner.state --begin 19000 --end 21000 --limit 12 --compact
```

Each row contains the raw tick then values in `signals` order. The default
edge is rising. Use `--edge falling` or `--edge any` when appropriate. Bounds
are inclusive. Null means no update yet. The final recorded value at each
tick may differ from the value seen by a pre-edge assertion.

Prefer `--compact` on `context`, `sample` and `find` for wide buses. Known values of
8 bits or more become 0x-prefixed hex. Preserve X/Z bit strings as returned.
For repeated queries, reuse one private `SMARTWAVE_CACHE_DIR` across CLI
processes when local storage of waveform data is appropriate. Caching is
disabled by default. Follow-ups can reorder or drop signals, switch between
full paths and unique suffixes, and add signals as the hypothesis evolves.
Group new signals in one query when possible because any missing signal
requires another scan of the VCD. FST reads only the missing handles.
Set `SMARTWAVE_CACHE_DEBUG=1` to see reuse counts on stderr. A full hit
shows `catalog=cached`. A new suffix needs a source catalog check even if
the full path has been cached.

Use physical times such as `20ns` or `0.25us` directly in native commands.
They must land on exact ticks. JSON output and SQL use raw ticks. Use
`--phase before` to exclude all changes at the selected tick when checking
pre-edge inputs. The default `--phase after` includes the final update.

For a known cycle or a synchronous failure hypothesis, use one command.

```bash
smartwave trace.fst context --clock clk --cycle 1250 --around-cycles 5 valid ready data --phase before
smartwave trace.fst find --clock clk --where 'valid && !ready' --consecutive 10 --first data
smartwave trace.fst find --clock clk --after-reset rst_n --unknown data
smartwave trace.fst find --clock clk --phase before --where 'prev(valid) && !prev(ready) && changed(data)'
smartwave trace.fst find --clock clk --where 'actual != prev(expected, 2)'
```

- Verify the clock, edge, phase and cycle origin against the testbench.
  The first rising edge is cycle 0 by default. Use `--cycle-base 1` for
  one-based numbering. `--after-reset rst_n` anchors to the first recorded
  low-to-high release. For active-high use `--after-reset rst --reset-active high`.
  A coincident clock edge counts only in the after phase. Later resets
  interrupt runs and changes while cycle numbers continue.
- Cycle context and find rows are `[cycle,tick,values...]` in `signals` order.
  If a find condition references the clock, its value is the first signal
  column in both `rows` and `evidence`.
  The default window includes two edges on each side. For a run, report both
  `match.time` (start) and `match.confirmed_time` (center of the window).
  `match:null` means no sampled match within the bounds. Use cycle context
  with `--timeline` for a suspected pulse between samples.
- Join terms using `&&`. Use `state == 0x3`, `!ready` (zero), `valid` (one),
  `unknown(data)` (X/Z) or `changed(data)` (different from the previous
  sample). To check data retention, test the previous stall. The first
  stalled sample can legally carry new data after a successful transfer.
- Compare equal-width signals or use `prev(name, N)` on either side.
  `prev(name)` defaults to one edge back. Inspect `evidence` for the
  referenced samples at the start of the run. History can precede
  `--begin` and is cleared by reset with `--after-reset`. Missing or X/Z
  operands fail both `==` and `!=`. Use `unknown(name)` for recorded X/Z.
- `rose(req)` and `fell(req)` test known one-bit transitions.
  `stable(data, 3)` requires three identical known samples including this one.

To explain a failure, include the relevant signals from the RTL and add
`--timeline` to `find` or cycle `context`.

```bash
smartwave trace.fst find --clock clk --phase before --where 'prev(valid) && !prev(ready) && changed(data)' expected --timeline --compact
smartwave trace.fst context --clock clk --cycle 1250 valid ready data --timeline --around-cycles 3
```

Read `timeline.events` in tick order. Report the paths, `from` and `to`,
and signed `delta_ticks` and `delta_cycles` relative to the requested edge
or confirmation edge. `sample_cycle` groups changes leading into that
sample, including short pulses that disappear before sampling. A null
`from` means first assignment. Changes on different paths at the same
tick have no established order. Treat timing as evidence and check the
RTL before attributing a cause.

For a regression with two traces, align by clock and reset.

```bash
smartwave diff pass.fst fail.vcd --clock clk --after-reset rst_n --signals valid ready data state --first --phase before
```

Check both resolved paths and the cycle origin. Each side has its own tick
and timescale. Inspect `first_difference` and the surrounding `rows`.
Distinguish a value mismatch from an extra edge on one side. `no_edges`
and `incomplete` cannot establish equality. X/Z compare literally in diff.
An equal result applies only to sampled signals at aligned cycles. Timestamp
differences alone do not trigger a mismatch.

When the schema is needed, run `smartwave --schema` once and reuse its output
for later queries in the same context. Do not repeat it after an ordinary query
error unless the error suggests a schema or function-signature mismatch.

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

Parse JSON from stdout. `truncated` means more rows exist. The default limit
is 32 for `sample` and 10000 for SQL.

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

## Debugging from existing context

Use the failing test, simulator log, assertion, or user description to form a
specific hypothesis before querying. Extract any known cycle, timestamp,
signal name, expected value, and observed value. Keep those facts separate from
what the waveform still needs to confirm.

1. Reuse the trace metadata and full paths from `context` when available.
2. Resolve any remaining names with a narrow catalog query. Prefer a distinctive
   hierarchy or suffix over listing every signal:

   ```sql
   SELECT path, width, type
   FROM signals
   WHERE path LIKE '%distinctive_name%'
   ORDER BY path
   LIMIT 30
   ```

3. Query the smallest useful time window around the suspected failure. For
   synchronous logic, use `find` or `sample` to check clock edges. Use SQL
   `search_intervals()` for time spent at specific levels between edges.
4. Return only the columns needed to check the hypothesis, and add SQL `LIMIT`
   when listing events. If `truncated` is true, narrow the time range or
   aggregate before asking for more rows.
5. Report the observed timestamps and values, state whether they support the
   hypothesis, and keep unknown (`x`/`z`) values distinct from `0` and `1`.
   Do not infer a cause from signal names alone.

Avoid dumping `snapshot()` or raw changes for the full trace as a first query.
With caching disabled, each CLI invocation parses the waveform again, so combine
related evidence in one focused query when the relevant paths and time
range are already known.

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
| `SIGNAL_AMBIGUOUS` | Check the candidate paths in the hint against the failing instance. Retry with the full path only when the instance is clear. |
| `SIGNAL_NOT_FOUND` | Check suggested paths against the RTL. Try a unique suffix with `context` or use `SELECT path FROM signals WHERE path LIKE '%hint%' LIMIT 20`. |
| `SQL_PREDICATE_ERROR` | The predicate string is malformed; check grammar (`PATH op LIT [AND ...]`, op is `=` or `!=`). |
| `SQL_WRITE_REJECTED` / `SQL_MULTI_STATEMENT` | SmartWave is read-only single-statement; submit one `SELECT` or `EXPLAIN` at a time. |
| `SQL_EXECUTION_ERROR` with "lateral join column parameters" | Stop trying to pass column refs to a table function. Use `sample_on(...)` for "value of X at every edge of Y", or `search_intervals(...)` for multi-signal time-window search. |
| `SQL_EXECUTION_ERROR` with "No function matches" | Run `smartwave --schema` again to re-confirm function names and types. |
| `FILE_NOT_FOUND` | Check the path exists and is readable. SmartWave only reads local files. |

The `hint` field always contains a recovery suggestion — read it before retrying.

## Gotchas

1. **Table-function arguments are literals only.** DuckDB does not allow column references as table-function parameters. If you find yourself wanting `value_at(s.path, e.time)` inside a `JOIN`, you need `sample_on()` or `search_intervals()` instead.
2. **SQL requires exact paths.** Reuse the full paths from `context` or the signal catalog, including any `TOP` prefix.
3. **End time `NULL` means "to end of trace".** Begin time defaults to 0 if `NULL`. Both are BIGINT.
4. **`x` and `z` are unknown bits, not strings.** Use bare `x` / `z` in `search_intervals` predicates: `'cpu.flag = x'`. For `intervals_where`, pass the string `'x'`.
5. **`edges()` only fires for width-1 or 0/1 integer values.** For multi-bit buses use `changes_of()` and filter by value transitions yourself, or use `sample_on()` for synchronous sampling.
6. **`value_int` is NULL when** the value contains x/z, or when width > 64 and the integer doesn't fit in 64 bits. Always check `has_unknown` before treating `value_int` as authoritative.
7. **Default row limit is 10000.** Pass `--limit N` (or set `SMARTWAVE_ROW_LIMIT`) for larger result sets, but prefer aggregations over dumping raw events.
8. **Wide-bus `value_text` is reconstructed on demand** from packed storage. Selecting `value_text` for a 8192-bit signal is cheap per row but produces 8192-char strings — use `value_int` (with `has_unknown=false`) when you only need the integer.
