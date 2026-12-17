# SmartWave

SmartWave is a C++ waveform query engine designed for AI-assisted RTL debug.
It reads VCD and FST files. Use `context` at a known time or cycle, `sample`
for a sequence of edges, `find` for the first matching edge or run, and SQL
for aggregation or interval queries.

The core idea is simple:

- C++ parses, indexes, and executes waveform-specific operations.
- SQL handles filtering, sorting, joining, grouping, limiting, and projection.
- AI tools receive JSON from native commands and read-only SQL.

## Status (v0.1)

What works today:

- VCD parsing of scalar (`0/1/x/z`), vector (`b...`), real (`r...`) and string
  (`s...`) value changes via mmap + sliding-window release. `$comment` blocks
  in the data section are skipped safely.
- FST input via the vendored GTKWave libfst (`*.fst` files auto-detected by
  extension). Parsed Waveform is identical between VCD and FST round-trips.
- Cross-simulator dialect coverage: vendored fixtures from Verilator and
  Icarus iverilog under `tests/fixtures/dialects/`.
- DuckDB-backed read-only SQL with the schema below; multi-statement and
  non-SELECT/EXPLAIN input is rejected with `code: SQL_WRITE_REJECTED` or
  `SQL_MULTI_STATEMENT`.
- Eight C++ table functions (`value_at`, `first_change_after`, `changes_of`,
  `snapshot`, `intervals`, `intervals_where`, `changed_between`, `edges`),
  plus `sample_on(trigger, edge_type, target, begin, end)` for synchronous
  cross-signal sampling and `search_intervals(predicate, begin, end)` for
  multi-signal interval search via a tiny equality-only predicate language
  (e.g. `'tb.valid = 1 AND tb.ready = 1'`). These two work around DuckDB's
  "table functions cannot take column references" limitation so AI agents
  can express the bread-and-butter waveform questions in one bound call.
- SQL row cap (`--limit N`, default 10000) with `truncated=true` surfaced
  to the caller.
- Packed-byte storage for wide-bus values; 8192-bit payloads cost ~1 KB each.
- Structured JSON errors on every failure path: `{error:{code,message,hint}}`,
  with stable codes documented in `--schema`.
- Linux x86_64 build (`cmake --build build`).

What is **not** done yet:

- WLF, GHW, FSDB input. VCD and FST only.
- Multi-platform builds — Linux only by design.
- Glob / regex selectors in native commands. `context`, `sample` and `find` accept unique suffixes.
- Vector-aware `edges` (only width-1 or 0/1 ints fire rising/falling).
- Sub-query expressions (`signal[31:24]`, masks, multi-signal correlation).
- Streaming for files larger than RAM.

## Build & test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## Quick examples

```bash
# Inspect schema, table functions, and constraints
smartwave --schema

# Native CLI commands
smartwave sim.vcd info
smartwave sim.vcd value-at tb.state 100000
smartwave sim.vcd snapshot 100000

# SQL queries (default LIMIT 10000)
smartwave sim.vcd sql "SELECT path FROM signals ORDER BY path"
smartwave sim.vcd sql "SELECT * FROM value_at('tb.state', 100000)"
smartwave sim.vcd sql "SELECT count(*) FROM intervals_where('tb.valid', 1, 0, NULL)" --limit 5000
```

## Inspect a failure tick

When the log already gives a raw tick and signal names, start here. This
example runs from the repository root after building.

```bash
./build/smartwave tests/fixtures/basic.vcd context 20 clk valid ready state
```

At tick 20 (20 ns) the clock rises, both handshake signals are high, and
`tb.state` reads `0011`. Its previous event was `0101` at tick 10 and its next
event is `0101` at tick 25. The trace shows the final recorded value at that
tick. It cannot establish simulator scheduling order between signals.

- Pass a decimal raw tick or a physical time such as `20ns`, `0.020us` or
  `20000ps`. Native time arguments accept `s`, `ms`, `us`, `ns`, `ps`, `fs`,
  `as` and `zs`. Physical times require a declared timescale and must convert
  exactly to an unsigned 64-bit tick. JSON times and SQL inputs use raw ticks.
- On `context`, `sample` and `find`, `--phase before` reads the last update
  strictly earlier than the tick. At tick 20 above this gives `0101`.
  The default `--phase after` includes all updates at that tick.
- Each selector matches a full case-sensitive path first, then a unique
  dot-separated suffix such as `u_inner.counter`. Repeated paths appear once.
  `SIGNAL_AMBIGUOUS` lists up to five candidates in the hint. Resolve the
  hierarchy before retrying. A missing name can return suggestions without
  selecting any of them. SQL functions still require full paths.
