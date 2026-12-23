#include "bar_csv.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <system_error>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace pineforge {
namespace {

static_assert(sizeof(void*) != 8 || sizeof(pf_bar_csv_v1) == 120);

// A double holds each of these without rounding, and every whole number up to 2^53. One divided by
// the other is rounded once, so the quotient is the double nearest to the decimal number.
constexpr double powers_of_ten[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,
                                    1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19};
constexpr std::uint64_t largest_exact = std::uint64_t{1} << 53;
constexpr std::ptrdiff_t safe_digits = 19; // so many never overflow the 64 bits they are added up in

bool digit(char c) noexcept { return static_cast<unsigned char>(c - '0') < 10; }
bool line_end(char c) noexcept { return c == '\n' || c == '\r'; }

// The number in eight characters, of which the first is the lowest byte and weighs most.
// Pairs, then fours, then all eight. A byte of zero counts as the digit 0.
std::uint64_t add_up(std::uint64_t text) noexcept {
    text = (text & 0x0F0F0F0F0F0F0F0Fu) * (10 * 256 + 1) >> 8;
    text = (text & 0x00FF00FF00FF00FFu) * (100 * 65536 + 1) >> 16;
    return (text & 0x0000FFFF0000FFFFu) * (std::uint64_t{10000} * 4294967296u + 1) >> 32;
}

// Adds the next eight characters to the number in one step, if all of them are digits.
bool eight_digits(const char* at, std::uint64_t& number) noexcept {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    std::uint64_t text;
    std::memcpy(&text, at, sizeof text);
    // The upper half of a digit's byte is 3, and it stays 3 when 6 is added.
    constexpr std::uint64_t upper = 0xF0F0F0F0F0F0F0F0u;
    if (((text & upper) | ((text + 0x0606060606060606u) & upper) >> 4) != 0x3333333333333333u) return false;
    number = number * 100000000u + add_up(text);
    return true;
#else
    (void)at; (void)number;
    return false;
#endif
}

// Everything below reads whole rows, so the line end behind them stops every loop.
const char* digits(const char* at, const char* end, std::uint64_t& number) noexcept {
    while (end - at >= 8 && eight_digits(at, number)) at += 8;
    for (; digit(*at); ++at) number = 10 * number + static_cast<unsigned>(*at - '0');
    return at;
}

// The rarer spellings: an exponent, more digits than the quick way takes, "nan".
const char* read_any_number(const char* at, double& value) noexcept {
    const auto letter = [&](int i, char c) { return (at[i] | 0x20) == c; };
    if (letter(0, 'n') && letter(1, 'a') && letter(2, 'n')) {
        value = std::numeric_limits<double>::quiet_NaN();
        return at + 3;
    }
    // from_chars knows no plus sign.
    if (*at == '+' && *++at == '-') return nullptr;
    const char* stop = at;
    while (digit(*stop) || *stop == '.' || *stop == '-' || *stop == '+' || (*stop | 0x20) == 'e') ++stop;
    const auto read = std::from_chars(at, stop, value);
    return read.ec == std::errc{} && read.ptr == stop ? stop : nullptr;
}

// These three return the end of the cell's text, or null if the cell holds something else.
const char* read_number(const char* at, const char* end, double& value) noexcept {
    const char* const begin = at;
    const bool minus = *at == '-';
    if (minus || *at == '+') ++at;
    const char* const whole = at;
    std::uint64_t number = 0;
    at = digits(at, end, number);
    std::ptrdiff_t count = at - whole, decimals = 0;
    if (*at == '.') {
        const char* const point = ++at;
        at = digits(at, end, number);
        decimals = at - point;
        count += decimals;
    }
    if (count == 0 || count > safe_digits || number > largest_exact || (*at | 0x20) == 'e')
        return read_any_number(begin, value);
    const double nearest = static_cast<double>(static_cast<std::int64_t>(number)) / powers_of_ten[decimals];
    value = minus ? -nearest : nearest;
    return at;
}

const char* read_time(const char* at, const char* end, std::int64_t& value) noexcept {
    const bool minus = *at == '-';
    if (minus || *at == '+') ++at;
    const char* const begin = at;
    std::uint64_t number = 0;
    at = digits(at, end, number);
    if (at == begin || at - begin >= safe_digits) return nullptr;
    value = minus ? -static_cast<std::int64_t>(number) : static_cast<std::int64_t>(number);
    return at;
}

const char* skip_text(const char* at, bool quoted) noexcept {
    for (const char stop = quoted ? '"' : ','; *at != stop && !line_end(*at); ++at)
        if (*at < ' ' || *at > '~' || *at == '"') return nullptr;
    return at;
}

#if defined(__SSE2__)
constexpr std::ptrdiff_t view = 64; // characters looked at in one go
constexpr std::ptrdiff_t few = 8;   // digits loaded in one go
constexpr std::uint32_t whole_powers[] = {1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000};

// A bit for each of the next 64 characters: 1 if it isn't a digit.
std::uint64_t other_characters(const char* at) noexcept {
    const __m128i zeros = _mm_set1_epi8('0'), nines = _mm_set1_epi8(9);
    std::uint64_t digits = 0;
    for (int i = 0; i < 4; ++i) {
        const __m128i text = _mm_loadu_si128(reinterpret_cast<const __m128i*>(at + 16 * i));
        const __m128i up_to_nine = _mm_cmpeq_epi8(_mm_max_epu8(_mm_xor_si128(text, zeros), nines), nines);
        digits |= std::uint64_t{static_cast<unsigned>(_mm_movemask_epi8(up_to_nine))} << 16 * i;
    }
    return ~digits;
}

// The number in one to eight digits.
std::uint64_t few_digits(const char* at, std::ptrdiff_t count) noexcept {
    std::uint64_t text;
    std::memcpy(&text, at, sizeof text);
    return add_up(text << 8 * (few - count)); // zeros come in front
}

// A cell of `whole` digits with a point and `decimals` more behind them, or without both.
// False: more digits than this way takes.
bool plain_number(const char* at, std::ptrdiff_t whole, std::ptrdiff_t decimals, double& value) noexcept {
    if (whole < 1 || whole > few || decimals > few) return false;
    std::uint64_t number = few_digits(at, whole);
    if (decimals) number = number * whole_powers[decimals] + few_digits(at + whole + 1, decimals);
    if (number > largest_exact) return false;
    value = static_cast<double>(static_cast<std::int64_t>(number)) / powers_of_ten[decimals];
    return true;
}

bool plain_time(const char* at, std::ptrdiff_t count, std::int64_t& value) noexcept {
    if (count < 1 || count > 2 * few) return false;
    const auto more = count - few;
    value = static_cast<std::int64_t>(more <= 0 ? few_digits(at, count)
                                                : few_digits(at, more) * 100000000u + few_digits(at + more, few));
    return true;
}
#endif

// Behind the line end at `at`: a line feed, a carriage return, or both.
const char* next_line(const char* at, const char* end) noexcept {
    const bool both = *at++ == '\r' && at != end && *at == '\n';
    return at + both;
}

enum class Cell : unsigned char { Text, Number, Time, Close };
struct Place { Cell cell = Cell::Text; unsigned char number = 0; };

struct Row {
    double numbers[5]; // open, high, low, close, volume
    std::int64_t time, close;
};

class Rows {
    static constexpr int most_places = 64;
    Place places_[most_places];
    int count_ = 0; // the places up to the last column that is wanted

