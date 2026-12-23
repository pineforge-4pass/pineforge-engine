#pragma once

// What both forms of a run's result share: JSON lines and the blocks of a
// result file have the same tables, columns, rules, counts and texts.
#include "report_sink_writer.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace pineforge {
namespace report_sink {

inline constexpr std::int64_t safe_integer = INT64_C(9007199254740991);
inline constexpr std::size_t max_line = CacheDefaults::TextWindows::run_name_bytes;
inline constexpr std::size_t max_origin = 64 * 1024;

[[noreturn]] inline void invalid(std::string message) {
    throw WriterError(WriterFailure::invalid_input, std::move(message));
}

// The larger descriptor of a result file that begins with this one, or null.
template<class Blocks, class Sink>
const Blocks* blocks_descriptor(const Sink& sink) {
    if (sink.struct_size != sizeof(Blocks) || sink.version != 2) return nullptr;
    const auto& blocks = reinterpret_cast<const Blocks&>(sink);
    if (blocks.more > 1 || blocks.reserved != 0) return nullptr;
    if (blocks.origin && (!*blocks.origin || ::strnlen(blocks.origin, max_origin + 1) > max_origin))
        return nullptr;
    return &blocks;
}

// What a setter takes: the descriptor of the lines, or the larger one, then `blocks`.
template<class Blocks, class Sink>
bool known_form(const Sink& sink, const Blocks*& blocks) {
    blocks = blocks_descriptor<Blocks>(sink);
    return blocks || (sink.struct_size == sizeof sink && sink.version == 1);
}
// How the engine keeps the rest of the larger one for its runs. The origin
// stands behind the name and the zero byte that ends it.
template<class State, class Blocks>
void keep_form(State& state, const Blocks& blocks) {
    state.blocks = true;
    state.more = blocks.more != 0;
    if (blocks.origin) state.run_id.append(1, '\0').append(blocks.origin);
}
template<class Blocks, class Sink, class State>
std::unique_ptr<LineWriter> make_writer(const Sink& sink, const State& state) {
    if (!state.blocks) return std::make_unique<LineWriter>(sink);
    Blocks blocks{sink, nullptr, state.more ? 1u : 0u, 0};
    blocks.sink.struct_size = sizeof blocks;
    blocks.sink.version = 2;
    const auto name = std::strlen(state.run_id.c_str());
    if (name < state.run_id.size()) blocks.origin = state.run_id.c_str() + name + 1;
    return std::make_unique<LineWriter>(blocks.sink);
}

struct Column { std::string_view field, type, unit; };
inline constexpr Column equity_columns[] = {
    {"time_ms", "i64", "unix_ms"}, {"equity", "f64?", "account_ccy"},
    {"open_profit", "f64?", "account_ccy"},
};
inline constexpr Column trade_columns[] = {
    {"n", "i64", ""}, {"side", "str", ""},
    {"entry_time", "i64", "unix_ms"}, {"exit_time", "i64", "unix_ms"},
    {"entry_price", "f64?", "quote_ccy"}, {"exit_price", "f64?", "quote_ccy"},
    {"qty", "f64?", "qty"}, {"pnl", "f64?", "account_ccy"}, {"pnl_pct", "f64?", "percent"},
    {"max_runup", "f64?", "account_ccy"}, {"max_drawdown", "f64?", "account_ccy"},
    {"commission", "f64?", "account_ccy"}, {"entry_bar_index", "i64", "script_bar"},
    {"exit_bar_index", "i64", "script_bar"}, {"open_at_end", "bool", ""},
    {"entry_incarnation", "u64", ""}, {"close_cause", "i64", ""},
    {"entry_id", "str", ""}, {"exit_id", "str", ""}, {"exit_comment", "str", ""},
    {"entry_commission", "f64?", "account_ccy"},
};
inline constexpr Column series_columns[] = {
    {"row", "i64", ""}, {"open_ms", "i64?", "unix_ms"}, {"close_ms", "i64?", "unix_ms"},
};
inline constexpr Column event_columns[] = {
    {"sequence", "u64", ""}, {"output_index", "i64", ""}, {"bar_index", "i64", ""},
    {"bar_open_ms", "i64?", "unix_ms"}, {"bar_close_ms", "i64?", "unix_ms"},
    {"ordinal_in_bar", "i64", ""}, {"phase", "i64", ""}, {"confirmed", "i64", ""},
    {"value", "f64?", ""}, {"message_hash64", "hex64", ""}, {"message", "str?", ""},
};
inline constexpr Column trace_columns[] = {
    {"timestamp", "i64", "unix_ms"}, {"bar_index", "i64", ""},
    {"name", "str", ""}, {"value", "f64?", ""},
};
inline constexpr Column hash_columns[] = {{"hash", "hex64", ""}};

// One kind of row: its letter in the lines, its name in a result file, its
// columns, and the letter of the numbered f64? columns behind them, one for
// each series (v0, v1, ...) or constant (c0, c1, ...) of the run.
struct Table {
    char tag;
    std::string_view kind;
    const Column* columns;
    std::size_t fixed;
    char numbered;
};
inline constexpr Table tables[] = {
    {'E', "equity", equity_columns, std::size(equity_columns), '\0'},
    {'T', "trades", trade_columns, std::size(trade_columns), '\0'},
    {'O', "series", series_columns, std::size(series_columns), 'v'},
    {'V', "events", event_columns, std::size(event_columns), '\0'},
    {'K', "constant", nullptr, 0, 'c'},
    {'X', "trace", trace_columns, std::size(trace_columns), '\0'},
    {'H', "hashes", hash_columns, std::size(hash_columns), '\0'},
};

inline bool enabled(char tag, const RecordSet& records) {
    if (tag == 'O' || tag == 'V' || tag == 'K') return records.outputs;
    if (tag == 'X') return records.trace;
    if (tag == 'H') return records.hashes;
    return true;
}

inline std::int64_t numbered_columns(const Table& table, const RecordSet& records) {
    return table.numbered == 'v' ? records.series_slots
        : table.numbered == 'c' ? records.constant_count : 0;
}

inline void expect_values(const LineWriter::ValueAt& values, std::int64_t count,
                          std::int64_t expected) {
    if (count != expected || count < 0 || (count > 0 && !values))
        invalid("report sink values differ from the header field count");
}

// The rows so far, and the rules that the next one has to meet.
struct Records {
    RecordSet records{};
    Trailer trailer{};
    // Output-only provenance beside the existing trailer/hash. No trading
    // decision or broker-state hash reads this bounded record fold.
    pf_report_sink_diagnostics_v1 provenance{};
    bool has_equity_time = false;
    std::int64_t equity_time = 0;

