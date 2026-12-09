#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

// A strategy.entry buy stop that turns a short into a long is judged once,
// from the bar it was sent from: strategy.equity at that bar's close (the
// open short's entry fee charged, its open profit marked there) against the
// long's quantity times the stop price times the margin, with no commission
// in it. The funds at a later close do not change that judgement. An order
// that equity does not cover never fills while it rests: its first reach
// inside a bar withdraws it, the short stays open, and a later bar that
// opens beyond the stop does not fill it. An order it covers fills in full
// at the stop on whichever bar reaches it; the margin check after that fill,
// the turning commission included, then calls any shortfall at the bar's
// high. A first reach at the opening print is left as before. Owned script
// and bars: margin 100, whole units, a commission per contract (#1525).
namespace {
using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kCapital = 10000.0;
constexpr double kFeePerUnit = 0.5;
constexpr double kShortUnits = 60.0;
constexpr double kOrderClose = 100.0;
constexpr double kStop = 101.0;
constexpr double kFillHigh = 102.0;
constexpr int kOrderBar = 1;
constexpr int kFillBar = 2;
constexpr int kLaterBar = 3;
constexpr int kNoCancel = -1;
constexpr std::int64_t kBarMs = 900'000;

// The short of 60 opens at 100 and pays 30 in fees, so strategy.equity at
// the order bar's close is 10000 - 30 = 9970.
constexpr double kUnfundedLong = 99.0; // 99 x 101 = 9999 > 9970
constexpr double kFundedLong = 98.0;   // 98 x 101 = 9898 <= 9970
// A stop 3.00 above that close: 96 x 103 = 9888 <= 9970 when the order is
// sent. A later close at 102 leaves 9970 - 60 x 2 = 9850, below 9888.
constexpr double kFarStop = 103.0;
constexpr double kFarLong = 96.0;

// Sent at bar 1's close; bar 2 reaches 101 inside the bar (open 100).
const Bar kReachOnNextBar[] = {
    {100.0, 100.0, 100.0, 100.0, 1.0, kBarMs},
    {100.0, 100.0, 100.0, 100.0, 1.0, 2 * kBarMs},
    {100.0, 102.0, 100.0, 101.0, 1.0, 3 * kBarMs},
    {101.0, 101.0, 101.0, 101.0, 1.0, 4 * kBarMs},
};
// Bar 2 stays below 101; bar 3 reaches it inside the bar.
const Bar kReachOnLaterBar[] = {
    {100.0, 100.0, 100.0, 100.0, 1.0, kBarMs},
    {100.0, 100.0, 100.0, 100.0, 1.0, 2 * kBarMs},
    {100.0, 100.0, 99.0, 100.0, 1.0, 3 * kBarMs},
    {100.0, 102.0, 100.0, 101.0, 1.0, 4 * kBarMs},
    {101.0, 101.0, 101.0, 101.0, 1.0, 5 * kBarMs},
};
// Bar 2 reaches 101 inside the bar; bar 3 opens at 102, beyond the stop.
const Bar kReachThenGappedOpen[] = {
    {100.0, 100.0, 100.0, 100.0, 1.0, kBarMs},
    {100.0, 100.0, 100.0, 100.0, 1.0, 2 * kBarMs},
    {100.0, 102.0, 100.0, 100.0, 1.0, 3 * kBarMs},
    {102.0, 103.0, 102.0, 102.0, 1.0, 4 * kBarMs},
    {102.0, 102.0, 102.0, 102.0, 1.0, 5 * kBarMs},
};
// Bar 2 closes at 102, below the stop at 103; bar 3 opens at 102 and reaches
// 103 inside the bar.
const Bar kFundsShortBeforeReach[] = {
    {100.0, 100.0, 100.0, 100.0, 1.0, kBarMs},
    {100.0, 100.0, 100.0, 100.0, 1.0, 2 * kBarMs},
    {100.0, 102.0, 100.0, 102.0, 1.0, 3 * kBarMs},
    {102.0, 104.0, 102.0, 103.0, 1.0, 4 * kBarMs},
    {103.0, 103.0, 103.0, 103.0, 1.0, 5 * kBarMs},
};

struct Case {
    const char* name;
    double long_units;
    double stop;
    int cancel_bar;  // the bar whose close cancels the order, or kNoCancel
    int sample_bar;  // `after` is read at this bar's close, `next` at the one after
    const Bar* bars;
    int bar_count;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.pyramiding = 1;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = kFeePerUnit;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("Short", false, kNaN, kNaN, kShortUnits);
        if (index == kOrderBar) {
            before = signed_position_size();
            strategy_entry("Long", true, kNaN, row_.stop, row_.long_units);
        }
        if (index == row_.cancel_bar) strategy_cancel("Long");
        if (index == row_.sample_bar) after = signed_position_size();
        if (index == row_.sample_bar + 1) next = signed_position_size();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.interval_index() <= kOrderBar) return;
        ++fills_after_send;
        if (fill.request().label == "Long") {
            turn_bar = fill.interval_index();
            turn_price = fill.resolved_price;
            turn_closed = std::abs(fill.closed_units);
            turn_opened = fill.opened_units;
        }
    }

    double before = kNaN, after = kNaN, next = kNaN;
    double turn_price = kNaN, turn_closed = kNaN, turn_opened = kNaN;
    int turn_bar = -1;
    int fills_after_send = 0;

