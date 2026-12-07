/*
 * test_range_end_order_not_filled.cpp — an order the script places in the
 * calculation of the final bar of the range is not filled on that bar.
 *
 * Under process_orders_on_close the engine offers the orders a bar's
 * calculation placed at that bar's close, right after the calculation. On
 * the final bar of the range TradingView has no later bar and no later pass
 * to fill them: the position such an order would close stays open and is
 * marked at the range end as before, and the position it would open does not
 * exist. Rows R1-R3 pin that rule for three order shapes. Rows G1-G3 pin what
 * stays as before: the same orders one bar earlier, a run without
 * process_orders_on_close, and a position opened before the final bar with
 * no order on the final bar.
 *
 * Synthetic daily bars and invented prices; no recorded data.
 */

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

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

#define CHECK_NEAR(a, b, tol)                                                  \
    do {                                                                       \
        double _a = (a), _b = (b);                                             \
        if (!(std::fabs(_a - _b) <= (tol))) {                                  \
            std::printf("  FAIL  %s:%d  %s == %.10f, expected %.10f\n",        \
                        __FILE__, __LINE__, #a, _a, _b);                       \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

static Bar mk_bar(int64_t ts, double o, double h, double l, double c) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c;
    b.volume = 1.0; b.timestamp = ts;
    return b;
}

namespace {

constexpr int64_t kDay = 86'400'000;

// Four daily bars, labels (i + 1) * kDay; bar 3 is the final bar of the range.
// A short entered on bar 1 fills at bar 1's close (102.00) under
// process_orders_on_close and at bar 2's open (also 102.00) without it. Bar 2
// closes at 101.00 and the final bar at 98.00.
std::vector<Bar> daily_bars() {
    std::vector<Bar> bars;
    bars.push_back(mk_bar(1 * kDay, 100.00, 101.00, 99.00, 100.00));
    bars.push_back(mk_bar(2 * kDay, 100.00, 103.00, 99.00, 102.00));
    bars.push_back(mk_bar(3 * kDay, 102.00, 104.00, 100.00, 101.00));
    bars.push_back(mk_bar(4 * kDay, 101.00, 102.00, 97.00, 98.00));
    return bars;
}

// Scripted probe, one character per bar: 'S' enters short; 'L' enters long;
// 'R' enters long and then closes the short, in that order (a reversal);
// 'C' closes the short; '.' does nothing. Fixed qty 1, no commission or
// slippage, 1x margin.
class Probe final : public source::PineStrategyHost {
public:
    Probe(bool process_orders_on_close, const char* script) : script_(script) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = process_orders_on_close;
        config.calc_on_order_fills = false;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i < 0 || i >= static_cast<int>(script_.size())) return;
        switch (script_[static_cast<std::size_t>(i)]) {
            case 'S': strategy_entry("S", false); break;
            case 'L': strategy_entry("L", true); break;
            case 'R':
                strategy_entry("L", true);
                strategy_close("S");
                break;
            case 'C': strategy_close("S"); break;
            default: break;
        }
    }

    double units() const { return live_position_size(); }
    const auto& range_end_rows() const { return range_end_trades_; }

private:
    std::string script_;
};

void run_probe(Probe& probe) {
    const std::vector<Bar> bars = daily_bars();
    probe.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(probe.last_error().empty());
}

// The short entered on entry_bar is still open after the final bar, and the
// range end marks it at the final close: entry 102.00, exit 98.00, profit 4.00
// on qty 1. No closed trade, no long anywhere in the report.
void check_short_marked_at_range_end(const Probe& probe, int entry_bar) {
    CHECK(probe.trade_count() == 0);
    CHECK_NEAR(probe.units(), -1.0, 1e-12);
    CHECK(probe.range_end_rows().size() == 1);
    if (probe.range_end_rows().size() == 1) {
        const Trade& row = probe.range_end_rows()[0];
        CHECK(row.open_at_end);
        CHECK(!row.is_long);
        CHECK_NEAR(row.qty, 1.0, 1e-12);
        CHECK_NEAR(row.entry_price, 102.00, 1e-9);
        CHECK(row.entry_bar_index == entry_bar);
        CHECK_NEAR(row.exit_price, 98.00, 1e-9);
        CHECK(row.exit_bar_index == 3);
        CHECK_NEAR(row.pnl, 4.00, 1e-9);
    }
    ReportC report{};
    probe.fill_report(&report);
    CHECK(report.total_trades == 1);
    CHECK(report.trades_len == 1);
    if (report.trades_len == 1 && report.trades != nullptr) {
        CHECK(report.trades[0].open_at_end == 1);
        CHECK(report.trades[0].is_long == 0);
        CHECK_NEAR(report.trades[0].exit_price, 98.00, 1e-9);
    }
    BacktestEngine::free_report(&report);
}

}  // namespace

