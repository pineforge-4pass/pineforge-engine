// A call that asks for exactly the order that stands there keeps that order's
// place in the queue, also when the order is from an earlier bar. Every other
// call of the same id goes to the back.

#include "entry_amount_fixture.hpp"

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace entry_amount;

enum class Calls { Stops, Closes, Turn, Markets, MarketsNewSize, Orders, OrdersNewSize,
                   LaterOrders, LaterEntry, LaterNewSize, LaterOtherCall };

struct Want {
    const char* id;
    double closed, opened;  // opened is positive on the first side
};

struct Row {
    const char* name;
    Calls calls;
    int cap;
    std::vector<std::pair<const char*, double>> lots;  // held on the first side
    std::vector<Want> fills;
    // A corrected entry plays the change of its size, a smaller order as a
    // sell on either side. So the same calls from a long can fill differently.
    std::vector<Want> from_long{};
};

class Book final : public Host {
public:
    Book(const Row& row, double side)
        : Host(Amount::Fixed, false, row.cap, 100), row_(row), side_(side) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        last_bar = pine_bar_index();
        const auto next = static_cast<std::size_t>(last_bar);
        if (next < row_.lots.size()) entry(row_.lots[next].first, 1, row_.lots[next].second);
        if (last_bar < 4) return;
        if (last_bar > 4) return call_again();
        position = live_position_size();
        const double near = bar.close - side_, far = bar.close - 2 * side_;
        switch (row_.calls) {
        case Calls::Stops:
            entry("A", -1, 1, far);
            entry("C", 1, 2);
            entry("C", 1, 1, missing, near);
            entry("B", 1, 2, missing, near);
            entry("C", 1, 1, missing, near);
            break;
        case Calls::Closes:
            strategy_close("C", "", missing, missing, false, 11);
            strategy_close("A", "", 7, missing, false, 12);
            strategy_close("C", "", missing, missing, false, 11);
            break;
        case Calls::Turn:
            entry("F", -1, 1);
            entry("F", -1, 1);
            entry("L", -1, 1);
            entry("F", -1, 1);
            break;
        case Calls::Markets:
        case Calls::MarketsNewSize:
            entry("A", 1, 1);
            entry("D", 1, 1);
            entry("A", 1, row_.calls == Calls::Markets ? 1 : 2);
            break;
        case Calls::Orders:
        case Calls::OrdersNewSize:
            strategy_order("X", side_ > 0, 1);
            strategy_order("Y", side_ > 0, 1);
            strategy_order("X", side_ > 0, row_.calls == Calls::Orders ? 1 : 2);
            break;
        case Calls::LaterOrders:
            order("B", 2, missing, below());
            order("A", 2, missing, below());
            break;
        case Calls::LaterEntry:
            entry("B", -1, 1, above());
            order("A", 3, above(), missing);
            break;
        case Calls::LaterNewSize:
            order("A", 1, above(), missing);
            order("B", 2, above(), missing);
            break;
        case Calls::LaterOtherCall:
            entry("A", -1, 3, above());
            entry("B", -1, 3, above());
            break;
        }
    }

    bool later() const { return row_.calls >= Calls::LaterOrders; }
    // The price reaches the level of the Later rows on the last bar.
    Bar last(int index) const {
        const double end = (row_.calls == Calls::LaterOrders ? below() - side_ : above() + side_);
        return {100, std::max(100.0, end), std::min(100.0, end), end, 1000, flat(index, 100).timestamp};
    }

    double position = 0;

private:
    double below() const { return 100 - side_; }
    double above() const { return 100 + side_; }
    void call_again() {
        switch (row_.calls) {
        case Calls::LaterOrders: order("B", 2, missing, below()); break;
        case Calls::LaterEntry: entry("B", -1, 1, above()); break;
        case Calls::LaterNewSize: order("A", 3, above(), missing); break;
        case Calls::LaterOtherCall: order("A", 3, above(), missing); break;
        default: break;
        }
    }
    void order(const char* id, double units, double limit, double stop) {
        strategy_order(id, side_ < 0, units, limit, stop);
    }
    void entry(const char* id, double turn, double units, double limit = missing,
               double stop = missing) {
        strategy_entry(id, side_ * turn > 0, limit, stop, units);
    }
    const Row& row_;
    const double side_;
};

const Row rows[] = {
    // Recorded on TradingView with scripts that make exactly these calls,
    // starting short. Starting long is the mirror image, derived, except for
    // the turn: that one is recorded from a long too, with the names F and L
    // the other way round. The second call makes the order one unit smaller,
    // a sell. From a short it closes the first call's lot, from a long it
    // opens a second one and L finds no free slot.
    {"stops", Calls::Stops, 2, {}, {{"C", 0, 1}, {"B", 0, 2}, {"A", 1, 0}}},
    {"closes of one script line", Calls::Closes, 3, {{"C", 2}, {"B", 9}, {"A", 1}},
     {{"__close__C", 2, 0}, {"__close__A", 1, 0}}},
    {"market entries of a turn", Calls::Turn, 1, {{"S", 1}}, {{"F", 1, 0}, {"L", 0, -1}},
     {{"F", 1, 0}}},
    // Recorded on TradingView from one side each; the other side is derived.
    // The second call comes on every later bar until the price is reached.
    {"orders, again on later bars", Calls::LaterOrders, 2, {{"H", 3}}, {{"B", 2, 0}, {"A", 1, -1}}},
    {"an entry, again on later bars", Calls::LaterEntry, 2, {{"H", 3}}, {{"B", 3, -1}, {"A", 0, -3}}},
    {"on later bars with a new size", Calls::LaterNewSize, 2, {{"H", 3}}, {{"B", 2, 0}, {"A", 1, -2}}},
    {"on later bars as a plain order", Calls::LaterOtherCall, 2, {{"H", 4}}, {{"B", 4, -3}, {"A", 0, -3}}},
    // Derived from the same rule, not measured.
    {"market entries", Calls::Markets, 2, {}, {{"A", 0, 1}, {"D", 0, 1}}},
    {"market entries, new size", Calls::MarketsNewSize, 2, {}, {{"D", 0, 1}, {"A", 0, 2}}},
    {"plain orders", Calls::Orders, 2, {}, {{"X", 0, 1}, {"Y", 0, 1}}},
    {"plain orders, new size", Calls::OrdersNewSize, 2, {}, {{"Y", 0, 1}, {"X", 0, 2}}},
};

std::string line(const std::string& id, double closed, double opened) {
    return id + " closed " + std::to_string(closed) + " opened " + std::to_string(opened + 0.0) + "; ";
}

bool check(const Row& row, double side) {
    Book book(row, side);
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) bars.push_back(flat(i, 100));
    if (book.later()) {
        bars.push_back(flat(6, 100));
        bars.push_back(book.last(7));
    }
    const bool done = book.completed(bars);
    double held = 0;
    for (const auto& lot : row.lots) held += side * lot.second;
    std::string got, want;
    for (const auto& fill : book.fills)
        if (fill.bar >= 5) got += line(fill.id, fill.closed, side * fill.opened);
    const auto& fills = side > 0 && !row.from_long.empty() ? row.from_long : row.fills;
    for (const auto& fill : fills) want += line(fill.id, fill.closed, fill.opened);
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
        for (double side : {-1.0, 1.0}) ok &= check(row, side);
    return ok ? 0 : 1;
}
