// A close of an id takes no more units than that id's open lots hold, also
// when the script names a larger number. It never reaches another id's units.

#include "entry_amount_fixture.hpp"

#include <cstddef>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace entry_amount;

struct Want {
    const char* id;
    double closed, opened;  // opened is positive on the first side
};

struct Row {
    const char* name;
    std::vector<std::pair<const char*, double>> lots;  // held on the first side
    const char* id;
    double units;   // the close asks for these
    double turn;    // an entry against the position right after it; 0 = none
    std::vector<Want> fills;
};

class Book final : public Host {
public:
    Book(const Row& row, double side)
        : Host(Amount::Fixed, false, 3, 100), row_(row), side_(side) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        const auto next = static_cast<std::size_t>(last_bar);
        if (next < row_.lots.size())
            strategy_entry(row_.lots[next].first, side_ > 0, missing, missing, row_.lots[next].second);
        if (last_bar != 4) return;
        position = live_position_size();
        strategy_close(row_.id, "", row_.units, missing, false, 11);
        if (row_.turn > 0) strategy_entry("T", side_ < 0, missing, missing, row_.turn);
    }

    double position = 0;

private:
    const Row& row_;
    const double side_;
};

const Row rows[] = {
    // Recorded on TradingView with scripts that make exactly these calls, the
    // first starting long, the second short. The other sides are derived.
    {"then a turn", {{"C", 2}, {"B", 1}}, "B", 2, 3, {{"__close__B", 1, 0}, {"T", 2, -3}}},
    {"the newest of two, then a turn", {{"B", 2}, {"C", 1}}, "C", 2, 3,
     {{"__close__C", 1, 0}, {"T", 2, -3}}},
    // Derived from the same rule, not measured.
    {"alone", {{"C", 2}, {"B", 9}, {"A", 1}}, "A", 7, 0, {{"__close__A", 1, 0}}},
    {"no more than it holds", {{"C", 2}, {"B", 9}}, "B", 7, 0, {{"__close__B", 7, 0}}},
};

std::string line(const std::string& id, double closed, double opened) {
    return id + " closed " + std::to_string(closed) + " opened " + std::to_string(opened + 0.0) + "; ";
}

bool check(const Row& row, double side) {
    Book book(row, side);
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100),
                                      flat(4, 100), flat(5, 100)});
    double held = 0;
    for (const auto& lot : row.lots) held += side * lot.second;
    // A close and a turn act on one side, so the close fills first.
    std::string got, want;
    for (const auto& fill : book.fills)
        if (fill.bar == 5) got += line(fill.id, fill.closed, side * fill.opened);
    for (const auto& fill : row.fills) want += line(fill.id, fill.closed, fill.opened);
    const bool compared = done && book.position == held;
    if (compared && got == want) return true;
    std::cerr << (compared ? "FAIL " : "NOT COMPARED ") << row.name
              << (side > 0 ? ", long" : ", short") << ": held " << book.position << '/' << held
              << ", fills " << got << "expected " << want << "error '" << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (double side : {1.0, -1.0}) ok &= check(row, side);
    return ok ? 0 : 1;
}
