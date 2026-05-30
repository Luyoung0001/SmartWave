#include "smartwave/sql/DuckDbEngine.hpp"

#include "smartwave/core/Error.hpp"

#include <duckdb.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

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

// SMARTWAVE_INSERT_TABLE_FUNCTIONS

// TableFunctionInfo carrying a pointer-to-pointer to the active waveform.
// The engine updates *waveform_slot on each attach_waveform() so a single
// catalog registration keeps tracking the latest waveform.
struct WaveformInfo : public duckdb::TableFunctionInfo {
    explicit WaveformInfo(const Waveform** slot) : waveform_slot(slot) {}
    const Waveform** waveform_slot;
};

const Waveform& current_waveform(duckdb::optional_ptr<duckdb::TableFunctionInfo> info) {
    if (!info) {
        throw std::runtime_error("waveform table function missing TableFunctionInfo");
    }
    auto& wave_info = info->Cast<WaveformInfo>();
    if (wave_info.waveform_slot == nullptr || *wave_info.waveform_slot == nullptr) {
        throw std::runtime_error("waveform table function called before attach_waveform()");
    }
    return **wave_info.waveform_slot;
}

std::optional<std::uint64_t> value_to_optional_u64(const duckdb::Value& value) {
    if (value.IsNull()) {
        return std::nullopt;
    }
    const auto signed_value = value.GetValue<std::int64_t>();
    if (signed_value < 0) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(signed_value);
}

std::uint64_t value_to_u64(const duckdb::Value& value, std::uint64_t default_value) {
    if (value.IsNull()) {
        return default_value;
    }
    const auto signed_value = value.GetValue<std::int64_t>();
    if (signed_value < 0) {
        return 0;
    }
    return static_cast<std::uint64_t>(signed_value);
}

std::string value_to_string(const duckdb::Value& value) {
    if (value.IsNull()) {
        throw std::runtime_error("expected a non-null string parameter");
    }
    return value.GetValue<std::string>();
}

std::uint32_t resolve_signal_id(const Waveform& waveform, const std::string& path) {
    const auto* signal = waveform.find_signal(path);
    if (signal == nullptr) {
        throw SmartWaveError(
            ErrorCode::SignalNotFound,
            "unknown signal path: " + path,
            "List signals with: smartwave <file.vcd> sql \"SELECT path FROM signals ORDER BY path\".");
    }
    return signal->id;
}

void emit_value_text_row(duckdb::Vector& vector, duckdb::idx_t row, const Value& value) {
    auto* data = duckdb::FlatVector::GetData<duckdb::string_t>(vector);
    data[row] = duckdb::StringVector::AddString(vector, text_of(value));
}

void emit_value_int_row(duckdb::Vector& vector, duckdb::idx_t row, const Value& value) {
    if (value.int_value.has_value() && !value.has_unknown) {
        auto* data = duckdb::FlatVector::GetData<std::uint64_t>(vector);
        data[row] = *value.int_value;
    } else {
        duckdb::FlatVector::SetNull(vector, row, true);
    }
}

void emit_string_row(duckdb::Vector& vector, duckdb::idx_t row, const std::string& text) {
    auto* data = duckdb::FlatVector::GetData<duckdb::string_t>(vector);
    data[row] = duckdb::StringVector::AddString(vector, text);
}

const duckdb::vector<duckdb::LogicalType>& change_row_types() {
    static const duckdb::vector<duckdb::LogicalType> types{
        duckdb::LogicalType::UBIGINT,  duckdb::LogicalType::UINTEGER,
        duckdb::LogicalType::VARCHAR,  duckdb::LogicalType::VARCHAR,
        duckdb::LogicalType::UBIGINT,  duckdb::LogicalType::BOOLEAN,
    };
    return types;
}
const duckdb::vector<duckdb::string>& change_row_names() {
    static const duckdb::vector<duckdb::string> names{
        "time", "signal_id", "path", "value_text", "value_int", "has_unknown",
    };
    return names;
}

const duckdb::vector<duckdb::LogicalType>& interval_row_types() {
    static const duckdb::vector<duckdb::LogicalType> types{
        duckdb::LogicalType::UBIGINT,  duckdb::LogicalType::UBIGINT,
        duckdb::LogicalType::UINTEGER, duckdb::LogicalType::VARCHAR,
        duckdb::LogicalType::VARCHAR,  duckdb::LogicalType::UBIGINT,
        duckdb::LogicalType::BOOLEAN,
    };
    return types;
}
const duckdb::vector<duckdb::string>& interval_row_names() {
    static const duckdb::vector<duckdb::string> names{
        "begin_time",  "end_time",   "signal_id", "path",
        "value_text",  "value_int",  "has_unknown",
    };
    return names;
}

void write_change_row(duckdb::DataChunk& output, duckdb::idx_t row,
                      std::uint64_t time, std::uint32_t signal_id,
                      const std::string& path, const Value& value) {
    duckdb::FlatVector::GetData<std::uint64_t>(output.data[0])[row] = time;
    duckdb::FlatVector::GetData<std::uint32_t>(output.data[1])[row] = signal_id;
    emit_string_row(output.data[2], row, path);
    emit_value_text_row(output.data[3], row, value);
    emit_value_int_row(output.data[4], row, value);
    duckdb::FlatVector::GetData<bool>(output.data[5])[row] = value.has_unknown;
}

void write_interval_row(duckdb::DataChunk& output, duckdb::idx_t row,
                        std::uint64_t begin_time, std::uint64_t end_time,
                        std::uint32_t signal_id, const std::string& path,
                        const Value& value) {
    duckdb::FlatVector::GetData<std::uint64_t>(output.data[0])[row] = begin_time;
    duckdb::FlatVector::GetData<std::uint64_t>(output.data[1])[row] = end_time;
    duckdb::FlatVector::GetData<std::uint32_t>(output.data[2])[row] = signal_id;
    emit_string_row(output.data[3], row, path);
    emit_value_text_row(output.data[4], row, value);
    emit_value_int_row(output.data[5], row, value);
    duckdb::FlatVector::GetData<bool>(output.data[6])[row] = value.has_unknown;
}

