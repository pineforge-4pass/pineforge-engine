#include "report_sink_blocks.hpp"

#include <pineforge/version.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <string>

namespace pineforge {
namespace report_sink {
namespace {

constexpr std::size_t group = 128;   // packed numbers that share one width
constexpr std::size_t sample = 512;  // rows that stand for a longer column
constexpr std::uint64_t missing = UINT64_C(0x7ff8000000000000);
constexpr std::uint64_t odd_value = ~UINT64_C(0);
constexpr std::int64_t most_rest = INT64_C(1) << 31;
constexpr double powers[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                             1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                             1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
constexpr char long_row[] = "report sink texts of one row exceed 512 KiB";

std::uint64_t bits_of(double value) {
    std::uint64_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}
double double_of(std::uint64_t bits) {
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

// One cell of a column. A value that isn't finite is missing.
std::uint64_t whole_cell(std::int64_t value) { return static_cast<std::uint64_t>(value); }
std::uint64_t real_cell(double value) { return std::isfinite(value) ? bits_of(value) : missing; }

std::uint64_t zigzag(std::uint64_t difference) {
    const auto twice = difference << 1;
    return difference >> 63 ? ~twice : twice;
}

unsigned width_of(std::uint64_t all) {
    return all ? 64 - static_cast<unsigned>(__builtin_clzll(all)) : 0;
}

std::size_t head_bytes(std::size_t columns) { return 48 + 4 * columns; }
std::size_t group_bytes(std::size_t count, unsigned width) { return 1 + (count * width + 7) / 8; }

// The numbers that the packed part of a column holds, one after the other.
// Both passes read them from here.
struct Offsets {
    const std::uint64_t* at;
    std::uint64_t base;
    std::uint64_t operator()() { return *at++ - base; }
};
struct Steps {
    const std::uint64_t* at;
    std::uint64_t base;
    std::uint64_t operator()() {
        const auto step = at[1] - at[0];
        ++at;
        return step - base;
    }
};
struct Bends {
    const std::uint64_t* at;
    std::uint64_t operator()() {
        const auto bend = (at[2] - at[1]) - (at[1] - at[0]);
        ++at;
        return zigzag(bend);
    }
};
struct Gaps {
    const std::uint64_t* at;
    std::uint64_t operator()() { return *at++ == missing ? 1 : 0; }
};
struct Rests { // of a decimal
    const std::uint64_t* at;
    std::uint64_t operator()() {
        const auto rest = *at++;
        return rest == odd_value ? 0 : rest;
    }
};
struct TextNumbers {
    const std::uint16_t* at;
    std::uint64_t operator()() { return *at++; }
};
struct SumRests { // of a sum: what the base and the other column leave of a value
    const std::uint64_t *values, *parts;
    const std::uint16_t* starts;
    const std::uint64_t* bases;
    std::size_t runs, row, run;
    std::uint64_t operator()() {
        while (values[row] == missing) ++row;
        while (run + 1 < runs && starts[run + 1] <= row) ++run;
        const double made = double_of(bases[run]) + double_of(parts[row]);
        return zigzag(values[row++] - bits_of(made));
    }
};

template<class Next>
std::size_t packed_bytes(std::size_t count, Next next) {
    std::size_t bytes = 0;
    while (count) {
        const auto size = std::min(count, group);
        std::uint64_t all = 0;
        for (std::size_t i = 0; i < size; ++i) all |= next();
        bytes += group_bytes(size, width_of(all));
        count -= size;
    }
    return bytes;
}

void store(char* to, std::uint64_t word) {
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    word = __builtin_bswap64(word);
#endif
    std::memcpy(to, &word, sizeof word);
}

// `width` bits of each number, the lowest first. Answers the bytes.
std::size_t pack(const std::uint64_t* values, std::size_t count, unsigned width, char* out) {
    char* const start = out;
    std::uint64_t word = 0;
    unsigned filled = 0;
    for (std::size_t i = 0; i < count; ++i) {
        word |= values[i] << filled;
        filled += width;
        if (filled >= 64) {
            store(out, word);
            out += 8;
            filled -= 64;
            word = filled ? values[i] >> (width - filled) : 0;
        }
    }
    for (unsigned bit = 0; bit < filled; bit += 8) *out++ = static_cast<char>(word >> bit);
    return static_cast<std::size_t>(out - start);
}

// The shortest encoding of a list of whole numbers, the first one where two
// are alike. An empty list takes no bytes at all.
struct Whole {
    std::size_t bytes = 0;
    Form form = Form::plain;
    std::uint64_t base = 0;
};
Whole whole(const std::uint64_t* values, std::size_t count, bool with_sign, bool with_plain) {
    if (!count) return {};
    const std::uint64_t sign = with_sign ? UINT64_C(1) << 63 : 0; // orders signed numbers as unsigned
    auto least = values[0] ^ sign;
    auto step = count > 1 ? std::numeric_limits<std::int64_t>::max() : 0;
    for (std::size_t i = 1; i < count; ++i) {
        least = std::min(least, values[i] ^ sign);
        step = std::min(step, static_cast<std::int64_t>(values[i] - values[i - 1]));
    }
    least ^= sign;
    Whole best{with_plain ? 1 + 8 * count : std::numeric_limits<std::size_t>::max(), Form::plain, 0};
    const auto consider = [&best](Form form, std::uint64_t base, std::size_t bytes) {
        if (bytes < best.bytes) best = Whole{bytes, form, base};
    };
    const auto least_step = static_cast<std::uint64_t>(step);
    consider(Form::offset, least, 9 + packed_bytes(count, Offsets{values, least}));
    consider(Form::steps, least_step, 17 + packed_bytes(count - 1, Steps{values, least_step}));
    consider(Form::bends, count > 1 ? values[1] - values[0] : 0,
             17 + packed_bytes(count > 2 ? count - 2 : 0, Bends{values}));
    return best;
}

template<class Place, class Visit>
void each_column(const Table& table, Place& place, Visit visit) {
    std::size_t numbers = 0, texts = 0;
    for (std::size_t i = 0; i < place.columns; ++i) {
        const char type = i < table.fixed ? table.columns[i].type[0] : 'f';
        visit(place.plans[i], type, type == 's' ? texts++ : numbers++);
    }
}

struct Count {
    std::size_t bytes = 0;
    void append(std::string_view text) { bytes += text.size(); }
    void append(char) { ++bytes; }
};

template<class Out>
void head_text(Out& out, const RecordSet& records, std::string_view name, std::string_view origin) {
    out.append("{\"schema\":\"pineforge-result\",\"version\":1,\"run_id\":");
    string(out, name);
    out.append(",\"engine\":");
    string(out, PINEFORGE_VERSION_STRING);
    out.append(",\"tables\":{");
    bool first_table = true;
    for (const auto& table : tables) {
        if (!enabled(table.tag, records)) continue;
        if (!first_table) out.append(',');
        first_table = false;
        string(out, table.kind);
        out.append(":[");
        for (std::size_t i = 0; i < table.fixed; ++i) {
            const auto& column = table.columns[i];
            out.append(i ? ",[" : "[");
            string(out, column.field);
            out.append(',');
            string(out, column.type);
            out.append(',');
            string(out, column.unit);
            out.append(']');
        }
        if (table.numbered) {
            // One entry stands for all of them: v0, v1, ...
            out.append(table.fixed ? ",[\"" : "[\"");
            out.append(table.numbered);
            out.append("\",\"f64?\",\"\",");
            integer(out, numbered_columns(table, records));
            out.append(']');
        }
        out.append(']');
    }
    out.append("},\"origin\":");
    out.append(origin);
    out.append('}');
}

const pf_report_sink_blocks_v1& checked(const pf_report_sink_v1& sink) {
    const auto* blocks = blocks_descriptor<pf_report_sink_blocks_v1>(sink);
    if (!blocks || !sink.path || !*sink.path) invalid("invalid report sink descriptor");
    return *blocks;
}
const pf_report_sink_fd_blocks_v1& checked(const pf_report_sink_fd_v1& sink) {
    const auto* blocks = blocks_descriptor<pf_report_sink_fd_blocks_v1>(sink);
    if (!blocks || sink.fd < 0) invalid("invalid report sink fd descriptor");
    return *blocks;
}

} // namespace

Blocks::Blocks(const pf_report_sink_v1& sink) : Output(checked(sink).sink.path) {
    const auto& blocks = checked(sink);
    keep(sink.run_id, blocks.origin, blocks.more);
}

Blocks::Blocks(const pf_report_sink_fd_v1& sink) : Output(checked(sink).sink.fd) {
    const auto& blocks = checked(sink);
    keep(sink.run_id, blocks.origin, blocks.more);
}

// The two texts of the head wait where the rows have theirs later.
void Blocks::keep(const char* name, const char* origin, std::uint32_t more) {
    more_ = more;
    origin_ = "{}";
    if (origin) {
        const auto bytes = std::strlen(origin);
        std::memcpy(texts_.data(), origin, bytes);
        origin_ = {texts_.data(), bytes};
    }
    char* const at = texts_.data() + max_origin;
    const auto room = texts_.size() - max_origin;
    const auto bytes = name ? ::strnlen(name, room) : 0;
    long_name_ = bytes == room;
    if (!long_name_ && bytes) std::memcpy(at, name, bytes);
    name_ = {at, long_name_ ? 0 : bytes};
}

void Blocks::write_header(const RecordSet& set) {
    try {
        if (phase != Phase::configured)
            throw WriterError(WriterFailure::invalid_state, "report sink header was already attempted");
        if (set.series_slots < 0 || set.constant_count < 0)
            invalid("report sink descriptor count exceeds the line bound");
        if (long_name_) invalid("report sink string exceeds the line bound");
        records = set;
        divide();
        if (borrowed) validate_stream();
        else create(0666, "open failed");
        phase = Phase::writing;
        Count text;
        head_text(text, records, name_, origin_);
        put_head("head", 1, 0, head_bytes(0) + text.bytes);
        struct Into {
            Blocks& blocks;
            void append(std::string_view part) { blocks.put_bytes(part.data(), part.size()); }
            void append(char part) { blocks.put_bytes(&part, 1); }
        } into{*this};
        head_text(into, records, name_, origin_);
    } catch (...) { fail(); throw; }
}

// The curve, the series and the hashes get one row each for every bar, so
// their places have room for the same number of rows. The one row of the
// constants takes the place of the series.
void Blocks::divide() {
    constexpr auto least = sizeof(Plan) + sizeof(std::uint64_t); // of a column with one row
    constexpr auto fits = wide_bytes / least - std::size(equity_columns)
        - std::size(hash_columns) - std::size(series_columns);
    const auto others = std::size(equity_columns) + (records.hashes ? std::size(hash_columns) : 0);
    const auto slots = static_cast<std::size_t>(records.outputs ? records.series_slots : 0);
    if (slots > fits)
        invalid("report sink has " + std::to_string(slots)
                + " plotted values, and one row of a result file takes "
                + std::to_string(fits) + " at most; the text form, version 1, takes more");
    const auto columns = others + (records.outputs ? std::size(series_columns) + slots : 0);
    const auto rows = std::min(most_rows, wide_bytes / (columns * sizeof(std::uint64_t)) - 1);

    char* at = rows_.data();
    const auto give = [&](std::size_t number, std::size_t count) {
        const auto bytes = count * (sizeof(Plan) + rows * sizeof(std::uint64_t));
        lay(number, at, bytes);
        at += bytes;
    };
    give(equity, std::size(equity_columns));
    if (records.hashes) give(hashes, std::size(hash_columns));
    if (records.outputs) {
        const auto rest = static_cast<std::size_t>(rows_.data() + wide_bytes - at);
        const auto constants = static_cast<std::size_t>(records.constant_count);
        if (constants > rest / least)
            invalid("report sink has " + std::to_string(constants)
                    + " constants, and one row of this result file takes "
                    + std::to_string(rest / least) + " at most");
        lay(constant, at, rest);
        lay(series, at, rest);
    }
    at = rows_.data() + wide_bytes;
    for (const std::size_t number : {trades, events, trace}) {
        lay(number, at, table_bytes);
        at += table_bytes;
    }
}

void Blocks::lay(std::size_t number, char* at, std::size_t bytes) {
    static_assert(sizeof(Plan) == 8 && alignof(Text) <= 8);
    const auto& table = tables[number];
    std::size_t texts = 0;
    for (std::size_t i = 0; i < table.fixed; ++i) texts += table.columns[i].type[0] == 's';
    auto& place = places_[number];
    place = {};
    place.columns = table.fixed + static_cast<std::size_t>(numbered_columns(table, records));
    const auto numbers = place.columns - texts;
    const auto plans = place.columns * sizeof(Plan);
    const auto row = numbers * sizeof(std::uint64_t) + texts * (sizeof(Text) + sizeof(std::uint16_t));
    place.most = std::min(most_rows, (bytes - plans) / std::max<std::size_t>(row, 1));
    place.plans = reinterpret_cast<Plan*>(at);
    place.numbers = reinterpret_cast<std::uint64_t*>(at + plans);
    place.texts = reinterpret_cast<Text*>(place.numbers + numbers * place.most);
    place.index = reinterpret_cast<std::uint16_t*>(place.texts + texts * place.most);
    std::fill_n(place.plans, place.columns, Plan{});
}

void Blocks::write_e(const pf_equity_point_t& point) {
    try {
        require_writing();
        expect_point(point);
        count_point(point);
        add(equity, {whole_cell(point.time_ms), real_cell(point.equity), real_cell(point.open_profit)});
    } catch (...) { fail(); throw; }
}

void Blocks::write_t(std::int64_t n, const pf_trade_t& trade, std::uint64_t entry_incarnation,
                     std::int64_t close_cause, std::string_view entry_id,
                     std::string_view exit_id, std::string_view exit_comment) {
    try {
        require_writing();
        expect_trade(n);
        trade_row(n, trade, entry_incarnation, close_cause, entry_id, exit_id, exit_comment);
    } catch (...) { fail(); throw; }
}

void Blocks::write_trade_fields(std::int64_t n, const pf_trade_t& trade,
                                std::uint64_t entry_incarnation, std::int64_t close_cause,
                                const TradeFieldReader& fields) {
    try {
        require_writing();
        expect_trade(n);
        using Field = report::TradeTextV1;
        constexpr std::array<Field, 3> wanted{{Field::EntryId, Field::ExitId, Field::ExitComment}};
        std::array<std::size_t, 3> sizes{};
        std::size_t staged = 0;
        for (std::size_t i = 0; i < wanted.size(); ++i) {
            fields(wanted[i], [&](std::string_view part) {
                if (part.empty()) return;
                if (part.size() > text_bytes - text_used_ - staged) {
                    // The open blocks need only what lies before these parts.
                    const char* const from = texts_.data() + text_used_;
                    close_texts();
                    std::memmove(texts_.data(), from, staged);
                    if (part.size() > text_bytes - staged) invalid(long_row);
                }
                std::memcpy(texts_.data() + text_used_ + staged, part.data(), part.size());
                staged += part.size();
                sizes[i] += part.size();
            });
        }
        // The copies for the file are made at the front of the free room and
        // are never shorter: from its very end these texts are read in time.
        char* const raw = texts_.data() + text_bytes - staged;
        std::memmove(raw, texts_.data() + text_used_, staged);
        trade_row(n, trade, entry_incarnation, close_cause, {raw, sizes[0]},
                  {raw + sizes[0], sizes[1]}, {raw + sizes[0] + sizes[1], sizes[2]});
    } catch (...) { fail(); throw; }
}

void Blocks::trade_row(std::int64_t n, const pf_trade_t& trade, std::uint64_t entry_incarnation,
                       std::int64_t close_cause, std::string_view entry_id,
                       std::string_view exit_id, std::string_view exit_comment) {
    take(trades, {trade.is_long ? "long" : "short", entry_id, exit_id, exit_comment});
    count_trade(trade);
    add(trades, {whole_cell(n), whole_cell(trade.entry_time), whole_cell(trade.exit_time),
                 real_cell(trade.entry_price), real_cell(trade.exit_price), real_cell(trade.qty),
                 real_cell(trade.pnl), real_cell(trade.pnl_pct), real_cell(trade.max_runup),
                 real_cell(trade.max_drawdown), real_cell(trade.commission),
                 whole_cell(trade.entry_bar_index), whole_cell(trade.exit_bar_index),
                 trade.open_at_end ? UINT64_C(1) : UINT64_C(0), entry_incarnation,
                 whole_cell(close_cause), real_cell(trade.entry_commission)});
}

void Blocks::write_o_from(std::int64_t row, std::int64_t open_ms, std::int64_t close_ms,
                          const LineWriter::ValueAt& values, std::int64_t count) {
    try {
        require_writing();
        expect('O', trailer.count_o);
        expect_series(row);
        expect_values(values, count, records.series_slots);
        auto& place = places_[series];
        auto* at = place.numbers + place.rows + std::size(series_columns) * place.most;
        for (std::int64_t i = 0; i < count; ++i, at += place.most)
            *at = real_cell(values(static_cast<std::size_t>(i)));
        ++trailer.count_o;
        add(series, {whole_cell(row), whole_cell(open_ms), whole_cell(close_ms)});
    } catch (...) { fail(); throw; }
}

void Blocks::write_v(const pf_output_event_v1_t& event, std::string_view message) {
    try {
        require_writing();
        expect('V', trailer.count_v);
        if (event.message) take(events, {message});
        else places_[events].index[places_[events].rows] = 0;
        ++trailer.count_v;
        add(events, {event.sequence, whole_cell(event.output_index), whole_cell(event.bar_index),
                     whole_cell(event.bar_open_ms), whole_cell(event.bar_close_ms),
                     event.ordinal_in_bar, event.phase, event.confirmed, real_cell(event.value),
                     event.message_hash64});
    } catch (...) { fail(); throw; }
}

void Blocks::write_k_from(const LineWriter::ValueAt& values, std::int64_t count) {
    try {
        require_writing();
        expect('K', trailer.count_k);
        expect_constants();
        expect_values(values, count, records.constant_count);
        close(series);
        auto& place = places_[constant];
        std::fill_n(place.plans, place.columns, Plan{});
        for (std::size_t i = 0; i < place.columns; ++i)
            place.numbers[i * place.most] = real_cell(values(i));
        ++trailer.count_k;
        place.rows = 1;
        close(constant);
        std::fill_n(places_[series].plans, places_[series].columns, Plan{});
    } catch (...) { fail(); throw; }
}

void Blocks::write_x(const pf_trace_entry_t& entry, std::string_view name) {
    try {
        require_writing();
        expect('X', trailer.count_x);
        take(trace, {name});
        ++trailer.count_x;
        add(trace, {whole_cell(entry.timestamp), whole_cell(entry.bar_index), real_cell(entry.value)});
    } catch (...) { fail(); throw; }
}

void Blocks::write_h(std::uint64_t value) {
    try {
        require_writing();
        expect('H', trailer.count_h);
        ++trailer.count_h;
        add(hashes, {value});
    } catch (...) { fail(); throw; }
}

// The numbers of a row, its last part. A place that is full becomes a block.
void Blocks::add(std::size_t number, std::initializer_list<std::uint64_t> row) {
    auto& place = places_[number];
    auto* at = place.numbers + place.rows;
    for (const auto cell : row) {
        *at = cell;
        at += place.most;
    }
    if (++place.rows == place.most) close(number);
}

// The texts of a row, before its numbers. Where they find no room, the open
// blocks that have texts are written first.
void Blocks::take(std::size_t number, std::initializer_list<std::string_view> row) {
    Count need;
    for (const auto text : row) repaired(need, text);
    if (need.bytes > text_bytes) invalid(long_row);
    if (need.bytes > text_bytes - text_used_) close_texts();
    auto& place = places_[number];
    std::size_t column = 0;
    for (const auto text : row) {
        place.index[column * place.most + place.rows] = text_number(place, column, text);
        ++column;
    }
}

std::uint16_t Blocks::text_number(Place& place, std::size_t column, std::string_view text) {
    struct Copy {
        char* to;
        std::size_t bytes;
        void append(std::string_view part) {
            std::memmove(to + bytes, part.data(), part.size());
            bytes += part.size();
        }
    } copy{texts_.data() + text_used_, 0};
    repaired(copy, text);
    const std::string_view mine(copy.to, copy.bytes);
    const auto sum = static_cast<std::uint32_t>(std::hash<std::string_view>{}(mine));
    auto* const texts = place.texts + column * place.most;
    auto& known = place.known[column];
    for (std::size_t i = 0; i < known; ++i)
        if (texts[i].sum == sum
                && std::string_view(texts_.data() + texts[i].at, texts[i].bytes) == mine)
            return static_cast<std::uint16_t>(i + 1);
    texts[known] = Text{sum, static_cast<std::uint32_t>(text_used_),
                        static_cast<std::uint32_t>(copy.bytes)};
    text_used_ += copy.bytes;
    return static_cast<std::uint16_t>(++known);
}

void Blocks::close_texts() {
    for (const std::size_t number : {trades, events, trace}) close(number);
}

void Blocks::close_all() {
    for (std::size_t number = 0; number < table_count; ++number) close(number);
}

void Blocks::close(std::size_t number) {
    auto& place = places_[number];
    if (!place.rows) return;
    const auto& table = tables[number];
    each_column(table, place, [&](Plan& plan, char type, std::size_t column) {
        if (type == 's') {
            const auto count = text_lengths(place, column);
            auto bytes = 5 + whole(whole_.data(), count, false, true).bytes;
            for (std::size_t i = 0; i < count; ++i) bytes += whole_[i];
            bytes += packed_bytes(place.rows, TextNumbers{place.index + column * place.most});
            plan.bytes = static_cast<std::uint32_t>(bytes);
            return;
        }
        const auto* const values = place.numbers + column * place.most;
        if (type == 'f') find_doubles(values, place.rows, plan);
        else plan.bytes = static_cast<std::uint32_t>(
                 whole(values, place.rows, type == 'i', true).bytes);
    });
    if (number == equity) {
        const auto bytes = find_sum(place);
        auto& plan = place.plans[1];
        if (bytes < plan.bytes) plan = {static_cast<std::uint32_t>(bytes), Form::sum, plan.k};
    }

    std::uint64_t length = head_bytes(place.columns);
    for (std::size_t i = 0; i < place.columns; ++i) length += place.plans[i].bytes;
    const auto start = put_;
    put_head(table.kind, place.rows, place.columns, length);
    for (std::size_t i = 0; i < place.columns; ++i) put_number(place.plans[i].bytes);
    each_column(table, place, [&](const Plan& plan, char type, std::size_t column) {
        const auto* const values = place.numbers + column * place.most;
        if (type == 's') put_texts(place, column);
        else if (type != 'f') put_whole(values, place.rows, type == 'i', true);
        else if (plan.form == Form::sum) put_sum(place);
        else put_doubles(values, place.rows, plan);
    });
    if (put_ - start != length) invalid("report sink block differs from its head");
    place.rows = 0;
    place.known = {};
    // The room for texts is free again once no open block has any.
    if (!places_[trades].rows && !places_[events].rows && !places_[trace].rows) text_used_ = 0;
}

// Into whole_, for the list of them that a column of texts begins with.
std::size_t Blocks::text_lengths(const Place& place, std::size_t column) {
    const auto* const texts = place.texts + column * place.most;
    const auto count = place.known[column];
    for (std::size_t i = 0; i < count; ++i) whole_[i] = texts[i].bytes;
    return count;
}

// Takes every value as a whole number over 10^k, into whole_, and what that
// leaves of its bits, into beside_. A value too far from such a number is odd
// and stands in full. Counts the bytes, and stops where they exceed `limit`.
Blocks::Split Blocks::split(const std::uint64_t* values, std::size_t rows, unsigned k,
                            std::size_t limit) {
    const double ten = powers[k];
    Split found{10, 0, 0, 0, false, false};
    std::uint64_t last = 0, all = 0;
    std::size_t big = 0, worst = 0;
    for (std::size_t row = 0; row < rows;) {
        const auto first = row;
        std::uint64_t rests = 0;
        std::size_t count = 0, odd = 0;
        for (; row < rows && count < group; ++row) {
            const auto bits = values[row];
            if (bits == missing) continue;
            const double scaled = double_of(bits) * ten;
            double number = scaled;
            if (std::fabs(scaled) < 0x1p52) {
                // Next to 2^52 a double has no fraction: this rounds, half to even.
                const double far = std::copysign(0x1p52, scaled);
                number = (scaled + far) - far;
            }
            const auto rest = bits - bits_of(number / ten);
            const auto distance = static_cast<std::int64_t>(rest);
            const auto at = found.there + count++;
            if (std::fabs(number) < 0x1p53 && distance > -most_rest && distance < most_rest) {
                last = static_cast<std::uint64_t>(static_cast<std::int64_t>(number));
                beside_[at] = zigzag(rest);
                rests |= beside_[at];
            } else {
                beside_[at] = odd_value;
                ++odd;
                if (!(std::fabs(scaled) < 0x1p53)) ++big;
            }
            whole_[at] = last;
        }
        if (!count) break;
        const auto bytes = group_bytes(count, width_of(rests)) + 12 * odd;
        if (bytes > worst) {
            worst = bytes;
            found.widest = first;
        }
        all |= rests;
        found.there += count;
        found.odd += odd;
        found.bytes += bytes;
        // A larger k makes no number fit that is too big for this one.
        found.beyond = 12 * big > limit;
        if (found.bytes > limit) return found;
    }
    if (found.there < rows) found.bytes += packed_bytes(rows, Gaps{values});
    found.bytes += whole(whole_.data(), found.there, true, false).bytes;
    found.exact = all == 0 && found.odd == 0;
    return found;
}

// Plain numbers win over a decimal of the same length, and a smaller k over a larger one.
Blocks::Split Blocks::attempt(const std::uint64_t* values, std::size_t rows, unsigned k, Plan& best) {
    const auto found = split(values, rows, k, best.bytes);
    if (found.bytes < best.bytes
            || (found.bytes == best.bytes && best.form == Form::decimal && k < best.k))
        best = {static_cast<std::uint32_t>(found.bytes), Form::decimal, static_cast<std::uint8_t>(k)};
    return found;
}

// The shortest form of these rows. The k of the block before comes first: with
// its length known, the others can stop early.
Blocks::Plan Blocks::search(const std::uint64_t* values, std::size_t rows, unsigned before) {
    Plan best{static_cast<std::uint32_t>(1 + 8 * rows), Form::plain, static_cast<std::uint8_t>(before)};
    // Where every value is a whole number over 10^k, a larger k only adds zeros to it.
    const auto end = attempt(values, rows, before, best).exact
        ? before : static_cast<unsigned>(std::size(powers));
    for (unsigned k = 0; k < end; ++k) {
        if (k == before) continue;
        const auto found = attempt(values, rows, k, best);
        if (found.exact || found.beyond) break;
    }
    return best;
}

// A short column is measured whole at every k. A long one takes the k that
// suits its middle and, where the column turns out longer than its middle
// foretold, the k that suits the rows around its widest group, if that is better.
void Blocks::find_doubles(const std::uint64_t* values, std::size_t rows, Plan& plan) {
    if (rows <= sample) {
        plan = search(values, rows, plan.k);
        return;
    }
    const auto middle = search(values + (rows - sample) / 2, sample, plan.k);
    plan = {static_cast<std::uint32_t>(1 + 8 * rows), Form::plain, middle.k};
    const auto found = attempt(values, rows, middle.k, plan);
    if (found.exact || found.bytes * sample * 32 <= middle.bytes * rows * 33) return;
    const auto from = std::min(found.widest - std::min(found.widest, sample / 2), rows - sample);
    const auto other = search(values + from, sample, middle.k);
    if (other.k != middle.k) attempt(values, rows, other.k, plan);
}

// The equity is the open profit over a base that moves only where a trade
// fills; what a base leaves is the last bits. Answers the bytes of that form,
// or the largest number where the two columns don't have it.
std::size_t Blocks::find_sum(const Place& place) {
    constexpr auto none = std::numeric_limits<std::size_t>::max();
    const auto* const values = place.numbers + place.most;
    const auto* const parts = values + place.most;
    double base = 0.0;
    std::size_t there = 0;
    runs_ = 0;
    for (std::size_t row = 0; row < place.rows; ++row) {
        const bool gap = values[row] == missing;
        if (gap != (parts[row] == missing)) return none;
        if (gap) {
            if (!runs_) {
                starts_[0] = 0;
                bases_[runs_++] = bits_of(base);
            }
            continue;
        }
        ++there;
        if (runs_) {
            const auto rest = static_cast<std::int64_t>(
                values[row] - bits_of(base + double_of(parts[row])));
            if (rest >= -2 && rest <= 2) continue;
        }
        base = double_of(values[row]) - double_of(parts[row]);
        if (!std::isfinite(base)) return none;
        starts_[runs_] = static_cast<std::uint16_t>(row);
        bases_[runs_++] = bits_of(base);
    }
    std::copy_n(starts_.begin(), runs_, whole_.begin());
    const auto starts = whole(whole_.data(), runs_, false, true).bytes;
    find_doubles(bases_.data(), runs_, base_plan_);
    return 9 + starts + base_plan_.bytes
        + packed_bytes(there, SumRests{values, parts, starts_.data(), bases_.data(), runs_, 0, 0});
}

void Blocks::put_bytes(const void* bytes, std::size_t count) {
    put({static_cast<const char*>(bytes), count});
    put_ += count;
}

template<class Number>
void Blocks::put_number(Number number) {
    char bytes[sizeof(std::uint64_t)];
    store(bytes, static_cast<std::uint64_t>(number));
    put_bytes(bytes, sizeof number);
}

template<class Next>
void Blocks::put_packed(std::size_t count, Next next) {
    std::array<std::uint64_t, group> values;
    std::array<char, 1 + group * sizeof(std::uint64_t)> bytes;
    while (count) {
        const auto size = std::min(count, group);
        std::uint64_t all = 0;
        for (std::size_t i = 0; i < size; ++i) {
            values[i] = next();
            all |= values[i];
        }
        const auto width = width_of(all);
        bytes[0] = static_cast<char>(width);
        put_bytes(bytes.data(), 1 + pack(values.data(), size, width, bytes.data() + 1));
        count -= size;
    }
}

void Blocks::put_plain(const std::uint64_t* values, std::size_t count) {
    std::array<char, group * sizeof(std::uint64_t)> bytes;
    while (count) {
        const auto size = std::min(count, group);
        put_bytes(bytes.data(), pack(values, size, 64, bytes.data()));
        values += size;
        count -= size;
    }
}

void Blocks::put_whole(const std::uint64_t* values, std::size_t count, bool with_sign,
                       bool with_plain) {
    if (!count) return;
    const auto best = whole(values, count, with_sign, with_plain);
    put_number(static_cast<std::uint8_t>(best.form));
    if (best.form == Form::plain) {
        put_plain(values, count);
    } else if (best.form == Form::offset) {
        put_number(best.base);
        put_packed(count, Offsets{values, best.base});
    } else {
        put_number(values[0]);
        put_number(best.base);
        if (best.form == Form::steps) put_packed(count - 1, Steps{values, best.base});
        else put_packed(count > 2 ? count - 2 : 0, Bends{values});
    }
}

void Blocks::put_doubles(const std::uint64_t* values, std::size_t rows, const Plan& plan) {
    put_number(static_cast<std::uint8_t>(plan.form));
    if (plan.form == Form::plain) return put_plain(values, rows);
    const auto parts = split(values, rows, plan.k, std::numeric_limits<std::size_t>::max());
    put_number(plan.k);
    put_number(static_cast<std::uint32_t>(rows - parts.there));
    if (parts.there < rows) put_packed(rows, Gaps{values});
    put_whole(whole_.data(), parts.there, true, false);
    put_packed(parts.there, Rests{beside_.data()});
    put_number(static_cast<std::uint32_t>(parts.odd));
    if (!parts.odd) return;
    std::uint32_t place = 0; // among the rows that have a value
    for (std::size_t row = 0; row < rows; ++row) {
        if (values[row] == missing) continue;
        if (beside_[place] == odd_value) {
            put_number(place);
            put_number(values[row]);
        }
        ++place;
    }
}

void Blocks::put_sum(const Place& place) {
    const auto* const values = place.numbers + place.most;
    const auto* const parts = values + place.most;
    put_number(static_cast<std::uint8_t>(Form::sum));
    put_number(std::uint32_t{2}); // the open profit's column
    put_number(static_cast<std::uint32_t>(runs_));
    std::copy_n(starts_.begin(), runs_, whole_.begin());
    put_whole(whole_.data(), runs_, false, true);
    put_doubles(bases_.data(), runs_, base_plan_);
    std::size_t there = 0;
    for (std::size_t row = 0; row < place.rows; ++row) there += values[row] != missing;
    put_packed(there, SumRests{values, parts, starts_.data(), bases_.data(), runs_, 0, 0});
}

void Blocks::put_texts(const Place& place, std::size_t column) {
    const auto count = text_lengths(place, column);
    put_number(static_cast<std::uint8_t>(Form::texts));
    put_number(static_cast<std::uint32_t>(count));
    put_whole(whole_.data(), count, false, true);
    const auto* const texts = place.texts + column * place.most;
    for (std::size_t i = 0; i < count; ++i) put_bytes(texts_.data() + texts[i].at, texts[i].bytes);
    put_packed(place.rows, TextNumbers{place.index + column * place.most});
}

void Blocks::put_kind(std::string_view kind) {
    char bytes[8] = {};
    std::copy(kind.begin(), kind.end(), bytes);
    put_bytes(bytes, sizeof bytes);
}

void Blocks::put_head(std::string_view kind, std::size_t rows, std::size_t columns,
                      std::uint64_t length) {
    put_bytes("PFRESULT", 8);
    put_number(std::uint16_t{1}); // the version of this kind of block
    put_number(std::uint16_t{0});
    put_number(static_cast<std::uint32_t>(head_bytes(columns)));
    put_number(length);
    put_number(static_cast<std::uint64_t>(rows));
    put_kind(kind);
    put_number(static_cast<std::uint32_t>(columns));
    put_number(std::uint32_t{0});
}

void Blocks::abandon() {
    try {
        require_writing();
        close_all();
    } catch (...) { fail(); throw; }
    Output::abandon();
}

Trailer Blocks::write_trailer() {
    if (phase == Phase::complete) return trailer;
    off_t rows_end = -1;
    try {
        require_writing();
        close_all();
        if (!borrowed) rows_end = offset + static_cast<off_t>(used);
        std::uint32_t count = 0;
        for (const auto& table : tables) count += enabled(table.tag, records) ? 1 : 0;
        put_head("end", 1, 0, head_bytes(0) + 8 + 16 * count + 32);
        put_number(more_);
        put_number(count);
        const auto rows = counts();
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (!enabled(tables[i].tag, records)) continue;
            put_kind(tables[i].kind);
            put_number(static_cast<std::uint64_t>(rows[i]));
        }
        // The sum covers its own block too, up to where it stands itself.
        hash.update({buffer, used});
        const auto sum = hash.digest();
        put({reinterpret_cast<const char*>(sum.data()), sum.size()}, false);
        flush();
        synchronize();
        const auto text = hash.hex_digest();
        std::memcpy(trailer.sha256_hex, text.c_str(), text.size() + 1);
        trailer.tables = static_cast<std::uint8_t>((records.outputs ? PF_REPORT_SINK_HAS_OUTPUTS : 0)
                                                   | (records.trace ? PF_REPORT_SINK_HAS_TRACE : 0)
                                                   | (records.hashes ? PF_REPORT_SINK_HAS_HASHES : 0));
        phase = Phase::complete;
        return trailer;
    } catch (...) {
        // The end may already be readable even though the sync failed.
        if (rows_end >= 0) cut(rows_end);
        fail();
        throw;
    }
}

} // namespace report_sink
} // namespace pineforge
