#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr double low_tick = 1.0 / (1u << 30);

enum class Case { Liquidation, Add, RefusedTurn };

class Book final : public source::PineStrategyHost {
public:
    explicit Book(Case scenario) : scenario_(scenario) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = scenario == Case::RefusedTurn ? 19.200000001
            : scenario == Case::Add ? 80.0 : 40.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = config.margin_short = 100.0;
        config.process_orders_on_close = scenario == Case::Liquidation;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(scenario == Case::Liquidation ? low_tick
            : scenario == Case::RefusedTurn ? 0.1 : 1e-9);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0)
            strategy_entry("held", true, missing, missing, scenario_ == Case::RefusedTurn ? 1 : 4);
        if (pine_bar_index() != 1) return;
        before = live_position_size();
        if (scenario_ == Case::RefusedTurn) {
            strategy_entry("turn", false);
            strategy_close("held");
        } else {
            if (scenario_ == Case::Add) strategy_order("add", true, 1);
            strategy_close_all();
        }
    }

    double before = missing;
private:
    Case scenario_;
};

bool check(Case scenario, const char* name) {
    const bool turn = scenario == Case::RefusedTurn;
    const bool call = scenario == Case::Liquidation;
    // The long uses all 40 at the first close. One tick down at the next
    // low, its value rounds back up to 40 while equity falls by four ticks.
    const double start = turn ? 6.0 : 10.0;
    const double low = call ? start - low_tick : start;
    // Equity rounds to 19.8. Three units fit on the money scale but the
    // per-unit budget of 6.6 falls below the signal tick product 66 * 0.1.
    const double signal = turn ? 6.6 : start;
    const double next = start;
    const Bar bars[] = {
        {start, start, start, start, 1, 900'000},
        {start, signal, low, signal, 1, 1'800'000},
        {next, next, next, next, 1, 2'700'000},
        {next, next, next, next, 1, 3'600'000},
    };
    Book book(scenario);
    book.run(bars, 4, "15", "15");
    // The call at the low comes before the calculation at the close, so the
    // script already sees the three units left. TradingView shows the size
    // after the call there too (recorded 2026-12-13, with orders that fill at
    // the next open). With orders on the close it is derived, not measured.
    const double held = turn ? 1 : call ? 3 : 4;
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != 4 || book.before != held) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d expected 0, error '%s' expected '', "
                     "bars %lld expected 4, held %g expected %g\n", name, book.last_run_status(),
                     book.last_error().c_str(), static_cast<long long>(book.script_bars_processed()),
                     book.before, held);
        return false;
    }
    const int expected = call ? 2 : 1;
    if (book.trade_count() != expected) {
        std::fprintf(stderr, "%s FAIL: closed trades %d expected %d\n", name, book.trade_count(), expected);
        return false;
    }
    if (call) {
        const Trade slice = book.get_trade(0);
        if (!slice.is_long || slice.exit_comment != "Margin call" || slice.qty != 1
            || slice.entry_bar_index != 0 || slice.exit_bar_index != 1 || slice.exit_price != low) {
            std::fprintf(stderr, "%s NOT COMPARED: expected one long unit from bar 0 called "
                         "on bar 1 at %.17g, got long=%d '%s' %g from bar %d on bar %d at %.17g\n",
                         name, low, slice.is_long, slice.exit_comment.c_str(), slice.qty,
                         slice.entry_bar_index, slice.exit_bar_index, slice.exit_price);
            return false;
        }
    }
    const Trade exit = book.get_trade(expected - 1);
    const double left = scenario == Case::Add ? 1 : 0;
    const double closed = held;
    const int exit_bar = call ? 1 : 2;
    const char* closer = turn ? "__close__held" : "__close__";
    if (!exit.is_long || exit.entry_id != "held" || exit.exit_id != closer
        || exit.qty != closed || exit.exit_bar_index != exit_bar || exit.exit_price != start
        || book.live_position_size() != left
        || book.report_trade_count() != expected + (left != 0)) {
        std::fprintf(stderr, "%s FAIL: %s -> %s qty %g bar %d price %.17g position %g rows %d; "
                     "expected held -> %s qty %g bar %d price %.17g position %g rows %d\n", name,
                     exit.entry_id.c_str(), exit.exit_id.c_str(), exit.qty, exit.exit_bar_index, exit.exit_price,
                     book.live_position_size(), book.report_trade_count(), closer, closed, exit_bar, start, left,
                     expected + (left != 0));
        return false;
    }
    return true;
}
} // namespace

int main() {
    bool ok = check(Case::Liquidation, "close after liquidation");
    ok &= check(Case::Add, "close keeps its call size");
    ok &= check(Case::RefusedTurn, "close after refused turn");
    return ok ? 0 : 1;
}