// ---- value_at(signal VARCHAR, time UBIGINT) ----
struct ValueAtBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::uint32_t signal_id = 0;
    std::string path;
    std::uint64_t query_time = 0;
};

struct EmitOnceState : public duckdb::GlobalTableFunctionState {
    bool emitted = false;
};

duckdb::unique_ptr<duckdb::GlobalTableFunctionState> emit_once_init(
    duckdb::ClientContext&, duckdb::TableFunctionInitInput&) {
    return duckdb::make_uniq<EmitOnceState>();
}

duckdb::unique_ptr<duckdb::FunctionData> value_at_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<ValueAtBind>();
    bind->waveform = &waveform;
    bind->path = value_to_string(input.inputs[0]);
    bind->signal_id = resolve_signal_id(waveform, bind->path);
    bind->query_time = input.inputs[1].IsNull() ? 0 : value_to_u64(input.inputs[1], 0);
    return_types = change_row_types();
    names = change_row_names();
    return bind;
}

void value_at_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                       duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<EmitOnceState>();
    if (state.emitted) {
        output.SetCardinality(0);
        return;
    }
    state.emitted = true;

    const auto& bind = data.bind_data->Cast<ValueAtBind>();
    auto value = bind.waveform->value_at(bind.signal_id, bind.query_time);
    if (!value.has_value()) {
        output.SetCardinality(0);
        return;
    }
    write_change_row(output, 0, bind.query_time, bind.signal_id, bind.path, *value);
    output.SetCardinality(1);
}

// ---- first_change_after(signal VARCHAR, time UBIGINT) ----
struct FirstChangeAfterBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::uint32_t signal_id = 0;
    std::string path;
    std::uint64_t after_time = 0;
};

duckdb::unique_ptr<duckdb::FunctionData> first_change_after_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<FirstChangeAfterBind>();
    bind->waveform = &waveform;
    bind->path = value_to_string(input.inputs[0]);
    bind->signal_id = resolve_signal_id(waveform, bind->path);
    bind->after_time = input.inputs[1].IsNull() ? 0 : value_to_u64(input.inputs[1], 0);
    return_types = change_row_types();
    names = change_row_names();
    return bind;
}

void first_change_after_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                                 duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<EmitOnceState>();
    if (state.emitted) {
        output.SetCardinality(0);
        return;
    }
    state.emitted = true;

    const auto& bind = data.bind_data->Cast<FirstChangeAfterBind>();
    auto change = bind.waveform->first_change_after(bind.signal_id, bind.after_time);
    if (!change.has_value()) {
        output.SetCardinality(0);
        return;
    }
    write_change_row(output, 0, change->time, bind.signal_id, bind.path, change->value);
    output.SetCardinality(1);
}

// SMARTWAVE_INSERT_OTHER_TABLE_FUNCTIONS

// ---- changes_of(signal VARCHAR, begin_time UBIGINT, end_time UBIGINT) ----
struct ChangesOfBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::uint32_t signal_id = 0;
    std::string path;
    std::optional<std::uint64_t> begin;
    std::optional<std::uint64_t> end;
};

struct CursorState : public duckdb::GlobalTableFunctionState {
    std::size_t cursor = 0;
};

duckdb::unique_ptr<duckdb::GlobalTableFunctionState> cursor_init(
    duckdb::ClientContext&, duckdb::TableFunctionInitInput&) {
    return duckdb::make_uniq<CursorState>();
}

duckdb::unique_ptr<duckdb::FunctionData> changes_of_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<ChangesOfBind>();
    bind->waveform = &waveform;
    bind->path = value_to_string(input.inputs[0]);
    bind->signal_id = resolve_signal_id(waveform, bind->path);
    bind->begin = value_to_optional_u64(input.inputs[1]);
    bind->end = value_to_optional_u64(input.inputs[2]);
    return_types = change_row_types();
    names = change_row_names();
    return bind;
}

void changes_of_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                         duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<CursorState>();
    const auto& bind = data.bind_data->Cast<ChangesOfBind>();
    const auto& changes = bind.waveform->changes_by_signal()[bind.signal_id];

    if (state.cursor == 0 && bind.begin.has_value()) {
        const auto first = std::lower_bound(
            changes.begin(), changes.end(), *bind.begin,
            [](const Change& change, std::uint64_t t) { return change.time < t; });
        state.cursor = static_cast<std::size_t>(first - changes.begin());
    }

    duckdb::idx_t row = 0;
    while (row < STANDARD_VECTOR_SIZE && state.cursor < changes.size()) {
        const auto& change = changes[state.cursor];
        if (bind.end.has_value() && change.time > *bind.end) {
            state.cursor = changes.size();
            break;
        }
        write_change_row(output, row, change.time, bind.signal_id, bind.path, change.value);
        ++row;
        ++state.cursor;
    }
    output.SetCardinality(row);
}

// ---- snapshot(time UBIGINT) ----
struct SnapshotBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::uint64_t query_time = 0;
};

duckdb::unique_ptr<duckdb::FunctionData> snapshot_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<SnapshotBind>();
    bind->waveform = &waveform;
    bind->query_time = input.inputs[0].IsNull() ? 0 : value_to_u64(input.inputs[0], 0);
    return_types = change_row_types();
    names = change_row_names();
    // override "time" semantics: keep schema for compatibility with existing macro
    return bind;
}

void snapshot_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                       duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<CursorState>();
    const auto& bind = data.bind_data->Cast<SnapshotBind>();
    const auto& signals = bind.waveform->signals();

    duckdb::idx_t row = 0;
    while (row < STANDARD_VECTOR_SIZE && state.cursor < signals.size()) {
        const auto& signal = signals[state.cursor++];
        auto value = bind.waveform->value_at(signal.id, bind.query_time);
        if (!value.has_value()) {
            continue;
        }
        write_change_row(output, row, bind.query_time, signal.id, signal.path, *value);
        ++row;
    }
    output.SetCardinality(row);
}

// ---- intervals(signal VARCHAR, begin_time UBIGINT, end_time UBIGINT) ----
struct IntervalsBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::uint32_t signal_id = 0;
    std::string path;
    std::optional<std::uint64_t> begin;
    std::optional<std::uint64_t> end;
};

struct IntervalsState : public duckdb::GlobalTableFunctionState {
    std::vector<Interval> rows;
    std::size_t cursor = 0;
    bool initialized = false;
};