private:
    const Case& row_;
};

bool run_case(const Case& row, Host& host) {
    host.run(row.bars, row.bar_count, "15", "15");
    if (!host.last_error().empty() || host.before != -kShortUnits
        || std::isnan(host.after) || std::isnan(host.next)) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', "
                     "short units %g expected %g, position samples %g and %g expected "
                     "both present\n",
                     row.name, host.last_error().c_str(), host.before, -kShortUnits,
                     host.after, host.next);
        return false;
    }
    return true;
}

int expect(const char* row, const char* what, double actual, double expected) {
    if (std::abs(actual - expected) <= 1e-9) return 0;
    std::fprintf(stderr, "%s: FAIL %s: %g expected %g\n", row, what, actual, expected);
    return 1;
}

// An unfunded order: no fill after it was sent, no trade, the short open.
int expect_withdrawn(const Case& row) {
    Host host(row);
    if (!run_case(row, host)) return 1;
    int failures = 0;
    failures += expect(row.name, "position at the sample bar", host.after, -kShortUnits);
    failures += expect(row.name, "position on the bar after", host.next, -kShortUnits);
    failures += expect(row.name, "fills after the order was sent", host.fills_after_send, 0);
    failures += expect(row.name, "closed trades", host.trade_count(), 0);
    return failures;
}

// A funded order: one fill at the stop on the reach bar, closing the whole
// short and opening the whole long; trade 0 is that short.
int expect_turn_at_stop(const Case& row, int reach_bar) {
    Host host(row);
    if (!run_case(row, host)) return 1;
    int failures = 0;
    failures += expect(row.name, "turn bar", host.turn_bar, reach_bar);
    failures += expect(row.name, "turn price", host.turn_price, row.stop);
    failures += expect(row.name, "turn closed units", host.turn_closed, kShortUnits);
    failures += expect(row.name, "turn opened units", host.turn_opened, row.long_units);
    if (host.trade_count() < 1) {
        std::fprintf(stderr, "%s: NOT COMPARED: closed short, %d trades expected at least 1\n",
                     row.name, host.trade_count());
        return failures + 1;
    }
    const Trade closed = host.get_trade(0);
    failures += expect(row.name, "closed short side", closed.is_long ? 1.0 : 0.0, 0.0);
    failures += expect(row.name, "closed short units", closed.qty, kShortUnits);
    failures += expect(row.name, "closed short entry", closed.entry_price, kOrderClose);
    failures += expect(row.name, "closed short exit", closed.exit_price, row.stop);
    failures += expect(row.name, "closed short exit bar", closed.exit_bar_index, reach_bar);
    return failures;
}

