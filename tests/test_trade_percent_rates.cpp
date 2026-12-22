// Each price uses its own rate for both the move and the entry value.
// Keep the largest percentages, with the opening fee as originally paid.
#include "../src/source/order_link_run.hpp"
#include "fx_chart_bar_factor_fixture.hpp"

#include <array>
#include <stdexcept>

namespace pineforge::source {
struct OrderLinkTest {
    static void resume(const OrderLink& from, OrderLink& to) {
        to.restore(from.snapshot());
    }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
using namespace fx_rows;
using Rates = std::array<double, 6>;

struct Host final : source::PineStrategyHost {
    using PineStrategyHost::link_;
    bool buy;

    Host(bool long_side, double fee, Rates rates) : buy(long_side) {
        source::PineStrategyConfig config{};
        config.margin_long = config.margin_short = 0;
        config.commission_value = fee;
        configure_pine_strategy(config);
        syminfo_.mintick = syminfo_.qty_step = qty_step_ = 1;
        syminfo_.pointvalue = 2;
        // Driving the link one bar at a time bypasses the run's setup
        // of the execution ticket. Give it the account's fee schedule.
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = config_.commission_value;
        initial_capital_ = config_.initial_capital;
        reset_run_state();
        const std::int64_t times[]{0, kMinute, 2*kMinute, 3*kMinute, 4*kMinute, 5*kMinute};
        if (!set_account_currency_fx_series(times, rates.data(), static_cast<int>(rates.size())))
            throw std::runtime_error("NOT COMPARED: expected six rates, series rejected");
        link_.begin();
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("lot", buy, kNaN, kNaN, 2);
        if (pine_bar_index() == 3) strategy_close("lot", "", 1);
        if (pine_bar_index() == 4) strategy_close("lot");
    }

    void step(const Bar& b) {
        bar_index_ = ++source_bar_index_;
        current_bar_ = b;
        link_.bar({b.open, b.high, b.low, b.close, b.timestamp, bar_index_, 0},
                  [&](const source::OrderLink::Piece&, bool) {
                      on_source_bar(current_bar_);
                      ++source_callback_count_;
                  });
        update_equity_extremes();
    }

    void counts(int open, int sold) const {
        if (pyramid_entries_.size() == static_cast<std::size_t>(open) && trade_count() == sold) return;
        std::fprintf(stderr, "NOT COMPARED: expected %d open/%d sold, got %zu/%d\n",
                     open, sold, pyramid_entries_.size(), trade_count());
        throw std::runtime_error("trade count");
    }

    void live(double profit, double up, double down) const {
        near("open return", open_trade_profit_percent(0), profit);
        near("open rise", open_trade_max_runup_percent(0), up);
        near("open fall", open_trade_max_drawdown_percent(0), down);
    }

