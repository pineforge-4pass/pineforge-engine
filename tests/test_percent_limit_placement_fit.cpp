// Engine issue 1270: a default percent-of-equity order is sized when its call
// places it. A market order, or a limit that is marketable at its call, is
// sized on the order bar's close on its nearest tick, taken from the close's
// own double with no decimal tie rule: 9.575, whose double is under the half
// of its tick, is on 9.57, and 19.975, whose double is over it, on 20.00. A
// resting LIMIT entry is sized on its limit, is refused when that size at the
// rounded close does not fit the equity, and keeps that size when it fills,
// at its limit on a touch or at an open better than its limit.
//
// Every bar and price here is invented; no TradingView value is restated.
// Each expectation follows from the rule its row comment names, never from
// what either code path prints. A row's declared percentage is test data.
// All rows are at full margin, and every entry is long except H1s, M1s, M2s, the short base
// of P2 / P4 and the short entry of P2s. A short entry keeps the existing sizing: M1s, M2s
// and P2s pin that. The rows before the P rows are from flat
// and without commission. A resting limit filled at an open better than its limit has row
// H2 here; its other rows are in test_pending_entry_amount.cpp and
// test_declared_zero_entry_budget.cpp. The P rows fill a resting limit as a same-side add
// to, or as a reversal of, an open fixed-size position, with and without a cash commission
// per order (engine issue 1346).

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;

constexpr double market = std::numeric_limits<double>::quiet_NaN();

