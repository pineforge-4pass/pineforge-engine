/*
 * test_fx_excursion_percent_two_factors.cpp -- a trade's run-up percent and
 * drawdown percent stay the ratio of its price extreme to its entry cost
 * (entry price x quantity) when the account factor changes while the trade is
 * open, both for the open trade and for the closed trade.
 *
 * The account-currency run-up and drawdown take each bar's excursion at that
 * bar's factor; the row test_fx_excursion_per_bar_factor owns those values.
 * The percent reads do not take a bar's factor: the open read divides the
 * extreme in price units by the entry cost in price units, and the closed
 * read divides the row's extreme, converted once at the exit factor, by the
 * entry cost in price units. A factor change under an open trade must
 * therefore leave the extreme they divide where the kernel sampled it.
 *
 * Scenario (one-minute chart, no magnifier, long 10, no commission, point
 * value 1, margin off):
 *   bar 0  flat 100                         the script enters long 10
 *   bar 1  flat 100                         the entry fills at the open, 100
 *   bar 2  open 100 high 120 low 90 close 100       factor 2.0
 *   bar 3  open 100 high 108 low 97 close 100       factor 1.0; the script
 *                                                   reads the open trade's
 *                                                   percents, then closes it
 *   bar 4  flat 100                         the close fills at the open, 100;
 *                                           the script reads the closed
 *                                           trade's percents
 *   bar 5  flat 100                         the script reads them again
 *   bar 6  flat 100
 *   served rate: 2.0 from bar 0, 1.0 from bar 3's open.
 *
 * Hand computation (entry cost = 100 * 10 = 1000):
 *   run-up extreme   = max(bar 2: (120 - 100) * 10 = 200,
 *                          bar 3: (108 - 100) * 10 =  80,
 *                          exit:  (100 - 100) * 10 =   0) = 200
 *   drawdown extreme = max(bar 2: (100 - 90) * 10 = 100,
 *                          bar 3: (100 - 97) * 10 =  30,
 *                          exit:  0)                       = 100
 *   run-up percent   = 200 / 1000 * 100 = 20
 *   drawdown percent = 100 / 1000 * 100 = 10
 * The open trade read on bar 3 has the same two extremes (bar 3 adds no
 * larger excursion), so it reads 20 and 10 too. The exit factor is 1.0, so
 * the closed trade's percent, which divides the account-currency extreme by
 * the entry cost, is the same ratio: 20 and 10, read on the exit bar and on
 * the bar after it.
 *
 * Why it is red without the percent fix: when bar 3 opens at factor 1.0, the
 * per-bar factor rule re-expresses the open lot's carried extremes in the new
 * factor's units (multiplied by 2.0 / 1.0), so they carry 400 and 200. The
 * percent reads divided those by the entry cost and reported 40 and 20,
 * twice the ratio, for the open trade and for the closed one. The fix reads
 * the kernel's never re-expressed copy of the extremes instead, here 200 and
 * 100.
 *
 * The four shapes after it (A1, A2, B1, B2) trade the same lot under a factor
 * change and then reach an extreme after it, where dividing the re-expressed
 * extreme by the product of its re-expressions is wrong too: there the
 * re-expressed extreme comes from one bar and the as-sampled extreme from
 * another, and only the copy the kernel sampled gives the ratio. Each shape's
 * comment carries its own arithmetic, then the two wrong values: the
 * re-expressed extreme read as it stands, and the same divided by the
 * product.
 */

#include <cstdint>
#include <cstdio>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"
#include "fx_chart_bar_factor_fixture.hpp"

using namespace pineforge;
using namespace fx_rows;

namespace {

// What the script read: the open trade's size and percents, and the closed
// trade's percents and exit price on the exit bar and on the bar after it.
// NaN where a read did not happen.
struct PercentReads {
    double open_size = kNaN;
    double open_runup = kNaN;
    double open_drawdown = kNaN;
    double closed_runup_exit_bar = kNaN;
    double closed_drawdown_exit_bar = kNaN;
    double closed_runup_next_bar = kNaN;
    double closed_drawdown_next_bar = kNaN;
    double exit_price = kNaN;
};

class Host : public pineforge::source::PineStrategyHost {
public:
    Host() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 10.0;
        commission_value_ = 0.0;
        margin_long_ = 0.0;
        margin_short_ = 0.0;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int calc = calcs_++;
        if (calc == 0) strategy_entry("L", true, kNaN, kNaN, 10.0);
        if (calc == 3) {
            reads.open_size = open_trade_size(0);
            reads.open_runup = open_trade_max_runup_percent(0);
            reads.open_drawdown = open_trade_max_drawdown_percent(0);
            strategy_close("L");
        }
        if (calc == 4 && trade_count() == 1) {
            reads.closed_runup_exit_bar = closed_trade_max_runup_percent(0);
            reads.closed_drawdown_exit_bar = closed_trade_max_drawdown_percent(0);
        }
        if (calc == 5 && trade_count() == 1) {
            reads.closed_runup_next_bar = closed_trade_max_runup_percent(0);
            reads.closed_drawdown_next_bar = closed_trade_max_drawdown_percent(0);
        }
    }

