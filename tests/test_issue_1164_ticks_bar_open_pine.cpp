// Issue #1164 (source-layer companion): PineStrategyHost in observed-ticks
// mode must run the bar-open risk (strategy.risk.max_intraday_loss) and margin
// checks that a backtest of the same bars runs, without double liquidation.
// An account order can trade at a different price on the next observed print.
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int checks = 0;
int failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++checks;                                                              \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__,       \
                         #cond);                                               \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

bool near(double a, double b, double eps = 1e-6) {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

constexpr std::int64_t kT0 = 1736121600000LL;  // 2025-01-06 00:00:00 UTC
constexpr std::int64_t kMinute = 60000LL;

Bar flat_bar(std::int64_t ts, double price, double volume = 1.0) {
    return Bar{price, price, price, price, volume, ts};
}

class PineProbe : public source::PineStrategyHost {
public:
    double position_size() const { return signed_position_size(); }
};

void compare_pine_runs(const PineProbe& batch, const PineProbe& ticks, double exit_price_delta = 0.0) {
    CHECK(batch.last_error().empty());
    CHECK(ticks.last_error().empty());
    CHECK(near(ticks.position_size(), batch.position_size()));
    CHECK(ticks.trade_count() == batch.trade_count());
    const int n = std::min(batch.trade_count(), ticks.trade_count());
    for (int i = 0; i < n; ++i) {
        const Trade expected = batch.get_trade(i);
        const Trade actual = ticks.get_trade(i);
        CHECK(actual.entry_id == expected.entry_id);
        CHECK(actual.exit_id == expected.exit_id);
        CHECK(actual.exit_comment == expected.exit_comment);
        CHECK(actual.is_long == expected.is_long);
        CHECK(actual.entry_bar_index == expected.entry_bar_index);
        CHECK(actual.exit_bar_index == expected.exit_bar_index);
        CHECK(near(actual.qty, expected.qty));
        CHECK(near(actual.entry_price, expected.entry_price));
        // Rule 17: the profit difference is the signed size times the price difference.
        CHECK(near(actual.exit_price, expected.exit_price + exit_price_delta));
        const double units = expected.is_long ? expected.qty : -expected.qty;
        CHECK(near(actual.pnl, expected.pnl + units * exit_price_delta));
    }
}

class IntradayRiskStrategy final : public PineProbe {
public:
    IntradayRiskStrategy(bool buy, bool add) : buy_(buy), add_(add) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_pine_risk_max_intraday_loss(1000.0, false);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry(buy_ ? "L" : "S", buy_, kNaN, kNaN, 100.0);
        if (bar_index_ == 1 && add_) strategy_entry(buy_ ? "L2" : "S2", buy_, kNaN, kNaN, 10.0);
    }

private:
    bool buy_, add_;
};

// Row 1b: 100 units lose 1200 at the open against a cash limit of 1000.
void row_1b_pine_intraday_loss_tick_formed(bool buy, bool add) {
    const double open = buy ? 88.0 : 112.0;
    const double next = buy ? 99.0 : 101.0;
    const std::vector<Bar> formed = {
        flat_bar(kT0, 100.0, 1.0),
        flat_bar(kT0 + kMinute, 100.0, 1.0),
        {open, std::max(open, next), std::min(open, next), next, 2.0, kT0 + 2 * kMinute},
    };

    IntradayRiskStrategy batch(buy, add);
    batch.run(formed.data(), static_cast<int>(formed.size()), "1", "1");
    // Derived from rules 21a and 22.
    // The add marks the older lot. Without an add the opening halt
    // gives the look. Batch closes in the opening reply in either case.
    CHECK(batch.last_error().empty());
    CHECK(near(batch.position_size(), 0.0));
    CHECK(batch.trade_count() == (add ? 2 : 1));
    if (batch.trade_count() >= 1) {
        const Trade row = batch.get_trade(0);
        CHECK(row.is_long == buy && row.entry_id == (buy ? "L" : "S"));
        CHECK(row.exit_comment == "Close Position (Max intraday Loss)");
        CHECK(row.entry_bar_index == 1 && row.exit_bar_index == 2);
        CHECK(near(row.qty, 100.0) && near(row.entry_price, 100.0));
        CHECK(near(row.exit_price, open) && near(row.pnl, -1200.0));
    }
    if (!add) return;
    if (batch.trade_count() == 2) {
        const Trade added = batch.get_trade(1);
        CHECK(added.is_long == buy && added.entry_id == (buy ? "L2" : "S2"));
        CHECK(added.exit_comment == "Close Position (Max intraday Loss)");
        CHECK(added.entry_bar_index == 2 && added.exit_bar_index == 2);
        CHECK(near(added.qty, 10.0) && near(added.entry_price, open));
        CHECK(near(added.exit_price, open) && near(added.pnl, 0.0));
    }

    IntradayRiskStrategy ticks(buy, add);
    CHECK(ticks.stream_begin(formed.data(), 2, "1", "1"));
    CHECK(ticks.stream_push_tick(TradeTick{kT0 + 2 * kMinute + 1000, 1, open, 1.0}));
    CHECK(ticks.stream_push_tick(TradeTick{kT0 + 2 * kMinute + 2000, 2, next, 1.0}));
    CHECK(ticks.stream_advance_time(kT0 + 3 * kMinute));
    CHECK(ticks.stream_end(false));

    // Live, the account's close trades with the next print (rules 21f and 22).
    CHECK(ticks.trade_count() == 2);
    if (ticks.trade_count() == 2) {
        const Trade row = ticks.get_trade(0);
        CHECK(row.entry_id == (buy ? "L" : "S"));
        CHECK(row.exit_comment == "Close Position (Max intraday Loss)");
        CHECK(near(row.qty, 100.0));
        CHECK(near(row.exit_price, next));
        CHECK(near(row.pnl, -100.0));
        const Trade added = ticks.get_trade(1);
        CHECK(added.entry_id == (buy ? "L2" : "S2"));
        CHECK(added.exit_comment == row.exit_comment);
        CHECK(near(added.qty, 10.0));
        CHECK(near(added.entry_price, open) && near(added.exit_price, next));
        CHECK(near(added.pnl, 110.0));
    }
    CHECK(near(ticks.position_size(), 0.0));
    // Ticks and batch: rules 21f and 22; profit difference by rule 17.
    compare_pine_runs(batch, ticks, next - open);
}