    std::array<std::int64_t, 7> counts() const {
        return {{trailer.count_e, trailer.count_t, trailer.count_o, trailer.count_v,
                 trailer.count_k, trailer.count_x, trailer.count_h}};
    }
    void expect(char tag, std::int64_t count) const {
        if (!enabled(tag, records)) invalid("report sink record is absent from the header");
        if (count == safe_integer) invalid("report sink record count exceeds its bound");
    }
    void expect_point(const pf_equity_point_t& point) const {
        if (trailer.count_e == safe_integer) invalid("report sink E count exceeds its bound");
        if (has_equity_time && point.time_ms < equity_time)
            invalid("report sink equity times are not ordered");
    }
    void expect_trade(std::int64_t n) const {
        if (trailer.count_t == safe_integer || n != trailer.count_t + 1)
            invalid("report sink trade row numbers must start at one and be contiguous");
    }
    void expect_series(std::int64_t row) const {
        if (row != trailer.count_o)
            invalid("report sink output rows must start at zero and be contiguous");
    }
    void expect_constants() const {
        if (trailer.count_k != 0) invalid("report sink constants were already written");
    }
    void count_point(const pf_equity_point_t& point) {
        if (trailer.count_e == 0) provenance.first = point;
        provenance.last = point;
        ++trailer.count_e;
        has_equity_time = true;
        equity_time = point.time_ms;
    }
    void count_trade(const pf_trade_t& trade) {
        ++trailer.count_t;
        if (trade.entry_bar_index <= 0) provenance.trade_at_start = 1;
    }
    pf_report_sink_diagnostics_v1 diagnostics(bool complete) const noexcept {
        pf_report_sink_diagnostics_v1 result{};
        if (complete) {
            result = provenance;
            result.count_e = trailer.count_e;
            result.complete = 1;
        }
        result.struct_size = sizeof result;
        result.version = 1;
        return result;
    }
};

inline void check_integer(std::int64_t value) {
    if (value < -safe_integer || value > safe_integer)
        invalid("report sink i64 exceeds the exact JSON integer bound");
}

template<class Out>
void integer(Out& out, std::int64_t value) {
    check_integer(value);
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec != std::errc{}) invalid("report sink integer conversion failed");
    out.append(std::string_view(buffer, static_cast<std::size_t>(result.ptr - buffer)));
}