// R1. Recorded TradingView trade list of a parity probe: no fill on the final
// bar. A reversal placed there (strategy.entry long, then strategy.close of
// the short) leaves the short open, marked at the range end, and opens no long.
static void row_reversal_on_final_bar_not_filled() {
    std::printf("-- R1: a reversal placed on the final bar is not filled --\n");
    Probe probe(/*process_orders_on_close=*/true, ".S.R");
    run_probe(probe);
    check_short_marked_at_range_end(probe, 1);
}

// R2. Recorded TradingView trade list of a parity probe: no fill on the final
// bar. An entry placed there from a flat book opens no position, so the range
// end has nothing to mark.
static void row_entry_on_final_bar_not_filled() {
    std::printf("-- R2: an entry placed on the final bar is not filled --\n");
    Probe probe(/*process_orders_on_close=*/true, "...L");
    run_probe(probe);
    CHECK(probe.trade_count() == 0);
    CHECK_NEAR(probe.units(), 0.0, 1e-12);
    CHECK(probe.range_end_rows().empty());
    ReportC report{};
    probe.fill_report(&report);
    CHECK(report.total_trades == 0);
    CHECK(report.trades_len == 0);
    BacktestEngine::free_report(&report);
}

// R3. Recorded TradingView trade list of a parity probe: no fill on the final
// bar. A close placed there leaves the short open, marked at the range end.
static void row_close_on_final_bar_not_filled() {
    std::printf("-- R3: a close placed on the final bar is not filled --\n");
    Probe probe(/*process_orders_on_close=*/true, ".S.C");
    run_probe(probe);
    check_short_marked_at_range_end(probe, 1);
}

// G1. Unchanged: the same reversal one bar before the final bar fills at that
// bar's close (101.00), and the long it opens is marked at the range end.
static void guard_reversal_one_bar_earlier_fills() {
    std::printf("-- G1: a reversal one bar before the final bar fills there --\n");
    Probe probe(/*process_orders_on_close=*/true, ".SR.");
    run_probe(probe);
    CHECK(probe.trade_count() == 1);
    if (probe.trade_count() == 1) {
        const Trade closed = probe.get_trade(0);
        CHECK(!closed.is_long);
        CHECK(!closed.open_at_end);
        CHECK_NEAR(closed.entry_price, 102.00, 1e-9);
        CHECK(closed.entry_bar_index == 1);
        CHECK_NEAR(closed.exit_price, 101.00, 1e-9);
        CHECK(closed.exit_bar_index == 2);
        CHECK_NEAR(closed.pnl, 1.00, 1e-9);
    }
    CHECK_NEAR(probe.units(), 1.0, 1e-12);
    CHECK(probe.range_end_rows().size() == 1);
    if (probe.range_end_rows().size() == 1) {
        const Trade& row = probe.range_end_rows()[0];
        CHECK(row.open_at_end);
        CHECK(row.is_long);
        CHECK_NEAR(row.qty, 1.0, 1e-12);
        CHECK_NEAR(row.entry_price, 101.00, 1e-9);
        CHECK(row.entry_bar_index == 2);
        CHECK_NEAR(row.exit_price, 98.00, 1e-9);
        CHECK(row.exit_bar_index == 3);
        CHECK_NEAR(row.pnl, -3.00, 1e-9);
    }
    ReportC report{};
    probe.fill_report(&report);
    CHECK(report.total_trades == 2);
    CHECK(report.trades_len == 2);
    BacktestEngine::free_report(&report);
}

// G2. Unchanged: without process_orders_on_close an order placed on the final
// bar waits for the next bar's open, which the range does not have, so it is
// not filled either; the short entered at bar 2's open is marked at the end.
static void guard_without_process_orders_on_close() {
    std::printf("-- G2: without process_orders_on_close the final bar fills nothing --\n");
    Probe probe(/*process_orders_on_close=*/false, ".S.R");
    run_probe(probe);
    check_short_marked_at_range_end(probe, 2);
}

// G3. Unchanged: a short opened before the final bar, with no order on the
// final bar, is marked at the range end at the final close.
static void guard_open_trade_marked_at_range_end() {
    std::printf("-- G3: an open trade with no order on the final bar is marked --\n");
    Probe probe(/*process_orders_on_close=*/true, ".S..");
    run_probe(probe);
    check_short_marked_at_range_end(probe, 1);
}

int main() {
    row_reversal_on_final_bar_not_filled();
    row_entry_on_final_bar_not_filled();
    row_close_on_final_bar_not_filled();
    guard_reversal_one_bar_earlier_fills();
    guard_without_process_orders_on_close();
    guard_open_trade_marked_at_range_end();
    std::printf("%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
