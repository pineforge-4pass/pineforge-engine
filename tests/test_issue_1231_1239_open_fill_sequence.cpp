#include "l4d_native_route_guard.hpp"
#include <type_traits>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using ChartScript = std::remove_pointer_t<decltype(source::PineRuntimeSecurityScope::current_owner())>;
using Phase = NativePathPhase;
// S: Long only, fill recalculation on; closing execution, every-tick calculation
// and bar magnification off. Both exits have a stop and a limit. The earlier
// limit sells at the open. Its recalculation buys at the open. That buy places
// a limit already below the open; it books the open price. Its recalculation
// buys at the high. All four fills belong to the same bar.
// measured on TradingView with owned scripts (2026-12-03)
class OpenSequence final : public ChartScript {
public:
    OpenSequence() {
        source::PineStrategyConfig settings{};
        settings.calc_on_order_fills = true;
        settings.calc_on_every_history_tick = false;
        settings.process_orders_on_close = false;
        settings.pyramiding = 0;
        configure_pine_strategy(settings);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.5);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (!adapter_.fixture_coof_recalc_active()) {
            if (bar == 0) strategy_entry("initial", true);
            if (bar == 1) strategy_exit("s1", "initial", 50.0, 43.0);
        } else if (bar == 2) {
            switch (++calls) {
            case 1: strategy_entry("s2", true); break;
            case 2: strategy_exit("s3", "s2", 50.5, 45.0); break;
            case 3: strategy_entry("s4", true); break;
            }
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.interval_index() != 2) return;
        const bool buy = fill.opened_units > 0 && fill.closed_units == 0;
        const bool sell = fill.opened_units == 0 && fill.closed_units > 0
            && fill.closed_trade_count == 1 && get_trade(static_cast<int>(fill.first_trade_index)).is_long;
        fills.push_back({fill.request().label, buy ? "buy" : sell ? "sell" : "other",
                         fill.raw_price, fill.resolved_price, fill.cursor.point.path_phase,
                         fill.cursor.t});
    }

    bool check(const char* id, std::size_t position, const char* side, double price,
               Phase phase, double print) const {
        std::size_t count = 0, at = 0;
        for (std::size_t i = 0; i < fills.size(); ++i) {
            if (fills[i].id == id) { ++count; at = i; }
        }
        if (count != 1) {
            std::fprintf(stderr, "%s NOT COMPARED: expected one fill on bar 2, got %zu\n", id, count);
            return false;
        }
        const auto& fill = fills[at];
        // At t = 0 the engine records the start of the phase, whose
        // raw price can differ from the price booked for the trade.
        if (at + 1 == position && fill.side == side && fill.phase == phase && fill.t == 0.0
            && fill.print == print && fill.price == price)
            return true;
        std::fprintf(stderr, "%s FAIL: expected fill %zu %s phase %d t=0 print %.17g price %.17g;"
                     " got %zu %s phase %d t=%.17g print %.17g price %.17g\n", id, position,
                     side, static_cast<int>(phase), print, price, at + 1, fill.side.c_str(),
                     static_cast<int>(fill.phase), fill.t, fill.print, fill.price);
        return false;
    }

    struct Fill { std::string id, side; double print, price; Phase phase; double t; };
    std::vector<Fill> fills;
    int calls = 0;
};
} // namespace

int main() {
    const pineforge::Bar bars[] = {{47, 48, 46, 47, 31, 360000},
                                   {47, 49, 46, 48, 37, 420000},
                                   {52, 55, 51.75, 53, 41, 480000}};
    OpenSequence script;
    script.run(bars, 3, "1", "1", false);
    // The sale starts the open phase. The buy starts the move toward
    // the low, so both phases start at the opening price.
    const bool s1 = script.check("s1", 1, "sell", bars[2].open, Phase::Open, bars[2].open);
    const bool s2 = script.check("s2", 2, "buy", bars[2].open, Phase::Low, bars[2].open);
    // derived from the rule, not measured; the old value cites no TradingView reading
    // expectation corrected: open -> low, because the rise starts at the raw low.
    const double third_print = bars[2].low;
    // derived from the rule, not measured; the old value cites no TradingView reading
    // expectation corrected: opening phase -> High, because the sale starts the rise.
    const bool s3 = script.check("s3", 3, "sell", bars[2].open, Phase::High, third_print);
    // derived from the rule, not measured; the old value cites no TradingView reading
    // expectation corrected: High -> Close, because the buy starts the last leg.
    const bool s4 = script.check("s4", 4, "buy", bars[2].high, Phase::Close, bars[2].high);
    if (!script.last_error().empty() || script.fills.size() != 4) {
        std::fprintf(stderr, "S NOT COMPARED: expected four fills and no error; got %zu (%s)\n",
                     script.fills.size(), script.last_error().c_str());
        return 1;
    }
    return s1 && s2 && s3 && s4 ? 0 : 1;
}