- The JSON contains `timescale`, `start_time`, `end_time`, `time`, and
  `signals` in request order. Each signal includes its path, width, current
  value fields and `event_time`, the last update at or before the tick.
  Before the first update, `event_time`, `value_text` and `value_int` are null.
  Recorded X/Z bits remain visible in `value_text`.
- `before` and `after` contain chronological `[tick, value_text]` pairs
  surrounding that update. Use `--around N` for up to N events per side
  (default 1, zero for just the current value). `omitted_before` and
  `omitted_after` count the remaining events.
- FST uses a signal mask. VCD scans the file and stores only selected changes.
  Trace bounds include VCD timestamp markers or FST header times, so they
  can extend beyond the first and last changes reported by `info`.

## Compare several signals across clock edges

```bash
./build/smartwave tests/fixtures/basic.vcd sample clk valid ready state data --compact
```

The result lists target paths and widths once in `signals`. Each row starts
with the tick, followed by values in that order. For this trace the rows are
`[[5,"0","0","0000","0x0"],[20,"1","1","0011","0x11"]]`. A missing initial
value appears as JSON null. Each cell uses the last recorded update at or
before the edge, including updates at that same tick.

- `--edge` accepts `rising` (default), `falling` and `any`, using the SQL
  `edges()` rules. The first clock assignment establishes the initial level.
- `--begin T` and `--end T` are inclusive times. `--limit N`
  defaults to 32 rows and must be positive. `truncated` means another
  qualifying edge exists. Sampling stops at that point.
- `--compact` works with `sample`, `context` and `find`, including neighboring
  events. It renders fully known buses of 8 or more bits as lowercase hex
  without leading zeros, prefixed with `0x`. Use the signal width for padding.
  Values containing X/Z keep their full bit strings.

## Inspect a cycle from a failure log

```bash
./build/smartwave tests/fixtures/basic.vcd context --clock clk --cycle 1 valid ready state --phase before --around-cycles 1
```

The rows are `[[0,5,"0","0","0000"],[1,20,"1","1","0101"]]`. Each row starts
with `[cycle, tick]` followed by the values in `signals` order. The top-level
`cycle` and `time` identify the requested edge. The clock can be irregular.

Cycle context and `find` share these options.

- `--edge rising|falling|any` picks the transitions to count. The first
  matching transition is cycle 0. Use `--cycle-base 1` for one-based logs.
- `--after-reset rst_n` starts at the first recorded 0 to 1 release.
  For an active-high reset use `--after-reset rst --reset-active high`.
  A missing release is an error. An edge at the release tick counts with
  `--phase after` and is excluded with `--phase before`. The result includes
  `release_time` and the reset signal. Later resets keep the same cycle
  numbering. Check that this matches the testbench counter.
- `--around-cycles N` includes up to N edges on each side (default 2).
  Use zero for just the selected edge. `--compact` preserves X/Z bits.

## Find the first matching edge or run

```bash
./build/smartwave tests/fixtures/clock.vcd find --clock clk --after-reset rst_n --where 'valid && !ready' --consecutive 3 --first data --compact
./build/smartwave tests/fixtures/clock.vcd find --clock clk --after-reset rst_n --unknown data
./build/smartwave tests/fixtures/clock.vcd find --clock clk --after-reset rst_n --where 'valid && !ready && changed(data)'
```

The first command finds a stall starting at cycle 5 (tick 65). Cycle 7
(tick 85) confirms the third consecutive sample. The response includes
`"match":{"cycle":5,"time":65,"confirmed_cycle":7,"confirmed_time":85}`
and a window centered on the confirmation. A long run still returns at
most `2*N+1` rows for radius N. A miss returns `"match":null` and empty
rows with exit status 0. Only the first match is returned. `--first` is
optional. The search stops after collecting the requested trailing edges.

- `--where` joins terms with `&&`. Bare `valid` means `valid == 1`, and
  `!ready` means `ready == 0`. Comparisons support `==` and `!=` with
  unsigned 64-bit decimal, hexadecimal (`0x`) or binary (`0b`) literals.
  Missing values and X/Z fail both numeric comparisons.
- `unknown(data)` or `--unknown data` matches any recorded X or Z bit.
  A missing initial value is JSON null and does not qualify.
- `changed(data)` compares the current and preceding sampled values,
  including X/Z transitions. Both must exist. Check the preceding handshake
  before interpreting a change on the first stalled edge as a violation.
