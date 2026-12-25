#include "report_sink_blocks.hpp"
#include "report_sink_format.hpp"
#include "report_sink_output.hpp"
#include "report_value_invalid.hpp"

#include <pineforge/version.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <system_error>

namespace pineforge {
namespace report_sink {
namespace {

// The existing wire contract bounds a line, including LF, to 1 MiB.
// Reserve that scratch once, and check before copying each field.
struct Line {
    std::array<char, max_line> bytes{};
    std::size_t used = 0;
    void clear() noexcept { used = 0; }
    void append(std::string_view value) {
        if (value.size() >= bytes.size() - used)
            invalid("report sink line exceeds 1 MiB including LF");
        // A valid multi-byte scalar may overlap its staged raw spelling.
        if (!value.empty()) std::memmove(bytes.data() + used, value.data(), value.size());
        used += value.size();
    }
    void append(char value) { append(std::string_view(&value, 1)); }
    std::string_view view() const { return {bytes.data(), used}; }
};

template<class Out>
void unsigned_integer(Out& out, std::uint64_t value) {
    if (value > static_cast<std::uint64_t>(safe_integer))
        invalid("report sink u64 exceeds the exact JSON integer bound");
    integer(out, static_cast<std::int64_t>(value));
}

// The two digits of each number from 00 to 99, one behind the other.
constexpr auto pairs = [] {
    std::array<char, 200> text{};
    for (std::size_t i = 0; i < 100; ++i) {
        text[2 * i] = static_cast<char>('0' + i / 10);
        text[2 * i + 1] = static_cast<char>('0' + i % 10);
    }
    return text;
}();

void eight_digits(char* out, std::uint32_t value) {
    const std::uint32_t high = value / 10000, low = value % 10000;
    std::memcpy(out, pairs.data() + 2 * (high / 100), 2);
    std::memcpy(out + 2, pairs.data() + 2 * (high % 100), 2);
    std::memcpy(out + 4, pairs.data() + 2 * (low / 100), 2);
    std::memcpy(out + 6, pairs.data() + 2 * (low % 100), 2);
}

// How many of eight digits stand in front of the zeros at their end.
std::size_t without_zeros(const char* digits) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    std::uint64_t text;
    std::memcpy(&text, digits, sizeof(text));
    text ^= 0x3030303030303030;
    return text ? 8 - static_cast<std::size_t>(__builtin_clzll(text)) / 8 : 0;
#else
    std::size_t count = 8;
    while (count && digits[count - 1] == '0') --count;
    return count;
#endif
}

constexpr auto fives = [] {
    std::array<std::uint64_t, 21> powers{{1}};
    for (std::size_t i = 1; i < powers.size(); ++i) powers[i] = 5 * powers[i - 1];
    return powers;
}();

constexpr double starts[] = {1e-4, 1e-3, 1e-2, 1e-1, 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6,
                             1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16};

// The digits that each power of two from 2^-14 up to 2^53 has in front of its point,
// or less the zeros behind it. Up to the next power that number grows by one at most.
constexpr auto places = [] {
    std::array<signed char, 68> table{};
    double power = 1.0 / 16384;
    for (std::size_t i = 0; i < table.size(); ++i, power *= 2) {
        int place = -4;
        while (place < 16 && power >= starts[place + 4]) ++place;
        table[i] = static_cast<signed char>(place);
    }
    return table;
}();

// Zero, or a size from 1e-4 up to 1e16, takes no exponent. Writes the shortest
// text that gives the value back, the nearest one if there are several, and
// returns its end, or nothing for any other size. Needs 40 bytes.
//
// With the point moved behind its seventeenth digit the value is exactly
// middle / 2^shift, and middle fits in 128 bits. The whole numbers from
// below + 1 to above give the value back: the bounds lie halfway to the doubles
// beside it. They are less than 23 apart, so at most one such number ends in two
// zeros. A bound is never the answer itself: up to 2^52 it is no whole number,
// and from there on the value is one. (The double below a power of two is only
// half as far away, but every power of two in this range is found exactly.)
char* written_out(char* out, double value) {
    __extension__ typedef unsigned __int128 Wide;
    if (std::signbit(value)) *out++ = '-';
    const double size = std::abs(value);
    if (size == 0.0) {
        std::memcpy(out, "0.0", 3);
        return out + 3;
    }
    if (!(size >= 1e-4 && size < 1e16)) return nullptr;
    std::uint64_t bits;
    std::memcpy(&bits, &size, sizeof(bits));
    int point = places[(bits >> 52) - 1009];
    point += size >= starts[point + 4];

    constexpr std::uint64_t leading = std::uint64_t{1} << 52;
    const std::uint64_t five = fives[17 - point];
    const int shift = 1060 + point - static_cast<int>(bits >> 52);
    const Wide middle = Wide{4 * (leading + bits % leading)} * five;
    const auto above = static_cast<std::uint64_t>((middle + 2 * five) >> shift);
    const auto below = static_cast<std::uint64_t>((middle - 2 * five) >> shift);
    std::uint64_t digits = above / 100 * 100;
    if (digits <= below) {
        // The nearest with one zero at its end if there is any, else the nearest.
        const auto twice = static_cast<std::uint64_t>(2 * middle >> shift);
        const std::uint64_t step = above / 10 * 10 > below ? 10 : 1;
        digits = twice / 2;
        if (step == 10) digits -= digits % 10;
        const std::uint64_t rest = twice - 2 * digits;
        // Two equally near: the even one.
        const bool tie = rest == step && (Wide{twice} << shift) == 2 * middle;
        if (tie ? digits / step % 2 != 0 : rest >= step) digits += step;
    }

    char text[40]{};
    text[0] = static_cast<char>('0' + digits / 10000000000000000);
    eight_digits(text + 1, static_cast<std::uint32_t>(digits / 100000000 % 100000000));
    eight_digits(text + 9, static_cast<std::uint32_t>(digits % 100000000));
    int kept = 9 + static_cast<int>(without_zeros(text + 9));
    if (kept == 9) kept = 1 + static_cast<int>(without_zeros(text + 1));
    if (point <= 0) {
        std::memcpy(out, "0.000", 5);
        std::memcpy(out + 2 - point, text, 17);
        return out + 2 - point + kept;
    }
    std::memcpy(out, text, 17);
    out[point] = '.';
    std::memcpy(out + point + 1, text + point, 17);
    return out + (kept > point ? kept : point + 1) + 1;
}

// The text of a number and its end. Needs 40 bytes; the text has at most 24.
char* number_text(char* out, double value) {
    if (std::isnan(report::number(value))) {
        std::memcpy(out, "null", 4);
        return out + 4;
    }
    if (char* const end = written_out(out, value)) return end;
    return std::to_chars(out, out + 40, value, std::chars_format::scientific).ptr;
}

template<class Out>
void real(Out& out, double value) {
    char text[40];
    out.append(std::string_view(text, static_cast<std::size_t>(number_text(text, value) - text)));
}

// A whole number of at most sixteen digits and its end.
char* integer_text(char* out, std::int64_t value) {
    constexpr std::int64_t eight = 100000000;
    if (value < eight) return std::to_chars(out, out + 17, value).ptr;
    out = std::to_chars(out, out + 8, value / eight).ptr;
    eight_digits(out, static_cast<std::uint32_t>(value % eight));
    return out + 8;
}

// A point of the curve as its line, LF and all.
constexpr std::size_t point_bytes = 5 + 17 + 1 + 24 + 1 + 24 + 2; // at most
constexpr std::size_t point_room = point_bytes + 40 - 24;          // while it is made
char* point_text(char* out, const pf_equity_point_t& point) {
    std::memcpy(out, "[\"E\",", 5);
    out = integer_text(out + 5, point.time_ms);
    *out = ',';
    out = number_text(out + 1, point.equity);
    *out = ',';
    out = number_text(out + 1, point.open_profit);
    std::memcpy(out, "]\n", 2);
    return out + 2;
}

void wire_string(Line& out, std::string_view value) {
    if (value.size() >= max_line) invalid("report sink string exceeds the line bound");
    string(out, value);
}

void wire_field(Line& out, const TradeFieldReader& fields, report::TradeTextV1 field) {
    // Use the unused tail of the existing line for raw bytes. The escaped
    // spelling never shrinks. Count even a field that cannot fit so the
    // existing raw-field and cumulative-line errors keep their precedence.
    std::size_t length = 0;
    fields(field, [&](std::string_view part) {
        if (part.size() >= max_line - length) invalid("report sink string exceeds the line bound");
        if (!part.empty() && length + part.size() <= max_line - out.used)
            std::memcpy(out.bytes.data() + out.used + length, part.data(), part.size());
        length += part.size();
    });
    if (length >= max_line - out.used) invalid("report sink line exceeds 1 MiB including LF");
    const auto* start = out.bytes.data() + out.used;
    struct Count {
        std::size_t size = 2;
        void append(std::string_view text) { size += text.size(); }
        void append(char) { ++size; }
    } count;
    string_body(count, {start, length});
    if (count.size >= max_line - out.used) invalid("report sink line exceeds 1 MiB including LF");
    // Leave enough space before the first input byte for *all* expansion
    // and both quotes. The output cursor cannot catch unread input.
    char* raw = out.bytes.data() + out.used + count.size - length;
    std::memmove(raw, start, length);
    string(out, {raw, length});
}

template<class Emit>
void columns(const Table& table, const RecordSet& records, Emit emit) {
    for (std::size_t i = 0; i < table.fixed; ++i) emit(table.columns[i]);
    const auto count = numbered_columns(table, records);
    for (std::int64_t i = 0; i < count; ++i) {
        char name[32];
        name[0] = table.numbered;
        const auto end = std::to_chars(name + 1, name + sizeof(name), i);
        if (end.ec != std::errc{}) invalid("report sink integer conversion failed");
        emit(Column{std::string_view(name, static_cast<std::size_t>(end.ptr - name)), "f64?", ""});
    }
}

void header(Line& line, const RecordSet& records) {
    if (records.series_slots < 0 || records.constant_count < 0
            || records.series_slots > static_cast<std::int64_t>(max_line)
            || records.constant_count > static_cast<std::int64_t>(max_line))
        invalid("report sink descriptor count exceeds the line bound");
    if (line.used == max_line) invalid("report sink string exceeds the line bound");
    line.append(",\"engine\":"); string(line, PINEFORGE_VERSION_STRING);
    line.append(",\"records\":[");
    bool first_record = true;
    for (const auto& table : tables) {
        if (!enabled(table.tag, records)) continue;
        if (!first_record) line.append(',');
        first_record = false;
        line.append("{\"type\":\""); line.append(table.tag); line.append('"');
        const char* keys[] = {",\"fields\":[", ",\"types\":[", ",\"units\":["};
        for (unsigned list = 0; list < 3; ++list) {
            line.append(keys[list]);
            bool first = true;
            columns(table, records, [&](const Column& column) {
                if (!first) line.append(',');
                first = false;
                string(line, list == 0 ? column.field : list == 1 ? column.type : column.unit);
            });
            line.append(']');
        }
        line.append('}');
    }
    line.append("]}");
}

void nullable_time(Line& line, std::int64_t time) {
    if (time == INT64_MIN) line.append("null");
    else integer(line, time);
}

void hash64(Line& line, std::uint64_t value) {
    static constexpr char digits[] = "0123456789abcdef";
    char text[] = "\"0000000000000000\"";
    for (int i = 16; i > 0; --i) {
        text[i] = digits[value & 15];
        value >>= 4;
    }
    line.append(std::string_view(text, 18));
}

void append_values(Line& line, const LineWriter::ValueAt& values, std::int64_t count,
                   std::int64_t expected) {
    expect_values(values, count, expected);
    for (std::int64_t i = 0; i < count; ++i) { line.append(','); real(line, values(i)); }
    line.append(']');
}

// Only the standalone public helpers return owning strings. The writer uses
// the same formatters directly with its fixed Line instead.
struct StringOutput {
    std::string value;
    void append(std::string_view text) { value.append(text.data(), text.size()); }
    void append(char text) { value += text; }
};
} // namespace

std::string f64(double value) {
    StringOutput out;
    real(out, value);
    return std::move(out.value);
}

std::string escaped_string(std::string_view utf8) {
    StringOutput out;
    string(out, utf8);
    return std::move(out.value);
}

void visit_escaped_string(std::string_view utf8, std::size_t window_bytes,
                          const std::function<void(std::string_view)>& visit) {
    struct Output {
        const std::function<void(std::string_view)>& visit;
        std::size_t width;
        std::array<char, CacheDefaults::TextWindows::chunk_bytes> data{};
        std::size_t used = 0;
        void flush() {
            if (used) visit({data.data(),used});
            used = 0;
        }
        void append(char c) {
            data[used++] = c;
            if (used == width) flush();
        }
        void append(std::string_view bytes) {
            for (const auto c : bytes) append(c);
        }
    } out{visit, std::clamp<std::size_t>(window_bytes, 1, CacheDefaults::TextWindows::chunk_bytes)};
    string(out,utf8);
    out.flush();
}

struct LineWriter::State : Output, Records {
    Line scratch;