Bar bar(int index, double open, double high, double low, double close) {
    constexpr std::int64_t start = 1'704'067'200'000LL;
    return {open, high, low, close, 1000.0, start + 60'000LL * index};
}

Bar flat(int index, double price) { return bar(index, price, price, price, price); }

enum class Issue { Once, EveryBarWhileFlat };

struct Shape {
    double capital;
    double tick;
    double limit;        // `market` for an order without a price
    Issue issue;
    int first_call_bar;  // the bar whose close makes the first call
    int close_bar;       // the bar whose close asks to close everything
    std::vector<Bar> bars;
    bool is_long = true; // false for a sell limit
};

struct Expected {
    bool trade;          // exactly one closed trade, or none at all
    int entry_bar;
    double entry_price;
    double qty;
};

class Entry final : public source::PineStrategyHost {
public:
    Entry(const Shape& shape, QtyType qty_type, double qty_value) : shape_(shape) {
        source::PineStrategyConfig config;
        config.initial_capital = shape.capital;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(qty_type);
        config.default_qty_value = qty_value;
        config.margin_long = config.margin_short = 100.0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(shape.tick);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        const double held = live_position_size();
        if (held != 0.0) ever_held = true;
        if (index == shape_.close_bar) {
            strategy_close_all();
            return;
        }
        const bool call = shape_.issue == Issue::Once
            ? index == shape_.first_call_bar
            : index >= shape_.first_call_bar && index < shape_.close_bar && held == 0.0;
        if (call) strategy_entry("L", shape_.is_long, shape_.limit);
    }

    bool ever_held = false;

private:
    Shape shape_;
};

// S1 / M1 / K1 / K2: an order called at bar 0, whose close 20.00 is on the
// tick: a market order, or for M1 a buy limit above that close. Bar 1 opens
// lower, at 19.50.
Shape market_gap_shape(double limit = market) {
    return {10'010.0, 0.05, limit, Issue::Once, 0, 2,
            {flat(0, 20.00), bar(1, 19.50, 19.60, 19.40, 19.55), flat(2, 19.55),
             flat(3, 19.55)}};
}

// M1s / M2s: the short mirror of M1. A sell limit is called at bar 0, whose
// close 20.00 is on the tick. Bar 1 opens higher, at 20.50, and never trades
// above its open, so a short filled there is never worth more than at its fill.
Shape market_gap_up_shape(double limit) {
    Shape shape{10'010.0, 0.05, limit, Issue::Once, 0, 2,
                {flat(0, 20.00), bar(1, 20.50, 20.50, 20.40, 20.45), flat(2, 20.45),
                 flat(3, 20.45)}};
    shape.is_long = false;
    return shape;
}

// A1 / L1 / K1 / K3: a buy limit called once at bar 0 (close 10.00). Bar 1
// opens above the limit and trades down through it.
Shape one_shot_shape(double limit) {
    return {10'000.0, 0.01, limit, Issue::Once, 0, 2,
            {flat(0, 10.00), bar(1, 10.00, 10.02, 9.50, 9.90), flat(2, 9.90),
             flat(3, 9.90)}};
}

// L1v: other bars, equity and tick. The call is made at bar 1, whose close
// 19.975 is half a tick between 19.95 and 20.00. Its double,
// 19.97500000000000142..., is over that half, so the close is on the tick
// 20.00. Bar 2 trades down through the limit.
Shape one_shot_variant_shape() {
    return {50'000.0, 0.05, 19.50, Issue::Once, 1, 3,
            {flat(0, 20.00), bar(1, 20.00, 20.00, 19.95, 19.975),
             bar(2, 19.95, 20.00, 19.40, 19.80), flat(3, 19.80), flat(4, 19.80)}};
}

// L2 / K1: the buy limit 9.60 called at every bar while flat. Bar 1 trades
// through the limit; bar 2 stays above it and closes at 9.65; bar 3 opens
// above the limit and trades through it.
Shape reissued_shape() {
    return {10'000.0, 0.01, 9.60, Issue::EveryBarWhileFlat, 0, 4,
            {flat(0, 10.00), bar(1, 10.00, 10.02, 9.50, 9.90),
             bar(2, 9.90, 9.92, 9.62, 9.65), bar(3, 9.66, 9.70, 9.55, 9.62),
             flat(4, 9.62), flat(5, 9.62)}};
}

// L2v: another bar position, equity and tick. Bar 2 trades through the limit
// 30.05; bars 3 and 4 stay above it and close at 30.25 and 30.20; bar 5 opens
// above the limit and trades through it.
Shape reissued_variant_shape() {
    return {40'000.0, 0.05, 30.05, Issue::EveryBarWhileFlat, 0, 6,
            {flat(0, 31.00), flat(1, 31.00), bar(2, 31.00, 31.05, 29.80, 30.60),
             bar(3, 30.60, 30.65, 30.10, 30.25), bar(4, 30.25, 30.30, 30.10, 30.20),
             bar(5, 30.15, 30.20, 29.90, 30.10), flat(6, 30.10), flat(7, 30.10)}};
}

// G1: a buy limit called once at bar 0 (close 10.00). Bar 1 opens below the
// limit.
Shape open_below_shape(double limit, double open) {
    return {10'000.0, 0.01, limit, Issue::Once, 0, 2,
            {flat(0, 10.00), bar(1, open, open + 0.10, open - 0.05, open + 0.05),
             flat(2, open + 0.05), flat(3, open + 0.05)}};
}

// H1 / H2 / H1s: a limit between two ticks, called once at bar 0, whose close
// 9.575 is half a tick between 9.57 and 9.58. The row gives bar 1; bars 2 and
// 3 are flat at its close.
Shape half_tick_limit_shape(bool is_long, double limit, double open, double high, double low,
                            double close) {
    Shape shape{40'000.0, 0.01, limit, Issue::Once, 0, 2,
                {bar(0, 9.57, 9.58, 9.57, 9.575), bar(1, open, high, low, close),
                 flat(2, close), flat(3, close)}};
    shape.is_long = is_long;
    return shape;
}

int check(const char* row, const Shape& shape, QtyType qty_type, double qty_value,
          const Expected& want) {
    Entry strategy(shape, qty_type, qty_value);
    strategy.run(shape.bars.data(), static_cast<int>(shape.bars.size()), "1", "1", false);
    if (strategy.last_run_status() != 0 || !strategy.last_error().empty()) {
        std::printf("NOT COMPARED %s: status=%d (expected 0) error='%s' (expected empty)\n",
                    row, strategy.last_run_status(), strategy.last_error().c_str());
        return 2;
    }
    const std::size_t count = strategy.closed_trade_count();
    for (std::size_t i = 0; i < count; ++i) {
        const Trade trade = strategy.get_trade(static_cast<int>(i));
        std::printf("%s trade %zu: entry_bar=%d exit_bar=%d entry_price=%.17g qty=%.17g\n",
                    row, i, trade.entry_bar_index, trade.exit_bar_index, trade.entry_price,
                    trade.qty);
    }
    bool same = strategy.live_position_size() == 0.0;
    if (!want.trade) {
        same = same && count == 0 && !strategy.ever_held;
        std::printf("%s %s: closed trades=%zu (expected 0); position ever held=%d "
                    "(expected 0); final position=%g (expected 0)\n",
                    same ? "PASS" : "FAIL", row, count, strategy.ever_held ? 1 : 0,
                    strategy.live_position_size());
        return same ? 0 : 1;
    }
    same = same && count == 1;
    if (count == 1) {
        const Trade trade = strategy.get_trade(0);
        same = same && trade.is_long == shape.is_long && trade.entry_bar_index == want.entry_bar
            && std::abs(trade.entry_price - want.entry_price) < 1e-9
            && trade.qty == want.qty;
    }
    std::printf("%s %s: closed trades=%zu (expected 1); expected entry_bar=%d "
                "entry_price=%.17g qty=%.17g; final position=%g (expected 0)\n",
                same ? "PASS" : "FAIL", row, count, want.entry_bar, want.entry_price,
                want.qty, strategy.live_position_size());
    return same ? 0 : 1;
}

// P rows (engine issue 1346): a fixed-size base position "B" is called at the
// bar-0 close and fills at the bar-1 open 10.00. A default percent-of-equity
// buy limit "A" at 9.50 is called once at the bar-1 close 10.00, where the
// base's open profit is 0. Bar 2 rises to 11.00 without touching the limit,
// so the equity moves between the call and the fill. Bar 3 opens at 11.00
// and trades down through the limit, which fills at 9.50: a same-side add to
// a long base, or a reversal of a short one. Everything is closed at the
// bar-4 close and fills at the bar-5 open 9.60. Capital 10000, tick 0.01,
// lot 1, pyramiding 2.
//
// P2s mirrors the reversal: A is a sell limit at 10.50 that reverses a long
// base. Bar 2 falls to 9.00 without touching the limit; bar 3 opens at 9.00
// and trades up through the limit, which fills at 10.50. Everything is closed
// at the bar-4 close and fills at the bar-5 open 10.40.
struct Stacked {
    bool base_long;     // B's side: A adds to B on the same side, else reverses it
    double base_qty;
    double commission;  // cash per order; 0 for none
    bool entry_long = true;  // false: A is the P2s sell limit
};

struct Leg {
    bool is_long;
    int entry_bar;
    double entry_price;
    int exit_bar;
    double exit_price;
    double qty;
};

class StackedEntry final : public source::PineStrategyHost {
public:
    StackedEntry(const Stacked& shape, double percent) : shape_(shape) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000.0;
        config.pyramiding = 2;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = percent;
        config.margin_long = config.margin_short = 100.0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.slippage = 0;
        if (shape.commission > 0.0) {
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = shape.commission;
        }
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("B", shape_.base_long, market, market, shape_.base_qty);
        if (index == 1) strategy_entry("A", shape_.entry_long, shape_.entry_long ? 9.50 : 10.50);
        if (index == 4) strategy_close_all();
    }

private:
    Stacked shape_;
};

