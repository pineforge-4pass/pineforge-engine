// Under close_entries_rule "ANY" one close takes its quantity, or its
// percentage, out of every lot of its id that is held at the call, and no
// more than a lot has. It leaves the lots of other ids alone.
//
// A close of a part also takes units of lots that open later. That isn't
// tested here.

#include "entry_amount_fixture.hpp"

#include <cstddef>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace entry_amount;

struct Lot {
    const char* id;
    double units;
    double by_close;  // the units that leave under the close's name
};

enum class Beside { Nothing, Order, Entry, CloseAgain };

struct Row {
    const char* name;
    double units, percent;  // of the close of A
    Beside beside;          // an order against the position, or the same close again without a quantity
    bool close_first;
    std::vector<Lot> held;  // oldest first, each from a bar of its own
    double after;           // positive on the side held before
    double order = 1;       // the units of the plain order
};

class Book final : public Host {
public:
    Book(const Row& row, double side, bool at_close)
        : Host(Amount::Fixed, at_close, 9, 100), row_(row), side_(side) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = config.slippage = 0;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.5);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        const auto at = static_cast<std::size_t>(last_bar);
        if (at < row_.held.size())
            strategy_entry(row_.held[at].id, side_ > 0, missing, missing, row_.held[at].units);
        if (last_bar == 6) {
            before = live_position_size();
            if (row_.close_first) close(row_.units, row_.percent);
            if (row_.beside == Beside::Order) strategy_order("order", side_ < 0, row_.order);
            if (row_.beside == Beside::Entry)
                strategy_entry("entry", side_ < 0, missing, missing, 1);
            if (row_.beside == Beside::CloseAgain) close(missing, missing);
            if (!row_.close_first) close(row_.units, row_.percent);
        }
        after = live_position_size();
    }

    // The units of each lot that left under the close's name.
    std::vector<double> by_close(int first_entry_bar) const {
        std::vector<double> units(row_.held.size(), 0.0);
        for (int i = 0; i < trade_count(); ++i) {
            const auto& trade = get_trade(i);
            const auto lot = static_cast<std::size_t>(trade.entry_bar_index - first_entry_bar);
            if (trade.exit_comment == "close" && lot < units.size()) units[lot] += trade.qty;
        }
        return units;
    }

    double before = 0, after = 0;

private:
    void close(double units, double percent) {
        strategy_close("A", "close", units, percent, false, 11);
    }

    const Row& row_;
    const double side_;
};

const Row rows[] = {
    // TradingView: the trade lists of two programs that hold two lots of one
    // unit under one id, half of the time behind a lot of another id. One
    // fills at the next open and one on the close.
    {"two lots", 1, missing, Beside::Nothing, true, {{"A", 1, 1}, {"A", 1, 1}}, 0},
    {"two lots behind another one", 1, missing, Beside::Nothing, true,
     {{"B", 1, 0}, {"A", 1, 1}, {"A", 1, 1}}, 1},
    {"then an order", 1, missing, Beside::Order, true, {{"A", 1, 1}, {"A", 1, 1}}, -1},
    {"then an order, another lot held", 1, missing, Beside::Order, true,
     {{"B", 1, 0}, {"A", 1, 1}, {"A", 1, 1}}, 0},
    {"then an entry", 1, missing, Beside::Entry, true, {{"A", 1, 1}, {"A", 1, 1}}, -1},
    {"then an entry, another lot held", 1, missing, Beside::Entry, true,
     {{"B", 1, 0}, {"A", 1, 1}, {"A", 1, 1}}, -1},
    {"behind an entry", 1, missing, Beside::Entry, false, {{"A", 1, 0}, {"A", 1, 0}}, -1},
    // Recorded only with orders on the close.
    {"behind an order", 1, missing, Beside::Order, false, {{"A", 1, 0}, {"A", 1, 1}}, 0},
    {"behind an order, another lot held", 1, missing, Beside::Order, false,
     {{"B", 1, 0}, {"A", 1, 1}, {"A", 1, 1}}, 0},

    // TradingView, recorded 2026-12-13 with a script that makes the same calls
    // with the same sizes, on both sides, over a whole chart, at the next
    // open. On the close they are derived, not measured.
    {"a part of each lot", 2, missing, Beside::Nothing, true, {{"A", 4, 2}, {"A", 6, 2}}, 6},
    {"half of each lot", missing, 50, Beside::Nothing, true, {{"A", 4, 2}, {"A", 6, 3}}, 5},
    {"more than one lot has", 2, missing, Beside::Nothing, true, {{"A", 1, 1}, {"A", 6, 2}}, 4},
    {"a lot of another id between them", 2, missing, Beside::Nothing, true,
     {{"A", 4, 2}, {"B", 3, 0}, {"A", 6, 2}}, 9},
    {"more than the first lot has", 5, missing, Beside::Nothing, true, {{"A", 4, 4}, {"A", 6, 5}}, 1},
    {"more than every lot has", 12, missing, Beside::Nothing, true, {{"A", 4, 4}, {"A", 6, 6}}, 0},
    {"then an order that takes the first lot", 2, missing, Beside::Order, true,
     {{"A", 4, 0}, {"B", 3, 0}, {"A", 6, 2}}, 6, 5},
    {"half of each, then an order that takes the rest", missing, 50, Beside::Order, true,
     {{"A", 4, 0}, {"A", 6, 0}}, 5, 5},

    {"the same line then asks for all", 2, missing, Beside::CloseAgain, true,
     // Derived, not measured: rule 7 leaves 10 - 2 - 2 = 6 in the book; the repeated close takes 4 then 2.
     {{"A", 4, 4}, {"A", 6, 2}}, 4},
};

std::string text(const std::vector<double>& units) {
    std::ostringstream line;
    line << std::setprecision(17);
    for (std::size_t i = 0; i < units.size(); ++i) line << (i ? " " : "") << units[i];
    return line.str();
}

bool check(const Row& row, double side, bool at_close) {
    Book book(row, side, at_close);
    std::vector<Bar> bars;
    for (int i = 0; i < 10; ++i) bars.push_back(flat(i, 100));
    const bool done = book.completed(bars);
    double held = 0;
    std::vector<double> want;
    for (const auto& lot : row.held) {
        held += lot.units;
        want.push_back(lot.by_close);
    }
    const auto got = book.by_close(at_close ? 0 : 1);
    const bool compared = done && book.before == side * held;
    if (compared && got == want && book.after == side * row.after) return true;
    std::cerr << std::setprecision(17) << (compared ? "FAIL " : "NOT COMPARED ") << row.name
              << (side > 0 ? ", long" : ", short") << (at_close ? ", on the close" : ", next open")
              << ": held " << book.before << '/' << side * held << ", closed of each lot "
              << text(got) << " / " << text(want) << ", left " << book.after << '/'
              << side * row.after << ", error '" << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    int ran = 0, failed = 0;
    for (const auto& row : rows)
        for (const double side : {1.0, -1.0})
            for (const bool at_close : {false, true}) {
                ++ran;
                failed += !check(row, side, at_close);
            }
    std::cerr << "ran " << ran << " failed " << failed << " skipped 0\n";
    return failed ? 1 : 0;
}