// Guard: main already gives no fill here (precommit_verdict refuses the turn).
// TradingView, measured 2026-12-09: a reached buy stop whose sending bar's equity is below
// its quantity times the stop price does not execute: no fill, no trade, the short open.
int unfunded_turn_leaves_no_fill() {
    const Case row{"unfunded turn", kUnfundedLong, kStop, kFillBar, kFillBar,
                   kReachOnNextBar, 4};
    return expect_withdrawn(row);
}

// TradingView, measured 2026-12-09: at the same stop distance, an order its
// sending bar's equity covers fills in full at the stop: the short closes
// and the whole long opens on that one fill.
int funded_turn_fills_in_full_at_stop() {
    const Case row{"funded turn", kFundedLong, kStop, kFillBar, kFillBar, kReachOnNextBar, 4};
    return expect_turn_at_stop(row, kFillBar);
}

// TradingView, measured 2026-12-09: after that fill the margin check holds
// the turning commission. At the high the long needs 98 x 102 = 9996, and
// equity is 10000 - 60 - 30 - 30 - 49 + 98 = 9929 (the short's loss to the
// stop, its two fees, the long's fee, the long's open profit): 67 short.
// 4 x trunc(67 / 102) is 0, so 1 unit is called, at the bar's high.
int funded_turn_margin_call_at_high() {
    const Case row{"funded turn margin call", kFundedLong, kStop, kFillBar, kFillBar,
                   kReachOnNextBar, 4};
    Host host(row);
    if (!run_case(row, host)) return 1;
    int failures = 0;
    failures += expect(row.name, "position after the stop bar", host.after, kFundedLong - 1.0);
    failures += expect(row.name, "position on the next bar", host.next, kFundedLong - 1.0);
    if (host.trade_count() != 2) {
        std::fprintf(stderr, "%s: NOT COMPARED: margin call, %d trades expected 2\n",
                     row.name, host.trade_count());
        return failures + 1;
    }
    const Trade called = host.get_trade(1);
    failures += expect(row.name, "called side", called.is_long ? 1.0 : 0.0, 1.0);
    failures += expect(row.name, "called units", called.qty, 1.0);
    failures += expect(row.name, "called entry", called.entry_price, kStop);
    failures += expect(row.name, "called price", called.exit_price, kFillHigh);
    failures += expect(row.name, "called bar", called.exit_bar_index, kFillBar);
    return failures;
}

// Guard: main already gives no fill here (precommit_verdict refuses the turn).
// TradingView, measured 2026-12-09: an order unfunded on its sending bar stays unfilled
// when its stop is first reached on a later bar; the short stays open.
int unfunded_turn_first_reached_later() {
    const Case row{"unfunded turn reached later", kUnfundedLong, kStop, kNoCancel, kLaterBar,
                   kReachOnLaterBar, 5};
    return expect_withdrawn(row);
}

// Guard: main already gives no fill here (precommit_verdict refuses the turn).
// TradingView, measured 2026-12-09: an order unfunded on its sending bar, reached inside a
// bar and then met by a later bar that opens beyond the stop, fills on neither; short open.
int unfunded_turn_reached_then_gapped_open() {
    const Case row{"unfunded turn then gapped open", kUnfundedLong, kStop, kNoCancel,
                   kLaterBar, kReachThenGappedOpen, 5};
    return expect_withdrawn(row);
}

// TradingView, measured 2026-12-09: an order funded on its sending bar fills
// at its stop on a later reach bar, even though the funds at the close
// before that bar no longer cover it; there is no second check at the reach.
int funded_turn_fills_after_funds_turn_short() {
    const Case row{"funded turn after funds turn short", kFarLong, kFarStop, kNoCancel,
                   kLaterBar, kFundsShortBeforeReach, 5};
    return expect_turn_at_stop(row, kLaterBar);
}
} // namespace

int main() {
    int failures = 0;
    failures += unfunded_turn_leaves_no_fill();
    failures += funded_turn_fills_in_full_at_stop();
    failures += funded_turn_margin_call_at_high();
    failures += unfunded_turn_first_reached_later();
    failures += unfunded_turn_reached_then_gapped_open();
    failures += funded_turn_fills_after_funds_turn_short();
    return failures ? 1 : 0;
}
