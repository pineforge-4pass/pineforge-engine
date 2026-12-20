// At one open the market orders fill before the priced ones. An exit given in
// ticks waits for its entry and gets its level there, but it ranks like any
// other priced order: a turn at a gapped open closes the trade, and the exit
// past its level has nothing left to close.

#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr double mid = 200;

struct Row {
    const char* name;
    double profit, loss;  // ticks from the entry price
    double gap;           // the next open, seen from a held long
};

class Book final : public source::PineStrategyHost {
public:
    Book(const Row& row, bool held_long) : row(row), held_long(held_long) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.pyramiding = 1;
        config.process_orders_on_close = false;
        config.commission_value = config.slippage = 0;
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("H", held_long, na, na, 10);
            strategy_exit("X", "H", na, na, na, na, na, 100, "", na, "", row.profit, row.loss);
        }
        if (pine_bar_index() == 2) {
            held = live_position_size();
            strategy_entry("T", !held_long, na, na, 4);
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.interval_index() < 2) return;
        fills += fill.request().label + " closes " + std::to_string(int(fill.closed_units))
            + " opens " + std::to_string(int(fill.opened_units)) + "; ";
    }
    const Row& row;
    bool held_long;
    double held = 0;
    std::string fills;
};

// Derived, not measured: TradingView fills the market orders of an open before
// its limits and stops, and this is the same rule for an exit given in ticks.
const Row rows[] = {
    {"profit passed by the open", 5, na, 20},
    {"loss passed by the open", na, 5, -20},
    {"profit and loss, profit passed", 5, 5, 20},
    {"profit and loss, loss passed", 5, 5, -20},
};

int check(const Row& row, bool held_long) {
    const double side = held_long ? 1 : -1;
    Book book(row, held_long);
    const double open = mid + side * row.gap;
    const Bar bars[] = {{mid, mid, mid, mid, 1, 60000},
                        {mid, mid, mid, mid, 1, 120000},
                        {mid, mid, mid, mid, 1, 180000},
                        {open, open, open, open, 1, 240000}};
    book.run(bars, 4, "1", "1");
    const std::string want = held_long ? "T closes 10 opens -4; " : "T closes 10 opens 4; ";
    if (book.last_run_status() == 0 && book.held == side * 10 && book.fills == want
        && book.live_position_size() == side * -4)
        return 0;
    std::cerr << "FAIL " << row.name << (held_long ? ", held long" : ", held short")
              << ": held " << book.held << ", fills " << book.fills << "end "
              << book.live_position_size() << "; expected " << want << "end " << side * -4
              << "; status " << book.last_run_status() << " '" << book.last_error() << "'\n";
    return 1;
}
} // namespace

int main() {
    int failed = 0;
    for (const auto& row : rows)
        for (bool held_long : {true, false}) failed += check(row, held_long);
    return failed ? 1 : 0;
}