duckdb::unique_ptr<duckdb::GlobalTableFunctionState> intervals_init(
    duckdb::ClientContext&, duckdb::TableFunctionInitInput&) {
    return duckdb::make_uniq<IntervalsState>();
}

duckdb::unique_ptr<duckdb::FunctionData> intervals_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<IntervalsBind>();
    bind->waveform = &waveform;
    bind->path = value_to_string(input.inputs[0]);
    bind->signal_id = resolve_signal_id(waveform, bind->path);
    bind->begin = value_to_optional_u64(input.inputs[1]);
    bind->end = value_to_optional_u64(input.inputs[2]);
    return_types = interval_row_types();
    names = interval_row_names();
    return bind;
}

void intervals_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                        duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<IntervalsState>();
    const auto& bind = data.bind_data->Cast<IntervalsBind>();
    if (!state.initialized) {
        state.rows = bind.waveform->intervals(bind.signal_id, bind.begin, bind.end);
        state.initialized = true;
    }

    duckdb::idx_t row = 0;
    while (row < STANDARD_VECTOR_SIZE && state.cursor < state.rows.size()) {
        const auto& iv = state.rows[state.cursor++];
        write_interval_row(output, row, iv.begin_time, iv.end_time, bind.signal_id, bind.path, iv.value);
        ++row;
    }
    output.SetCardinality(row);
}

// ---- intervals_where(signal VARCHAR, target ANY, begin_time UBIGINT, end_time UBIGINT) ----
struct IntervalsWhereBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::uint32_t signal_id = 0;
    std::string path;
    Value target;
    std::optional<std::uint64_t> begin;
    std::optional<std::uint64_t> end;
};

Value parse_target_value(const duckdb::Value& input, std::uint32_t width) {
    if (input.IsNull()) {
        Value v;
        v.width = width;
        return v;
    }
    const auto type_id = input.type().id();
    if (type_id == duckdb::LogicalTypeId::TINYINT || type_id == duckdb::LogicalTypeId::SMALLINT ||
        type_id == duckdb::LogicalTypeId::INTEGER || type_id == duckdb::LogicalTypeId::BIGINT ||
        type_id == duckdb::LogicalTypeId::UTINYINT || type_id == duckdb::LogicalTypeId::USMALLINT ||
        type_id == duckdb::LogicalTypeId::UINTEGER || type_id == duckdb::LogicalTypeId::UBIGINT ||
        type_id == duckdb::LogicalTypeId::HUGEINT || type_id == duckdb::LogicalTypeId::UHUGEINT) {
        std::uint64_t integer = 0;
        if (type_id == duckdb::LogicalTypeId::UBIGINT || type_id == duckdb::LogicalTypeId::UINTEGER ||
            type_id == duckdb::LogicalTypeId::USMALLINT || type_id == duckdb::LogicalTypeId::UTINYINT ||
            type_id == duckdb::LogicalTypeId::UHUGEINT) {
            integer = input.GetValue<std::uint64_t>();
        } else {
            const auto signed_value = input.GetValue<std::int64_t>();
            integer = signed_value < 0 ? 0ULL : static_cast<std::uint64_t>(signed_value);
        }
        // Match the in-waveform storage convention so values_equal works:
        //   width <= 64 (or unspecified): only int_value is set, text is empty.
        //   width > 64: pack bits big-endian; int_value remains set since the
        //               value fits in 64 bits.
        Value v;
        v.width = width;
        v.has_unknown = false;
        v.int_value = integer;
        if (width > 64) {
            const std::size_t n_bytes = static_cast<std::size_t>((width + 7U) / 8U);
            v.text.assign(n_bytes, '\0');
            auto* packed = reinterpret_cast<unsigned char*>(v.text.data());
            for (std::uint32_t i = 0; i < 64 && i < width; ++i) {
                if ((integer >> i) & 1U) {
                    const std::size_t byte_idx = n_bytes - 1 - (i / 8);
                    packed[byte_idx] |= static_cast<unsigned char>(1U << (i % 8));
                }
            }
        }
        return v;
    }
    return make_value(input.GetValue<std::string>(), width);
}

duckdb::unique_ptr<duckdb::FunctionData> intervals_where_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<IntervalsWhereBind>();
    bind->waveform = &waveform;
    bind->path = value_to_string(input.inputs[0]);
    bind->signal_id = resolve_signal_id(waveform, bind->path);
    const auto* signal = waveform.signal_by_id(bind->signal_id);
    bind->target = parse_target_value(input.inputs[1], signal ? signal->width : 0);
    bind->begin = value_to_optional_u64(input.inputs[2]);
    bind->end = value_to_optional_u64(input.inputs[3]);
    return_types = interval_row_types();
    names = interval_row_names();
    return bind;
}

void intervals_where_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                              duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<IntervalsState>();
    const auto& bind = data.bind_data->Cast<IntervalsWhereBind>();
    if (!state.initialized) {
        state.rows = bind.waveform->intervals_where(bind.signal_id, bind.target, bind.begin, bind.end);
        state.initialized = true;
    }

    duckdb::idx_t row = 0;
    while (row < STANDARD_VECTOR_SIZE && state.cursor < state.rows.size()) {
        const auto& iv = state.rows[state.cursor++];
        write_interval_row(output, row, iv.begin_time, iv.end_time, bind.signal_id, bind.path, iv.value);
        ++row;
    }
    output.SetCardinality(row);
}

// ---- changed_between(begin_time UBIGINT, end_time UBIGINT) ----
struct ChangedBetweenBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};

duckdb::unique_ptr<duckdb::FunctionData> changed_between_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<ChangedBetweenBind>();
    bind->waveform = &waveform;
    bind->begin = value_to_u64(input.inputs[0], 0);
    bind->end = input.inputs[1].IsNull() ? std::numeric_limits<std::uint64_t>::max()
                                          : value_to_u64(input.inputs[1], 0);
    return_types = {duckdb::LogicalType::UINTEGER, duckdb::LogicalType::VARCHAR,
                    duckdb::LogicalType::VARCHAR, duckdb::LogicalType::UINTEGER};
    names = {"signal_id", "path", "type", "width"};
    return bind;
}

