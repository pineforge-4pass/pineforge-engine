#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <initializer_list>
#include <limits>
#include <tuple>
#include <vector>

namespace {
using namespace pineforge;
constexpr double market = std::numeric_limits<double>::quiet_NaN();

struct Call {
    int bar;
    double price;
    double units;
};

class Book final : public source::PineStrategyHost {
public:
    Book(double capital, double step) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = 0;
        config.margin_short = 50;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        if (step > 0) set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("sale", false, market, market, 20);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.definition->origin == native_order::RequestOrigin::KernelLiquidation) {
            calls.push_back({event.interval_index(), event.resolved_price, event.closed_units});
            return;
        }
        ++openings;
        entry = {event.interval_index(), event.resolved_price, event.opened_units};
    }

    int openings = 0;
    Call entry{};
    std::vector<Call> calls;
};

bool check(const char* name, double capital, double step, double first_high, double second_high,
           std::initializer_list<Call> expected) {
    Book book(capital, step);
    const Bar bars[] = {{100, 100, 100, 100, 1, 60'000},
                        {100, 100, 100, 100, 1, 120'000},
                        {100, first_high, 100, 100, 1, 180'000},
                        {100, second_high, 100, 100, 1, 240'000}};
    book.run(bars, 4, "1", "1");
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != 4
        || book.openings != 1 || book.entry.bar != 1 || book.entry.price != 100 || book.entry.units != -20) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/4 "
                     "openings %d/1 bar %d/1 price %.17g/100 units %.17g/-20\n", name,
                     book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), book.openings,
                     book.entry.bar, book.entry.price, book.entry.units);
        return false;
    }
    if (book.calls.size() != expected.size() || book.trade_count() != static_cast<int>(expected.size())) {
        std::fprintf(stderr, "%s FAIL: kernel calls %zu/%zu closed trades %d/%zu; "
                     "trade details NOT COMPARED\n", name, book.calls.size(), expected.size(),
                     book.trade_count(), expected.size());
        return false;
    }
    int index = 0;
    for (const auto& want : expected) {
        const auto& call = book.calls[index];
        const auto trade = book.get_report_trade(index);
        if (call.bar != want.bar || call.price != want.price || call.units != want.units
            || trade.is_long || trade.entry_id != "sale" || trade.exit_id != "Close position order" // Margin call.
            || trade.exit_comment != "Margin call" || trade.exit_bar_index != want.bar
            || trade.exit_price != want.price || trade.qty != want.units) {
            std::fprintf(stderr, "%s FAIL: call %d bar/price/units %d/%.17g/%.17g, "
                         "report %s -> %s (%s) %d/%.17g/%.17g, expected short sale -> "
                         "margin call %d/%.17g/%.17g\n", name, index, call.bar, call.price,
                         call.units, trade.entry_id.c_str(), trade.exit_id.c_str(),
                         trade.exit_comment.c_str(), trade.exit_bar_index, trade.exit_price,
                         trade.qty, want.bar, want.price, want.units);
            return false;
        }
        ++index;
    }
    std::printf("%s PASS\n", name);
    return true;
}

class FallingLong final : public source::PineStrategyHost {
public:
    explicit FallingLong(bool after_fills) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.margin_long = 50;
        config.calc_on_order_fills = after_fills;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        ++calculations;
        if (pine_bar_index() == 0 && signed_position_size() == 0)
            strategy_entry("L", true, market, market, 15);
        const auto point = current_execution_point();
        if (point && point->decision.coordinate.path_phase == NativePathPhase::Open
            && pine_bar_index() == 1 && signed_position_size() == 15) ++opening_reads;
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (!fill.opened_units) return;
        ++openings;
        entry = {fill.interval_index(), fill.resolved_price, fill.opened_units};
    }

    void on_native_margin_call(const native_order::MarginCallEvent& call) override {
        calls.push_back(call);
    }

    int calculations = 0, opening_reads = 0, openings = 0;
    Call entry{};
    std::vector<native_order::MarginCallEvent> calls;
};

