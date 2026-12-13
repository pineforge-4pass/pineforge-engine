// Under close_entries_rule "ANY" a close of an id takes the lots of that id
// and ends with the last one, also when another lot stays held. An entry of
// the same id called with it fills first when it buys, so a close of a long
// takes the new lot too. For shorts the close is the buy: it fills first and
// the new lot stays. Lots of the id that open later stay whole.
//
// A close of a part also takes units of lots that open later. That isn't
// tested here.

#include "entry_amount_fixture.hpp"

#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace entry_amount;

struct Row {
    const char* name;
    double units;       // of the close, missing for all
    bool lot_held;      // L, 4 units, beside M, 3 units
    bool immediately;
    double order;       // a plain order against the position, called after the close
    bool again;         // L is entered again, 6 units, in the same calculation
    double closed_long, closed_short;  // in the whole run
    bool then_immediately = false;     // L is closed once more, immediately
};

class Book final : public Host {
public:
    Book(const Row& row, double side) : Host(Amount::Fixed, false, 9, 100), row_(row), side_(side) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = config.slippage = 0;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 && row_.lot_held) enter("L", 4);
        if (last_bar == 1) enter("M", 3);
        if (last_bar == 4) {
            before = live_position_size();
            strategy_close("L", "close", row_.units, missing, row_.immediately, 11);
            if (row_.order > 0) strategy_order("order", side_ < 0, row_.order);
            if (row_.again) enter("L", 6);
            if (row_.then_immediately)
                strategy_close("L", "now", missing, missing, true, 12);
        }
        if (last_bar == 6 && !row_.again) enter("L", 6);
        if (last_bar == 8) enter("L", 5);
        after = live_position_size();
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        closed += e.closed_units;
        if (e.closed_units > 0) last_close = e.interval_index();
    }

    double before = 0, after = 0, closed = 0;
    int last_close = -1;

private:
    void enter(const char* id, double units) {
        strategy_entry(id, side_ > 0, missing, missing, units);
    }

    const Row& row_;
    const double side_;
};

// TradingView, recorded 2026-12-13 with a script that makes the same calls
// with the same sizes, on both sides, over a whole chart.
const Row rows[] = {
    {"all of the lot", missing, true, false, 0, false, 4, 4},
    {"all of the lot by its units", 4, true, false, 0, false, 4, 4},
    {"all of the lot, immediately", missing, true, true, 0, false, 4, 4},
    {"no lot of the id is held", missing, false, false, 0, false, 0, 0},
    {"an entry of the same id in the same calculation", missing, true, false, 0, true, 10, 4},

    // Derived, not measured: the order behind the close takes units of the
    // lot, and the close takes the rest of it.
    {"an order takes a part of the lot", 3, true, false, 2, false, 4, 4},
    // The rule is recorded on TradingView.
    // expectation corrected: 4 -> 9. The next call wakes the older close
    // with three units left in the book. It takes three of four, so it
    // still covers the six that open later. The newer close gets nothing.
    {"a second close wakes the first", missing, true, false, 0, false, 9, 9, true},
};

bool check(const Row& row, double side) {
    Book book(row, side);
    std::vector<Bar> bars;
    for (int i = 0; i < 12; ++i) bars.push_back(flat(i, 100));
    const bool done = book.completed(bars);
    const double held = (row.lot_held ? 4 : 0) + 3;
    const double closed = side > 0 ? row.closed_long : row.closed_short;
    const double left = held + 6 + 5 - closed;
    const bool compared = done && book.before == side * held;
    const bool timing = row.then_immediately
        ? book.last_close == 7 && book.trade_count() == 2
            && book.get_trade(0).exit_bar_index == 5 && book.get_trade(0).qty == 3
            && book.get_trade(1).entry_bar_index == 7 && book.get_trade(1).qty == 6
            && book.get_trade(0).exit_comment == "close" && book.get_trade(1).exit_comment == "close"
        : book.last_close <= 5;
    if (compared && book.closed == closed && book.after == side * left && timing)
        return true;
    std::cerr << (compared ? "FAIL " : "NOT COMPARED ") << row.name
              << (side > 0 ? ", long" : ", short") << ": held " << book.before << '/' << side * held
              << ", closed " << book.closed << '/' << closed << ", left " << book.after << '/'
              << side * left << ", last close in bar " << book.last_close << ", error '"
              << book.last_error() << "'\n";
    return false;
}

enum class Calls { CloseFirst, EntryFirst, CloseAlone };

struct OnClose {
    const char* name;
    int m_bar;  // L opens on bar 1; -1 means no M
    Calls calls;
};