- `--begin` and `--end` bound the run and its window inclusively. Cycle
  numbering stays fixed. `changed()` can use the edge just before the range.
  With reset alignment, reset or unknown reset levels break runs and
  invalidate the previous sample, including pulses between clock edges.
- Additional positional signals appear first, followed by condition signals
  and reset. Names use the same resolution rules as `context`. The search
  sees sampled values only. Use SQL or `changes` to inspect inter-edge pulses.

## Reuse a parsed trace across processes

Caching is opt-in. Use a private local directory outside the source tree.
SmartWave creates the final directory with mode 0700 if its parent exists.

```bash
export SMARTWAVE_CACHE_DIR="$(mktemp -d)"
./build/smartwave tests/fixtures/basic.vcd sample clk valid ready state
./build/smartwave tests/fixtures/basic.vcd context 20 clk valid ready state
```

These two commands share a cache entry because the file path and selector
list, including order and spelling, match. Changing time, edge or output
format reuses the entry. SQL and commands that load the full trace share
a separate entry. Set `SMARTWAVE_CACHE_DEBUG=1` to see hits and misses on
stderr. Unset `SMARTWAVE_CACHE_DIR` to disable caching.

The first query pays the write cost. Cache files contain waveform data and
may be much larger than a compressed FST. Entries over 256 MiB are skipped.
There is no automatic eviction across files or selector lists. Remove the
private cache directory when finished. SmartWave checks source identity,
size, modification and change times, format version and a checksum before
reuse. Stale or damaged entries are rebuilt. If caching is unavailable the
query still runs against the source.

## Performance (Release build, single thread)

Per query, on Verilator-generated VCDs with 16 signals (8 of which are 8192-bit
buses). Wall clock includes parse + query + JSON formatting:

| size  | parse + query | RSS    |
|-------|---------------|--------|
| 10MB  | 0.03s         | 35MB   |
| 100MB | 0.15s         | 48MB   |
| 1GB   | 1.4s          | 178MB  |
| 2GB   | 2.8s          | 325MB  |

The bottleneck is the VCD parser (mmap + tokenizer); DuckDB / SQL execution
adds < 100ms even on the 2GB workload.

### Local FST benchmark

Large FST benchmark files are generated under the ignored
`tests/generated/fst-bench/` directory. Run every preset, or name only the
presets you need:

```bash
tests/benchmark_fst.sh
tests/benchmark_fst.sh 1m 5m
SMARTWAVE_BENCH_RUNS=1 tests/benchmark_fst.sh 1m
```

The presets target approximate compressed file sizes. The script runs each
preset three times and reports the median by default. With direct packed-value
callbacks between libfst and SmartWave, the same 16-signal workload produced:

| preset | FST size | changes | parse + info | RSS |
|--------|----------|---------|--------------|-----|
| 1m     | 1.06MB   | 225,528 | 0.33s        | 272MB |
| 5m     | 5.36MB   | 1,127,528 | 1.62s      | 785MB |
| 10m    | 10.74MB  | 2,255,028 | 3.32s      | 1.41GB |

For FST, compressed size is not directly comparable to VCD size. Parse time
and memory follow the decompressed value-change count more closely than the
on-disk size. Before the packed callback, libfst expanded every binary value
to ASCII and SmartWave immediately packed it again; the same presets took
2.88s, 13.67s, and 26.55s respectively.

## Response format

Every `sql` invocation returns a JSON object:

```json
{
  "columns": [{"name":"path","type":"VARCHAR"}],
  "rows":    [{"path":"tb.state"}],
  "row_count": 1,
  "truncated": false
}
```

`truncated=true` indicates the row cap (`--limit N` or
`SMARTWAVE_ROW_LIMIT`) was hit and additional rows were dropped.

## Goals

SmartWave aims to answer common waveform questions directly:

- What are all signal values at a specific time?
- What is one signal's value at a specific time?
- What signals exist in this waveform?
- What is the total simulation time?
- When did a signal equal a specific value?
- When did a signal first change after a given time?
- Which signals changed in a time window?
- When did valid/ready handshakes occur?
- How many clock cycles are present in a time range?

SmartWave is not intended to replace GUI waveform viewers for visual inspection.
It is intended to make waveform data fast, scriptable, indexable, and easy for
AI agents to query.

## License

SmartWave is licensed under the Apache License, Version 2.0 — see `LICENSE`.
Third-party components and their licenses are documented in `NOTICE`.

## AI-agent skill

A self-contained agent skill ships with the project at
`.claude/skills/smartwave/SKILL.md`. Any Claude-Code-compatible AI agent
that opens this repository auto-loads it and immediately knows how to use
SmartWave (bootstrap commands, the 12 SQL building blocks, the canonical
debug query patterns, error envelope, gotchas).