struct ChangedBetweenState : public duckdb::GlobalTableFunctionState {
    std::vector<const Signal*> signals;
    std::size_t cursor = 0;
    bool initialized = false;
};

duckdb::unique_ptr<duckdb::GlobalTableFunctionState> changed_between_init(
    duckdb::ClientContext&, duckdb::TableFunctionInitInput&) {
    return duckdb::make_uniq<ChangedBetweenState>();
}

void changed_between_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                              duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<ChangedBetweenState>();
    const auto& bind = data.bind_data->Cast<ChangedBetweenBind>();
    if (!state.initialized) {
        state.signals = bind.waveform->changed_between(bind.begin, bind.end);
        std::sort(state.signals.begin(), state.signals.end(),
                  [](const Signal* a, const Signal* b) { return a->path < b->path; });
        state.initialized = true;
    }

    duckdb::idx_t row = 0;
    while (row < STANDARD_VECTOR_SIZE && state.cursor < state.signals.size()) {
        const auto* signal = state.signals[state.cursor++];
        duckdb::FlatVector::GetData<std::uint32_t>(output.data[0])[row] = signal->id;
        emit_string_row(output.data[1], row, signal->path);
        emit_string_row(output.data[2], row, signal->type);
        duckdb::FlatVector::GetData<std::uint32_t>(output.data[3])[row] = signal->width;
        ++row;
    }
    output.SetCardinality(row);
}

// ---- edges(signal VARCHAR, edge_type VARCHAR, begin_time UBIGINT, end_time UBIGINT) ----
struct EdgesBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::uint32_t signal_id = 0;
    std::string path;
    std::string edge_type;
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};

struct EdgesRow {
    std::uint64_t time = 0;
    Value previous;
    Value current;
};

struct EdgesState : public duckdb::GlobalTableFunctionState {
    std::vector<EdgesRow> rows;
    std::size_t cursor = 0;
    bool initialized = false;
};

duckdb::unique_ptr<duckdb::GlobalTableFunctionState> edges_init(
    duckdb::ClientContext&, duckdb::TableFunctionInitInput&) {
    return duckdb::make_uniq<EdgesState>();
}

duckdb::unique_ptr<duckdb::FunctionData> edges_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<EdgesBind>();
    bind->waveform = &waveform;
    bind->path = value_to_string(input.inputs[0]);
    bind->signal_id = resolve_signal_id(waveform, bind->path);
    bind->edge_type = value_to_string(input.inputs[1]);
    std::transform(bind->edge_type.begin(), bind->edge_type.end(), bind->edge_type.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    bind->begin = value_to_u64(input.inputs[2], 0);
    bind->end = input.inputs[3].IsNull() ? std::numeric_limits<std::uint64_t>::max()
                                          : value_to_u64(input.inputs[3], 0);
    return_types = {
        duckdb::LogicalType::UBIGINT,  duckdb::LogicalType::UINTEGER,
        duckdb::LogicalType::VARCHAR,  duckdb::LogicalType::VARCHAR,
        duckdb::LogicalType::UBIGINT,  duckdb::LogicalType::VARCHAR,
        duckdb::LogicalType::UBIGINT,  duckdb::LogicalType::BOOLEAN,
    };
    names = {
        "time",         "signal_id",     "path",
        "previous_value_text", "previous_value_int",
        "value_text",   "value_int",     "has_unknown",
    };
    return bind;
}

bool edge_matches(const std::string& edge_type, const Value& previous, const Value& current) {
    if (values_equal(previous, current)) {
        return false;
    }
    if (edge_type == "any") {
        return true;
    }
    if (!previous.int_value.has_value() || !current.int_value.has_value()) {
        return false;
    }
    if (edge_type == "rising") {
        return *previous.int_value == 0 && *current.int_value == 1;
    }
    if (edge_type == "falling") {
        return *previous.int_value == 1 && *current.int_value == 0;
    }
    return false;
}

void edges_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                    duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<EdgesState>();
    const auto& bind = data.bind_data->Cast<EdgesBind>();
    if (!state.initialized) {
        const auto& changes = bind.waveform->changes_by_signal()[bind.signal_id];
        for (std::size_t i = 1; i < changes.size(); ++i) {
            const auto& prev = changes[i - 1];
            const auto& curr = changes[i];
            if (curr.time < bind.begin || curr.time > bind.end) {
                continue;
            }
            if (!edge_matches(bind.edge_type, prev.value, curr.value)) {
                continue;
            }
            state.rows.push_back({curr.time, prev.value, curr.value});
        }
        state.initialized = true;
    }

    duckdb::idx_t row = 0;
    while (row < STANDARD_VECTOR_SIZE && state.cursor < state.rows.size()) {
        const auto& edge = state.rows[state.cursor++];
        duckdb::FlatVector::GetData<std::uint64_t>(output.data[0])[row] = edge.time;
        duckdb::FlatVector::GetData<std::uint32_t>(output.data[1])[row] = bind.signal_id;
        emit_string_row(output.data[2], row, bind.path);
        emit_value_text_row(output.data[3], row, edge.previous);
        emit_value_int_row(output.data[4], row, edge.previous);
        emit_value_text_row(output.data[5], row, edge.current);
        emit_value_int_row(output.data[6], row, edge.current);
        duckdb::FlatVector::GetData<bool>(output.data[7])[row] = edge.current.has_unknown;
        ++row;
    }
    output.SetCardinality(row);
}

// ---- sample_on(trigger VARCHAR, edge_type VARCHAR, target VARCHAR, begin BIGINT, end BIGINT) ----
// For every edge of `trigger` matching `edge_type` in [begin,end], emit the
// value of `target` at that timestamp. This is the synchronous-sampling
// primitive: sample state at every clock posedge, sample data at every valid
// handshake, etc. It exists because DuckDB table functions cannot take column
// references as arguments, so users cannot write
//   SELECT value_at(...,e.time) FROM edges(...) e
// directly. This function provides the equivalent in one bound call.
struct SampleOnBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::uint32_t trigger_signal_id = 0;
    std::uint32_t target_signal_id = 0;
    std::string trigger_path;
    std::string target_path;
    std::string edge_type;
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};

struct SampleOnRow {
    std::uint64_t time = 0;
    Value value;
};