    // The quick way through the cells from place `i` on: digits, maybe a point among them, no sign, no
    // quotes. All their ends are found at once. Returns the start of the first cell that isn't like that
    // and leaves its place in `i`; behind the last column that is wanted, the line end or the next cell.
    const char* plain_cells(const char* at, const char* end, Row& row, int& i) const noexcept {
#if defined(__SSE2__)
        std::uint64_t others = 0;
        std::ptrdiff_t begin = 0;
        for (; i < count_; ++i) {
            // A cell has two of these characters at most, a point and its end. With fewer in sight look again from here.
            if (!(others & (others - 1))) {
                at += begin;
                begin = 0;
                if (end - at < view + few) return at;
                others = other_characters(at);
                if (!(others & (others - 1))) return at;
            }
            auto stop = static_cast<std::ptrdiff_t>(__builtin_ctzll(others));
            others &= others - 1;
            const auto whole = stop - begin;
            const bool point = at[stop] == '.';
            if (point) {
                stop = __builtin_ctzll(others);
                others &= others - 1;
            }
            const bool comma = at[stop] == ',';
            if (!comma && !(line_end(at[stop]) && i + 1 == count_)) return at + begin;
            const Place place = places_[i];
            const char* const cell = at + begin;
            if (place.cell == Cell::Number) {
                const auto decimals = point ? stop - begin - whole - 1 : 0;
                if (!plain_number(cell, whole, decimals, row.numbers[place.number])) return cell;
            } else if (place.cell == Cell::Text || point
                       || !plain_time(cell, whole, place.cell == Cell::Time ? row.time : row.close)) {
                return cell;
            }
            begin = stop + comma;
        }
        return at + begin;
#else
        (void)end; (void)row; (void)i;
        return at;
#endif
    }
public:
    bool set(const std::int32_t* column) noexcept {
        for (int name = 0; name < PF_BAR_CSV_COLUMNS; ++name) {
            const auto at = column[name];
            if (at < 0 && (name == PF_BAR_CSV_VOLUME || name == PF_BAR_CSV_TIME_CLOSE)) continue;
            if (at < 0 || at >= most_places) return false;
            places_[at].cell = name == PF_BAR_CSV_TIMESTAMP ? Cell::Time :
                               name == PF_BAR_CSV_TIME_CLOSE ? Cell::Close : Cell::Number;
            places_[at].number = static_cast<unsigned char>(name);
            count_ = std::max(count_, at + 1);
        }
        return true;
    }
    // The line end behind the row at `at`, or null if the row isn't known.
    const char* read(const char* at, const char* end, Row& row) const noexcept {
        int i = 0;
        for (at = plain_cells(at, end, row, i);; ++i, ++at) {
            const Place place = i < count_ ? places_[i] : Place{};
            const bool quoted = *at == '"';
            if (quoted) ++at;
            switch (place.cell) {
            case Cell::Number: at = read_number(at, end, row.numbers[place.number]); break;
            case Cell::Time: at = read_time(at, end, row.time); break;
            case Cell::Close: at = read_time(at, end, row.close); break;
            case Cell::Text: at = skip_text(at, quoted); break;
            }
            if (!at || (quoted && *at++ != '"')) return nullptr;
            if (*at != ',') return line_end(*at) && i + 1 >= count_ ? at : nullptr;
        }
    }
};

// Reads the lines from `at` to `end`, which stands behind a line end. Leaves `at` in front of
// the first row that it doesn't read.
int read_lines(const Rows& rows, const char*& at, const char* end, pf_bar_csv_v1& piece) noexcept {
    auto count = piece.rows, lines = piece.lines;
    auto first = piece.first_time, last = piece.last_time;
    int result = PF_BAR_CSV_READ;
    Row row;
    row.numbers[PF_BAR_CSV_VOLUME] = std::numeric_limits<double>::quiet_NaN();
    row.close = 0;
    for (; at != end; ++lines) {
        const char* stop = at;
        if (!line_end(*at)) {
            if (count == piece.room) {
                result = PF_BAR_CSV_NO_ROOM;
                break;
            }
            stop = rows.read(at, end, row);
            if (!stop) {
                result = PF_BAR_CSV_UNKNOWN_ROW;
                break;
            }
            piece.bars[count] = {row.numbers[0], row.numbers[1], row.numbers[2], row.numbers[3], row.numbers[4], row.time};
            if (piece.time_close) piece.time_close[count] = row.close;
            first = count ? std::min(first, row.time) : row.time;
            last = count ? std::max(last, row.time) : row.time;
            ++count;
        }
        at = next_line(stop, end);
    }
    piece.rows = count;
    piece.lines = lines;
    piece.first_time = first;
    piece.last_time = last;
    return result;
}

} // namespace