// Recorded on TradingView on 2026-12-13 with orders that fill on the close
const OnClose on_close[] = {
    {"L alone, close first", -1, Calls::CloseFirst},
    {"L alone, entry first", -1, Calls::EntryFirst},
    {"M younger, close first", 2, Calls::CloseFirst},
    {"M younger, entry first", 2, Calls::EntryFirst},
    {"M older, close first", 0, Calls::CloseFirst},
    {"close alone", -1, Calls::CloseAlone},
    // Derived, not measured: the calls reversed beside the older lot
    {"M older, entry first", 0, Calls::EntryFirst},
};

class ClosingBook final : public Host {
public:
    ClosingBook(const OnClose& row, double side)
        : Host(Amount::Fixed, true, 9, 0), row_(row), side_(side) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = config.slippage = 0;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == row_.m_bar) enter("M", 3);
        if (last_bar == 1) enter("L", 4);
        if (last_bar == 4) {
            before = live_position_size();
            if (row_.calls == Calls::EntryFirst) enter("L", 6);
            strategy_close("L", "close", missing, missing, false, 11);
            if (row_.calls == Calls::CloseFirst) enter("L", 6);
        }
        if (last_bar == 5) after = live_position_size();
        if (last_bar == 7) enter("L", 5);
        if (last_bar == 8) later = live_position_size();
    }

    double before = 0, after = 0, later = 0;

private:
    void enter(const char* id, double units) {
        strategy_entry(id, side_ > 0, missing, missing, units);
    }

    const OnClose& row_;
    const double side_;
};

bool check(const OnClose& row, double side) {
    ClosingBook book(row, side);
    std::vector<Bar> bars;
    for (int i = 0; i < 10; ++i) bars.push_back(flat(i, 100));
    const bool done = book.completed(bars);
    const double other = row.m_bar < 0 ? 0 : 3;
    const bool again = row.calls != Calls::CloseAlone;
    const bool takes_new = again && side > 0;
    const double held = side * (other + 4);
    const double left = side * (other + (again && side < 0 ? 6 : 0));
    const bool compared = done && book.before == held;

    std::size_t next = 0;
    const auto fill = [&](int bar, const char* id, double opened, double closed) {
        if (next == book.fills.size()) return false;
        const auto& f = book.fills[next++];
        return f.bar == bar && f.at_close(ClosePoint::AfterCalculation) && f.id == id
            && f.opened == side * opened && f.closed == closed;
    };
    const bool in_order = (row.m_bar != 0 || fill(0, "M", 3, 0))
        && fill(1, "L", 4, 0) && (row.m_bar != 2 || fill(2, "M", 3, 0))
        && (!takes_new || fill(4, "L", 6, 0))
        // The rule is recorded on TradingView.
        // expectation corrected: one fill of 10 -> a fill for each lot.
        && fill(4, "__close__L", 0, 4)
        && (!takes_new || fill(4, "__close__L", 0, 6))
        && (!again || takes_new || fill(4, "L", 6, 0))
        && fill(7, "L", 5, 0) && next == book.fills.size();
    double old_lot = 0, new_lot = 0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto& trade = book.get_trade(i);
        if (trade.entry_id != "L" || trade.exit_bar_index != 4) continue;
        if (trade.entry_bar_index == 1) old_lot += trade.qty;
        if (trade.entry_bar_index == 4) new_lot += trade.qty;
    }
    if (compared && in_order && old_lot == 4 && new_lot == (takes_new ? 6 : 0)
        && book.after == left && book.later == left + side * 5) return true;
    std::cerr << (compared ? "FAIL " : "NOT COMPARED ") << row.name
              << (side > 0 ? ", long" : ", short") << ": held " << book.before << '/' << held
              << ", closed by lot " << old_lot << "/4 " << new_lot << '/' << (takes_new ? 6 : 0)
              << ", left " << book.after << '/' << left << ", later " << book.later << '/'
              << left + side * 5 << ", fills (bar, id, opened, closed):";
    for (const auto& f : book.fills)
        std::cerr << " (" << f.bar << ", " << f.id << ", " << f.opened << ", " << f.closed << ')';
    std::cerr << ", error '" << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    int ran = 0, failed = 0;
    for (const auto& row : rows)
        for (const double side : {1.0, -1.0}) {
            ++ran;
            failed += !check(row, side);
        }
    for (const auto& row : on_close)
        for (const double side : {1.0, -1.0}) {
            ++ran;
            failed += !check(row, side);
        }
    std::cerr << "ran " << ran << " failed " << failed << " skipped 0\n";
    return failed ? 1 : 0;
}