struct SampleOnState : public duckdb::GlobalTableFunctionState {
    std::vector<SampleOnRow> rows;
    std::size_t cursor = 0;
    bool initialized = false;
};

duckdb::unique_ptr<duckdb::GlobalTableFunctionState> sample_on_init(
    duckdb::ClientContext&, duckdb::TableFunctionInitInput&) {
    return duckdb::make_uniq<SampleOnState>();
}

duckdb::unique_ptr<duckdb::FunctionData> sample_on_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<SampleOnBind>();
    bind->waveform = &waveform;
    bind->trigger_path = value_to_string(input.inputs[0]);
    bind->trigger_signal_id = resolve_signal_id(waveform, bind->trigger_path);
    bind->edge_type = value_to_string(input.inputs[1]);
    std::transform(bind->edge_type.begin(), bind->edge_type.end(), bind->edge_type.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    bind->target_path = value_to_string(input.inputs[2]);
    bind->target_signal_id = resolve_signal_id(waveform, bind->target_path);
    bind->begin = value_to_u64(input.inputs[3], 0);
    bind->end = input.inputs[4].IsNull() ? std::numeric_limits<std::uint64_t>::max()
                                          : value_to_u64(input.inputs[4], 0);
    return_types = change_row_types();
    names = change_row_names();
    return bind;
}

void sample_on_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                        duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<SampleOnState>();
    const auto& bind = data.bind_data->Cast<SampleOnBind>();
    if (!state.initialized) {
        const auto& trigger_changes = bind.waveform->changes_by_signal()[bind.trigger_signal_id];
        for (std::size_t i = 1; i < trigger_changes.size(); ++i) {
            const auto& prev = trigger_changes[i - 1];
            const auto& curr = trigger_changes[i];
            if (curr.time < bind.begin || curr.time > bind.end) {
                continue;
            }
            if (!edge_matches(bind.edge_type, prev.value, curr.value)) {
                continue;
            }
            auto sampled = bind.waveform->value_at(bind.target_signal_id, curr.time);
            if (!sampled.has_value()) {
                continue;
            }
            state.rows.push_back({curr.time, std::move(*sampled)});
        }
        state.initialized = true;
    }

    duckdb::idx_t row = 0;
    while (row < STANDARD_VECTOR_SIZE && state.cursor < state.rows.size()) {
        const auto& sample = state.rows[state.cursor++];
        write_change_row(output, row, sample.time, bind.target_signal_id, bind.target_path, sample.value);
        ++row;
    }
    output.SetCardinality(row);
}

// ---- search_intervals(predicate VARCHAR, begin BIGINT, end BIGINT) ----
// Predicate grammar (intentionally tiny so AI agents and humans can both write
// it without a manual):
//
//   predicate := clause (AND clause)*
//   clause    := path ('=' | '!=') literal
//   path      := dotted identifier characters [A-Za-z0-9_.]+
//   literal   := <decimal> | 0x<hex> | 0b<binary> | x | z
//
// AND is left-associative and case-insensitive. The result is the set of
// time intervals during which every clause holds, clipped to [begin, end].
//
// This exists because DuckDB cannot accept lateral joins on table functions:
// without it, an AI must write multi-CTE intersections by hand.

enum class PredicateOp { Eq, Neq };

struct PredicateLiteral {
    bool is_int = false;
    std::uint64_t int_value = 0;
    std::string text_value; // raw form for non-integer literals (x, z, …)
};

struct PredicateClause {
    std::string path;
    PredicateOp op;
    PredicateLiteral literal;
};

[[noreturn]] void throw_predicate_error(const std::string& msg, std::string_view src) {
    throw SmartWaveError(
        ErrorCode::SqlPredicateError,
        "search_intervals predicate: " + msg + " (in `" + std::string(src) + "`)",
        "Predicate grammar: PATH (= | !=) LITERAL [AND PATH (= | !=) LITERAL ...]; "
        "literals are decimal, 0x..., 0b..., or x/z. See --schema.");
}

bool is_ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' ||
           c == '[' || c == ']' || c == ':';
}

void skip_pred_ws(std::string_view src, std::size_t& pos) {
    while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) {
        ++pos;
    }
}

bool eat_keyword_and(std::string_view src, std::size_t& pos) {
    skip_pred_ws(src, pos);
    if (pos + 3 > src.size()) return false;
    if ((src[pos] == 'A' || src[pos] == 'a') &&
        (src[pos + 1] == 'N' || src[pos + 1] == 'n') &&
        (src[pos + 2] == 'D' || src[pos + 2] == 'd')) {
        if (pos + 3 == src.size() || !is_ident_char(src[pos + 3])) {
            pos += 3;
            return true;
        }
    }
    return false;
}

PredicateLiteral parse_predicate_literal(std::string_view src, std::size_t& pos) {
    skip_pred_ws(src, pos);
    if (pos >= src.size()) {
        throw_predicate_error("expected literal value", src);
    }
    const std::size_t start = pos;
    while (pos < src.size() && !std::isspace(static_cast<unsigned char>(src[pos]))) {
        ++pos;
    }
    std::string token(src.substr(start, pos - start));
    PredicateLiteral lit;
    if (token == "x" || token == "X" || token == "z" || token == "Z") {
        lit.is_int = false;
        lit.text_value = token;
        return lit;
    }
    // Numeric: decimal, 0x..., 0b...
    int base = 10;
    std::size_t scan_start = 0;
    if (token.size() > 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X')) {
        base = 16;
        scan_start = 2;
    } else if (token.size() > 2 && token[0] == '0' && (token[1] == 'b' || token[1] == 'B')) {
        base = 2;
        scan_start = 2;
    }
    if (scan_start >= token.size()) {
        throw_predicate_error("invalid literal `" + token + "`", src);
    }
    std::uint64_t value = 0;
    for (std::size_t i = scan_start; i < token.size(); ++i) {
        const char ch = token[i];
        int digit = -1;
        if (ch >= '0' && ch <= '9') digit = ch - '0';
        else if (base == 16 && ch >= 'a' && ch <= 'f') digit = ch - 'a' + 10;
        else if (base == 16 && ch >= 'A' && ch <= 'F') digit = ch - 'A' + 10;
        if (digit < 0 || digit >= base) {
            throw_predicate_error("invalid digit in literal `" + token + "`", src);
        }
        value = value * static_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(digit);
    }
    lit.is_int = true;
    lit.int_value = value;
    return lit;
}