To enable the skill globally for any project on your machine:

```bash
# Build + install SmartWave
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix ~/.local

# Drop the skill into the user-level skills directory
cp -r ~/.local/share/SmartWave/skill/smartwave ~/.claude/skills/
```

Now `smartwave` is on `$PATH` (assuming `~/.local/bin` is in `$PATH`) and
any Claude session anywhere on your machine knows how to drive it.

## SQL Model

Waveform data is sparse: VCD records only value changes, not every signal value
at every timestamp. SmartWave therefore exposes both raw change events and
waveform-aware functions such as `value_at()` and `snapshot()`.

### Tables

#### `signals`

One row per logical signal.

```sql
signals(
  signal_id INTEGER,
  path TEXT,
  name TEXT,
  scope TEXT,
  width INTEGER,
  type TEXT
);
```

Example:

```sql
SELECT path, width, type
FROM signals
ORDER BY path;
```

#### `changes` (replaced by `changes_of()`)

Earlier drafts of this README described a `changes` table with one row per
event. The current build does **not** materialize a `changes` table in DuckDB
— with millions of value changes, importing them all costs gigabytes of memory
and minutes of latency. Instead, `changes_of(signal, begin_time, end_time)` is
a C++ table function that streams events directly out of the in-memory
waveform; see *Core Waveform Functions* below.

```sql
SELECT time, value_text
FROM changes_of('tb.state', 0, NULL);
```

#### `waveform_info`

Metadata for the loaded waveform.

```sql
waveform_info(
  timescale TEXT,
  start_time INTEGER,
  end_time INTEGER,
  duration_ticks INTEGER,
  signal_count INTEGER,
  change_count INTEGER
);
```

Example:

```sql
SELECT duration_ticks
FROM waveform_info;
```

## Core Waveform Functions

These functions provide the waveform semantics that plain SQL cannot express
well over sparse value-change data.

### `snapshot(time)`

Returns all known signal values at a specific timestamp.

```sql
SELECT *
FROM snapshot(100000);
```

Expected result shape:

```sql
time INTEGER,
signal_id INTEGER,
path TEXT,
value_text TEXT,
value_int BIGINT,
has_unknown BOOLEAN
```

### `value_at(signal, time)`

Returns one signal's value at a specific timestamp.

```sql
SELECT *
FROM value_at('tb.state', 100000);
```

### `changes_of(signal, begin_time, end_time)`

Returns value-change events for one signal in a time range.

```sql
SELECT *
FROM changes_of('tb.state', 0, 200000);
```

### `intervals(signal, begin_time, end_time)`

Converts sparse changes into value-holding intervals.

```sql
SELECT *
FROM intervals('tb.state', 0, 200000);
```

Expected result shape:

```sql
begin_time INTEGER,
end_time INTEGER,
signal_id INTEGER,
path TEXT,
value_text TEXT,
value_int BIGINT,
has_unknown BOOLEAN
```

### `intervals_where(signal, value, begin_time, end_time)`

Returns intervals where a signal equals a target value.

```sql
SELECT *
FROM intervals_where('tb.state', 0x5, 0, 200000);
```

This should return intervals, not one row per tick. A signal that stays at
`0x5` for one million ticks should produce one interval row.

### `first_change_after(signal, time)`

Returns the first value-change event after a given timestamp.

```sql
SELECT *
FROM first_change_after('tb.state', 0x10000);
```

### `edges(signal, edge_type, begin_time, end_time)`

Returns signal edges in a time range.

```sql
SELECT *
FROM edges('tb.clk', 'rising', 0, 200000);
```

Valid edge types:

- `rising`
- `falling`
- `any`

### `changed_between(begin_time, end_time)`

Returns signals that changed in a time range.

```sql
SELECT DISTINCT path
FROM changed_between(1000, 2000)
ORDER BY path;
```

## Recommended First Milestone

The first usable milestone should implement these read-only capabilities:

1. Load a VCD file.
2. Build `signals`, `changes`, and `waveform_info`.
3. Query all signal names.
4. Query total simulation time.
5. Query raw changes for a signal.
6. Query `value_at(signal, time)`.
7. Query `snapshot(time)`.
8. Query `first_change_after(signal, time)`.
9. Query `intervals(signal, begin_time, end_time)`.
10. Query `intervals_where(signal, value, begin_time, end_time)`.

After this milestone, SQL filtering can handle many higher-level questions:

