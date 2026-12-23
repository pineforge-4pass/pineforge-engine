// SPDX-License-Identifier: Apache-2.0
// Bars out of CSV text. A number becomes the double nearest to its text, bit for bit what strtod makes of
// it, whatever its spelling. In front of every other row the reader stops, and never in front of a usual one.
#include <pineforge/bar_csv.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Random = std::mt19937_64;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

std::uint64_t bits(double value) {
    std::uint64_t result;
    std::memcpy(&result, &value, sizeof result);
    return result;
}

struct Read {
    int result = 0;
    std::vector<pf_bar_t> bars;
    std::vector<std::int64_t> closes;
    pf_bar_csv_v1 piece{};
};

// The columns are open, high, low, close, volume, timestamp, time_close, in this order.
Read read(const std::string& text, bool ends = true, std::uint64_t room = 8) {
    Read out;
    out.bars.resize(room);
    out.closes.resize(room);
    auto& piece = out.piece;
    piece.struct_size = sizeof piece;
    piece.version = 1;
    piece.text = text.data();
    piece.text_size = text.size();
    piece.text_ends = ends;
    for (int i = 0; i < PF_BAR_CSV_COLUMNS; ++i) piece.column[i] = i;
    piece.bars = out.bars.data();
    piece.time_close = out.closes.data();
    piece.room = room;
    out.result = pf_bar_csv_read_v1(&piece);
    out.bars.resize(piece.rows);
    out.closes.resize(piece.rows);
    return out;
}

std::string digits(Random& random, std::uint64_t count) {
    std::string text;
    while (count--) text += static_cast<char>('0' + random() % 10);
    return text;
}

// A number in one of the spellings that a file can have.
std::string number(Random& random) {
    const char* const signs[] = {"", "", "", "-", "+"};
    const std::string sign = signs[random() % 5];
    switch (random() % 7) {
    case 0: return sign + digits(random, 1 + random() % 7) + '.' + digits(random, random() % 9);
    case 1: return sign + digits(random, random() % 3) + '.' + digits(random, 1 + random() % 30);
    case 2: return sign + digits(random, 1 + random() % 30);
    case 3: return sign + digits(random, 1 + random() % 20) + (random() % 2 ? "." + digits(random, random() % 20) : "")
                 + (random() % 2 ? "e" : "E") + signs[random() % 5] + digits(random, 1 + random() % 3);
    case 4: { // the shortest text of any double
        double value;
        const std::uint64_t any = random();
        std::memcpy(&value, &any, sizeof value);
        char text[32];
        return std::isfinite(value) ? std::string(text, std::to_chars(text, text + sizeof text, value).ptr) : "0";
    }
    case 5: { // halfway between two doubles
        const auto half = (std::uint64_t{1} << 53) + (random() >> 11 | 1);
        return sign + std::to_string(half) + (random() % 2 ? ".0" : "");
    }
    default: { // about as many digits as fit exactly, with the point anywhere
        auto text = std::to_string(random() >> (random() % 14 + 4));
        return sign + text.insert(random() % (text.size() + 1), ".");
    }
    }
}

std::string junk(Random& random) {
    const char some[] = "0123456789012345.+-eE_ \"naif";
    std::string text;
    for (auto count = random() % 9; count; --count) text += some[random() % (sizeof some - 1)];
    return text;
}

// The cell without its quotes. False: quotes in the wrong place.
bool unquote(std::string& cell) {
    if (!cell.empty() && cell.front() == '"') {
        if (cell.size() < 2 || cell.back() != '"') return false;
        cell = cell.substr(1, cell.size() - 2);
    }
    return cell.find('"') == cell.npos;
}

bool take_digits(const std::string& text, std::size_t& at) {
    const auto begin = at;
    while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
    return at != begin;
}

// What the header names as a number: decimal, in the range of a double, or "nan".
bool known_number(const std::string& text) {
    if (text.size() == 3 && (text[0] | 32) == 'n' && (text[1] | 32) == 'a' && (text[2] | 32) == 'n') return true;
    std::size_t at = !text.empty() && (text[0] == '-' || text[0] == '+');
    const auto begin = at;
    bool any = take_digits(text, at);
    if (at < text.size() && text[at] == '.') any = take_digits(text, ++at) || any;
    if (!any) return false;
    const bool zero = text.substr(begin, at - begin).find_first_of("123456789") == text.npos;
    if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
        ++at;
        at += at < text.size() && (text[at] == '-' || text[at] == '+');
        if (!take_digits(text, at)) return false;
    }
    if (at != text.size()) return false;
    const double value = std::strtod(text.c_str(), nullptr);
    return std::isfinite(value) && (zero || value != 0);
}

