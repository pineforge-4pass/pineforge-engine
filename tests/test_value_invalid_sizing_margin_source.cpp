// D6 rows 1/3/7. Authored before the adapter producers.
// Source-bound companion to the source-free native TU. The public stream
// warmup ABI runs real source callbacks; no generated/private fixture is used.
#define PINEFORGE_VALUE_INVALID_SIZING_MARGIN_FIXTURES 1
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pineforge.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using namespace pineforge::source;
int checks = 0;
int failures = 0;
const char* row = "setup";
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
    std::fprintf(stderr, "FAIL %s:%d %s\n", row, __LINE__, #condition); } } while (0)
constexpr double inf = std::numeric_limits<double>::infinity();
constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double largest = std::numeric_limits<double>::max();

class Probe final : public PineStrategyHost {
public:
    explicit Probe(QtyType type = QtyType::PERCENT_OF_EQUITY,
                   double value = 100.0, CommissionType fee = CommissionType::PERCENT,
                   double fee_value = 0.0, double margin = 0.0, double capital = 1000.0) {
        PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(type);
        config.default_qty_value = value;
        config.commission_type = static_cast<int>(fee);
        config.commission_value = fee_value;
        config.margin_long = config.margin_short = margin;
        configure_pine_strategy(config);
    }
    std::function<void(Probe&, int)> script;
    int calls = 0;
    void on_source_bar(const Bar&) override {
        const int index = calls++;
        if (script) script(*this, index);
    }
    double position_units() const { return signed_position_size(); }
    double fixture_units(const PineSizingSnapshot& sizing) const {
        return fixture_default_sizing_units(sizing);
    }
};
PineSizingSnapshot snapshot() {
    PineSizingSnapshot out;
    out.equity = 1000.0;
    out.mark = out.price = 100.0;
    out.fx = 1.0;
    return out;
}
struct Result {
    int rc = 0;
    int status = 0;
    std::string code, args;
    std::vector<pf_trade_t> trades;
};
Result run(Probe& probe) {
    pf_strategy_t handle = static_cast<BacktestEngine*>(&probe);
    pf_bar_t bars[5]{};
    for (int i = 0; i < 5; ++i) {
        bars[i].timestamp = 1736121600000LL + i * 60000LL;
        bars[i].open = bars[i].high = bars[i].low = bars[i].close = 100.0;
        bars[i].volume = 1.0;
    }
    Result out;
    out.rc = strategy_stream_begin(handle, bars, 5, "1", "1");
    out.status = strategy_last_run_status(handle);
    const char* code = strategy_get_last_error_code(handle);
    const char* args = strategy_get_last_error_args(handle);
    CHECK(code && args);
    out.code = code ? code : "<null>";
    out.args = args ? args : "<null>";
    if (out.rc == 0) CHECK(strategy_stream_end(handle, 0) == 0);
    pf_report_t report{};
    (void)strategy_stream_fill_report(handle, &report);
    if (report.total_trades > 0 && report.trades)
        out.trades.assign(report.trades, report.trades + report.total_trades);
    CHECK(report.total_trades == static_cast<int>(out.trades.size()));
    strategy_native_report_free_v1(&report);
    return out;
}
void completed(const Result& result) {
    CHECK(result.rc == 0);
    CHECK(result.status == 0);
    CHECK(result.code.empty());
    CHECK(result.args.empty());
}
bool same_bits(double a, double b) { return std::memcmp(&a, &b, sizeof(double)) == 0; }

void row1_cash_arithmetic_overflow() {
    row = "row1_percent_cash_overflow";
    // Margin 100: with both margins at 0 a declared percentage is capped at 100,
    // which would keep this product finite.
    Probe percent(QtyType::PERCENT_OF_EQUITY, largest, CommissionType::PERCENT, 0.0, 100.0);
    percent.script = [](Probe& p, int index) {
        if (index) return;
        auto sizing = snapshot();
        sizing.equity = largest;
        // expectation corrected: the run fails -> no answer and it goes on, because the question
        // is no order. Recorded on TradingView: past the range of a double the answer is na.
        CHECK(std::isnan(p.fixture_units(sizing)));
    };
    completed(run(percent));
    CHECK(percent.calls > 1);

    row = "row1_cash_fee_unit_cost_overflow";
    Probe unit_cost(QtyType::PERCENT_OF_EQUITY, 100, CommissionType::CASH_PER_CONTRACT, 1);
    unit_cost.script = [](Probe& p, int index) {
        if (index) return;
        auto sizing = snapshot();
        sizing.price = largest;
        sizing.fx = 2.0;
        // expectation corrected: the run fails -> 0, because "divide the money by the unit cost in
        // double arithmetic" (docs/order-machine.md) leaves nothing at a cost past every double.
        CHECK(p.fixture_units(sizing) == 0.0);
    };
    completed(run(unit_cost));
    CHECK(unit_cost.calls > 1);

    row = "row1_finite_cash_fee_quotient";
    Probe fee_output(QtyType::PERCENT_OF_EQUITY, 100, CommissionType::CASH_PER_CONTRACT, 1);
    fee_output.script = [](Probe& p, int index) {
        if (index) return;
        auto sizing = snapshot();
        sizing.price = largest / 2.0;
        // Derived from rule 18c; no TradingView reading of these numbers
        // The quotient is finite but smaller than the host's first step.
        CHECK(same_bits(p.fixture_units(sizing), 0.0));
    };
    completed(run(fee_output));

    row = "row1_cash_fee_output_overflow";
    // Derived from rule 18c; no TradingView reading of these numbers
    struct Quote { double share, price; };
    for (const auto quote : {Quote{100, largest / 2.0}, Quote{0.99999999996, 1.7976931349e307}}) {
        Probe fee_output(QtyType::PERCENT_OF_EQUITY, quote.share, CommissionType::CASH_PER_CONTRACT, 1);
        fee_output.set_syminfo_mintick(1.0);
        fee_output.set_syminfo_metadata("qty_step", 1.0);
        fee_output.script = [quote](Probe& p, int index) {
            if (index) return;
            auto sizing = snapshot();
            sizing.price = quote.price;
            CHECK(p.fixture_units(sizing) == 0.0);
            CHECK(p.default_entry_qty(quote.price) == 0.0);
        };
        const auto result = run(fee_output);
        completed(result);
        CHECK(fee_output.calls > 1);
        CHECK(result.trades.empty());
    }

    row = "row1_cash_fee_divisor_overflow";
    Probe divisor(QtyType::PERCENT_OF_EQUITY, 100, CommissionType::CASH_PER_CONTRACT, largest);
    divisor.script = [](Probe& p, int index) {
        if (index) return;
        auto sizing = snapshot();
        sizing.equity = 1.0;
        sizing.price = largest / 2.0;
        // expectation corrected: the run fails -> 0, by the same sentence of that page.
        CHECK(p.fixture_units(sizing) == 0.0);
    };
    completed(run(divisor));
    CHECK(divisor.calls > 1);

    row = "row1_cash_order_fee_subtraction_overflow";
    Probe subtraction(QtyType::PERCENT_OF_EQUITY, -100, CommissionType::CASH_PER_ORDER, largest);
    subtraction.script = [](Probe& p, int index) {
        if (index) return;
        auto sizing = snapshot();
        sizing.equity = largest / 2.0;
        // expectation corrected: the run fails -> no answer, as in the first case here (recorded).
        CHECK(std::isnan(p.fixture_units(sizing)));
    };
    completed(run(subtraction));
    CHECK(subtraction.calls > 1);
}
void row1_nonfinite_conversion_input() {
    for (const bool price : {false, true}) {
        for (const double value : {inf, nan}) {
            row = price ? "row1_price_nonfinite" : "row1_fx_nonfinite";
            Probe probe;
            probe.script = [price, value](Probe& p, int index) {
                if (index) return;
                auto sizing = snapshot();
                if (price) sizing.price = value;
                else sizing.fx = value;
                // expectation corrected: the run fails -> 0, as at a price of na (recorded on
                // TradingView); a rate that is no number works the same way.
                CHECK(p.fixture_units(sizing) == 0.0);
            };
            completed(run(probe));
        }
    }
}
void row3_nonfinite_equity() {
    for (const bool cash_fee : {false, true}) {
        for (const double equity : {inf, -inf, nan}) {
            row = cash_fee ? "row3_strategy_equity_nonfinite" : "row3_equity_nonfinite";
            Probe probe(QtyType::PERCENT_OF_EQUITY, 100,
                        cash_fee ? CommissionType::CASH_PER_CONTRACT : CommissionType::PERCENT,
                        cash_fee ? 1.0 : 0.0);
            probe.script = [equity](Probe& p, int index) {
                if (index) return;
                auto sizing = snapshot();
                sizing.equity = equity;
                // expectation corrected: the run fails -> it goes on, because the question is no
                // order. An endless size has no answer, and one that is no number is 0. Both are
                // recorded on TradingView, the second at a price of na.
                const double units = p.fixture_units(sizing);
                CHECK(std::isinf(equity) ? std::isnan(units) : units == 0.0);
            };
            completed(run(probe));
        }
    }
}
void size_error(const Result& result) {
    CHECK(result.rc == -1);
    CHECK(result.status == 1);
    CHECK(result.code == "pine_invalid_argument");
    CHECK(result.args == "{\"argument\":\"RE10024\",\"function\":\"strategy.entry\",\"rule\":\"must_be_positive\"}");
    CHECK(result.trades.empty());
}

void explicit_quantity_waits_for_negative_limit() {
    row = "explicit_quantity_waits_for_negative_limit";
    Probe probe;
    probe.set_syminfo_string("ticker", "MADE_UP_CROSS_ZERO");
    probe.set_syminfo_mintick(1.0);
    // The second bar reaches zero. Only the third reaches the buy limit.
    const Bar bars[] = {
        {2, 3,  1, 2, 1, 1736121600000LL},
        {2, 2,  0, 1, 1, 1736121660000LL},
        {1, 2, -1, 1, 1, 1736121720000LL},
    };
    probe.script = [](Probe& p, int index) {
        if (!index) p.strategy_entry("L", true, -1.0, nan, 1.0);
        if (index == 1) {
            CHECK(p.pending_order_count() == 1);
            CHECK(p.position_units() == 0.0);
        }
    };
    probe.run(bars, 3);
    CHECK(probe.last_error().empty());
    CHECK(probe.report_trade_count() == 1);
    if (probe.report_trade_count() != 1) return;
    const auto trade = probe.get_report_trade(0);
    CHECK(trade.open_at_end);
    CHECK(trade.entry_bar_index == 2);
    CHECK(trade.entry_price == -1.0);
    CHECK(trade.qty == 1.0);
}

void equity_size_stops_at_negative_limit() {
    row = "equity_size_stops_at_negative_limit";
    Probe probe;
    probe.set_syminfo_string("ticker", "MADE_UP_CROSS_ZERO");
    probe.set_syminfo_mintick(1.0);
    // Dividing a positive share of equity by the limit gives a negative quantity.
    probe.script = [](Probe& p, int index) {
        if (!index) p.strategy_entry("L", true, -1.0);
    };
    // expectation corrected: strategy_runtime_error -> pine_invalid_argument, because the size below
    // zero stops the call after the cut to whole steps (recorded on TradingView), not the price.
    size_error(run(probe));
    CHECK(probe.calls == 1);
    CHECK(probe.position_units() == 0.0);
}

void row7_placement_requirement_overflow() {
    // Derived from rule 18c; no TradingView reading of these numbers
    // The cut leaves more than a trillion units before margin is asked.
    for (const bool is_long : {false, true}) {
        row = is_long ? "row7_default_long_placement_overflow"
                      : "row7_default_short_placement_overflow";
        // Recorded on TradingView: 1e20 units stop the script.
        Probe default_units(QtyType::FIXED, 1.0e20, CommissionType::PERCENT, 0.0, 100.0);
        default_units.script = [is_long](Probe& p, int index) {
            if (!index) p.strategy_entry("L", is_long);
        };
        size_error(run(default_units));
    }
}
void keep_finite_explicit_placement_overflow() {
    // docs/order-machine.md: "Above `1e12` units it stops with `RE10024`."
    // expectation corrected: the order is dropped and the script runs on -> RE10024, because
    // the orders that TradingView drops (recorded) have steps finer than 1, whose count comes
    // back as 0. This symbol declares no step, so its size stays the number it is.
    for (const double margin : {100.0, 200.0}) {
        for (const bool is_long : {false, true}) {
            for (const double units : {1.0e100, 1.0e307}) {
                row = margin == 100.0 ? "keep_explicit_signal_overflow_stops"
                                     : "keep_explicit_affordability_overflow_stops";
                Probe probe(QtyType::FIXED, 1.0, CommissionType::PERCENT, 0.0, margin);
                bool continued = false;
                probe.script = [is_long, units, &continued](Probe& p, int index) {
                    if (!index) {
                        p.strategy_entry("overflow", is_long, nan, nan, units);
                        continued = true;
                        p.strategy_entry("L", is_long, nan, nan, 1.0);
                    }
                    if (index == 2) {
                        CHECK(p.position_units() == (is_long ? 1.0 : -1.0));
                        p.strategy_close("L");
                    }
                };
                const auto result = run(probe);
                size_error(result);
                CHECK(!continued);
                CHECK(probe.position_units() == 0.0);
            }
        }
    }
}
void keep_defined_zero_equity() {
    for (const bool cash_fee : {false, true}) {
        for (const double equity : {0.0, -1.0}) {
            row = cash_fee ? "row2_keep_cash_fee_equity" : "row2_keep_percent_equity";
            Probe probe(QtyType::PERCENT_OF_EQUITY, 100,
                        cash_fee ? CommissionType::CASH_PER_CONTRACT : CommissionType::PERCENT,
                        cash_fee ? 1.0 : 0.0);
            probe.script = [equity](Probe& p, int index) {
                if (index) return;
                auto sizing = snapshot();
                sizing.equity = equity;
                const double units = p.fixture_units(sizing);
                CHECK(same_bits(units, 0.0));
                if (units > 0.0) p.strategy_entry("unexpected", true, nan, nan, units);
            };
            const auto result = run(probe);
            if (equity < 0) {
                // Without margin a share of negative equity stops the script at
                // the query itself. With margin the same query quotes zero.
                CHECK(result.rc == -1);
                CHECK(result.status == 1);
                CHECK(result.code == "pine_invalid_argument");
                CHECK(result.args == "{\"argument\":\"RE10141\",\"function\":"
                                     "\"strategy.default_entry_qty\",\"rule\":\"must_be_positive\"}");
                Probe margined(QtyType::PERCENT_OF_EQUITY, 100,
                               cash_fee ? CommissionType::CASH_PER_CONTRACT : CommissionType::PERCENT,
                               cash_fee ? 1.0 : 0.0, 100);
                margined.script = probe.script;
                completed(run(margined));
            } else {
                completed(result);
            }
            CHECK(result.trades.empty());
            CHECK(probe.position_units() == 0.0);
        }
    }
    row = "row1_keep_zero_percent_cash";
    Probe zero(QtyType::PERCENT_OF_EQUITY, 0.0);
    zero.script = [](Probe& p, int index) {
        if (!index) p.strategy_entry("zero", true);
    };
    const auto result = run(zero);
    completed(result);
    CHECK(result.trades.empty());
}
// Recorded on TradingView with other amounts: without margin the question for a share of an equity
// below zero goes by the price as it is. With a fee of 4 for each unit one costs -2 at a price of
// -6, and -900 / -2 is a size above zero. At -3 it costs 1, the size is below zero, and the script
// stops. With margin such a share is no units at any price.
void share_of_an_equity_below_zero_at_a_price_below_zero() {
    for (const double margin : {0.0, 100.0}) {
        for (const double price : {-6.0, -3.0}) {
            row = "share_of_an_equity_below_zero_at_a_price_below_zero";
            const bool stops = margin == 0.0 && price == -3.0;
            Probe probe(QtyType::PERCENT_OF_EQUITY, 100, CommissionType::CASH_PER_CONTRACT, 4.0, margin);
            probe.script = [margin, price](Probe& p, int index) {
                if (index) return;
                auto sizing = snapshot();
                sizing.equity = -900.0;
                sizing.price = price;
                CHECK(p.fixture_units(sizing) == (margin == 0.0 ? 450.0 : 0.0));
            };
            const auto result = run(probe);
            if (!stops) {
                completed(result);
                continue;
            }
            CHECK(result.rc == -1 && result.status == 1 && result.code == "pine_invalid_argument");
            CHECK(result.args.find("\"argument\":\"RE10141\"") != std::string::npos);
        }
    }
}
// The highest price of an opening is the money divided by the margin. A margin of zero sets
// none. With one below zero it comes out below zero, and "Where this comes out below zero
// there is no limit, and every price passes" (docs/order-machine.md).
// expectation corrected: no trade -> one trade at a margin of -1, because of that sentence.
// Version 1.16.0 trades there as well. There is no TradingView reading.
void nonpositive_margin_price_test() {
    for (const double margin : {0.0, -1.0}) {
        row = "row8_keep_nonpositive_margin_model";
        Probe probe(QtyType::FIXED, 1.0, CommissionType::PERCENT, 0.0, margin);
        probe.script = [](Probe& p, int index) {
            if (!index) p.strategy_entry("L", true, nan, nan, 1.0);
            if (index == 2) p.strategy_close("L");
        };
        const auto result = run(probe);
        completed(result);
        CHECK(result.trades.size() == 1);
        const auto state = probe.native_state();
        CHECK(state.spec && !state.spec->margin);
    }
}

// expectation corrected: 2.99999999 -> 2.99999, because nextafter(300, 0)
// divided by 100 is just below three and its sixth digit is at 0.00001.
constexpr double last_step_below_three = 299'999'000 * order_action::quantity_unit;

void finite_boundary_sized_vs_explicit() {
    row = "source_finite_boundary_sized_vs_explicit";
    const double cash = std::nextafter(300.0, 0.0);
    const double raw_units = cash / (100.0 * 1.0 * 1.0);
    Probe sized(QtyType::CASH, cash, CommissionType::PERCENT, 0.0, 100.0);
    sized.script = [](Probe& p, int index) {
        if (!index) {
            // expectation corrected: 3 -> 2.99999, because cash counts as it is written
            // (recorded on TradingView) and is not rounded to 300 before the division.
            CHECK(same_bits(p.fixture_units(snapshot()), last_step_below_three));
            CHECK(same_bits(p.default_entry_qty(100.0), last_step_below_three));
            p.strategy_entry("L", true);
        }
        if (index == 2) p.strategy_close("L");
    };
    Probe explicit_units(QtyType::FIXED, 1.0, CommissionType::PERCENT, 0.0, 100.0);
    explicit_units.script = [raw_units](Probe& p, int index) {
        if (!index) p.strategy_entry("L", true, nan, nan, raw_units);
        if (index == 2) p.strategy_close("L");
    };
    const auto actual = run(sized);
    const auto reference = run(explicit_units);
    completed(actual);
    completed(reference);
    CHECK(actual.trades.size() == 1 && reference.trades.size() == 1);
    if (actual.trades.size() != 1 || reference.trades.size() != 1) return;
    const auto& a = actual.trades[0];
    const auto& b = reference.trades[0];
    // expectation corrected: 3 -> 2.99999, because cash just below 300 buys just below three
    // units and loses one step like the explicit size.
    CHECK(same_bits(a.qty, last_step_below_three));
    CHECK(same_bits(b.qty, last_step_below_three));
    CHECK(same_bits(a.entry_price, b.entry_price));
    CHECK(same_bits(a.exit_price, b.exit_price));
    CHECK(same_bits(a.pnl, b.pnl));
    CHECK(same_bits(a.commission, b.commission));
    CHECK(a.entry_time == b.entry_time && a.exit_time == b.exit_time);
}
void finite_cash_fee_boundary_uses_the_rounded_share() {
    row = "source_finite_cash_fee_boundary";
    const double money = std::nextafter(303.0, 0.0);
    Probe derived(QtyType::PERCENT_OF_EQUITY, 100.0,
                  CommissionType::CASH_PER_CONTRACT, 1.0, 100.0);
    derived.script = [money](Probe& p, int index) {
        if (!index) {
            auto sizing = snapshot();
            sizing.equity = money;
            const double units = p.fixture_units(sizing);
            // Derived from rule 18b; no TradingView reading of these numbers
            CHECK(same_bits(units, 3.0));
            p.strategy_entry("L", true, nan, nan, units);
        }
        if (index == 2) p.strategy_close("L");
    };
    Probe reference(QtyType::PERCENT_OF_EQUITY, 100.0,
                    CommissionType::CASH_PER_CONTRACT, 1.0, 100.0);
    reference.script = [](Probe& p, int index) {
        if (!index) p.strategy_entry("L", true, nan, nan, 3.0);
        if (index == 2) p.strategy_close("L");
    };
    const auto actual = run(derived);
    const auto explicit_size = run(reference);
    completed(actual);
    completed(explicit_size);
    CHECK(actual.trades.size() == 1 && explicit_size.trades.size() == 1);
    if (actual.trades.size() != 1 || explicit_size.trades.size() != 1) return;
    const auto& a = actual.trades[0];
    const auto& b = explicit_size.trades[0];
    // Derived from rule 18b; no TradingView reading of these numbers
    CHECK(same_bits(a.qty, 3.0));
    CHECK(same_bits(a.qty, b.qty));
    CHECK(same_bits(a.entry_price, b.entry_price));
    CHECK(same_bits(a.exit_price, b.exit_price));
    CHECK(same_bits(a.pnl, b.pnl));
    CHECK(same_bits(a.commission, b.commission));
    CHECK(a.entry_time == b.entry_time && a.exit_time == b.exit_time);
}

void signed_query_cuts_whole_steps_after_fees() {
    row = "signed_query_cuts_whole_steps_after_fees";
    Probe probe(QtyType::PERCENT_OF_EQUITY, 50, CommissionType::CASH_PER_CONTRACT, 10);
    probe.set_syminfo_metadata("qty_step", 1.0);
    probe.script = [](Probe& p, int index) {
        if (index) return;
        // Derived from rule 18b; no TradingView reading of these numbers
        // Half of 1000 buys four whole units at 100 plus 10 per unit.
        auto sizing = snapshot();
        CHECK(p.fixture_units(sizing) == 4.0);
        sizing.price = -sizing.price;
        // expectation corrected: -4 -> -5, because the price keeps its sign: 10 on top of -100
        // is -90 per unit, and 500 / -90 is -5.55... (docs/order-machine.md: "The sign of the
        // size follows by itself.").
        CHECK(p.fixture_units(sizing) == -5.0);
        CHECK(p.default_entry_qty(sizing.price) == -5.0);
    };
    completed(run(probe));
    CHECK(probe.calls > 0);

    // Derived from rule 18b; no TradingView reading of these numbers
    Probe edge(QtyType::PERCENT_OF_EQUITY, 0.7, CommissionType::CASH_PER_CONTRACT,
               0.6, 0.0, 100.0);
    edge.set_syminfo_mintick(0.1);
    edge.set_syminfo_metadata("qty_step", 1.0);
    edge.script = [](Probe& p, int index) {
        // expectation corrected: -1 -> 1, because 0.6 on top of -0.1 costs 0.5 per unit, and
        // 0.7 / 0.5 buys one.
        if (!index) CHECK(p.default_entry_qty(-0.1) == 1.0);
    };
    completed(run(edge));
    CHECK(edge.calls > 0);
}

void per_contract_fee_keeps_an_exact_step() {
    row = "per_contract_fee_keeps_an_exact_step";
    for (double share : {0.7, 0.70000000004}) {
        Probe probe(QtyType::PERCENT_OF_EQUITY, share, CommissionType::CASH_PER_CONTRACT,
                    0.6, 0.0, 100.0);
        probe.set_syminfo_mintick(0.1);
        probe.set_syminfo_metadata("qty_step", 1.0);
        probe.script = [](Probe& p, int index) {
            if (index) return;
            // Derived from rule 18b; no TradingView reading of these numbers
            // Both shares round to 0.7, exactly the cost of one unit at 0.1 + 0.6.
            CHECK(p.default_entry_qty(0.1) == 1.0);
        };
        completed(run(probe));
        CHECK(probe.calls > 0);
    }
}

void percentage_fee_rounds_the_price_before_division() {
    row = "percentage_fee_rounds_the_price_before_division";
    Probe probe(QtyType::PERCENT_OF_EQUITY, 100, CommissionType::PERCENT, 10, 0, 110);
    probe.set_syminfo_mintick(1.0);
    probe.set_syminfo_metadata("qty_step", 1.0);
    double quoted = nan;
    probe.script = [&quoted](Probe& p, int index) {
        if (!index) {
            // Derived from rule 18b; no TradingView reading of these numbers
            // The price including the fee rounds to 110. The share buys one unit.
            quoted = p.default_entry_qty(100);
            CHECK(quoted == 1.0);
            p.strategy_entry("share", true);
        }
        if (index == 1) CHECK(p.position_units() == quoted);
    };
    const auto result = run(probe);
    completed(result);
    CHECK(probe.calls > 1);
}

void round_the_budget_before_subtracting_the_ticket() {
    row = "round_the_budget_before_subtracting_the_ticket";
    Probe probe(QtyType::PERCENT_OF_EQUITY, 100, CommissionType::CASH_PER_ORDER,
                1'000'000'000.0, 0.0, 1'000'000'000.25);
    probe.set_syminfo_mintick(1.0);
    probe.set_syminfo_metadata("qty_step", 0.1);
    probe.script = [](Probe& p, int index) {
        if (index) return;
        // expectation corrected: +/-0.2 -> 0, because the money is rounded before the fee
        // comes off (recorded on TradingView): r(1,000,000,000.25) - 1,000,000,000.
        CHECK(p.default_entry_qty(1.0) == 0.0);
        CHECK(p.default_entry_qty(-1.0) == 0.0);
    };
    completed(run(probe));
    CHECK(probe.calls > 0);

    // Derived from rule 18b and rule 18c; no TradingView reading of these numbers
    Probe edge(QtyType::PERCENT_OF_EQUITY, 100, CommissionType::CASH_PER_ORDER,
               1.0, 0.0, std::nextafter(1.1, 0.0));
    edge.set_syminfo_mintick(1.0);
    edge.script = [](Probe& p, int index) {
        if (!index) CHECK(same_bits(p.default_entry_qty(1.0), 0.1));
    };
    completed(run(edge));
    CHECK(edge.calls > 0);

    Probe short_of_fee(QtyType::PERCENT_OF_EQUITY, 100, CommissionType::CASH_PER_ORDER,
                       2.0, 0.0, 1.0);
    short_of_fee.script = [](Probe& p, int index) {
        if (!index) CHECK(p.default_entry_qty(1.0) == -1.0);
    };
    completed(run(short_of_fee));
    CHECK(short_of_fee.calls > 0);
}

// Recorded on TradingView: a fee per order that takes more than the whole share leaves a size
// below zero and stops the script, whatever the margins. One that takes exactly all of it
// leaves a size of nothing, and the script runs on.
void fee_as_large_as_the_share() {
    for (const double margin : {0.0, 100.0}) {
        for (const bool is_long : {false, true}) {
            for (const double fee : {400.0, 600.0}) {
                row = fee > 400.0 ? "fee_above_the_share" : "fee_of_exactly_the_share";
                Probe probe(QtyType::PERCENT_OF_EQUITY, 100, CommissionType::CASH_PER_ORDER,
                            fee, margin, 400.0);
                probe.script = [is_long](Probe& p, int index) {
                    if (!index) p.strategy_entry("L", is_long);
                };
                const auto result = run(probe);
                if (fee > 400.0) {
                    size_error(result);
                    continue;
                }
                completed(result);
                CHECK(probe.calls > 1);
                CHECK(result.trades.empty());
            }
        }
    }
}
} // namespace
int main() {
    row1_cash_arithmetic_overflow();
    row1_nonfinite_conversion_input();
    row3_nonfinite_equity();
    explicit_quantity_waits_for_negative_limit();
    equity_size_stops_at_negative_limit();
    row7_placement_requirement_overflow();
    keep_finite_explicit_placement_overflow();
    keep_defined_zero_equity();
    share_of_an_equity_below_zero_at_a_price_below_zero();
    nonpositive_margin_price_test();
    finite_boundary_sized_vs_explicit();
    finite_cash_fee_boundary_uses_the_rounded_share();
    signed_query_cuts_whole_steps_after_fees();
    per_contract_fee_keeps_an_exact_step();
    percentage_fee_rounds_the_price_before_division();
    round_the_budget_before_subtracting_the_ticket();
    fee_as_large_as_the_share();
    std::printf("Sizing/margin source: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