    PercentReads reads;

private:
    int calcs_ = 0;
};

void percents_keep_the_price_ratio_across_a_factor_change() {
    std::vector<Bar> bars;
    bars.push_back(flat_at(0, 100.0));
    bars.push_back(flat_at(1, 100.0));
    bars.push_back(bar_at(2, 100.0, 120.0, 90.0, 100.0));
    bars.push_back(bar_at(3, 100.0, 108.0, 97.0, 100.0));
    bars.push_back(flat_at(4, 100.0));
    bars.push_back(flat_at(5, 100.0));
    bars.push_back(flat_at(6, 100.0));

    const std::int64_t fx_ts[] = {0, 3 * kMinute};
    const double fx_rate[] = {2.0, 1.0};

    Host host;
    FX_CHECK(host.set_account_currency_fx_series(fx_ts, fx_rate, 2));
    run_plain(host, bars);
    require_completed(host);
    FX_CHECK(host.trade_count() == 1);

    near("open trade size on bar 3", host.reads.open_size, 10.0);
    near("open run-up percent on bar 3", host.reads.open_runup, 20.0);
    near("open drawdown percent on bar 3", host.reads.open_drawdown, 10.0);
    near("closed run-up percent on the exit bar", host.reads.closed_runup_exit_bar, 20.0);
    near("closed drawdown percent on the exit bar", host.reads.closed_drawdown_exit_bar, 10.0);
    near("closed run-up percent on the next bar", host.reads.closed_runup_next_bar, 20.0);
    near("closed drawdown percent on the next bar", host.reads.closed_drawdown_next_bar, 10.0);
}

// How a shape's trade ends after the factor change at bar 3's open: closed
// by the script on bar 4 (the close fills at bar 5's open), or by an exit
// order placed on bar 3 that fills inside bar 4 (a limit at 125 or a stop at
// 85).
enum class Ending { ScriptCloseOnBarFour, LimitExitInBarFour, StopExitInBarFour };

// The lot of every shape: the script enters long 10 on bar 0, and the entry
// fills at bar 1's open, 100 (entry cost 100 * 10 = 1000). A script close
// reads the open trade's size and percents on bar 4 before it closes, and
// the closed trade's percents and exit price on bar 5, the exit bar. An exit
// order is placed on bar 3, and the closed trade is read on bar 4, the exit
// bar.
class ShapeHost : public pineforge::source::PineStrategyHost {
public:
    explicit ShapeHost(Ending ending) : ending_(ending) {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 10.0;
        commission_value_ = 0.0;
        margin_long_ = 0.0;
        margin_short_ = 0.0;
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int calc = calcs_++;
        if (calc == 0) strategy_entry("L", true, kNaN, kNaN, 10.0);
        const int exit_calc = (ending_ == Ending::ScriptCloseOnBarFour) ? 5 : 4;
        if (ending_ == Ending::ScriptCloseOnBarFour && calc == 4) {
            reads.open_size = open_trade_size(0);
            reads.open_runup = open_trade_max_runup_percent(0);
            reads.open_drawdown = open_trade_max_drawdown_percent(0);
            strategy_close("L");
        }
        if (ending_ == Ending::LimitExitInBarFour && calc == 3)
            strategy_exit("X", "L", 125.0, kNaN);
        if (ending_ == Ending::StopExitInBarFour && calc == 3)
            strategy_exit("X", "L", kNaN, 85.0);
        if (calc == exit_calc && trade_count() == 1) {
            reads.closed_runup_exit_bar = closed_trade_max_runup_percent(0);
            reads.closed_drawdown_exit_bar = closed_trade_max_drawdown_percent(0);
            reads.exit_price = closed_trade_exit_price(0);
        }
    }

    PercentReads reads;

private:
    Ending ending_;
    int calcs_ = 0;
};

