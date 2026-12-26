#include "../runner/usual_rows.hpp"
#include "../src/odd_rows.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

// pineforge-run asks two questions about all rows of a piece of a price file together: how many commas its text has,
// and whether every row is a usual one. It looks at single rows only behind a no. So a row that OddRows::look() would
// count has to give a no, wherever in the piece it stands, and usual rows a yes. Newer processors take many characters
// and several prices in one step. With these steps and without them the answers are the same.

namespace {
using namespace pineforge;

struct Way {
    const char* name;
    std::uint64_t (*commas)(std::string_view);
    bool (*usual)(const pf_bar_t*, std::size_t);
};
std::vector<Way> ways() {
    std::vector<Way> all{{"one after the other", batch::commas_plain, batch::usual_prices_plain},
                         {"as the program asks", batch::commas, batch::usual_prices}};
#ifdef PINEFORGE_WIDE_STEPS
    if (batch::wide_steps()) all.push_back({"with wide steps", batch::commas_wide, batch::usual_prices_wide});
#endif
    return all;
}

bool counts(const Way& way) {
    std::string mixed(70'000, '1');
    for (std::size_t i = 0; i < mixed.size(); ++i)
        if ((i * i + i / 7) % 5 == 0) mixed[i] = ',';
    const std::string alone(70'000, ',');  // more than a byte counts at each place
    const auto right = [&](std::string_view text, const char* name) {
        const auto got = way.commas(text), expected = static_cast<std::uint64_t>(
            std::count(text.begin(), text.end(), ','));
        if (got != expected)
            std::cerr << "FAIL " << way.name << ": " << text.size() << " characters, " << name << ": expected "
                      << expected << " commas, got " << got << '\n';
        return got == expected;
    };
    bool ok = right(mixed, "mixed") && right(alone, "commas alone");
    for (std::size_t from = 0; from < 34 && ok; ++from)
        for (std::size_t size = 0; size < 600 && ok; ++size)
            ok = right(std::string_view(mixed).substr(from, size), "mixed");
    for (const std::size_t whole : {8'064, 16'128, 32'640})
        for (std::size_t size = whole - 130; size < whole + 130 && ok; ++size)
            ok = right(std::string_view(alone).substr(0, size), "commas alone");
    return ok;
}

constexpr double endless = std::numeric_limits<double>::infinity(), none = std::numeric_limits<double>::quiet_NaN(),
                 tiny = std::numeric_limits<double>::denorm_min();
struct Prices {
    double open, high, low, close;
};
const std::vector<Prices> usual{{5, 8, 3, 6}, {3, 8, 3, 8}, {8, 8, 3, 3}, {5, 5, 5, 5}, {5, endless, 3, 6},
                                {tiny, tiny, tiny, tiny}};
const std::vector<Prices> odd{{5, 8, 0, 6}, {5, 8, -0.0, 6}, {0, 8, 0, 6}, {5, 8, 0, 0}, {0, 0, 0, 0},
                              {-5, -3, -8, -6}, {5, 8, -3, 6}, {2, 8, 3, 6}, {5, 8, 3, 2}, {9, 8, 3, 6},
                              {5, 8, 3, 9}, {5, 3, 8, 6}, {5, 8, 3, endless}};
// OddRows::look() says nothing of these. The program asks it for each row then.
const std::vector<Prices> no_numbers{{none, 8, 3, 6}, {5, none, 3, 6}, {5, 8, none, 6}, {5, 8, 3, none},
                                     {none, none, none, none}};

bool looks_odd(const pf_bar_t& bar) {
    OddRows rows;
    rows.look(bar, [] { return 1; });
    return rows.zero.count || rows.crossed.count || rows.outside.count || rows.below_zero;
}

bool judges(const Way& way) {
    const auto bar = [](const Prices& row) { return pf_bar_t{row.open, row.high, row.low, row.close, 1, 0}; };
    bool ok = true;
    const auto asks = [&](const std::vector<Prices>& rows, bool yes, bool stands_out) {
        for (const Prices& row : rows)
            for (std::size_t count = 1; count < 10; ++count)
                for (std::size_t place = 0; place <= count; ++place) {
                    // The last place is the one behind them, and nobody asks for that row.
                    std::vector<pf_bar_t> bars(count + 1, bar(usual.front()));
                    bars[place] = bar(row);
                    if (looks_odd(bars[place]) != stands_out) {
                        std::cerr << "NOT COMPARED: OddRows sees another row in " << row.open << ' ' << row.high << ' '
                                  << row.low << ' ' << row.close << '\n';
                        return false;
                    }
                    const bool expected = yes || place == count;
                    if (way.usual(bars.data(), count) == expected) continue;
                    std::cerr << "FAIL " << way.name << ": " << count << " rows, open " << row.open << ", high "
                              << row.high << ", low " << row.low << " and close " << row.close << " in row " << place + 1
                              << ": expected " << (expected ? "yes" : "no") << '\n';
                    return false;
                }
        return true;
    };
    ok = asks(usual, true, false) && ok;
    ok = asks(odd, false, true) && ok;
    ok = asks(no_numbers, false, false) && ok;
    if (!way.usual(nullptr, 0)) {
        std::cerr << "FAIL " << way.name << ": no rows: expected yes\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Way& way : ways()) {
        ok = counts(way) && ok;
        ok = judges(way) && ok;
    }
    return ok ? 0 : 1;
}
