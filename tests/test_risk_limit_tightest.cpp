#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
using Declare = void (*)(Host&);

constexpr double price = 64;
constexpr double lot = 0.25;

class Cycle final : public Host {
public:
    explicit Cycle(Declare on_bar = nullptr) : on_bar_(on_bar) {
        source::PineStrategyConfig config{};
        config.initial_capital = 4096;
        config.pyramiding = 3;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 1;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(lot);
        set_syminfo_metadata("qty_step", lot);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        if (on_bar_) on_bar_(*this);
        // At the next open the round trip costs six in fees. Even with
        // the other lot's fee this exceeds five but not two percent.
        strategy_order("cycle", true, 3);
        strategy_order("tail", true, lot);
        strategy_order("sell", false, 3);
    }

private:
    Declare on_bar_;
};

bool check(Cycle& host, const char* name, const char* when, double expected_exit) {
    constexpr std::int64_t start = 86400000;
    const Bar bars[] = {
        {48, 48, 48, 48, 8, start},
        {price, price, 63.75, price, 8, start + 60000},
        {72, 72, 72, 72, 8, start + 120000},
    };
    host.run(bars, 3, "1", "1");
    if (!host.last_error().empty() || host.closed_trade_count() != 2) {
        std::fprintf(stderr, "FAIL %s (%s): expected two closed trades and no error, "
                     "got %zu and '%s'; risk exit NOT COMPARED\n",
                     name, when, host.closed_trade_count(), host.last_error().c_str());
        return false;
    }
    const Trade cycle = host.get_trade(0);
    if (cycle.entry_id != "cycle" || cycle.qty != 3 || cycle.entry_price != price
        || cycle.exit_price != price || cycle.entry_bar_index != 1 || cycle.exit_bar_index != 1) {
        std::fprintf(stderr, "FAIL %s (%s): expected cycle 3 at %g on bar 1 both ways, "
                     "got %s %.17g at %.17g/%.17g on bars %d/%d; risk exit NOT COMPARED\n",
                     name, when, price, cycle.entry_id.c_str(), cycle.qty, cycle.entry_price,
                     cycle.exit_price, cycle.entry_bar_index, cycle.exit_bar_index);
        return false;
    }
    const Trade tail = host.get_trade(1);
    if (tail.entry_id != "tail" || !tail.is_long || tail.close_cause != execution::CloseCause::RiskLimit
        || tail.qty != lot || tail.exit_price != expected_exit || tail.exit_bar_index != 1) {
        std::fprintf(stderr, "FAIL %s (%s): expected risk sale of tail %g at %g on bar 1, "
                     "got %s %s %.17g at %.17g on bar %d, cause %d\n", name, when, lot, expected_exit,
                     tail.entry_id.c_str(), tail.is_long ? "long" : "short", tail.qty,
                     tail.exit_price, tail.exit_bar_index, static_cast<int>(tail.close_cause));
        return false;
    }
    return true;
}

bool check_both(const char* name, Declare declare, double expected_exit = price) {
    Cycle stored;
    declare(stored);
    bool ok = check(stored, name, "before run", expected_exit);
    Cycle live(declare);
    ok &= check(live, name, "on bar", expected_exit);
    return ok;
}

class DailyLoss final : public Host {
public:
    DailyLoss() {
        source::PineStrategyConfig config{};
        config.initial_capital = 384;
        config.pyramiding = 3;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 1;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(lot);
        set_syminfo_metadata("qty_step", lot);
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_intraday_loss(5, false);
        set_pine_risk_max_intraday_loss(2, true);
        const int bar = pine_bar_index();
        if (bar == 2) {
            // End the middle day flat, with 192 less equity in fees.
            strategy_order("control", true, 96);
            strategy_order("flatten", false, 96);
        }
        if (bar == 0 || bar == 4) {
            const double units = bar == 0 ? 3 : 2;
            strategy_order("cycle", true, units);
            strategy_order("tail", true, lot);
            strategy_order("sell", false, units);
        }
    }
};

