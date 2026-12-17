#include "smartwave/fst/FstParser.hpp"

#include "smartwave/core/Error.hpp"

#include <fstapi.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace smartwave {

namespace {

// FST timescale is a signed exponent of seconds (e.g. -9 = 1ns, -12 = 1ps).
// Translate to the human-readable form SmartWave already exposes.
std::string format_timescale(signed char exponent) {
    static const std::unordered_map<int, const char*> kKnown = {
        {0,   "1s"},
        {-3,  "1ms"},
        {-6,  "1us"},
        {-9,  "1ns"},
        {-12, "1ps"},
        {-15, "1fs"},
        {-18, "1as"},
        {-21, "1zs"},
    };
    const auto it = kKnown.find(static_cast<int>(exponent));
    if (it != kKnown.end()) {
        return it->second;
    }
    std::ostringstream out;
    out << "1e" << static_cast<int>(exponent) << "s";
    return out.str();
}

const char* fst_var_type_name(unsigned char typ) {
    switch (typ) {
    case FST_VT_VCD_EVENT:    return "event";
    case FST_VT_VCD_INTEGER:  return "integer";
    case FST_VT_VCD_PARAMETER:return "parameter";
    case FST_VT_VCD_REAL:     return "real";
    case FST_VT_VCD_REAL_PARAMETER:
    case FST_VT_VCD_REALTIME: return "real";
    case FST_VT_VCD_REG:      return "reg";
    case FST_VT_VCD_SUPPLY0:  return "supply0";
    case FST_VT_VCD_SUPPLY1:  return "supply1";
    case FST_VT_VCD_TIME:     return "time";
    case FST_VT_VCD_TRI:      return "tri";
    case FST_VT_VCD_TRIAND:   return "triand";
    case FST_VT_VCD_TRIOR:    return "trior";
    case FST_VT_VCD_TRIREG:   return "trireg";
    case FST_VT_VCD_TRI0:     return "tri0";
    case FST_VT_VCD_TRI1:     return "tri1";
    case FST_VT_VCD_WAND:     return "wand";
    case FST_VT_VCD_WIRE:     return "wire";
    case FST_VT_VCD_WOR:      return "wor";
    case FST_VT_VCD_PORT:     return "port";
    case FST_VT_GEN_STRING:   return "string";
    default:                  return "wire";
    }
}

// State carried through the fstReaderIterBlocks3 callbacks.
struct FstParseContext {
    Waveform* waveform;
    // Map from FST handle (1-based, dense) to SmartWave signal_id.
    std::vector<std::uint32_t> handle_to_signal_id;
    // Fixed-width logic callbacks always contain exactly the declared number
    // of bytes. Zero marks real/string values whose text length is dynamic.
    std::vector<std::uint32_t> value_length_by_handle;
    std::vector<bool> packed_eligible_by_handle;
};

bool is_real_type(unsigned char typ) {
    return typ == FST_VT_VCD_REAL ||
           typ == FST_VT_VCD_REAL_PARAMETER ||
           typ == FST_VT_VCD_REALTIME ||
           typ == FST_VT_SV_SHORTREAL;
}

void on_value_change(void* user_data, std::uint64_t time, fstHandle handle,
                     const unsigned char* value) {
    auto* ctx = static_cast<FstParseContext*>(user_data);
    if (handle == 0 || handle > ctx->handle_to_signal_id.size()) {
        return;
    }
    const auto signal_id = ctx->handle_to_signal_id[handle - 1];
    if (signal_id == std::numeric_limits<std::uint32_t>::max()) {
        return;
    }
    const auto fixed_length = ctx->value_length_by_handle[handle - 1];
    const auto length = fixed_length != 0
        ? static_cast<std::size_t>(fixed_length)
        : std::strlen(reinterpret_cast<const char*>(value));
    std::string_view text(reinterpret_cast<const char*>(value), length);
    ctx->waveform->add_change_by_id(time, signal_id, text);
}

void on_value_change_varlen(void* user_data, std::uint64_t time, fstHandle handle,
                            const unsigned char* value, std::uint32_t len) {
    auto* ctx = static_cast<FstParseContext*>(user_data);
    if (handle == 0 || handle > ctx->handle_to_signal_id.size()) {
        return;
    }
    const auto signal_id = ctx->handle_to_signal_id[handle - 1];
    if (signal_id == std::numeric_limits<std::uint32_t>::max()) {
        return;
    }
    std::string_view text(reinterpret_cast<const char*>(value), len);
    ctx->waveform->add_change_by_id(time, signal_id, text);
}

int on_value_change_packed(void* user_data, std::uint64_t time, fstHandle handle,
                           const unsigned char* value, std::uint32_t bit_count) {
    auto* ctx = static_cast<FstParseContext*>(user_data);
    if (handle == 0 || handle > ctx->handle_to_signal_id.size() ||
        !ctx->packed_eligible_by_handle[handle - 1]) {
        return 0;
    }
    const auto signal_id = ctx->handle_to_signal_id[handle - 1];
    if (signal_id == std::numeric_limits<std::uint32_t>::max()) {
        return 0;
    }
    const auto* signal = ctx->waveform->signal_by_id(signal_id);
    if (signal == nullptr || signal->width != bit_count) {
        return 0;
    }

    const auto byte_count = static_cast<std::size_t>((bit_count + 7U) / 8U);
    ctx->waveform->add_packed_change_by_id(
        time, signal_id,
        std::string_view(reinterpret_cast<const char*>(value), byte_count));
    return 1;
}

} // namespace