bool margin_call_after_opening_fill() {
    const Bar bars[] = {{100, 100, 100, 100, 1, 60'000},
                        {100, 100,  60,  61, 1, 120'000},
                        { 61,  61,  61,  61, 1, 180'000}};
    FallingLong close_only(false), on_fills(true);
    const auto play = [&](FallingLong& book, const char* mode, int extra) {
        book.run(bars, 3, "1", "1");
        if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != 3
            || book.openings != 1 || book.entry.bar != 1 || book.entry.price != 100 || book.entry.units != 15) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/3 "
                         "openings %d/1 bar %d/1 price %g/100 units %g/15\n",
                         mode, book.last_run_status(), book.last_error().c_str(),
                         static_cast<long long>(book.script_bars_processed()), book.openings,
                         book.entry.bar, book.entry.price, book.entry.units);
            return false;
        }
        if (book.calls.size() != 1 || book.trade_count() != 1) {
            std::fprintf(stderr, "%s FAIL: calculations %d/%d calls %zu/1 trades %d/1 held %g/11; "
                         "trade details NOT COMPARED\n", mode, book.calculations, 3 + extra,
                         book.calls.size(), book.trade_count(), book.live_position_size());
            return false;
        }
        // Rule 21: at the low, 450 required less 400 equity calls for 4 * floor(50 / 30).
        // expectation corrected: 450 -> 11 * 60 / 2 = 330 required, because the notice tells
        // what is left behind the sale (native_order.hpp, MarginCallEvent).
        const auto& call = book.calls.front();
        const auto trade = book.get_report_trade(0);
        const bool ok = call.equity == 400 && call.required == 330 && call.units == 4
            && call.position_before == 15 && call.position_after == 11
            && call.fill_price == 60 && call.bar_time_ms == bars[1].timestamp
            && trade.is_long && trade.entry_id == "L" && trade.exit_comment == "Margin call"
            && trade.entry_bar_index == 1 && trade.exit_bar_index == 1
            && trade.entry_price == 100 && trade.exit_price == 60 && trade.qty == 4
            && book.live_position_size() == 11 && book.calculations == 3 + extra
            && book.opening_reads == extra;
        std::printf("%s %s: calculations %d at_open %d calls %zu trades %d entry %g exit %g units %g "
                    "bar %d held %g equity %g required %g\n", mode, ok ? "PASS" : "FAIL",
                    book.calculations, book.opening_reads, book.calls.size(), book.trade_count(),
                    trade.entry_price, trade.exit_price, trade.qty, trade.exit_bar_index,
                    book.live_position_size(), call.equity, call.required);
        return ok;
    };
    if (!play(close_only, "close only", 0) || !play(on_fills, "on fills", 1)) return false;

    const auto row = [](const Trade& t) {
        return std::tie(t.entry_id, t.exit_id, t.entry_comment, t.exit_comment, t.is_long,
                        t.entry_bar_index, t.exit_bar_index, t.entry_time, t.exit_time,
                        t.entry_price, t.exit_price, t.qty, t.pnl, t.commission, t.close_cause);
    };
    if (close_only.calls.size() == on_fills.calls.size()
        && row(close_only.get_report_trade(0)) == row(on_fills.get_report_trade(0))) return true;
    std::fprintf(stderr, "FAIL: margin call count or closed trade differs between calculations\n");
    return false;
}
} // namespace

int main() {
    // Derived, not measured (K7 fifth edition §2). Need 1040, equity 1024.4.
    // expectation corrected: 8 -> 12 steps, because 15.6 / 52 is exactly three decimal tenths.
    // Rules 18 and 21 cut the decimal quotient before multiplying by four.
    const bool stepped = check("step boundary", 1104.4, .1, 104, 100, {{2, 104, 120000000 * 1e-8}});

    // Derived from rule 21b, not measured. At 101, (1010 - 980) / 50.5
    // buys 59405940 steps. Covering four times that leaves 17.6237624 short.
    // At 105, (925.247526 - 909.5049504) / 52.5 buys 29985858 steps.
    // expectation corrected: 2.376/1.2004 -> 2.37623760/1.19943432, because rule 18 defaults to 1e-8.
    const bool fallback = check("second look without a declared step", 1000, 0, 101, 105,
                                {{2, 101, 237623760 * 1e-8}, {3, 105, 119943432 * 1e-8}});
    const bool after_open = margin_call_after_opening_fill();
    return stepped && fallback && after_open ? 0 : 1;
}
