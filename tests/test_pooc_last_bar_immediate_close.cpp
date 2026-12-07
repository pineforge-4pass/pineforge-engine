/*
 * test_pooc_last_bar_immediate_close.cpp — a close placed on the last bar of
 * the range under process_orders_on_close, read back after the run.
 *
 * Under process_orders_on_close the orders a bar's calculation places wait
 * for that bar's close and fill right after the calculation. On the last bar
 * of the range there is no later bar and no later pass to fill them, so a
 * plain close placed there is not filled and the position stays open. A close
 * with immediately = true does not wait: it fills at the call, inside the
 * bar's calculation, so it stands on the last bar too. After the run the
 * script-facing position must read the real book, not a value kept from
 * before the close.
 *
 * GUARD: long "L" entered on the first bar and closed with immediately = true
 * on the second and last bar. After the run the position reads 0.0 and one
 * closed trade is booked.
 * CONTROL: the same run with a plain close (immediately = false) on the last
 * bar. The close is not filled: after the run the position reads 1.0 and no
 * trade is closed.
 * FREEZE: the same run closing on the last bar with the ordinary close of an
 * empty id, strategy_close(""). That call fills at once, inside the bar's
 * calculation, and keeps the script's view of the position at its value from
 * before the close for the rest of that bar. After the run the position must
 * read the real book, 0.0, with one closed trade, not the 1.0 kept on the last
 * bar.
 *
 * Synthetic bars at one flat price and plain numbers; no recorded data.
 */

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"
#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

static bool near(double a, double b, double tol = 1e-9) {
    return std::fabs(a - b) <= tol;
}

static constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

static Bar mk(double c, int64_t ts) {
    Bar b;
    b.open = c; b.high = c; b.low = c; b.close = c;
    b.volume = 1000.0; b.timestamp = ts;
    return b;
}

namespace {

// Fixed qty 1, no commission or slippage, process_orders_on_close. Enters long
// "L" on the first bar. On the second and last bar, while long, it notes the
// position it holds and closes "L", with or without immediately.
class LastBarClose : public pineforge::source::PineStrategyHost {
public:
    explicit LastBarClose(bool immediately) : immediately_(immediately) {
        initial_capital_ = 1'000'000; default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0; commission_value_ = 0.0; slippage_ = 0;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true);
        if (bar_index_ == 1 && signed_position_size() > 0.0) {
            held_at_close_ = signed_position_size();
            if (immediately_) {
                strategy_close("L", {}, kNaN, kNaN, /*immediately=*/true);
            } else {
                strategy_close("L");
            }
        }
    }
    double ssize() const { return signed_position_size(); }
    double held_at_close() const { return held_at_close_; }

private:
    bool immediately_;
    double held_at_close_ = 0.0;
};

void run_two_bars(LastBarClose& s) {
    Bar bars2[2] = { mk(100, 600'000), mk(100, 1'200'000) };  // close on last bar
    s.run(bars2, 2);
    CHECK(s.last_error().empty());
}

// The same setup, closing on the last bar with the ordinary close of an empty
// id, strategy_close(""), which closes the whole position. Under
// process_orders_on_close that call fills at once and keeps the script's view
// of the position at its value from before the close for the rest of the bar.
class LastBarEmptyIdClose : public pineforge::source::PineStrategyHost {
public:
    LastBarEmptyIdClose() {
        initial_capital_ = 1'000'000; default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0; commission_value_ = 0.0; slippage_ = 0;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true);
        if (bar_index_ == 1 && signed_position_size() > 0.0) {
            held_at_close_ = signed_position_size();
            strategy_close("");
        }
    }
    double ssize() const { return signed_position_size(); }
    double held_at_close() const { return held_at_close_; }

private:
    double held_at_close_ = 0.0;
};

void run_two_bars(LastBarEmptyIdClose& s) {
    Bar bars2[2] = { mk(100, 600'000), mk(100, 1'200'000) };  // close on last bar
    s.run(bars2, 2);
    CHECK(s.last_error().empty());
}

}  // namespace

// GUARD. The close with immediately = true fills at the call, inside the last
// bar's calculation; the last-bar rule holds back only the orders that wait
// for the bar's close, so this one stands. The post-run read must show the
// real, flat book.
static void guard_immediate_close_on_last_bar_reads_flat() {
    std::printf("GUARD: POOC immediately=true close on the last bar fills; post-run FLAT\n");
    LastBarClose s(/*immediately=*/true);
    run_two_bars(s);
    CHECK(near(s.held_at_close(), 1.0));   // long when the close was placed
    CHECK(s.trade_count() == 1);           // the close filled
    CHECK(near(s.ssize(), 0.0));   // RED-if-broken: 1.0, the frozen snapshot
}

// CONTROL. A plain close (immediately = false) on the last bar waits for the
// bar's close, and the range has no later pass to fill it, so it is not
// filled: after the run the long is still held and no trade is closed.
static void control_plain_close_on_last_bar_not_filled() {
    std::printf("CONTROL: POOC plain close on the last bar is not filled; post-run LONG\n");
    LastBarClose s(/*immediately=*/false);
    run_two_bars(s);
    CHECK(near(s.held_at_close(), 1.0));   // long when the close was placed
    CHECK(s.trade_count() == 0);           // the close did not fill
    CHECK(near(s.ssize(), 1.0));           // the last-bar rule: the long stays open
}

// FREEZE. The ordinary close with an empty id on the last bar fills at the
// call, inside the calculation, so the last-bar rule lets it stand. The call
// also keeps the script's view of the position at its value from before the
// close for the rest of that bar. After the run that kept view must be gone:
// the read shows the real, flat book.
static void freeze_empty_id_close_on_last_bar_reads_flat() {
    std::printf("FREEZE: POOC strategy_close(\"\") on the last bar fills; post-run FLAT\n");
    LastBarEmptyIdClose s;
    run_two_bars(s);
    CHECK(near(s.held_at_close(), 1.0));   // long when the close was placed
    CHECK(s.trade_count() == 1);           // the close filled
    CHECK(near(s.ssize(), 0.0));   // RED-if-broken: 1.0, the view frozen on the last bar
}

int main() {
    guard_immediate_close_on_last_bar_reads_flat();
    control_plain_close_on_last_bar_not_filled();
    freeze_empty_id_close_on_last_bar_reads_flat();
    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