std::vector<PredicateClause> parse_predicate(std::string_view src) {
    std::vector<PredicateClause> clauses;
    std::size_t pos = 0;
    while (true) {
        skip_pred_ws(src, pos);
        if (pos >= src.size()) {
            break;
        }
        // path
        const std::size_t path_start = pos;
        while (pos < src.size() && is_ident_char(src[pos])) {
            ++pos;
        }
        if (pos == path_start) {
            throw_predicate_error("expected signal path", src);
        }
        PredicateClause clause;
        clause.path.assign(src.substr(path_start, pos - path_start));

        skip_pred_ws(src, pos);
        if (pos >= src.size()) {
            throw_predicate_error("expected operator after `" + clause.path + "`", src);
        }
        if (pos + 1 < src.size() && src[pos] == '!' && src[pos + 1] == '=') {
            clause.op = PredicateOp::Neq;
            pos += 2;
        } else if (src[pos] == '=') {
            clause.op = PredicateOp::Eq;
            pos += 1;
        } else {
            throw_predicate_error("expected `=` or `!=` after `" + clause.path + "`", src);
        }

        clause.literal = parse_predicate_literal(src, pos);
        clauses.push_back(std::move(clause));

        if (!eat_keyword_and(src, pos)) {
            skip_pred_ws(src, pos);
            if (pos < src.size()) {
                throw_predicate_error(
                    "unexpected trailing input near `" + std::string(src.substr(pos)) + "`",
                    src);
            }
            break;
        }
    }
    if (clauses.empty()) {
        throw_predicate_error("predicate is empty", src);
    }
    return clauses;
}

Value materialize_clause_target(const PredicateLiteral& lit, std::uint32_t width) {
    if (lit.is_int) {
        Value v;
        v.width = width;
        v.has_unknown = false;
        v.int_value = lit.int_value;
        if (width > 64) {
            const std::size_t n_bytes = static_cast<std::size_t>((width + 7U) / 8U);
            v.text.assign(n_bytes, '\0');
            auto* packed = reinterpret_cast<unsigned char*>(v.text.data());
            for (std::uint32_t i = 0; i < 64 && i < width; ++i) {
                if ((lit.int_value >> i) & 1U) {
                    const std::size_t byte_idx = n_bytes - 1 - (i / 8);
                    packed[byte_idx] |= static_cast<unsigned char>(1U << (i % 8));
                }
            }
        }
        return v;
    }
    return make_value(lit.text_value, width);
}

// Two-pointer intersection of two sorted, non-overlapping interval lists.
std::vector<std::pair<std::uint64_t, std::uint64_t>> intersect_intervals(
    const std::vector<std::pair<std::uint64_t, std::uint64_t>>& a,
    const std::vector<std::pair<std::uint64_t, std::uint64_t>>& b) {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> out;
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < a.size() && j < b.size()) {
        const auto begin = std::max(a[i].first, b[j].first);
        const auto end = std::min(a[i].second, b[j].second);
        if (begin < end) {
            out.emplace_back(begin, end);
        }
        if (a[i].second < b[j].second) {
            ++i;
        } else {
            ++j;
        }
    }
    return out;
}

struct SearchIntervalsBind : public duckdb::TableFunctionData {
    const Waveform* waveform = nullptr;
    std::string raw_predicate;
    std::vector<PredicateClause> clauses;
    std::optional<std::uint64_t> begin;
    std::optional<std::uint64_t> end;
};

struct SearchIntervalsState : public duckdb::GlobalTableFunctionState {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> result;
    std::size_t cursor = 0;
    bool initialized = false;
};

duckdb::unique_ptr<duckdb::GlobalTableFunctionState> search_intervals_init(
    duckdb::ClientContext&, duckdb::TableFunctionInitInput&) {
    return duckdb::make_uniq<SearchIntervalsState>();
}

duckdb::unique_ptr<duckdb::FunctionData> search_intervals_bind(
    duckdb::ClientContext&, duckdb::TableFunctionBindInput& input,
    duckdb::vector<duckdb::LogicalType>& return_types,
    duckdb::vector<duckdb::string>& names) {
    const auto& waveform = current_waveform(input.info);
    auto bind = duckdb::make_uniq<SearchIntervalsBind>();
    bind->waveform = &waveform;
    bind->raw_predicate = value_to_string(input.inputs[0]);
    bind->clauses = parse_predicate(bind->raw_predicate);
    bind->begin = value_to_optional_u64(input.inputs[1]);
    bind->end = value_to_optional_u64(input.inputs[2]);
    // Validate signal paths upfront so a malformed predicate fails fast.
    for (const auto& clause : bind->clauses) {
        (void)resolve_signal_id(waveform, clause.path);
    }
    return_types = {duckdb::LogicalType::UBIGINT, duckdb::LogicalType::UBIGINT};
    names = {"begin_time", "end_time"};
    return bind;
}

void search_intervals_function(duckdb::ClientContext&, duckdb::TableFunctionInput& data,
                               duckdb::DataChunk& output) {
    auto& state = data.global_state->Cast<SearchIntervalsState>();
    const auto& bind = data.bind_data->Cast<SearchIntervalsBind>();
    if (!state.initialized) {
        std::vector<std::pair<std::uint64_t, std::uint64_t>> running;
        bool first = true;
        for (const auto& clause : bind.clauses) {
            const auto signal_id = resolve_signal_id(*bind.waveform, clause.path);
            const auto* signal = bind.waveform->signal_by_id(signal_id);
            const auto target = materialize_clause_target(clause.literal,
                                                          signal ? signal->width : 0);
            const auto all = bind.waveform->intervals(signal_id, bind.begin, bind.end);
            std::vector<std::pair<std::uint64_t, std::uint64_t>> matched;
            matched.reserve(all.size());
            for (const auto& iv : all) {
                const bool eq = values_equal(iv.value, target);
                const bool keep = (clause.op == PredicateOp::Eq) ? eq : !eq;
                if (keep) {
                    matched.emplace_back(iv.begin_time, iv.end_time);
                }
            }
            if (first) {
                running = std::move(matched);
                first = false;
            } else {
                running = intersect_intervals(running, matched);
            }
            if (running.empty()) {
                break;
            }
        }
        state.result = std::move(running);
        state.initialized = true;
    }

    duckdb::idx_t row = 0;
    while (row < STANDARD_VECTOR_SIZE && state.cursor < state.result.size()) {
        const auto& iv = state.result[state.cursor++];
        duckdb::FlatVector::GetData<std::uint64_t>(output.data[0])[row] = iv.first;
        duckdb::FlatVector::GetData<std::uint64_t>(output.data[1])[row] = iv.second;
        ++row;
    }
    output.SetCardinality(row);
}