class MarginStrategy final : public PineProbe {
public:
    MarginStrategy() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = 50.0;
        config.margin_short = 100.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        qty_step_ = 0.0;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true, kNaN, kNaN, 20.0);
    }
};

// Row 1a (Pine margin_long): the opening shortfall fixes one liquidation size
// for both walks, without double-calling between on_bar_open and on_tick.
void row_1a_pine_margin_tick_formed() {
    const std::vector<Bar> formed = {
        flat_bar(kT0, 100.0, 1.0),
        flat_bar(kT0 + kMinute, 100.0, 1.0),
        {90.0, 95.0, 90.0, 95.0, 2.0, kT0 + 2 * kMinute},
    };

    MarginStrategy batch;
    batch.run(formed.data(), static_cast<int>(formed.size()), "1", "1");
    // Batch takes the margin call in the opening reply (rule 21d).
    CHECK(batch.trade_count() == 1);
    if (batch.trade_count() == 1) CHECK(near(batch.get_trade(0).exit_price, 90.0));

    MarginStrategy ticks;
    CHECK(ticks.stream_begin(formed.data(), 2, "1", "1"));
    CHECK(ticks.stream_push_tick(TradeTick{kT0 + 2 * kMinute + 1000, 1, 90.0, 1.0}));
    CHECK(ticks.stream_push_tick(TradeTick{kT0 + 2 * kMinute + 2000, 2, 95.0, 1.0}));
    CHECK(ticks.stream_advance_time(kT0 + 3 * kMinute));
    CHECK(ticks.stream_end(false));

    CHECK(ticks.trade_count() == 1);
    if (ticks.trade_count() == 1) {
        const Trade row = ticks.get_trade(0);
        CHECK(row.entry_id == "L");
        CHECK(row.exit_comment == "Margin call");
        // Live, the margin call trades with the next print (rule 21f).
        CHECK(near(row.exit_price, 95.0));
    }
    compare_pine_runs(batch, ticks, 95.0 - 90.0);
}

class ControlStrategy final : public PineProbe {
public:
    ControlStrategy() {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true, kNaN, kNaN, 5.0);
        if (bar_index_ == 1) strategy_close_all();
    }
};

// Row 3 (Pine control): no margin or risk event keeps orders and fills
// unchanged in observed-ticks mode.
void row_3_pine_control_unchanged() {
    const std::vector<Bar> formed = {
        flat_bar(kT0, 100.0, 1.0),
        flat_bar(kT0 + kMinute, 102.0, 1.0),
        {105.0, 106.0, 104.0, 105.0, 4.0, kT0 + 2 * kMinute},
    };

    ControlStrategy batch;
    batch.run(formed.data(), static_cast<int>(formed.size()), "1", "1");

    ControlStrategy ticks;
    CHECK(ticks.stream_begin(formed.data(), 2, "1", "1"));
    CHECK(ticks.stream_push_tick(TradeTick{kT0 + 2 * kMinute + 1000, 1, 105.0, 1.0}));
    CHECK(ticks.stream_push_tick(TradeTick{kT0 + 2 * kMinute + 2000, 2, 106.0, 1.0}));
    CHECK(ticks.stream_push_tick(TradeTick{kT0 + 2 * kMinute + 3000, 3, 104.0, 1.0}));
    CHECK(ticks.stream_push_tick(TradeTick{kT0 + 2 * kMinute + 4000, 4, 105.0, 1.0}));
    CHECK(ticks.stream_advance_time(kT0 + 3 * kMinute));
    CHECK(ticks.stream_end(false));

    CHECK(ticks.trade_count() == 1);
    if (ticks.trade_count() == 1) {
        CHECK(near(ticks.get_trade(0).pnl, 15.0));
    }
    compare_pine_runs(batch, ticks);
}

}  // namespace

int main() {
    row_1b_pine_intraday_loss_tick_formed(true, true);
    row_1b_pine_intraday_loss_tick_formed(false, true);
    row_1b_pine_intraday_loss_tick_formed(true, false);
    row_1a_pine_margin_tick_formed();
    row_3_pine_control_unchanged();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