bool known_time(const std::string& text) {
    const std::size_t begin = !text.empty() && (text[0] == '-' || text[0] == '+');
    auto at = begin;
    return take_digits(text, at) && at == text.size() && at - begin <= 18;
}

// The reader looks at many characters at a time as long as there are enough of them. So every cell stands in
// a text that ends right behind its row, and in one that goes on; there it starts at any place of its row.
const std::string more = "\n1,2,3,4,5,6,7\n1,2,3,4,5,6,7\n1,2,3,4,5,6,7\n1,2,3,4,5,6,7\n1,2,3,4,5,6,7\n1,2,3,4,5,6,7\n";

std::string four_prices(Random& random) {
    std::string text;
    for (int i = 0; i < 4; ++i) text += digits(random, 1 + random() % 8) + '.' + digits(random, random() % 9) + ',';
    return text;
}

void one_number(const std::string& cell, Random& random) {
    std::string text = cell;
    const bool known = unquote(text) && known_number(text);
    const auto value = known ? bits(std::strtod(text.c_str(), nullptr)) : 0;
    const auto check = [&](const std::string& row, double pf_bar_t::*field) {
        const auto got = read(row);
        require(got.result == (known ? PF_BAR_CSV_READ : PF_BAR_CSV_UNKNOWN_ROW), "read or left: [" + cell + "] in " + row);
        require(!known || bits(got.bars.at(0).*field) == value, "other bits: [" + cell + "] in " + row);
    };
    check(cell + ",1,2,3,4,5,6", &pf_bar_t::open);
    check("1,2,3,4," + cell + ",5,6\n", &pf_bar_t::volume);
    check(cell + ",1,2,3,4,5,6" + more, &pf_bar_t::open);
    check(four_prices(random) + cell + ",5,6" + more, &pf_bar_t::volume);
}

void one_time(const std::string& cell, Random& random) {
    std::string text = cell;
    const bool known = unquote(text) && known_time(text);
    const std::int64_t time = known ? std::strtoll(text.c_str(), nullptr, 10) : 0;
    const auto check = [&](const std::string& front, const std::string& back, std::size_t rows_behind) {
        const auto rows = front + "5," + cell + ",7\n" + front + "5,6," + cell + back;
        const auto got = read(rows);
        require(got.result == (known ? PF_BAR_CSV_READ : PF_BAR_CSV_UNKNOWN_ROW)
                && got.bars.size() == (known ? 2 + rows_behind : 0), "time read or left: [" + cell + "] in " + rows);
        if (!known) return;
        require(got.bars[0].timestamp == time && got.closes[0] == 7 && got.bars[1].timestamp == 6 && got.closes[1] == time,
                "other time: [" + cell + "] in " + rows);
        require(got.piece.first_time == std::min<std::int64_t>(time, 6)
                && got.piece.last_time == std::max<std::int64_t>(time, 6), "other bounds: [" + cell + "]");
    };
    check("1,2,3,4,", "", 0);
    check(four_prices(random), more, 6);
}

void cells() {
    Random random(20261222);
    for (int i = 0; i < 250000; ++i) { // four texts each
        const auto text = number(random);
        one_number(random() % 8 ? text : '"' + text + '"', random);
        one_number(junk(random), random);
        one_time(junk(random), random);
        one_time(std::to_string(static_cast<std::int64_t>(random() >> random() % 64)), random);
    }
    for (const char* text : {"nan", "NaN", "NAN", "\"nan\"", "-nan", "+nan", "nan(1)", "inf", "-inf", "Infinity",
                             "", " ", " 1", "1 ", "\t1", "1_000", "+-1", "0x10", "1e400", "1e-400", "-0", "-0.0",
                             "4.9e-324", "2.2250738585072011e-308", "1.7976931348623157e308", "9007199254740992",
                             "9007199254740993", ".0000000000000000001", "0.0000000000000000001", "\xef\xbc\x91", "1\x01",
                             "12345678.12345678", "90071992.54740992", "90071992.54740993", "99999999.99999999", "5.", "0.00"})
        one_number(text, random);
}

