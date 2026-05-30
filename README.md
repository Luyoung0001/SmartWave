# SmartWave

SmartWave is a C++ waveform query engine designed for AI-assisted RTL debug.
It exposes VCD waveform data through a SQL-compatible interface, so agents and
scripts can query simulation results with stable, structured semantics instead
of relying on a graphical waveform viewer.

The core idea is simple:

- C++ parses, indexes, and executes waveform-specific operations.
- SQL handles filtering, sorting, joining, grouping, limiting, and projection.
- AI tools talk to SmartWave through read-only SQL and receive JSON results.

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

## Initial Scope

The first version targets VCD input.

Planned input support:

- VCD parsing
- Signal hierarchy extraction
- Timescale extraction
- Scalar and vector value changes
- Unknown and high-impedance values: `x` and `z`
- Reassembled bit-exploded buses where possible

Out of scope for the first version:

- FSDB, WLF, SHM, FST, or other non-VCD formats
- GUI waveform rendering
- Mutating or rewriting waveform files
- Full protocol decoding
- Full SQL database implementation from scratch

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

#### `changes`

One row per value-change event.

```sql
changes(
  signal_id INTEGER,
  time INTEGER,
  value_text TEXT,
  value_int BIGINT,
  has_unknown BOOLEAN
);
```

Example:

```sql
SELECT c.time, s.path, c.value_text
FROM changes c
JOIN signals s ON s.signal_id = c.signal_id
WHERE s.path = 'tb.state'
ORDER BY c.time;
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

This can be implemented later as a dedicated multi-signal interval function.
For the first version, the engine should provide a higher-level search function
instead of forcing users to write complex temporal joins.

Proposed:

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

## Current Status

Implementation has started.

Current MVP:

- C++20/CMake project skeleton
- Public headers under `include/smartwave/`, implementation files under `src/`
- CLI split into `smartwave::run_cli()`
- VCD header parsing for common `$timescale`, `$scope`, `$upscope`, and `$var`
- Scalar and vector value-change parsing
- In-memory waveform model
- Per-signal change lists
- `value_at()` using binary search
- `snapshot()`
- `changes_of()`
- `intervals()`
- `intervals_where()`
- `first_change_after()`
- `changed_between()`
- JSON-producing CLI commands for the functions above
- `--schema` command exposing the planned SQL tables and table functions
- DuckDB embedded dependency wired through CMake
- `DuckDbEngine` materializing `signals`, `changes`, and `waveform_info`
- SQL query execution with JSON result output
- CTest coverage for core waveform queries and representative CLI commands

Not implemented yet:

- DuckDB table functions
- Bit-exploded bus reassembly
- Extended VCD port states
- Escaped identifier edge cases
- External test framework integration such as Catch2 or GoogleTest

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

The `sql` command currently supports ordinary SQL over the materialized
`signals`, `changes`, and `waveform_info` tables. Waveform-specific table
functions such as `value_at()` and `snapshot()` are still planned.