bool check_daily_loss() {
    constexpr std::int64_t day = 86400000;
    constexpr std::int64_t minute = 60000;
    const Bar bars[] = {
        {48, 48, 48, 48, 8, day},
        {64, 64, 63.75, 64, 8, day + minute},
        {56, 56, 56, 56, 8, 2 * day},
        {80, 80, 80, 80, 8, 2 * day + minute},
        {88, 88, 88, 88, 8, 3 * day},
        {72, 72, 71.75, 72, 8, 3 * day + minute},
    };
    DailyLoss host;
    host.run(bars, 6, "1", "1");
    if (!host.last_error().empty() || host.closed_trade_count() != 5) {
        std::fprintf(stderr, "FAIL daily loss: expected five closed trades and no error, "
                     "got %zu and '%s'; daily exits NOT COMPARED\n",
                     host.closed_trade_count(), host.last_error().c_str());
        return false;
    }
    const auto check_sale = [&](int index, const char* id, double qty, int bar, bool risk, double exit) {
        const Trade trade = host.get_trade(index);
        const double at = bars[bar].open;
        const bool forced = trade.close_cause == execution::CloseCause::RiskLimit;
        if (trade.entry_id != id || !trade.is_long || trade.qty != qty || forced != risk
            || trade.entry_price != at || trade.exit_price != exit
            || trade.entry_bar_index != bar || trade.exit_bar_index != bar) {
            std::fprintf(stderr, "FAIL daily loss: expected long %s %g at %g/%g on bar %d, "
                         "risk %d; got %s %s %.17g at %.17g/%.17g on bars %d/%d, risk %d\n",
                         id, qty, at, exit, bar, risk, trade.entry_id.c_str(),
                         trade.is_long ? "long" : "short", trade.qty, trade.entry_price,
                         trade.exit_price, trade.entry_bar_index, trade.exit_bar_index, forced);
            return false;
        }
        return true;
    };
    // The first changed tick adds 0.0625 to each loss. The first
    // 6.3125 crosses 5 but not 7.68. The last 4.3125 crosses 2% of
    // 185.4375 but not 5.
    bool ok = check_sale(0, "cycle", 3, 1, false, 64);
    // expectation corrected: 64 -> 63.75, because only the low changes the mark.
    // derived from recorded rules 21, 22 (machine play)
    ok &= check_sale(1, "tail", lot, 1, true, 63.75);
    ok &= check_sale(2, "control", 96, 3, false, 80);
    ok &= check_sale(3, "cycle", 2, 5, false, 72);
    // expectation corrected: 72 -> 71.75, because only the low changes the mark.
    // derived from recorded rules 21, 22 (machine play)
    ok &= check_sale(4, "tail", lot, 5, true, 71.75);
    return ok;
}
} // namespace

int main() {
    bool ok = check_both("drawdown percent then cash", [](Host& host) {
        host.set_pine_risk_max_drawdown(2, true);
        host.set_pine_risk_max_drawdown(5, false);
    });
    ok &= check_both("drawdown cash then percent", [](Host& host) {
        host.set_pine_risk_max_drawdown(5, false);
        host.set_pine_risk_max_drawdown(2, true);
    });
    // expectation corrected: 64 -> 63.75, because the high repeats the opening tick.
    // derived from recorded rules 21, 22 (machine play)
    ok &= check_both("daily loss percent then cash", [](Host& host) {
        host.set_pine_risk_max_intraday_loss(2, true);
        host.set_pine_risk_max_intraday_loss(5, false);
    }, 63.75);
    // The same cycle crosses 0.125 percent of the peak but not 32 cash.
    ok &= check_both("tighter drawdown percent then cash", [](Host& host) {
        host.set_pine_risk_max_drawdown(0.125, true);
        host.set_pine_risk_max_drawdown(32, false);
    });
    ok &= check_both("tighter drawdown cash then percent", [](Host& host) {
        host.set_pine_risk_max_drawdown(32, false);
        host.set_pine_risk_max_drawdown(0.125, true);
    });
    ok &= check_daily_loss();
    return ok ? 0 : 1;
}