    void sold(int i, double profit, double up, double down) const {
        near("row return", get_trade(i).pnl_pct, profit);
        near("sold return", closed_trade_profit_percent(i), profit);
        near("sold rise", closed_trade_max_runup_percent(i), up);
        near("sold fall", closed_trade_max_drawdown_percent(i), down);
    }
};

void split_with_fee() {
    const Rates rates{1, 2, 1, 4, 3, 2};
    Host h(true, 1, rates);
    h.step(flat_at(0, 100));
    h.step(flat_at(1, 100));
    h.step(bar_at(2, 100, 120, 90, 100));
    h.step(bar_at(3, 100, 110, 95, 105));
    h.counts(1, 0);
    // Per unit: entry fee 1% of 100*2*2 = 4. At rate 1 the ratios
    // (20*2-4)/204 and (10*2+4)/204 beat 76/804 and 44/804 at rate 4.
    const double up = 36.0 / 204 * 100, down = 24.0 / 204 * 100;
    // The open return also pays for a close at this price and rate, 1% of 105*2*4, as recorded on
    // TradingView. The rise and the fall don't.
    // expectation corrected: 36/804 -> 27.6/804, because the closing fee is taken off too.
    h.live((5*2*4 - 4 - 8.40) / 804.0 * 100, up, down);
    h.step(flat_at(4, 105));
    h.counts(1, 1);
    near("later cash rise", h.get_trade(0).max_runup, 10*2*4 - 4);
    near("later cash fall", h.get_trade(0).max_drawdown, 5*2*4 + 4);
    // The exit fees are 1% of 105*2 times the respective rates, 3 and 2.
    const double first = (5*2*3 - 4 - 6.30) / 604 * 100;
    h.sold(0, first, up, down);
    Host next(true, 1, rates);
    source::OrderLinkTest::resume(h.link_, next.link_);
    next.counts(1, 1);
    // The rest shows what the sold unit got, for the price and the rate are the same.
    // expectation corrected: 26/604 -> 19.7/604, because the closing fee is taken off too.
    next.live(first, up, down);
    next.step(flat_at(5, 105));
    next.counts(0, 2);
    next.sold(0, first, up, down);
    next.sold(1, (5*2*2 - 4 - 4.20) / 404 * 100, up, down);
    next.link_.end();
}

void exit_at_a_new_rate(double last, double cash_rise, double rise) {
    Host h(true, 1.5, {1, 1, 1, 1, 1.04, 1.04});
    h.step(flat_at(0, 10000));
    h.step(flat_at(1, 10000));
    h.step(bar_at(2, 10000, 10305, 10000, last));
    h.step(flat_at(3, last));
    h.counts(1, 0);
    // One unit is worth 10000*2 and paid 1.5% of it. The high earned 305*2.
    const double before = (305*2 - 300) / 20300.0 * 100, down = 300 / 20300.0 * 100;
    // expectation corrected: 280/20300 -> -28.7/20300 at 10290 and 300/20300 -> -9/20300 at 10300,
    // because the open return also pays 1.5% for a close, as recorded on TradingView.
    h.live(((last - 10000)*2 - 300 - last*2*0.015) / 20300 * 100, before, down);
    h.step(flat_at(4, 10300));
    h.counts(1, 1);
    // The return always takes the exit's rate. The exit is a look of its
    // own only when its price is new, not when only the rate is.
    const double fee = 10300*2*1.04*0.015;
    h.sold(0, (300*2*1.04 - 300 - fee) / (20000*1.04 + 300) * 100, rise, down);
    near("cash rise", h.get_trade(0).max_runup, cash_rise);
    near("cash fall", h.get_trade(0).max_drawdown, 300);
    h.link_.end();
}

void short_without_fee(Rates rates) {
    Host h(false, 0, rates);
    h.step(flat_at(0, 100));
    h.step(flat_at(1, 100));
    h.step(bar_at(2, 100, 115, 80, 100));
    h.step(flat_at(3, 90));
    h.counts(1, 0);
    // Short from 100: 10/100 profit, 20/100 up, 15/100 down at any rate.
    h.live(10, 20, 15);
    h.step(flat_at(4, 75));
    h.step(flat_at(5, 120));
    h.counts(0, 2);
    // Each exit sets a new extreme: +25/100 then -20/100.
    h.sold(0, 25, 25, 15);
    h.sold(1, -20, 25, 20);
    h.link_.end();
}

void negative_entry() {
    Host h(true, 0, {1, 2, 3, 1, 2, 3});
    h.step(flat_at(0, -100));
    h.step(flat_at(1, -100));
    h.step(bar_at(2, -100, -80, -130, -100));
    h.step(flat_at(3, -110));
    h.counts(1, 0);
    // The cost is negative. A loss of 30 gives -30/-100 = 30% up, and a gain
    // of 20 gives 20/-100, so 20% down. The same sign rules the return.
    h.live(10, 30, 20);
    h.step(flat_at(4, -110));
    h.step(flat_at(5, -90));
    h.counts(0, 2);
    h.sold(0, 10, 30, 20);
    h.sold(1, -10, 30, 20);
    h.link_.end();
}
} // namespace

int main() try {
    split_with_fee();
    // A new price: 300*2*1.04 - 300 beats the high. The old price: it does not.
    exit_at_a_new_rate(10290, 324, 324 / 21100.0 * 100);
    exit_at_a_new_rate(10300, 310, 310 / 20300.0 * 100);
    short_without_fee({1, 2, 3, 4, 2, 1});
    short_without_fee({2, 2, 2, 2, 2, 2});
    short_without_fee({1, 1, 1, 1, 1, 1});
    negative_entry();
    return finish("trade percentages at each rate");
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