// SMARTWAVE_INSERT_REGISTER_TABLE_FUNCTIONS

void register_waveform_table_functions(duckdb::Connection& connection,
                                       duckdb::shared_ptr<WaveformInfo> info) {
    auto register_one = [&](duckdb::TableFunction function) {
        function.function_info = info;
        duckdb::CreateTableFunctionInfo create_info(std::move(function));
        connection.BeginTransaction();
        try {
            auto& catalog = duckdb::Catalog::GetSystemCatalog(*connection.context);
            catalog.CreateTableFunction(*connection.context, create_info);
            connection.Commit();
        } catch (...) {
            connection.Rollback();
            throw;
        }
    };

    register_one(duckdb::TableFunction(
        "value_at", {duckdb::LogicalType::VARCHAR, duckdb::LogicalType::BIGINT},
        value_at_function, value_at_bind, emit_once_init));

    register_one(duckdb::TableFunction(
        "first_change_after", {duckdb::LogicalType::VARCHAR, duckdb::LogicalType::BIGINT},
        first_change_after_function, first_change_after_bind, emit_once_init));

    register_one(duckdb::TableFunction(
        "changes_of",
        {duckdb::LogicalType::VARCHAR, duckdb::LogicalType::BIGINT, duckdb::LogicalType::BIGINT},
        changes_of_function, changes_of_bind, cursor_init));

    register_one(duckdb::TableFunction(
        "snapshot", {duckdb::LogicalType::BIGINT},
        snapshot_function, snapshot_bind, cursor_init));

    register_one(duckdb::TableFunction(
        "intervals",
        {duckdb::LogicalType::VARCHAR, duckdb::LogicalType::BIGINT, duckdb::LogicalType::BIGINT},
        intervals_function, intervals_bind, intervals_init));

    register_one(duckdb::TableFunction(
        "intervals_where",
        {duckdb::LogicalType::VARCHAR, duckdb::LogicalType::ANY,
         duckdb::LogicalType::BIGINT, duckdb::LogicalType::BIGINT},
        intervals_where_function, intervals_where_bind, intervals_init));

    register_one(duckdb::TableFunction(
        "changed_between", {duckdb::LogicalType::BIGINT, duckdb::LogicalType::BIGINT},
        changed_between_function, changed_between_bind, changed_between_init));

    register_one(duckdb::TableFunction(
        "edges",
        {duckdb::LogicalType::VARCHAR, duckdb::LogicalType::VARCHAR,
         duckdb::LogicalType::BIGINT, duckdb::LogicalType::BIGINT},
        edges_function, edges_bind, edges_init));

    register_one(duckdb::TableFunction(
        "sample_on",
        {duckdb::LogicalType::VARCHAR, duckdb::LogicalType::VARCHAR,
         duckdb::LogicalType::VARCHAR, duckdb::LogicalType::BIGINT,
         duckdb::LogicalType::BIGINT},
        sample_on_function, sample_on_bind, sample_on_init));

    register_one(duckdb::TableFunction(
        "search_intervals",
        {duckdb::LogicalType::VARCHAR, duckdb::LogicalType::BIGINT,
         duckdb::LogicalType::BIGINT},
        search_intervals_function, search_intervals_bind, search_intervals_init));
}

// SMARTWAVE_INSERT_RESULT_TO_JSON