```sql
SELECT *
FROM intervals_where('tb.state', 0x5, 0, 200000)
WHERE begin_time > 10000
ORDER BY begin_time
LIMIT 10;
```

## Example Queries

### 1. All signal values at one time

```sql
SELECT path, value_text
FROM snapshot(100000)
ORDER BY path;
```

### 2. One signal value at one time

```sql
SELECT value_text, value_int
FROM value_at('tb.cpu.state', 100000);
```

### 3. All signal names

```sql
SELECT path
FROM signals
ORDER BY path;
```

### 4. Total waveform duration

```sql
SELECT duration_ticks
FROM waveform_info;
```

### 5. All intervals where a signal equals `0x5`

```sql
SELECT begin_time, end_time, value_text
FROM intervals_where('tb.cpu.state', 0x5, 0, NULL)
ORDER BY begin_time;
```

### 6. First change after `0x10000`

```sql
SELECT time, value_text
FROM first_change_after('tb.cpu.state', 0x10000);
```

### 7. Raw changes after `0x10000`

```sql
SELECT time, value_text
FROM changes_of('tb.cpu.state', 0x10000, NULL)
ORDER BY time
LIMIT 20;
```

### 8. Rising clock edges

```sql
SELECT time
FROM edges('tb.clk', 'rising', 0, NULL)
ORDER BY time
LIMIT 100;
```

### 9. Valid and ready are both high

Use the implemented `search_intervals()` function to find windows where both
signals are high:

```sql
SELECT *
FROM search_intervals('tb.valid = 1 AND tb.ready = 1', 0, NULL);
```

## AI Interface Rules

The AI-facing SQL interface should be constrained and predictable:

- Read-only SQL only.
- Default result limit.
- Query timeout.
- JSON output.
- Clear error messages.
- Stable table and function names.
- Time values are always returned as raw integer ticks.
- Human-readable time formatting can be added as an optional column later.

## Implementation Direction

Recommended architecture:

```text
SmartWave
├── VCD parser
├── Signal registry
├── Per-signal time index
├── Value storage
├── SQL adapter
├── Waveform table functions
└── JSON output layer
```

Recommended SQL strategy:

- Use an embedded SQL engine instead of writing a full SQL parser.
- Prefer DuckDB for analysis-heavy table functions and JSON output.
- Consider SQLite only if binary size and portability matter more than
  analytical query features.

## Non-Goals

- SmartWave does not try to implement every SQL feature itself.
- SmartWave does not expand stable signal values into one row per clock tick.
- SmartWave does not assume every simulation has a clock.
- SmartWave does not hide unknown values; `x`, `z`, and undefined values must
  remain visible in query results.

## Implementation status

SmartWave currently parses VCD and FST into an in-memory waveform model and
provides read-only DuckDB SQL with JSON results. The `signals` and
`waveform_info` tables are materialized. Waveform queries such as
`value_at()`, `changes_of()`, `edges()`, `sample_on()`, and
`search_intervals()` are implemented as table functions.

Known limits include Linux x86_64 for the bundled DuckDB build, exact signal
paths in SQL, no WLF/GHW/FSDB support, and no streaming query for waveforms that
exceed available memory. See *What is not done yet* near the top of this README
for the current feature gaps.

## Build

```bash
cmake -S . -B build
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

DuckDB support is enabled by default. CMake downloads the official DuckDB
`libduckdb-linux-amd64.zip` release package for DuckDB `1.4.4` on Linux x86_64.

To build without DuckDB:

```bash
cmake -S . -B build -DSMARTWAVE_WITH_DUCKDB=OFF
```

## MVP CLI Examples

```bash
./build/smartwave tests/fixtures/basic.vcd info
./build/smartwave tests/fixtures/basic.vcd list
./build/smartwave tests/fixtures/basic.vcd value-at tb.state 12
./build/smartwave tests/fixtures/basic.vcd snapshot 15
./build/smartwave tests/fixtures/basic.vcd changes tb.state 0 30
./build/smartwave tests/fixtures/basic.vcd intervals tb.state 0 30
./build/smartwave tests/fixtures/basic.vcd intervals-where tb.state 0x5 0 30
./build/smartwave tests/fixtures/basic.vcd first-change-after tb.state 20
./build/smartwave tests/fixtures/basic.vcd changed-between 11 16
./build/smartwave --schema
./build/smartwave tests/fixtures/basic.vcd sql "SELECT path FROM signals ORDER BY path"
./build/smartwave tests/fixtures/basic.vcd sql "SELECT * FROM waveform_info"
```

The `sql` command supports ordinary SQL over the materialized `signals` and
`waveform_info` tables, plus the waveform table functions documented above.