// Bars 0 and 1 flat at 100, bar 2 open 100 high 120 low 90 close 100 (run-up
// (120 - 100) * 10 = 200, drawdown (100 - 90) * 10 = 100 under the first
// factor), bar 3 flat at 100 (the factor changes at its open), the given bar
// 4, then bars 5 and 6 flat at 100.
PercentReads run_shape(Ending ending, const Bar& bar_four, double first_factor,
                       double second_factor) {
    std::vector<Bar> bars;
    bars.push_back(flat_at(0, 100.0));
    bars.push_back(flat_at(1, 100.0));
    bars.push_back(bar_at(2, 100.0, 120.0, 90.0, 100.0));
    bars.push_back(flat_at(3, 100.0));
    bars.push_back(bar_four);
    bars.push_back(flat_at(5, 100.0));
    bars.push_back(flat_at(6, 100.0));

    const std::int64_t fx_ts[] = {0, 3 * kMinute};
    const double fx_rate[] = {first_factor, second_factor};

    ShapeHost host(ending);
    FX_CHECK(host.set_account_currency_fx_series(fx_ts, fx_rate, 2));
    run_plain(host, bars);
    require_completed(host);
    FX_CHECK(host.trade_count() == 1);
    return host.reads;
}

// Shape A1: the factor falls from 2.0 to 1.0 at bar 3's open, and bar 4
// (open 100 high 130 low 85 close 100) reaches beyond bar 2's extremes in
// price but not in account value.
//   run-up extreme   = max(bar 2: 200, bar 4: (130 - 100) * 10 = 300,
//                          exit at 100: 0) = 300
//   drawdown extreme = max(bar 2: 100, bar 4: (100 - 85) * 10 = 150,
//                          exit: 0) = 150
//   open percents on bar 4 = 300 / 1000 * 100 = 30 and 150 / 1000 * 100 = 15
//   closed percents        = 300 * 1.0 / 1000 * 100 = 30
//                            and 150 * 1.0 / 1000 * 100 = 15 (exit factor 1.0)
// The re-expressed extremes carry 200 * 2.0 = 400 and 100 * 2.0 = 200 from
// bar 3's open, and bar 4's 300 and 150 do not exceed them: read as they
// stand they give 40 and 20, open and closed; divided by the product 2.0 they
// give 20 and 10. Both miss 30 and 15.
void percents_take_a_later_larger_extreme_after_a_falling_factor() {
    const PercentReads reads = run_shape(Ending::ScriptCloseOnBarFour,
                                         bar_at(4, 100.0, 130.0, 85.0, 100.0), 2.0, 1.0);
    near("A1 open trade size on bar 4", reads.open_size, 10.0);
    near("A1 open run-up percent on bar 4", reads.open_runup, 30.0);
    near("A1 open drawdown percent on bar 4", reads.open_drawdown, 15.0);
    near("A1 exit price", reads.exit_price, 100.0);
    near("A1 closed run-up percent", reads.closed_runup_exit_bar, 30.0);
    near("A1 closed drawdown percent", reads.closed_drawdown_exit_bar, 15.0);
}

// Shape A2: the factor rises from 1.0 to 2.0 at bar 3's open, and bar 4
// (open 100 high 115 low 92 close 100) stays inside bar 2's extremes in price
// but not in account value.
//   run-up extreme   = max(bar 2: 200, bar 4: (115 - 100) * 10 = 150,
//                          exit at 100: 0) = 200
//   drawdown extreme = max(bar 2: 100, bar 4: (100 - 92) * 10 = 80,
//                          exit: 0) = 100
//   open percents on bar 4 = 200 / 1000 * 100 = 20 and 100 / 1000 * 100 = 10
//   closed percents        = 200 * 2.0 / 1000 * 100 = 40
//                            and 100 * 2.0 / 1000 * 100 = 20 (exit factor 2.0)
// The re-expressed extremes carry 200 * 0.5 = 100 and 100 * 0.5 = 50 from
// bar 3's open, and bar 4 raises them to 150 and 80: read as they stand they
// give open 15 and 8, closed 150 * 2.0 / 1000 * 100 = 30 and
// 80 * 2.0 / 1000 * 100 = 16; divided by the product 0.5 they give open 30
// and 16, closed 60 and 32.
void percents_keep_an_earlier_extreme_after_a_rising_factor() {
    const PercentReads reads = run_shape(Ending::ScriptCloseOnBarFour,
                                         bar_at(4, 100.0, 115.0, 92.0, 100.0), 1.0, 2.0);
    near("A2 open trade size on bar 4", reads.open_size, 10.0);
    near("A2 open run-up percent on bar 4", reads.open_runup, 20.0);
    near("A2 open drawdown percent on bar 4", reads.open_drawdown, 10.0);
    near("A2 exit price", reads.exit_price, 100.0);
    near("A2 closed run-up percent", reads.closed_runup_exit_bar, 40.0);
    near("A2 closed drawdown percent", reads.closed_drawdown_exit_bar, 20.0);
}

