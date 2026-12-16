#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <initializer_list>
#include <limits>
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
            || trade.is_long || trade.entry_id != "sale" || trade.exit_id != source::kMarginCallLabel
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
    return stepped && fallback ? 0 : 1;
}