// The same rows, however the text is cut and whatever ends a line.
void pieces() {
    const std::string plain = "1.5,2,1,2,10,1000,2000\n1.25,2,1,2,11,3000,4000\n\n"
                              "\"1.75\",2,1,2,\"12\",5000,\"6000\",a note,\"one, two\"\n1,2,1,2,13,7000,8000";
    const auto same = [](const Read& got, std::size_t from, const Read& all) {
        for (std::size_t i = 0; i < got.bars.size(); ++i)
            if (std::memcmp(&got.bars[i], &all.bars.at(from + i), sizeof(pf_bar_t))
                || got.closes[i] != all.closes.at(from + i)) return false;
        return true;
    };
    const auto expected = read(plain);
    require(expected.result == PF_BAR_CSV_READ && expected.bars.size() == 4 && expected.piece.lines == 5
            && expected.closes[2] == 6000 && expected.bars[2].open == 1.75, "the rows of the plain text");
    for (const std::string end : {"\n", "\r\n", "\r"}) {
        std::string text;
        for (const char c : plain) c == '\n' ? text += end : text += c;
        for (std::size_t cut = 0; cut <= text.size(); ++cut) {
            const auto first = read(text.substr(0, cut), false);
            const auto rest = read(text.substr(first.piece.text_used), true);
            const auto where = "cut at " + std::to_string(cut) + " with an end of " + std::to_string(end.size());
            require(first.result == PF_BAR_CSV_READ && rest.result == PF_BAR_CSV_READ, "left a row, " + where);
            require(first.bars.size() + rest.bars.size() == 4 && same(first, 0, expected)
                    && same(rest, first.bars.size(), expected), "other rows, " + where);
            require(first.piece.lines + rest.piece.lines == 5, "other lines, " + where);
        }
    }
    for (std::uint64_t room = 0; room < 4; ++room) {
        const auto first = read(plain, true, room);
        const auto rest = read(plain.substr(first.piece.text_used));
        require(first.result == PF_BAR_CSV_NO_ROOM && first.bars.size() == room && same(first, 0, expected)
                && same(rest, room, expected) && first.piece.lines + rest.piece.lines == 5,
                "a full array of " + std::to_string(room));
    }
}

// The rows in front of one that it doesn't know are read, and that one is where the text goes on.
void left_rows() {
    const std::string good = "1,2,3,4,5,6,7\n";
    for (const std::string odd : {"1,2,3,4,5,6\n", "x\n", " \n", "1,2,3,4,5,6,7,\"a\"\"b\"\n", "1,2,3,4,5,6,7,a\"b\n",
                                  "1,2,3,4,5,6,7,\"a\nb\"\n", "1,2,3,4,5,6,\"7\"x\n", "1,2,3,4,5,6,7,\xc3\xa9\n"}) {
        const auto got = read(good + "\n" + good + odd + good);
        require(got.result == PF_BAR_CSV_UNKNOWN_ROW && got.bars.size() == 2 && got.piece.lines == 3
                && got.piece.text_used == 2 * good.size() + 1, "in front of [" + odd + "]");
    }
}

// Without a volume it is NaN; without another column no row is known. An impossible question answers -1.
void columns() {
    const std::string text = "6,1,2,3,4\n";
    pf_bar_t bar{};
    pf_bar_csv_v1 piece{};
    piece.struct_size = sizeof piece;
    piece.version = 1;
    piece.text = text.data();
    piece.text_size = text.size();
    piece.bars = &bar;
    piece.room = 1;
    const std::int32_t places[] = {1, 2, 3, 4, -1, 0, -1};
    std::memcpy(piece.column, places, sizeof places);
    require(pf_bar_csv_read_v1(&piece) == PF_BAR_CSV_READ && piece.rows == 1 && bar.open == 1 && bar.timestamp == 6
            && bits(bar.volume) == bits(std::numeric_limits<double>::quiet_NaN()), "no volume");
    piece.column[PF_BAR_CSV_LOW] = -1;
    require(pf_bar_csv_read_v1(&piece) == PF_BAR_CSV_UNKNOWN_ROW && !piece.rows && !piece.text_used, "no low price");
    piece.column[PF_BAR_CSV_LOW] = 3;
    piece.column[PF_BAR_CSV_TIME_CLOSE] = 0;
    require(pf_bar_csv_read_v1(&piece) == PF_BAR_CSV_INVALID, "no place for the close times");
    piece.version = 2;
    require(pf_bar_csv_read_v1(&piece) == PF_BAR_CSV_INVALID && pf_bar_csv_read_v1(nullptr) == PF_BAR_CSV_INVALID,
            "another version");
}
} // namespace

int main() {
    try {
        cells();
        pieces();
        left_rows();
        columns();
    } catch (const std::exception& error) {
        std::cerr << "test_bar_csv: " << error.what() << '\n';
        return 1;
    }
    std::cout << "test_bar_csv: every number has the bits of its text\n";
    return 0;
}