inline constexpr std::string_view broken_byte = "\xef\xbf\xbd"; // U+FFFD

// The bytes of the UTF-8 character with which a text begins, 0 where none does.
inline std::size_t character(std::string_view text) {
    const auto byte = static_cast<unsigned char>(text[0]);
    if (byte < 0x80) return 1;
    std::size_t length = 0;
    if (byte >= 0xc2 && byte <= 0xdf) length = 2;
    else if (byte >= 0xe0 && byte <= 0xef) length = 3;
    else if (byte >= 0xf0 && byte <= 0xf4) length = 4;
    if (length == 0 || length > text.size()) return 0;
    for (std::size_t i = 1; i < length; ++i) {
        const auto next = static_cast<unsigned char>(text[i]);
        if (next < 0x80 || next > 0xbf) return 0;
    }
    const auto second = static_cast<unsigned char>(text[1]);
    if ((byte == 0xe0 && second < 0xa0) || (byte == 0xed && second >= 0xa0)
            || (byte == 0xf0 && second < 0x90) || (byte == 0xf4 && second >= 0x90))
        return 0;
    return length;
}

// A text as a result file holds it. It never shrinks.
template<class Out>
void repaired(Out& out, std::string_view text) {
    while (!text.empty()) {
        std::size_t good = 0;
        while (good < text.size()) {
            const auto length = character(text.substr(good));
            if (!length) break;
            good += length;
        }
        if (good) out.append(text.substr(0, good));
        text.remove_prefix(good);
        if (!text.empty()) { out.append(broken_byte); text.remove_prefix(1); }
    }
}

// The same text inside a JSON string.
template<class Out>
void string_body(Out& out, std::string_view utf8) {
    static constexpr char hex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < utf8.size();) {
        const auto byte = static_cast<unsigned char>(utf8[i]);
        if (byte < 0x20) {
            const char escaped[] = {'\\', 'u', '0', '0', hex[byte >> 4], hex[byte & 15]};
            out.append(std::string_view(escaped, sizeof(escaped)));
            ++i;
        } else if (byte < 0x80) {
            if (byte == '"' || byte == '\\') out.append('\\');
            out.append(static_cast<char>(byte));
            ++i;
        } else if (const auto length = character(utf8.substr(i))) {
            out.append(utf8.substr(i, length));
            i += length;
        } else {
            out.append(broken_byte);
            ++i;
        }
    }
}

template<class Out>
void string(Out& out, std::string_view utf8) {
    out.append('"');
    string_body(out, utf8);
    out.append('"');
}

} // namespace report_sink
} // namespace pineforge
