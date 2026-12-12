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
        if (event.opened_units == 0) return;
        ++openings;
        entry = {event.interval_index(), event.resolved_price, event.opened_units};
    }

    void on_native_margin_call(const native_order::MarginCallEvent& event) override {
        calls.push_back({event.cursor.point.interval_index, event.mark, event.units});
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
    // After rounding the shortage, (15.6 / 52) / .1 is just below three.
    // Cut before multiplying: the call buys eight steps.
    const bool stepped = check("step boundary", 1104.4, .1, 104, 100, {{2, 104, 8 * .1}});

    // Derived, not measured (K7 fifth edition §5). The first shortage is 30.
    // Covering 240/101 leaves 1780/101 short. At the next high, need is
    // 93450/101 and equity is 91860/101. Round each before subtracting:
    // 925.2475248 - 909.5049505 gives a shortage of 15.7425743.
    const bool undivided = check("second look without a step", 1000, 0, 101, 105,
                                 {{2, 101, 240.0 / 101}, {3, 105, 4 * (15.7425743 / 52.5)}});
    return stepped && undivided ? 0 : 1;
}