    // Stage the copied name directly in the already allocated header line.
    // Reserve the two terminal used counts for the two existing header
    // errors. A companion discards this prefix before encoding its header.
    void stage_name(const char* name) {
        const auto n = name ? ::strnlen(name, max_line) : 0;
        if (n == max_line) {
            scratch.used = max_line;
            return;
        }
        scratch.append("{\"schema\":\"pf-report-sink\",\"version\":1,\"run_id\":");
        struct Prefix {
            Line& line;
            void append(std::string_view bytes) {
                if (bytes.size() >= max_line - line.used) line.used = max_line - 1;
                else line.append(bytes);
            }
            void append(char c) { append(std::string_view(&c, 1)); }
        } prefix{scratch};
        string(prefix, std::string_view(name ? name : "", n));
    }

    explicit State(const pf_report_sink_v1& sink) : Output(checked(sink).path) {
        stage_name(sink.run_id);
    }
    explicit State(const pf_report_sink_fd_v1& sink) : Output(checked(sink).fd) {
        stage_name(sink.run_id);
    }
    static const pf_report_sink_v1& checked(const pf_report_sink_v1& sink) {
        if (sink.struct_size != sizeof(pf_report_sink_v1) || sink.version != 1
                || !sink.path || !*sink.path)
            invalid("invalid report sink descriptor");
        return sink;
    }
    static const pf_report_sink_fd_v1& checked(const pf_report_sink_fd_v1& sink) {
        if (sink.struct_size != sizeof(pf_report_sink_fd_v1) || sink.version != 1
                || sink.fd < 0)
            invalid("invalid report sink fd descriptor");
        return sink;
    }

