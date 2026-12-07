/*
 * test_pooc_last_bar_immediate_close.cpp — a close placed on the last bar of
 * the range under process_orders_on_close, read back after the run.
 *
 * Under process_orders_on_close the orders a bar's calculation places fill
 * at that bar's close, right after the calculation. The range ends before
 * `to`, so its last bar is the bar before `to`, and an order placed there
 * fills at that bar's close like on any other bar. A close with
 * immediately = true fills at the call, inside the calculation. After the
 * run the script-facing position must read the real book, not a value kept
 * from before the close.
 *
 * GUARD: long "L" entered on the first bar and closed with immediately = true
 * on the second and last bar. After the run the position reads 0.0 and one
 * closed trade is booked.
 * FILLS: the same run with a plain close (immediately = false) on the last
 * bar. The close fills at the last bar's close: one closed trade exits on
 * that bar and the position reads 0.0 after the run.
 * CLOSE_ALL: the same run closing on the last bar with strategy_close_all().
 * It fills at the last bar's close the same way.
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

enum class LastBarExit { Immediate, Plain, CloseAll };

// Fixed qty 1, no commission or slippage, process_orders_on_close. Enters long
// "L" on the first bar. On the second and last bar, while long, it notes the
// position it holds and closes it: "L" with or without immediately, or all.
class LastBarClose : public pineforge::source::PineStrategyHost {
public:
    explicit LastBarClose(LastBarExit exit) : exit_(exit) {
        initial_capital_ = 1'000'000; default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0; commission_value_ = 0.0; slippage_ = 0;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true);
        if (bar_index_ == 1 && signed_position_size() > 0.0) {
            held_at_close_ = signed_position_size();
            if (exit_ == LastBarExit::Immediate) {
                strategy_close("L", {}, kNaN, kNaN, /*immediately=*/true);
            } else if (exit_ == LastBarExit::Plain) {
                strategy_close("L");
            } else {
                strategy_close_all();
            }
        }
    }
    double ssize() const { return signed_position_size(); }
    double held_at_close() const { return held_at_close_; }

private:
    LastBarExit exit_;
    double held_at_close_ = 0.0;
};

// One closed trade, entered on bar 0 and exited on the last bar (bar 1) at
// that bar's close, 101 (its open is 100), with no open row left at the end
// of the run.
template <class Host>
static void check_one_trade_closed_on_last_bar(Host& s) {
    CHECK(s.trade_count() == 1);
    if (s.trade_count() != 1) return;
    const Trade& t = s.get_trade(0);
    CHECK(t.entry_bar_index == 0);
    CHECK(t.exit_bar_index == 1);
    CHECK(!t.open_at_end);
    CHECK(near(t.exit_price, 101.0));
}

void run_two_bars(LastBarClose& s) {
    Bar bars2[2] = { mk(100, 600'000), mk(101, 1'200'000) };  // close on last bar
    bars2[1].open = 100.0; bars2[1].low = 100.0;  // the last bar rises 100 -> 101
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
    Bar bars2[2] = { mk(100, 600'000), mk(101, 1'200'000) };  // close on last bar
    bars2[1].open = 100.0; bars2[1].low = 100.0;  // the last bar rises 100 -> 101
    s.run(bars2, 2);
    CHECK(s.last_error().empty());
}

}  // namespace

// GUARD. The close with immediately = true fills at the call, inside the last
// bar's calculation. The post-run read must show the real, flat book.
static void guard_immediate_close_on_last_bar_reads_flat() {
    std::printf("GUARD: POOC immediately=true close on the last bar fills; post-run FLAT\n");
    LastBarClose s(LastBarExit::Immediate);
    run_two_bars(s);
    CHECK(near(s.held_at_close(), 1.0));   // long when the close was placed
    CHECK(s.trade_count() == 1);           // the close filled
    CHECK(near(s.ssize(), 0.0));   // RED-if-broken: 1.0, the frozen snapshot
}

// FILLS. A plain close (immediately = false) on the last bar waits for that
// bar's close and fills there, as on every other bar: the range's last bar
// is a whole bar. One trade closes on it and the book is flat after the run.
// TradingView, measured with an owned script, fills a process-on-close order
// at the close of the last bar before the range end.
static void fills_plain_close_on_last_bar() {
    std::printf("FILLS: POOC plain close on the last bar fills at its close; post-run FLAT\n");
    LastBarClose s(LastBarExit::Plain);
    run_two_bars(s);
    CHECK(near(s.held_at_close(), 1.0));   // long when the close was placed
    check_one_trade_closed_on_last_bar(s); // RED-if-broken: no fill, or an open row
    CHECK(near(s.ssize(), 0.0));
}

// CLOSE_ALL. strategy_close_all() on the last bar fills at that bar's close
// the same way.
static void close_all_on_last_bar_fills() {
    std::printf("CLOSE_ALL: POOC close_all on the last bar fills at its close; post-run FLAT\n");
    LastBarClose s(LastBarExit::CloseAll);
    run_two_bars(s);
    CHECK(near(s.held_at_close(), 1.0));   // long when the close was placed
    check_one_trade_closed_on_last_bar(s); // RED-if-broken: no fill, or an open row
    CHECK(near(s.ssize(), 0.0));
}

// FREEZE. The ordinary close with an empty id on the last bar fills at the
// call, inside the calculation. The call also keeps the script's view of the
// position at its value from before the close for the rest of that bar.
// After the run that kept view must be gone: the read shows the real, flat
// book.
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
    fills_plain_close_on_last_bar();
    close_all_on_last_bar_fills();
    freeze_empty_id_close_on_last_bar_reads_flat();
    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