void append_value_json(std::ostringstream& out, const duckdb::Value& value) {
    if (value.IsNull()) {
        out << "null";
        return;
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

// Wraps the result as
// {"columns":[{name,type}],"rows":[...],"row_count":N,"truncated":bool}
// and stops emitting rows once `row_limit` is reached.
std::string result_to_json_wrapped(duckdb::MaterializedQueryResult& result,
                                   std::uint64_t row_limit) {
    std::ostringstream out;
    out << "{\"columns\":[";
    for (duckdb::idx_t c = 0; c < result.ColumnCount(); ++c) {
        if (c != 0) {
            out << ",";
        }
        out << "{\"name\":\"" << json_escape(result.names[c]) << "\","
            << "\"type\":\"" << json_escape(result.types[c].ToString()) << "\"}";
    }
    out << "],\"rows\":[";

    std::uint64_t emitted = 0;
    bool truncated = false;
    bool first_row = true;
    while (true) {
        auto chunk = result.Fetch();
        if (!chunk) {
            break;
        }
        for (duckdb::idx_t r = 0; r < chunk->size(); ++r) {
            if (emitted >= row_limit) {
                truncated = true;
                break;
            }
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
                append_value_json(out, value);
            }
            out << "}";
            ++emitted;
        }
        if (truncated) {
            break;
        }
    }

    out << "],\"row_count\":" << emitted
        << ",\"truncated\":" << (truncated ? "true" : "false") << "}";
    return out.str();
}

bool statement_type_is_read_only(duckdb::StatementType type) {
    return type == duckdb::StatementType::SELECT_STATEMENT ||
           type == duckdb::StatementType::EXPLAIN_STATEMENT;
}

const char* statement_type_label(duckdb::StatementType type) {
    switch (type) {
    case duckdb::StatementType::SELECT_STATEMENT: return "SELECT";
    case duckdb::StatementType::INSERT_STATEMENT: return "INSERT";
    case duckdb::StatementType::UPDATE_STATEMENT: return "UPDATE";
    case duckdb::StatementType::DELETE_STATEMENT: return "DELETE";
    case duckdb::StatementType::CREATE_STATEMENT: return "CREATE";
    case duckdb::StatementType::DROP_STATEMENT: return "DROP";
    case duckdb::StatementType::ALTER_STATEMENT: return "ALTER";
    case duckdb::StatementType::COPY_STATEMENT: return "COPY";
    case duckdb::StatementType::PRAGMA_STATEMENT: return "PRAGMA";
    case duckdb::StatementType::SET_STATEMENT: return "SET";
    case duckdb::StatementType::ATTACH_STATEMENT: return "ATTACH";
    case duckdb::StatementType::DETACH_STATEMENT: return "DETACH";
    case duckdb::StatementType::TRANSACTION_STATEMENT: return "TRANSACTION";
    case duckdb::StatementType::CALL_STATEMENT: return "CALL";
    case duckdb::StatementType::EXECUTE_STATEMENT: return "EXECUTE";
    case duckdb::StatementType::PREPARE_STATEMENT: return "PREPARE";
    case duckdb::StatementType::EXPORT_STATEMENT: return "EXPORT";
    case duckdb::StatementType::VACUUM_STATEMENT: return "VACUUM";
    case duckdb::StatementType::ANALYZE_STATEMENT: return "ANALYZE";
    case duckdb::StatementType::EXPLAIN_STATEMENT: return "EXPLAIN";
    default: return "<unsupported>";
    }
}

// SMARTWAVE_INSERT_ENGINE
class DuckDbEngine final : public SqlEngine {
public:
    DuckDbEngine()
        : database_(nullptr), connection_(database_), waveform_(nullptr) {
        auto info = duckdb::make_shared_ptr<WaveformInfo>(&waveform_);
        register_waveform_table_functions(connection_, std::move(info));
    }

    void attach_waveform(const Waveform& waveform) override {
        waveform_ = &waveform;

        exec_checked(connection_, "DROP TABLE IF EXISTS signals");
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
                throw std::runtime_error(
                    signal_stmt ? signal_stmt->GetError() : "failed to prepare signals insert");
            }
            for (const auto& signal : waveform.signals()) {
                auto result = signal_stmt->Execute(
                    signal.id, signal.path, signal.name, signal.scope, signal.width, signal.type);
                if (!result || result->HasError()) {
                    throw std::runtime_error(
                        result ? result->GetError() : "failed to insert signal");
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
        // Parse first so we can enforce read-only single-statement semantics
        // before the SQL ever reaches the executor.
        duckdb::vector<duckdb::unique_ptr<duckdb::SQLStatement>> statements;
        try {
            statements = connection_.ExtractStatements(sql);
        } catch (const std::exception& e) {
            throw SmartWaveError(
                ErrorCode::SqlParseError,
                std::string("SQL parse error: ") + e.what(),
                "Check the query syntax against --schema; only SELECT and EXPLAIN are accepted.");
        }
        if (statements.empty()) {
            throw SmartWaveError(
                ErrorCode::SqlParseError,
                "SQL parse error: no statement found",
                "Pass a single SELECT or EXPLAIN statement.");
        }
        if (statements.size() > 1) {
            throw SmartWaveError(
                ErrorCode::SqlMultiStatement,
                "SQL guard: multi-statement input is not allowed (got " +
                    std::to_string(statements.size()) + " statements)",
                "Submit one SELECT or EXPLAIN at a time; combine with subqueries or CTEs if needed.");
        }
        const auto type = statements.front()->type;
        if (!statement_type_is_read_only(type)) {
            throw SmartWaveError(
                ErrorCode::SqlWriteRejected,
                std::string("SQL guard: only SELECT and EXPLAIN are allowed (got ") +
                    statement_type_label(type) + ")",
                "SmartWave is read-only. Use SELECT against signals/waveform_info or one of the table_functions listed in --schema.");
        }

        auto result = connection_.Query(sql);
        if (!result || result->HasError()) {
            const std::string err = result ? result->GetError() : "DuckDB query failed";
            // DuckDB wraps exceptions thrown from inside our C++ table-function
            // bind hooks into a generic "Invalid Error: …" string. Re-surface the
            // original SmartWave code so AI consumers see a stable shape no matter
            // whether the lookup happened via CLI or via SQL.
            if (err.find("unknown signal path:") != std::string::npos) {
                throw SmartWaveError(
                    ErrorCode::SignalNotFound,
                    err,
                    "List signals with: SELECT path FROM signals ORDER BY path.");
            }
            if (err.find("search_intervals predicate:") != std::string::npos) {
                throw SmartWaveError(
                    ErrorCode::SqlPredicateError,
                    err,
                    "Predicate grammar: PATH (= | !=) LITERAL [AND ...]; "
                    "literals are decimal, 0x..., 0b..., or x/z. See --schema.");
            }
            // DuckDB's lateral-join restriction is the single most common
            // beginner mistake when calling smartwave's table functions; point
            // straight at sample_on / search_intervals as the fix.
            if (err.find("does not support lateral join column parameters") != std::string::npos) {
                throw SmartWaveError(
                    ErrorCode::SqlExecutionError,
                    err,
                    "DuckDB cannot pass column references to table functions. "
                    "Use sample_on() to sample one signal at every edge of another, "
                    "or search_intervals() to find time windows where multiple signals "
                    "satisfy a predicate. See --schema.");
            }
            if (err.find("No function matches") != std::string::npos ||
                err.find("does not exist") != std::string::npos) {
                throw SmartWaveError(
                    ErrorCode::SqlExecutionError,
                    err,
                    "Run smartwave --schema to inspect the available tables and table_functions.");
            }
            throw SmartWaveError(
                ErrorCode::SqlExecutionError,
                err,
                "Compare the query against --schema; signal paths must match exactly.");
        }
        return result_to_json_wrapped(*result, row_limit_);
    }

    void set_row_limit(std::uint64_t row_limit) override {
        row_limit_ = row_limit == 0 ? std::numeric_limits<std::uint64_t>::max()
                                    : row_limit;
    }

private:
    duckdb::DuckDB database_;
    duckdb::Connection connection_;
    const Waveform* waveform_;
    std::uint64_t row_limit_ = kDefaultSqlRowLimit;
};
} // namespace

std::unique_ptr<SqlEngine> make_duckdb_engine() {
    return std::make_unique<DuckDbEngine>();
}

} // namespace smartwave