// Shape B1: the factor falls from 2.0 to 1.0 at bar 3's open, and a limit
// exit at 125 placed on bar 3 fills inside bar 4 (open 100 high 126 low 99
// close 100), beyond bar 2's run-up in price.
//   run-up extreme   = max(bar 2: 200, the fill: (125 - 100) * 10 = 250) = 250
//   drawdown extreme = max(bar 2: 100, bar 4 before the fill: at most
//                          (100 - 99) * 10 = 10) = 100
//   closed percents  = 250 * 1.0 / 1000 * 100 = 25
//                      and 100 * 1.0 / 1000 * 100 = 10 (exit factor 1.0)
// Either path order inside bar 4 gives these: the fill bounds the run-up,
// and bar 4's low adds at most 10 to a drawdown of 100. The re-expressed
// extremes carry 400 and 200, and the row takes max(400, 250) = 400 and
// max(200, -250) = 200: read as they stand they give 40 and 20; divided by
// the product 2.0 they give 20 and 10, and the run-up misses 25.
void percents_take_a_limit_fill_beyond_the_extreme_after_a_factor_change() {
    const PercentReads reads = run_shape(Ending::LimitExitInBarFour,
                                         bar_at(4, 100.0, 126.0, 99.0, 100.0), 2.0, 1.0);
    near("B1 exit price", reads.exit_price, 125.0);
    near("B1 closed run-up percent", reads.closed_runup_exit_bar, 25.0);
    near("B1 closed drawdown percent", reads.closed_drawdown_exit_bar, 10.0);
}

// Shape B2: the factor falls from 2.0 to 1.0 at bar 3's open, and a stop exit
// at 85 placed on bar 3 fills inside bar 4 (open 100 high 101 low 80 close
// 90), beyond bar 2's drawdown in price.
//   run-up extreme   = max(bar 2: 200, bar 4 before the fill: at most
//                          (101 - 100) * 10 = 10,
//                          the fill: (85 - 100) * 10 = -150) = 200
//   drawdown extreme = max(bar 2: 100, the fill: (100 - 85) * 10 = 150) = 150
//   closed percents  = 200 * 1.0 / 1000 * 100 = 20
//                      and 150 * 1.0 / 1000 * 100 = 15 (exit factor 1.0)
// Either path order inside bar 4 gives these: the fill bounds the drawdown,
// and bar 4's high adds at most 10 to a run-up of 200. The re-expressed
// extremes carry 400 and 200, and the row takes 400 and max(200, 150) = 200:
// read as they stand they give 40 and 20; divided by the product 2.0 they
// give 20 and 10, and the drawdown misses 15.
void percents_take_a_stop_fill_beyond_the_extreme_after_a_factor_change() {
    const PercentReads reads = run_shape(Ending::StopExitInBarFour,
                                         bar_at(4, 100.0, 101.0, 80.0, 90.0), 2.0, 1.0);
    near("B2 exit price", reads.exit_price, 85.0);
    near("B2 closed run-up percent", reads.closed_runup_exit_bar, 20.0);
    near("B2 closed drawdown percent", reads.closed_drawdown_exit_bar, 15.0);
}

}  // namespace

int main() {
    std::printf("-- run-up and drawdown percents keep the price ratio across a factor change\n");
    percents_keep_the_price_ratio_across_a_factor_change();
    std::printf("-- A1: a later, larger price extreme after a falling factor\n");
    percents_take_a_later_larger_extreme_after_a_falling_factor();
    std::printf("-- A2: an earlier price extreme kept after a rising factor\n");
    percents_keep_an_earlier_extreme_after_a_rising_factor();
    std::printf("-- B1: a limit fill beyond the extreme after a factor change\n");
    percents_take_a_limit_fill_beyond_the_extreme_after_a_factor_change();
    std::printf("-- B2: a stop fill beyond the extreme after a factor change\n");
    percents_take_a_stop_fill_beyond_the_extreme_after_a_factor_change();
    return finish("excursion percents across a factor change");
}