int read_bar_csv(pf_bar_csv_v1& piece) noexcept {
    piece.rows = piece.lines = piece.text_used = 0;
    piece.first_time = piece.last_time = 0;
    const char* const text = piece.text;
    const auto size = piece.text_size;
    if ((size && !text) || (piece.room && !piece.bars)
        || (piece.room && !piece.time_close && piece.column[PF_BAR_CSV_TIME_CLOSE] >= 0))
        return PF_BAR_CSV_INVALID;
    if (!size) return PF_BAR_CSV_READ;
    Rows rows;
    if (!rows.set(piece.column)) return PF_BAR_CSV_UNKNOWN_ROW;

    // Whole rows only. Behind a carriage return at the very end a line feed may still come.
    auto whole = size - (!piece.text_ends && text[size - 1] == '\r');
    while (whole && !line_end(text[whole - 1])) --whole;
    const char* at = text;
    const int result = read_lines(rows, at, text + whole, piece);
    piece.text_used = static_cast<std::uint64_t>(at - text);
    if (result != PF_BAR_CSV_READ || !piece.text_ends || whole == size) return result;

    // The last row of a file that has no line end behind it gets one here.
    char last[4096];
    const auto rest = size - whole;
    if (rest >= sizeof last) return PF_BAR_CSV_UNKNOWN_ROW;
    std::memcpy(last, at, rest);
    last[rest] = '\n';
    at = last;
    const int ending = read_lines(rows, at, last + rest + 1, piece);
    if (ending == PF_BAR_CSV_READ) piece.text_used = size;
    return ending;
}

} // namespace pineforge