std::vector<Bar> stacked_bars(bool entry_long) {
    if (!entry_long) {
        return {flat(0, 10.00), flat(1, 10.00), bar(2, 10.00, 10.00, 9.00, 9.00),
                bar(3, 9.00, 10.60, 9.00, 10.40), flat(4, 10.40), flat(5, 10.40),
                flat(6, 10.40)};
    }
    return {flat(0, 10.00), flat(1, 10.00), bar(2, 10.00, 11.00, 10.00, 11.00),
            bar(3, 11.00, 11.00, 9.40, 9.60), flat(4, 9.60), flat(5, 9.60), flat(6, 9.60)};
}

int check_stacked(const char* row, const Stacked& shape, double percent,
                  const std::vector<Leg>& want) {
    StackedEntry strategy(shape, percent);
    const std::vector<Bar> bars = stacked_bars(shape.entry_long);
    strategy.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    if (strategy.last_run_status() != 0 || !strategy.last_error().empty()) {
        std::printf("NOT COMPARED %s: status=%d (expected 0) error='%s' (expected empty)\n",
                    row, strategy.last_run_status(), strategy.last_error().c_str());
        return 2;
    }
    const std::size_t count = strategy.closed_trade_count();
    bool same = strategy.live_position_size() == 0.0 && count == want.size();
    for (std::size_t i = 0; i < count; ++i) {
        const Trade trade = strategy.get_trade(static_cast<int>(i));
        std::printf("%s trade %zu: long=%d entry_bar=%d exit_bar=%d entry_price=%.17g "
                    "exit_price=%.17g qty=%.17g\n",
                    row, i, trade.is_long ? 1 : 0, trade.entry_bar_index, trade.exit_bar_index,
                    trade.entry_price, trade.exit_price, trade.qty);
        if (i < want.size()) {
            const Leg& leg = want[i];
            same = same && trade.is_long == leg.is_long && trade.entry_bar_index == leg.entry_bar
                && std::abs(trade.entry_price - leg.entry_price) < 1e-9
                && trade.exit_bar_index == leg.exit_bar
                && std::abs(trade.exit_price - leg.exit_price) < 1e-9 && trade.qty == leg.qty;
        }
    }
    for (std::size_t i = 0; i < want.size(); ++i) {
        const Leg& leg = want[i];
        std::printf("%s expected trade %zu: long=%d entry_bar=%d exit_bar=%d entry_price=%.17g "
                    "exit_price=%.17g qty=%.17g\n",
                    row, i, leg.is_long ? 1 : 0, leg.entry_bar, leg.exit_bar, leg.entry_price,
                    leg.exit_price, leg.qty);
    }
    std::printf("%s %s: closed trades=%zu (expected %zu); final position=%g (expected 0)\n",
                same ? "PASS" : "FAIL", row, count, want.size(), strategy.live_position_size());
    return same ? 0 : 1;
}
} // namespace