    template<class Fields>
    void trade_row(std::int64_t n, const pf_trade_t& trade, std::uint64_t entry_incarnation,
                   std::int64_t close_cause, Fields fields);
    void line(bool hashed = true) {
        // Line::append reserves the LF, even at the line limit.
        scratch.bytes[scratch.used] = '\n';
        put({scratch.bytes.data(), scratch.used + 1}, hashed);
    }
    // A point that is sure to fit is written where it goes to the file from. The last
    // ones of a window take the scratch line, because they can lie on its border.
    void point_into_window(const pf_equity_point_t& point) noexcept {
        used = static_cast<std::size_t>(point_text(buffer + used, point) - buffer);
        count_point(point);
    }
    template<class Build>
    void record(char tag, std::int64_t& count, Build build) {
        try {
            require_writing();
            expect(tag, count);
            scratch.clear(); build(scratch); line(); ++count;
        } catch (...) { fail(); throw; }
    }
};

// Version 2 is the version of the larger descriptors of a result file.
LineWriter::LineWriter(const pf_report_sink_v1& sink) {
    if (sink.version == 2) blocks_ = std::make_unique<Blocks>(sink);
    else state_ = std::make_unique<State>(sink);
}
LineWriter::LineWriter(const pf_report_sink_fd_v1& sink) {
    if (sink.version == 2) blocks_ = std::make_unique<Blocks>(sink);
    else state_ = std::make_unique<State>(sink);
}
LineWriter::~LineWriter() {
    static_assert(sizeof(State) <= kWriterBytes);
    static_assert(sizeof(Blocks) <= kWriterBytes);
}

// Only lines have a companion.
LineWriter::State& LineWriter::companion_state() {
    if (state_) return *state_;
    blocks_->fail();
    throw WriterError(WriterFailure::invalid_state, "invalid companion writer state");
}

void LineWriter::begin_companion(std::string_view header_text) {
    auto& state = companion_state();
    try {
        if (state.phase != State::Phase::configured || state.borrowed)
            throw WriterError(WriterFailure::invalid_state, "invalid companion writer state");
        state.scratch.clear();
        state.scratch.append(header_text);
        // Caller path follows symlinks (no O_NOFOLLOW). Same-file refusal
        // covers path primaries only; an fd primary may alias this target.
        state.create(0600, "companion open failed");
        state.phase = State::Phase::writing;
        state.line();
    } catch (...) { state.fail(); throw; }
}

void LineWriter::companion_record(std::string_view record_text) {
    auto& state = companion_state();
    try {
        state.require_writing();
        state.scratch.clear();
        state.scratch.append(record_text);
        state.line();
    } catch (...) { state.fail(); throw; }
}

void LineWriter::finish_companion(std::string_view counts, std::string_view base_sha256) {
    auto& state = companion_state();
    if (state.phase == State::Phase::complete) return;
    try {
        state.require_writing();
        state.hash.update({state.buffer, state.used});
        const auto digest = state.hash.hex_digest();
        auto& line = state.scratch;
        line.clear();
        line.append("{\"trailer\":\"pf-report-replay\",\"version\":1,\"counts\":");
        line.append(counts);
        line.append(",\"sha256\":"); wire_string(line, digest);
        if (!base_sha256.empty()) {
            line.append(",\"base_sha256\":"); wire_string(line, base_sha256);
        }
        line.append('}');
        state.line(false);
        state.flush();
        state.synchronize();
        state.phase = State::Phase::complete;
    } catch (...) { state.fail(); throw; }
}

void LineWriter::write_header(const RecordSet& records) {
    if (blocks_) return blocks_->write_header(records);
    auto& state = *state_;
    try {
        if (state.phase != State::Phase::configured)
            throw WriterError(WriterFailure::invalid_state, "report sink header was already attempted");
        header(state.scratch, records);
        if (state.borrowed) state.validate_stream();
        else state.create(0666, "open failed");
        state.records = records;
        state.phase = State::Phase::writing;
        state.line();
    } catch (...) { state.fail(); throw; }
}

void LineWriter::write_e(const pf_equity_point_t& point) {
    if (blocks_) return blocks_->write_e(point);
    auto& state = *state_;
    try {
        state.require_writing();
        state.expect_point(point);
        check_integer(point.time_ms);
        if (io_window - state.used >= point_room) return state.point_into_window(point);
        auto& line = state.scratch;
        // line() adds the LF.
        line.used = static_cast<std::size_t>(point_text(line.bytes.data(), point) - line.bytes.data()) - 1;
        state.line();
        state.count_point(point);
    } catch (...) { state.fail(); throw; }
}

void LineWriter::write_t(std::int64_t n, const pf_trade_t& trade,
                         std::uint64_t entry_incarnation, std::int64_t close_cause,
                         std::string_view entry_id, std::string_view exit_id,
                         std::string_view exit_comment) {
    if (blocks_)
        return blocks_->write_t(n, trade, entry_incarnation, close_cause,
                                entry_id, exit_id, exit_comment);
    state_->trade_row(n, trade, entry_incarnation, close_cause, [&](Line& line) {
        for (const auto value : {entry_id, exit_id, exit_comment}) {
            line.append(','); wire_string(line, value);
        }
    });
}

void LineWriter::write_trade_fields(std::int64_t n, const pf_trade_t& trade,
                                    std::uint64_t entry_incarnation, std::int64_t close_cause,
                                    const TradeFieldReader& fields) {
    if (blocks_)
        return blocks_->write_trade_fields(n, trade, entry_incarnation, close_cause, fields);
    state_->trade_row(n, trade, entry_incarnation, close_cause, [&](Line& line) {
        using Field = report::TradeTextV1;
        for (const auto field : {Field::EntryId, Field::ExitId, Field::ExitComment}) {
            line.append(','); wire_field(line, fields, field);
        }
    });
}

template<class Fields>
void LineWriter::State::trade_row(std::int64_t n, const pf_trade_t& trade,
                                  std::uint64_t entry_incarnation, std::int64_t close_cause,
                                  Fields fields) {
    auto& state = *this;
    try {
        state.require_writing();
        state.expect_trade(n);
        auto& line = state.scratch;
        line.clear();
        line.append("[\"T\","); integer(line, n);
        line.append(trade.is_long ? ",\"long\"," : ",\"short\",");
        integer(line, trade.entry_time); line.append(','); integer(line, trade.exit_time);
        const double values[] = {trade.entry_price, trade.exit_price, trade.qty, trade.pnl,
                                 trade.pnl_pct, trade.max_runup, trade.max_drawdown, trade.commission};
        for (const double value : values) { line.append(','); real(line, value); }
        line.append(','); integer(line, trade.entry_bar_index);
        line.append(','); integer(line, trade.exit_bar_index);
        line.append(trade.open_at_end ? ",true," : ",false,");
        unsigned_integer(line, entry_incarnation); line.append(','); integer(line, close_cause);
        fields(line);
        line.append(','); real(line, trade.entry_commission);
        line.append(']'); state.line();
        state.count_trade(trade);
    } catch (...) { state.fail(); throw; }
}

pf_report_sink_diagnostics_v1 LineWriter::diagnostics() const noexcept {
    return blocks_ ? blocks_->diagnostics(blocks_->phase == Output::Phase::complete)
                   : state_->diagnostics(state_->phase == Output::Phase::complete);
}

void LineWriter::release() noexcept {
    if (blocks_) blocks_->release();
    else state_->release();
}

void LineWriter::abandon() {
    if (blocks_) blocks_->abandon();
    else state_->abandon();
}

Trailer LineWriter::write_trailer() {
    if (blocks_) return blocks_->write_trailer();
    auto& state = *state_;
    if (state.phase == State::Phase::complete) return state.trailer;
    off_t record_end = -1;
    try {
        state.require_writing();
        // A stream flush releases the tail; a file flush retains it for
        // aligned rewrite. Consume exactly the logical bytes before either.
        state.hash.update({state.buffer, state.used});
        state.flush();
        const auto digest = state.hash.hex_digest();
        auto& line = state.scratch;
        line.clear();
        line.append("{\"trailer\":\"pf-report-sink\",\"version\":1,\"counts\":{");
        const auto counts = state.counts();
        bool first = true;
        for (std::size_t i = 0; i < counts.size(); ++i) {
            const char tag = tables[i].tag;
            if (!enabled(tag, state.records)) continue;
            if (!first) line.append(',');
            first = false;
            line.append('"'); line.append(tag); line.append("\":"); integer(line, counts[i]);
        }
        line.append("},\"sha256\":\""); line.append(digest); line.append("\"}");
        if (!state.borrowed) record_end = state.offset + static_cast<off_t>(state.used);
        state.line(false); state.flush(); state.synchronize();
        std::memcpy(state.trailer.sha256_hex, digest.c_str(), digest.size() + 1);
        state.phase = State::Phase::complete;
        return state.trailer;
    } catch (...) {
        // The trailer may already be readable even though sync failed.
        // Restore the whole-record prefix without masking the original error.
        if (record_end >= 0) state.cut(record_end);
        state.fail();
        throw;
    }
}

void LineWriter::write_o_from(std::int64_t row, std::int64_t open_ms, std::int64_t close_ms,
                              const ValueAt& values, std::int64_t count) {
    if (blocks_) return blocks_->write_o_from(row, open_ms, close_ms, values, count);
    auto& state = *state_;
    state.record('O', state.trailer.count_o, [&](Line& line) {
        state.expect_series(row);
        line.append("[\"O\","); integer(line, row);
        line.append(','); nullable_time(line, open_ms);
        line.append(','); nullable_time(line, close_ms);
        append_values(line, values, count, state.records.series_slots);
    });
}

void LineWriter::write_v(const pf_output_event_v1_t& event, std::string_view message) {
    if (blocks_) return blocks_->write_v(event, message);
    auto& state = *state_;
    state.record('V', state.trailer.count_v, [&](Line& line) {
        line.append("[\"V\","); unsigned_integer(line, event.sequence);
        line.append(','); integer(line, event.output_index);
        line.append(','); integer(line, event.bar_index);
        line.append(','); nullable_time(line, event.bar_open_ms);
        line.append(','); nullable_time(line, event.bar_close_ms);
        line.append(','); integer(line, event.ordinal_in_bar);
        line.append(','); integer(line, event.phase);
        line.append(','); integer(line, event.confirmed);
        line.append(','); real(line, event.value);
        line.append(','); hash64(line, event.message_hash64);
        line.append(',');
        if (event.message) wire_string(line, message);
        else line.append("null");
        line.append(']');
    });
}

void LineWriter::write_k_from(const ValueAt& values, std::int64_t count) {
    if (blocks_) return blocks_->write_k_from(values, count);
    auto& state = *state_;
    state.record('K', state.trailer.count_k, [&](Line& line) {
        state.expect_constants();
        line.append("[\"K\"");
        append_values(line, values, count, state.records.constant_count);
    });
}

void LineWriter::write_x(const pf_trace_entry_t& entry, std::string_view name) {
    if (blocks_) return blocks_->write_x(entry, name);
    auto& state = *state_;
    state.record('X', state.trailer.count_x, [&](Line& line) {
        line.append("[\"X\","); integer(line, entry.timestamp);
        line.append(','); integer(line, entry.bar_index);
        line.append(','); wire_string(line, name);
        line.append(','); real(line, entry.value);
        line.append(']');
    });
}

void LineWriter::write_h(std::uint64_t hash) {
    if (blocks_) return blocks_->write_h(hash);
    auto& state = *state_;
    state.record('H', state.trailer.count_h, [&](Line& line) {
        line.append("[\"H\","); hash64(line, hash); line.append(']');
    });
}

// The way back: the lines from above as the rows of a report in JSON.
namespace {

static_assert(sizeof(void*) != 8 || (sizeof(pf_report_rows_v1) == 168 && sizeof(pf_report_list_v1) == 32));

constexpr std::size_t wide = 32; // no number and no name with its signs is longer

// The text in front of a value: {"time_ms": before the first one, ,"equity": before the next.
struct RowKey {
    std::array<char, wide> text{};
    std::size_t size = 0;
    void name(std::string_view field, bool first) {
        text[0] = first ? '{' : ',';
        text[1] = '"';
        std::copy(field.begin(), field.end(), text.begin() + 2);
        text[field.size() + 2] = '"';
        text[field.size() + 3] = ':';
        size = field.size() + 4;
    }
};

// The place for the rows of one kind.
struct RowText {
    char *const begin, *const end;
    char* at;
    std::uint64_t rows = 0;
    RowText(char* place, std::uint64_t room) : begin(place), end(place + room), at(place) {}
};

// Copies up to 32 bytes, in one step where so many can be read.
char* put(char* to, const char* from, std::size_t size, const char* end) noexcept {
    if (static_cast<std::size_t>(end - from) >= wide) std::memcpy(to, from, wide);
    else std::memcpy(to, from, size);
    return to + size;
}

// Of a line of one kind a report shows the first Front values and the last one.
template<std::size_t Front, std::size_t Columns>
class RowKind {
    std::array<RowKey, Front + 1> keys_;
    std::size_t room_ = wide + 2; // for the longest row
public:
    explicit RowKind(const Column (&line)[Columns]) {
        for (std::size_t i = 0; i <= Front; ++i) {
            keys_[i].name(line[i < Front ? i : Columns - 1].field, i == 0);
            room_ += keys_[i].size + wide;
        }
    }
    // at stands behind the tag's comma, stop on the line end.
    int take(const char* at, const char* stop, const char* end, RowText& rows) const noexcept {
        if (static_cast<std::size_t>(rows.end - rows.at) < room_) return PF_REPORT_ROWS_NO_ROOM;
        char* to = rows.at;
        const auto value = [&](const RowKey& key, const char* next) {
            const auto size = static_cast<std::size_t>(next - at);
            if (size - 1 >= wide) return false;
            std::memcpy(to, key.text.data(), wide);
            to = put(to + key.size, at, size, end);
            return true;
        };
        for (std::size_t i = 0; i < Front; ++i) {
            const auto* next = static_cast<const char*>(std::memchr(at, ',', static_cast<std::size_t>(stop - at)));
            if (!next || !value(keys_[i], next)) return PF_REPORT_ROWS_OTHER_LINE;
            at = next + 1;
        }
        if constexpr (Front + 1 < Columns) {
            // Texts of the script stand between, but none behind the last comma.
            const char* last = stop;
            while (last[-1] != ',') --last;
            at = last;
        }
        if (stop[-1] != ']' || !value(keys_[Front], stop - 1)) return PF_REPORT_ROWS_OTHER_LINE;
        *to++ = '}';
        *to++ = ',';
        rows.at = to;
        ++rows.rows;
        return PF_REPORT_ROWS_TAKEN;
    }
};

// The replay's file has a line for each row of a kind, in the same order. The line names the row again,
// by its time or its number, and behind that stand the values that the row gets at its end.
template<std::size_t Values>
class ReplayKind {
    std::array<RowKey, Values> keys_;
    const std::string_view tag_, rest_, more_;
    std::size_t room_; // for the longest values
public:
    // rest is what the line has behind these values, more is what the row has behind them.
    ReplayKind(std::string_view tag, const char* const (&names)[Values], std::string_view rest, std::string_view more)
        : tag_(tag), rest_(rest), more_(more), room_(more.size() + wide + 2) {
        for (std::size_t i = 0; i < Values; ++i) {
            keys_[i].name(names[i], false);
            room_ += keys_[i].size + wide;
        }
    }
    // The last row was made of the report's line; that is given from behind its tag's comma.
    int take(const char*& at, const char* end, const char* line, RowText& rows) const noexcept {
        const auto* stop = static_cast<const char*>(std::memchr(at, '\n', static_cast<std::size_t>(end - at)));
        if (!stop || static_cast<std::size_t>(rows.end - rows.at) < room_) return PF_REPORT_ROWS_NO_ROOM;
        std::string_view text(at, static_cast<std::size_t>(stop - at));
        const auto starts = [&](std::string_view with) {
            if (text.substr(0, with.size()) != with) return false;
            text.remove_prefix(with.size());
            return true;
        };
        const auto* name_end = static_cast<const char*>(std::memchr(line, ',', wide + 1));
        if (!starts(tag_)) return PF_REPORT_ROWS_OTHER_LINE;
        if (tag_[2] == 'Q') text.remove_prefix(text.find(',') + 1); // the point's number
        if (!starts({line, static_cast<std::size_t>(name_end + 1 - line)})) return PF_REPORT_ROWS_OTHER_LINE;
        char* to = rows.at - 2; // the row's own end
        for (std::size_t i = 0; i < Values; ++i) {
            if (i) text.remove_prefix(1);
            const auto size = std::min(text.find(','), text.size() - 1); // a bracket stands behind the last one
            if (size - 1 >= wide) return PF_REPORT_ROWS_OTHER_LINE;
            std::memcpy(to, keys_[i].text.data(), wide);
            to = put(to + keys_[i].size, text.data(), size, end);
            text.remove_prefix(size);
        }
        if (text != rest_) return PF_REPORT_ROWS_OTHER_LINE;
        to = std::copy(more_.begin(), more_.end(), to);
        *to++ = '}';
        *to++ = ',';
        rows.at = to;
        at = stop + 1;
        return PF_REPORT_ROWS_TAKEN;
    }
};

// Where a trade's quantity stands. A report says "missing" for a value that isn't finite, but it can't do so
// for a quantity: then nowhere.
const char* quantity(const char* at, const char* stop) noexcept {
    static_assert(trade_columns[6].field == std::string_view("qty"));
    for (int i = 0; i < 6; ++i) {
        at = static_cast<const char*>(std::memchr(at, ',', static_cast<std::size_t>(stop - at)));
        if (!at) return nullptr;
        ++at;
    }
    return *at != 'n' ? at : nullptr;
}

// Adds the profit behind a trade's quantity to the three sums.
void add_profit(const char* at, const char* stop, pf_report_rows_v1& piece) noexcept {
    static_assert(trade_columns[7].field == std::string_view("pnl"));
    at = static_cast<const char*>(std::memchr(at, ',', static_cast<std::size_t>(stop - at))) + 1;
    double profit = std::nan(""); // stays so for "null"
    std::from_chars(at, stop, profit);
    (profit > 0 ? piece.gains : piece.losses) += profit;
    piece.profit += profit;
}

// How much of a value a list shows: of a whole number not its ".0". Nothing of what isn't one.
std::size_t shown(const char* at, std::size_t size, bool whole) noexcept {
    if (size - 1 >= wide) return 0;
    if (!whole || (size == 4 && *at == 'n')) return size;
    return size > 2 && *at != '-' && at[size - 2] == '.' && at[size - 1] == '0' ? size - 2 : 0;
}

// The values of an O line go to the lists. at stands behind the tag's comma, stop on the line end.
int take_values(const char* at, const char* stop, const char* end, pf_report_rows_v1& piece) noexcept {
    const char* const bracket = stop - 1;
    if (!piece.list_count || *bracket != ']') return PF_REPORT_ROWS_OTHER_LINE;
    auto* list = piece.lists;
    const auto* const last = list + piece.list_count;
    const auto leave = [&](int result) {
        // Its first values are in a list already.
        while (list != piece.lists) {
            --list;
            do --list->text_size; while (list->text_size && list->text[list->text_size - 1] != ',');
        }
        return result;
    };
    for (std::uint32_t value = 0;; ++value) {
        const auto* next = static_cast<const char*>(std::memchr(at, ',', static_cast<std::size_t>(bracket - at)));
        if (!next) next = bracket;
        for (; list != last && list->value == value; ++list) {
            const auto size = shown(at, static_cast<std::size_t>(next - at), list->whole != 0);
            if (!size) return leave(PF_REPORT_ROWS_OTHER_LINE);
            if (list->text_room - list->text_size <= wide) return leave(PF_REPORT_ROWS_NO_ROOM);
            char* to = put(list->text + list->text_size, at, size, end);
            *to++ = ',';
            list->text_size = static_cast<std::uint64_t>(to - list->text);
        }
        if (list == last) break;
        if (next == bracket) return leave(PF_REPORT_ROWS_OTHER_LINE);
        at = next + 1;
    }
    ++piece.list_rows;
    return PF_REPORT_ROWS_TAKEN;
}

} // namespace

int take_rows(pf_report_rows_v1& piece) noexcept {
    piece.text_used = piece.equity_size = piece.equity_rows = piece.trades_size = piece.trades_rows = 0;
    piece.list_rows = piece.replay_used = 0;
    if ((piece.text_size && !piece.text) || (piece.equity_room && !piece.equity)
        || (piece.trades_room && !piece.trades) || (piece.list_count && !piece.lists)
        || (piece.replay_size && !piece.replay))
        return PF_REPORT_ROWS_INVALID;
    for (std::uint64_t i = 0; i < piece.list_count; ++i) {
        piece.lists[i].text_size = 0;
        if (piece.lists[i].text_room && !piece.lists[i].text) return PF_REPORT_ROWS_INVALID;
    }
    const RowKind<2, std::size(equity_columns)> equity_kind(equity_columns);
    const RowKind<16, std::size(trade_columns)> trade_kind(trade_columns);
    const ReplayKind<5> equity_replay(
        "[\"Q\",", {"settlement_count", "net_profit_sum", "equity_basis", "equity_term", "open_fee_sum"}, "]", "");
    const ReplayKind<1> trade_replay(
        "[\"R\",", {"settlement_index"},
        ",null,null,null,null,null,null,null,null,null,null,null,null,null]", ",\"recut\":null");
    RowText equity(piece.equity, piece.equity_room), trades(piece.trades, piece.trades_room);
    const char* at = piece.text;
    const char* const end = at + piece.text_size;
    const char* replay = piece.replay;
    // A row, and the replay's values behind it. Neither is taken without the other.
    const auto take = [&](const auto& kind, const auto& kind_replay, const char* stop, RowText& rows) {
        char* const before = rows.at;
        int taken = kind.take(at + 5, stop, end, rows);
        if (taken != PF_REPORT_ROWS_TAKEN || !replay) return taken;
        taken = kind_replay.take(replay, piece.replay + piece.replay_size, at + 5, rows);
        if (taken != PF_REPORT_ROWS_TAKEN) {
            rows.at = before;
            --rows.rows;
        }
        return taken;
    };
    int result = PF_REPORT_ROWS_TAKEN;
    while (at != end) {
        const auto* stop = static_cast<const char*>(std::memchr(at, '\n', static_cast<std::size_t>(end - at)));
        if (!stop) break;
        result = PF_REPORT_ROWS_OTHER_LINE;
        if (stop - at > 5 && at[0] == '[' && at[1] == '"' && at[3] == '"' && at[4] == ',') {
            if (at[2] == 'E') result = take(equity_kind, equity_replay, stop, equity);
            else if (at[2] == 'T') {
                const char *const units = quantity(at + 5, stop), *const line = replay;
                if (units) result = take(trade_kind, trade_replay, stop, trades);
                // Of a trade that is still open the replay says null behind its number.
                if (line && result == PF_REPORT_ROWS_TAKEN
                    && static_cast<const char*>(std::memchr(line + 5, ',', wide))[1] != 'n')
                    add_profit(units, stop, piece);
            } else if (at[2] == 'O') result = take_values(at + 5, stop, end, piece);
        }
        if (result != PF_REPORT_ROWS_TAKEN) break;
        at = stop + 1;
    }
    piece.text_used = static_cast<std::uint64_t>(at - piece.text);
    piece.equity_size = static_cast<std::uint64_t>(equity.at - equity.begin);
    piece.equity_rows = equity.rows;
    piece.trades_size = static_cast<std::uint64_t>(trades.at - trades.begin);
    piece.trades_rows = trades.rows;
    piece.replay_used = static_cast<std::uint64_t>(replay - piece.replay);
    return result;
}

} // namespace report_sink
} // namespace pineforge
