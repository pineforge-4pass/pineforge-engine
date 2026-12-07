/*
 * test_stop_reversal_and_old_stop_leg_at_one_point.cpp
 *
 * A long's own stop exit leg and an opposite short stop entry rest at one
 * price, and the bar reaches that price inside its path (not at the open).
 * TradingView fills the short entry first, as a reversal: it closes the
 * long and opens a short of the entry's own size. The long's stop leg,
 * sized when it was placed, then fills at the same price and opens a
 * second short lot of the same size. At full margin the doubled book is
 * over its margin at that print, and one margin call there liquidates the
 * whole book: both short lots close at the fill price. Nothing fills at a
 * later point of the bar's path.
 *
 * Invented numbers: equity 10000, point value 10, tick 1, qty step 1,
 * default quantity 100% of equity, margin 100 on both sides. The long of
 * 10 fills at 99. The short entry (10, so a reversal of 20) and the long's
 * stop leg rest at 95. The event bar opens at its high 97, trades down to
 * 95 and closes at 97 (path open, high, low, close). After the reversal at
 * 95 the equity is 9600 and the doubled short of 20 needs 19000, so the
 * call takes the whole book at 95.
 */

#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);    \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

static bool near(double a, double b, double tol = 1e-6) {
    return std::fabs(a - b) < tol;
}

namespace {

static constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

static Bar mk_bar(int64_t ts, double o, double h, double l, double c, double v) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c; b.volume = v; b.timestamp = ts;
    return b;
}

class ReversalProbe : public pineforge::source::PineStrategyHost {
public:
    ReversalProbe() {
        attach_pine_execution_adapter();
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_pointvalue(10.0);
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
    }

    std::string entry_id(int i) const { return closed_trade_entry_id(i); }
    std::string exit_comment(int i) const { return closed_trade_exit_comment(i); }
    double exit_price(int i) const { return closed_trade_exit_price(i); }
    double entry_price(int i) const { return closed_trade_entry_price(i); }
    double trade_size(int i) const { return closed_trade_size(i); }
    int exit_bar(int i) const { return closed_trade_exit_bar_index(i); }
    double position_size() const { return signed_position_size(); }

    void on_source_bar(const Bar& /*bar*/) override {
        const int index = pine_bar_index();
        if (index == 0) {
            // Market long at the default quantity; fills at bar 1's open.
            strategy_entry("L", true);
        } else if (index == 1) {
            // While long: the opposite stop entry first, then the long's
            // bracket, whose stop leg rests at the same level.
            strategy_entry("S", false, kNaN, /*stop=*/95.0);
            strategy_exit("X", "L", /*limit=*/120.0, /*stop=*/95.0);
        }
    }
};

static int margin_call_rows(const ReversalProbe& eng) {
    int count = 0;
    for (int i = 0; i < eng.trade_count(); ++i) {
        if (eng.exit_comment(i) == std::string("Margin call")) ++count;
    }
    return count;
}

static void test_reversal_fills_before_old_stop_leg_and_call_takes_the_fill_print() {
    std::printf("test_reversal_fills_before_old_stop_leg_and_call_takes_the_fill_print\n");
    std::vector<Bar> bars = {
        mk_bar(1000, 99.0, 99.0, 99.0, 99.0, 1.0),   // 0: signal
        mk_bar(2000, 99.0, 100.0, 98.0, 99.0, 1.0),  // 1: long fills, orders placed
        mk_bar(3000, 97.0, 97.0, 95.0, 97.0, 1.0),   // 2: both stops reached at the low
    };

    ReversalProbe eng;
    eng.run(bars.data(), (int)bars.size());

    CHECK(eng.trade_count() == 3);
    // 1. The reversal fill closes the long at the level.
    CHECK(eng.entry_id(0) == std::string("L"));
    CHECK(near(eng.trade_size(0), 10.0));
    CHECK(near(eng.exit_price(0), 95.0));
    CHECK(eng.exit_bar(0) == 2);
    // ...and opens the first short lot, of the entry's own size.
    CHECK(eng.entry_id(1) == std::string("S"));
    CHECK(near(eng.trade_size(1), -10.0));
    CHECK(near(eng.entry_price(1), 95.0));
    // 2. The old stop leg's fill opens the second short lot at the level.
    CHECK(near(eng.trade_size(2), -10.0));
    CHECK(near(eng.entry_price(2), 95.0));
    // 3. One margin call takes the whole book at the level's print.
    CHECK(margin_call_rows(eng) == 2);
    CHECK(near(eng.exit_price(1), 95.0));
    CHECK(near(eng.exit_price(2), 95.0));
    CHECK(eng.exit_bar(1) == 2);
    CHECK(eng.exit_bar(2) == 2);
    // 4. Nothing fills at a later point of the bar's path.
    for (int i = 0; i < eng.trade_count(); ++i) CHECK(near(eng.exit_price(i), 95.0));
    CHECK(near(eng.position_size(), 0.0));
}

}  // namespace

int main() {
    std::printf("=== test_stop_reversal_and_old_stop_leg_at_one_point ===\n");

    test_reversal_fills_before_old_stop_leg_and_call_takes_the_fill_print();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return (tests_failed > 0) ? 1 : 0;
}