int main() {
    const QtyType percent = QtyType::PERCENT_OF_EQUITY;
    const QtyType fixed = QtyType::FIXED;
    int status = 0;
    const auto run = [&status](int verdict) {
        if (verdict > status) status = verdict;
    };

    // S1, rule 1: measured on TradingView with owned scripts (2026-12-04);
    // engine behaviour kept (green before the change). The size is
    // floor(10010 / 20.00) = 500 at the call and is kept at the bar-1 open
    // 19.50, where a size taken at the fill would be
    // floor(10010 / 19.50) = 513.
    run(check("S1", market_gap_shape(), percent, 100.0, {true, 1, 19.50, 500.0}));
    // M1, rule 1: measured on TradingView with owned scripts (2026-12-04). A
    // buy limit of 20.50 is above the bar-0 close 20.00, so it is marketable
    // at its call and is sized on that close, floor(10010 / 20.00) = 500,
    // which costs 10000 and fits. It fills at the bar-1 open 19.50 and keeps
    // 500. A size taken on the limit would be floor(10010 / 20.50) = 488, one
    // taken at the fill floor(10010 / 19.50) = 513.
    run(check("M1", market_gap_shape(20.50), percent, 100.0, {true, 1, 19.50, 500.0}));
    // M1s, the short mirror of M1. No TradingView side: the short side keeps
    // the existing sizing. A sell limit of 19.50 is under the bar-0 close
    // 20.00, so it is marketable at its call. Its size over the limit,
    // floor(10010 / 19.50) = 513, would cost 513 x 20.00 = 10260 at that
    // close, more than the equity 10010, yet the call is kept: a short call
    // is not checked. It fills at the bar-1 open 20.50 with the size taken at
    // the fill, floor(10010 / 20.50) = 488, which costs 10004 and fits.
    run(check("M1s", market_gap_up_shape(19.50), percent, 100.0, {true, 1, 20.50, 488.0}));
    // M2s, the M1s shape at 95 %. No TradingView side: the short side keeps
    // the existing sizing. The size over the limit, floor(9509.50 / 19.50) =
    // 487, costs 487 x 20.00 = 9740 at the close and fits. A short entry is
    // not sized on that close at its call: it takes the size at the fill,
    // floor(9509.50 / 20.50) = 463, at the bar-1 open 20.50. Sized on the
    // close at the call it would be floor(9509.50 / 20.00) = 475.
    run(check("M2s", market_gap_up_shape(19.50), percent, 95.0, {true, 1, 20.50, 463.0}));

    // A1, rules 2 and 3: measured on TradingView with owned scripts
    // (2026-12-04); engine behaviour kept (green before the change). At 97 %
    // the size at the call is floor(9700 / 9.75) = 994 and costs
    // 994 x 10.00 = 9940 at the rounded close, which fits 10000. The order is
    // accepted and fills at the limit on the touch inside bar 1.
    run(check("A1", one_shot_shape(9.75), percent, 97.0, {true, 1, 9.75, 994.0}));

    // L1, rule 2: measured on TradingView with owned scripts (2026-12-04). At
    // 100 % the size at the call is floor(10000 / 9.60) = 1041 and costs
    // 1041 x 10.00 = 10410, which does not fit 10000. The call is refused;
    // the touch inside bar 1 makes no trade.
    run(check("L1", one_shot_shape(9.60), percent, 100.0, {false, 0, 0.0, 0.0}));
    // L1v, rule 2: a derived row, no TradingView side; the expected value
    // follows from the measured rule. At 97.58 % the size at the call is
    // floor(48790 / 19.50) = 2502. At the rounded close 20.00 it costs 50040,
    // which does not fit 50000: refused, no trade. At the raw close 19.975 it
    // would cost 49977.45 and fit, and at the lower tick 19.95 it would cost
    // 49914.90 and fit, so this row also tells the rounded close from the
    // raw one and the upper tick from the lower one.
    run(check("L1v", one_shot_variant_shape(), percent, 97.58, {false, 0, 0.0, 0.0}));

    // L2, rules 2 and 3: measured on TradingView with owned scripts
    // (2026-12-04). At 99 % the size at each call is
    // floor(9900 / 9.60) = 1031. At the closes 10.00 and 9.90 it costs 10310
    // and 10206.90: refused, so the touch inside bar 1 makes no trade. At the
    // bar-2 close 9.65 it costs 9949.15 and fits: accepted. It fills at the
    // limit on the touch inside bar 3, with that size.
    run(check("L2", reissued_shape(), percent, 99.0, {true, 3, 9.60, 1031.0}));
    // L2v, rules 2 and 3: a derived row, no TradingView side; the expected
    // value follows from the measured rules. At 99 % the size at each call is
    // floor(39600 / 30.05) = 1317. At the closes 31.00, 31.00 and 30.60 it
    // costs 40827, 40827 and 40300.20: refused, so the touch inside bar 2
    // makes no trade. At the closes 30.25 and 30.20 it costs 39839.25 and
    // 39773.40 and fits: accepted both times. It fills at the limit on the
    // touch inside bar 5.
    run(check("L2v", reissued_variant_shape(), percent, 99.0, {true, 5, 30.05, 1317.0}));

    // G1, rule 2: a derived row, no TradingView side; the expected value
    // follows from the measured rule. The L1 order is refused at its call, so
    // the bar-1 open of 9.40 below its limit fills nothing.
    run(check("G1", open_below_shape(9.60, 9.40), percent, 100.0, {false, 0, 0.0, 0.0}));

    // K1, rule 4. No TradingView side: engine behaviour kept. A fixed size of
    // 100 keeps its behaviour under the S1, L1 and L2 shapes: it fills at the
    // next open as a market order, and at the limit on the first touch.
    run(check("K1-S1", market_gap_shape(), fixed, 100.0, {true, 1, 19.50, 100.0}));
    run(check("K1-L1", one_shot_shape(9.60), fixed, 100.0, {true, 1, 9.60, 100.0}));
    run(check("K1-L2", reissued_shape(), fixed, 100.0, {true, 1, 9.60, 100.0}));

    // K2, rule 1. No TradingView side: engine behaviour kept. The close is on
    // the tick, so rule 1 leaves the 50 % market size as it was,
    // floor(5005 / 20.00) = 250, kept at the bar-1 open 19.50.
    run(check("K2", market_gap_shape(), percent, 50.0, {true, 1, 19.50, 250.0}));

    // K3, rules 2 and 3. No TradingView side: engine behaviour kept. At 50 %
    // the size at the call is floor(5000 / 9.60) = 520 and costs
    // 520 x 10.00 = 5200, which fits. It fills at the limit on the touch
    // inside bar 1, with 520.
    run(check("K3", one_shot_shape(9.60), percent, 50.0, {true, 1, 9.60, 520.0}));

    // A resting limit between two ticks is rounded to the tick before it is
    // used, a buy limit down and a sell limit up: the size, the fill check
    // and a fill without a gap all use the rounded limit. Each H row places
    // its limit at the bar-0 close 9.575, with 50 % of 40000 = 20000 to
    // spend. That close's double, 9.57499999999999928..., is under the half
    // between 9.57 and 9.58, so the close is on the tick 9.57.
    //
    // H1, a buy limit two ticks under the close, filled on a touch:
    // measured on TradingView with owned scripts (2026-12-05).
    // The limit 9.555 is rounded down to 9.55, so the size at the call is
    // floor(20000 / 9.55) = 2094; it costs 2094 x 9.57 = 20039.58 and fits
    // 40000. Bar 1 opens at 9.58, above the limit, and its low touches 9.55:
    // the fill is at 9.55 with 2094. The raw limit would give
    // floor(20000 / 9.555) = 2093.
    run(check("H1", half_tick_limit_shape(true, 9.555, 9.58, 9.60, 9.55, 9.57), percent, 50.0,
              {true, 1, 9.55, 2094.0}));
    // H2, the H1 limit filled at a lower open:
    // measured on TradingView with owned scripts (2026-12-05).
    // Bar 1 opens at 9.40, below the rounded limit 9.55: the fill is at that
    // open and keeps floor(20000 / 9.55) = 2094, which costs
    // 2094 x 9.57 = 20039.58 at the call and fits 40000. The raw limit would
    // give 2093, a size taken at the fill floor(20000 / 9.40) = 2127.
    run(check("H2", half_tick_limit_shape(true, 9.555, 9.40, 9.45, 9.35, 9.42), percent, 50.0,
              {true, 1, 9.40, 2094.0}));
    // H1s, the short mirror of H1, a sell limit two ticks over the close:
    // measured on TradingView with owned scripts (2026-12-05).
    // The limit 9.595 is rounded up to 9.60, so the size at the call is
    // floor(20000 / 9.60) = 2083; it costs 2083 x 9.57 = 19934.31 and fits
    // 40000. Bar 1 opens at 9.58, below the limit, and its high touches 9.60:
    // the fill is at 9.60 with 2083. The raw limit would give
    // floor(20000 / 9.595) = 2084, the lower tick 9.59
    // floor(20000 / 9.59) = 2085.
    run(check("H1s", half_tick_limit_shape(false, 9.595, 9.58, 9.60, 9.56, 9.59), percent, 50.0,
              {true, 1, 9.60, 2083.0}));

    // P rows, engine issue 1346. Rule P, measured on TradingView with owned
    // scripts (2026-12-07, at margin 0, adds and reversals alike): a resting
    // percent LIMIT entry that fills as a same-side add or as a reversal keeps
    // the size of its call, floor((pct x strategy.equity at the call - the
    // cash commission per order) / limit), with the commission taken once,
    // after the percentage. strategy.equity at the call already holds the
    // base entry's fee. A reversal's size is the new position's own: the
    // closed base is not added to it, and its closing leg is its own trade.
    // These rows apply that rule at full margin, where every size fits.
    //
    // P1, a rule instance, not a measured row: rule P (measured on TradingView
    // with owned scripts, 2026-12-07, at margin 0) applied here at full margin,
    // to an add without commission. At the call the equity is 10000, so A is
    // floor(5000 / 9.50) = 526. A size taken at the fill would be
    // floor(4900 / 9.50) = 515 (equity 9800 at 9.50), one taken at the bar-2
    // close floor(5200 / 9.50) = 547 (equity 10400).
    run(check_stacked("P1", {true, 400.0, 0.0}, 50.0,
                      {{true, 1, 10.00, 5, 9.60, 400.0}, {true, 3, 9.50, 5, 9.60, 526.0}}));
    // P2, a rule instance, not a measured row: rule P (measured on TradingView
    // with owned scripts, 2026-12-07, at margin 0) applied here at full margin,
    // to a reversal without commission. A is floor(5000 / 9.50) = 526, the
    // new long's own size; the short base closes at the limit 9.50 on bar 3,
    // with its 400. A size taken at the fill would be floor(5100 / 9.50) = 536
    // (equity 10200), one taken at the bar-2 close floor(4800 / 9.50) = 505
    // (equity 9600); with the closed base added, 926.
    run(check_stacked("P2", {false, 400.0, 0.0}, 50.0,
                      {{false, 1, 10.00, 3, 9.50, 400.0}, {true, 3, 9.50, 5, 9.60, 526.0}}));
    // P3, a rule instance, not a measured row: rule P (measured on TradingView
    // with owned scripts, 2026-12-07, at margin 0) applied here at full margin,
    // to an add under a cash commission of 25 per order. The base's fee
    // leaves 9975 at the call, so A is floor((4987.5 - 25) / 9.50) = 522.
    // Without the commission it would be floor(4987.5 / 9.50) = 525; with the
    // commission taken twice, floor(4937.5 / 9.50) = 519; sized at the fill,
    // floor((4887.5 - 25) / 9.50) = 511 (equity 9775). At 50 %,
    // 50 % x (9975 - 2 x 25) is the same 4962.5: P5 tells that form apart.
    run(check_stacked("P3", {true, 400.0, 25.0}, 50.0,
                      {{true, 1, 10.00, 5, 9.60, 400.0}, {true, 3, 9.50, 5, 9.60, 522.0}}));
    // P4, a rule instance, not a measured row: rule P (measured on TradingView
    // with owned scripts, 2026-12-07, at margin 0) applied here at full margin,
    // to a reversal under a cash commission of 25 per order. A is
    // floor((4987.5 - 25) / 9.50) = 522, the new long's own size; the short
    // base closes at 9.50 on bar 3 with its 400. Sized at the fill it would be
    // floor((5087.5 - 25) / 9.50) = 532 (equity 10175).
    run(check_stacked("P4", {false, 400.0, 25.0}, 50.0,
                      {{false, 1, 10.00, 3, 9.50, 400.0}, {true, 3, 9.50, 5, 9.60, 522.0}}));
    // P5, a rule instance, not a measured row: rule P (measured on TradingView
    // with owned scripts at 25 %, 2026-12-07) applied here at full margin, to
    // the P3 add at 25 %. A is floor((2493.75 - 25) / 9.50) = 259. The form
    // 25 % x (9975 - 2 x 25) would give floor(2481.25 / 9.50) = 261, the
    // commission taken twice floor(2443.75 / 9.50) = 257, a size taken at the
    // fill floor((2443.75 - 25) / 9.50) = 254 (equity 9775).
    run(check_stacked("P5", {true, 400.0, 25.0}, 25.0,
                      {{true, 1, 10.00, 5, 9.60, 400.0}, {true, 3, 9.50, 5, 9.60, 259.0}}));
    // P2s, the short mirror of P2. No TradingView side: the short side keeps
    // the existing sizing. A short entry is not sized at its call: A takes
    // 50 % of the equity at the fill over the limit. The long base is worth
    // 400 x (10.50 - 10.00) = 200 more there, so A is floor(5100 / 10.50) =
    // 485, the new short's own size; the long base closes at 10.50 on bar 3
    // with its 400. Sized at the call it would be floor(5000 / 10.50) = 476
    // (equity 10000).
    run(check_stacked("P2s", {true, 400.0, 0.0, false}, 50.0,
                      {{true, 1, 10.00, 3, 10.50, 400.0}, {false, 3, 10.50, 5, 10.40, 485.0}}));
    return status;
}
