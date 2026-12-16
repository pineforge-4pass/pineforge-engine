// SPDX-License-Identifier: Apache-2.0
//
// The same checks as the money examples in order_words.hpp, on the program
// rows in tests/fixtures/order_words_examples/money_calculations.tsv and
// money_settlements.tsv (private fixtures). Each file is tab-separated: a
// header line, "source" followed by the table header, then one line per
// program, its source line range in order_words.hpp followed by the program
// row. A missing or malformed file fails the test.
//
// Build it once per player. Without PINEFORGE_ORDER_WORDS_EXAMPLES_PLAYER_LINK
// the rows play on the order machine of test_order_calculations.cpp; with it
// they play on the order link of test_order_link_margin.cpp.
#include "order_words.hpp"
#include "trade_print.hpp"

#include <cstddef>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifndef PINEFORGE_ORDER_WORDS_EXAMPLES_FIXTURE_DIR
#error "PINEFORGE_ORDER_WORDS_EXAMPLES_FIXTURE_DIR must name tests/fixtures/order_words_examples"
#endif

// Include every header of the player first, so that the renamed entry
// point reaches only the player's own file.
#ifdef PINEFORGE_ORDER_WORDS_EXAMPLES_PLAYER_LINK
#include "order_link_replay.hpp"
#include "recorded_compare.hpp"

#include <algorithm>
#include <array>
#include <optional>

#define main order_words_examples_player_main
#include "test_order_link_margin.cpp"
#undef main
#else
#include "../src/source/order_link_exit.hpp"
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <utility>

#define main order_words_examples_player_main
#include "test_order_calculations.cpp"
#undef main
#endif

namespace order_words_examples {
constexpr char kSource[] = "tests/order_words.hpp:";

struct Fixture {
    const char* file;
    const char* name;
    std::string header;
    std::size_t rows;
};

// Reads one fixture into a table text; on failure returns false with the
// reason in `error`.
bool load(const Fixture& fixture, std::string& text, std::string& error) {
    const auto path = std::string(PINEFORGE_ORDER_WORDS_EXAMPLES_FIXTURE_DIR) + "/" + fixture.file;
    std::ifstream in(path);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    if (in.bad() || !in.eof()) {
        error = path + ": expected a complete file, got a read error";
        return false;
    }
    const auto header = "source\t" + fixture.header;
    if (lines.empty() || lines[0] != header) {
        error = path + ":1: the header is not 'source' followed by the " + fixture.name + " header";
        return false;
    }
    const auto columns = order_words::split(header, '\t').size();
    const std::string source = kSource;
    text = fixture.header + "\n";
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const auto cells = order_words::split(lines[i], '\t');
        bool filled = cells.size() == columns;
        for (const auto& cell : cells) filled = filled && !cell.empty();
        if (!filled || cells[0].size() <= source.size() || cells[0].compare(0, source.size(), source) != 0) {
            error = path + ":" + std::to_string(i + 1) + ": a row needs " + std::to_string(columns) +
                    " nonempty fields, the first a line range in " + source;
            return false;
        }
        text += lines[i].substr(cells[0].size() + 1) + "\n";
    }
    if (lines.size() - 1 != fixture.rows) {
        error = path + ": expected " + std::to_string(fixture.rows) + " rows, read " +
                std::to_string(lines.size() - 1);
        return false;
    }
    return true;
}
} // namespace order_words_examples

int main() {
    using order_words_examples::Fixture;
    const std::string money = std::string(order_words::money_header) + order_words::money_columns;
    const Fixture fixtures[] = {
        {"money_calculations.tsv", "money calculations", money, 2},
        {"money_settlements.tsv", "money settlements", money + "\ttrades", 1},
    };
    std::string texts[2], error;
    for (std::size_t i = 0; i < 2; ++i) {
        if (!order_words_examples::load(fixtures[i], texts[i], error)) {
            std::cerr << "FAIL: private fixture: " << error << '\n';
            return 1;
        }
    }

    bool good = true;
    const auto output = trade_print::output();
#ifdef PINEFORGE_ORDER_WORDS_EXAMPLES_PLAYER_LINK
    for (std::size_t i = 0; i < 2; ++i) {
        std::istringstream input(texts[i]);
        if (!order_link_replay::table<Money>(input, fixtures[i].name, true, output)) good = false;
    }
    const bool outcomes = order_words::check_money_outcomes([](std::istream& input, const std::string& name) {
        return order_link_replay::table<Money>(input, name, true);
    }, false, texts[1]);
    const bool external = order_words::check_money_outcomes([](std::istream& input, const std::string& name) {
        return order_link_replay::table<Money>(input, name, false);
    }, true, texts[1]);
    good = good && outcomes && external;
#else
    for (std::size_t i = 0; i < 2; ++i) {
        std::istringstream input(texts[i]);
        if (!table(input, fixtures[i].name, output)) good = false;
    }
    const bool outcomes = order_words::check_money_outcomes([](std::istream& input, const std::string& name) {
        return table(input, name, nullptr);
    }, false, texts[1]);
    good = good && outcomes;
#endif
    return good ? 0 : 1;
}