Waveform FstParser::parse(const std::filesystem::path& path, const std::vector<std::string>& selectors,
                          const Waveform::RestoreSignal& restore) const {
    std::unique_ptr<void, decltype(&::fstReaderClose)> reader(::fstReaderOpen(path.c_str()), &::fstReaderClose);
    void* ctx = reader.get();
    if (ctx == nullptr) {
        throw SmartWaveError(
            ErrorCode::FileNotFound,
            "cannot open FST file: " + path.string(),
            "Check the path, file permissions, and that the file is a valid GTKWave-format FST.");
    }

    Waveform waveform;
    waveform.set_timescale(format_timescale(::fstReaderGetTimescale(ctx)));

    FstParseContext parse_ctx;
    parse_ctx.waveform = &waveform;

    const auto var_count = ::fstReaderGetMaxHandle(ctx);
    parse_ctx.handle_to_signal_id.assign(var_count, std::numeric_limits<std::uint32_t>::max());
    parse_ctx.value_length_by_handle.assign(var_count, 0);
    parse_ctx.packed_eligible_by_handle.assign(var_count, false);

    std::vector<std::string> scopes;
    ::fstReaderIterateHierRewind(ctx);
    while (auto* h = ::fstReaderIterateHier(ctx)) {
        switch (h->htyp) {
        case FST_HT_SCOPE:
            scopes.emplace_back(h->u.scope.name, h->u.scope.name_length);
            break;
        case FST_HT_UPSCOPE:
            if (!scopes.empty()) {
                scopes.pop_back();
            }
            break;
        case FST_HT_VAR: {
            Signal signal;
            // libfst stores the variable name with the bit-range suffix
            // appended, e.g. "state [3:0]" for a 4-bit reg. Strip the trailing
            // " [...]" so signal.name and signal.path match VCD parser output
            // and SQL lookups by path work without manual gymnastics.
            std::string_view raw_name(h->u.var.name, h->u.var.name_length);
            const auto bracket = raw_name.find(" [");
            if (bracket != std::string_view::npos) {
                raw_name = raw_name.substr(0, bracket);
            }
            signal.name.assign(raw_name);
            signal.width = h->u.var.length == 0 ? 1 : h->u.var.length;
            signal.type = fst_var_type_name(h->u.var.typ);
            // Compose dotted scope path.
            for (const auto& s : scopes) {
                if (!signal.scope.empty()) signal.scope.push_back('.');
                signal.scope.append(s);
            }
            signal.path = signal.scope.empty() ? signal.name : signal.scope + "." + signal.name;
            // Use the FST handle as a stable string symbol for symbol_to_id_,
            // even though FstParser bypasses it via add_change_by_id.
            signal.symbol = std::to_string(static_cast<unsigned long>(h->u.var.handle));

            const auto handle = h->u.var.handle;
            const auto fixed_value_length =
                !is_real_type(h->u.var.typ) &&
                h->u.var.typ != FST_VT_GEN_STRING &&
                h->u.var.typ != FST_VT_VCD_PORT
                ? signal.width
                : 0;
            if (h->u.var.is_alias && handle <= parse_ctx.handle_to_signal_id.size() &&
                parse_ctx.handle_to_signal_id[handle - 1] != std::numeric_limits<std::uint32_t>::max()) {
                // Alias: another logical signal sharing the same FST handle.
                // Emit it as its own Signal so SQL queries can address it by
                // path, but route value changes from the underlying handle.
                signal.id = static_cast<std::uint32_t>(waveform.signals().size());
                waveform.add_signal(std::move(signal));
                // No remap of handle_to_signal_id — the underlying signal still
                // owns the handle, and aliases simply don't see value changes
                // independently in this MVP. (Future work: explicit alias map.)
            } else {
                signal.id = static_cast<std::uint32_t>(waveform.signals().size());
                const auto smartwave_id = signal.id;
                waveform.add_signal(std::move(signal));
                if (handle >= 1 && handle <= parse_ctx.handle_to_signal_id.size()) {
                    parse_ctx.handle_to_signal_id[handle - 1] = smartwave_id;
                    parse_ctx.value_length_by_handle[handle - 1] = fixed_value_length;
                    parse_ctx.packed_eligible_by_handle[handle - 1] =
                        fixed_value_length != 0;
                }
            }
            break;
        }
        case FST_HT_ATTRBEGIN:
        case FST_HT_ATTREND:
        default:
            // Ignore attribute sections in this MVP.
            break;
        }
    }

    if (selectors.empty()) {
        ::fstReaderSetFacProcessMaskAll(ctx);
    } else {
        waveform = waveform.selected_catalog(selectors);
        waveform.note_time(::fstReaderGetStartTime(ctx));
        waveform.note_time(::fstReaderGetEndTime(ctx));
        const auto pending = waveform.pending_signals(restore);
        if (pending.empty()) return waveform;
        for (const auto id : pending) {
            const auto& signal = waveform.signals()[id];
            const auto handle = static_cast<fstHandle>(std::stoul(signal.symbol));
            parse_ctx.handle_to_signal_id.at(handle - 1) = signal.id;
            ::fstReaderSetFacProcessMask(ctx, handle);
        }
    }
    ::fstReaderIterBlocks3(
        ctx, on_value_change, on_value_change_varlen, on_value_change_packed,
        &parse_ctx, nullptr);

    waveform.finalize();
    return waveform;
}

} // namespace smartwave
