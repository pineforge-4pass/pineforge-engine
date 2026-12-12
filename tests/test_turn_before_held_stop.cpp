#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr double held_units = 7;
constexpr double turn_units = 4;

class Book final : public source::PineStrategyHost {
public:
    explicit Book(bool held_long) : held_long_(held_long) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = false;
        config.initial_capital = 20000;
        config.slippage = 0;
        config.commission_value = 0;
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0)
            strategy_entry("held", held_long_, omitted, omitted, held_units);
        if (pine_bar_index() == 1)
            strategy_exit("stop", "held", omitted, held_long_ ? 51 : 55);
        if (pine_bar_index() == 2) {
            before = live_position_size();
            strategy_entry("turn", !held_long_, omitted, omitted, turn_units);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        ++fills;
        last_label = fill.request().label;
        last_at_open = fill.cursor.point.path_phase == NativePathPhase::Open;
        last_bar = fill.interval_index();
        opened = fill.opened_units;
    }

    double before = omitted;
    int fills = 0;
    std::string last_label;
    bool last_at_open = false;
    int last_bar = -1;
    double opened = omitted;

private:
    bool held_long_;
};

bool check(bool held_long) {
    const char* side = held_long ? "long" : "short";
    const double held = held_long ? held_units : -held_units;
    const double position = held_long ? -turn_units : turn_units;
    const double open = held_long ? 48 : 58;
    // The stop rests through bar 2. Bar 3 gaps past it at the turn's open.
    const Bar bars[] = {{53, 54, 52, 53, 1, 60000},
                        {53, 54, 52, 53, 1, 120000},
                        {53, 54, 52, 53, 1, 180000},
                        {open, open + 2, open - 2, open + 1, 1, 240000}};
    Book book(held_long);
    book.run(bars, 4, "1", "1");
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != 4 || book.before != held) {
        std::cerr << side << " NOT COMPARED: status " << book.last_run_status()
                  << "/0 error '" << book.last_error() << "'/'' bars "
                  << book.script_bars_processed() << "/4 held " << book.before << '/' << held << '\n';
        return false;
    }
    if (book.fills != 2 || book.closed_trade_count() != 1) { // Measured on TradingView (2026-12-12): the market order fills first; the stop finds nothing left to close.
        std::cerr << side << " FAIL: trades NOT COMPARED: fills " << book.fills
                  << "/2 closed trades " << book.closed_trade_count() << "/1\n";
        return false;
    }
    const auto trade = book.closed_trade(0);
    const bool at_open = book.last_at_open && book.last_bar == 3 && book.last_label == "turn"; // Measured on TradingView (2026-12-12): the market order fills first; the stop finds nothing left to close.
    const bool by_turn = trade.entry_id == "held" && trade.exit_id == "turn" && !trade.exit_from_bracket; // Measured on TradingView (2026-12-12): the market order fills first; the stop finds nothing left to close.
    const bool whole = trade.is_long == held_long && trade.qty == held_units && trade.exit_price == open; // Measured on TradingView (2026-12-12): the market order fills first; the stop finds nothing left to close.
    const bool turned = book.opened == position && book.live_position_size() == position; // Measured on TradingView (2026-12-12): the market order fills first; the stop finds nothing left to close.
    if (at_open && by_turn && whole && turned) return true;
    std::cerr << side << " FAIL: expected held -> turn at bar 3 open, qty " << held_units
              << " price " << open << " position " << position << "; got "
              << trade.entry_id << " -> " << trade.exit_id << " bracket " << trade.exit_from_bracket
              << " long " << trade.is_long << " qty " << trade.qty << " price " << trade.exit_price
              << " last fill " << book.last_label << " bar " << book.last_bar << " at open "
              << book.last_at_open << " opened " << book.opened << " position "
              << book.live_position_size() << '\n';
    return false;
}
} // namespace

int main() {
    const bool from_long = check(true);
    const bool from_short = check(false);
    return from_long && from_short ? 0 : 1;
}
