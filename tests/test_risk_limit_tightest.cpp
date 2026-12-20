#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>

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

    Declare every_bar = nullptr;

    void on_source_bar(const Bar&) override {
        if (every_bar) every_bar(*this);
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

bool check(Cycle& host, const char* name, const char* when, std::optional<double> expected_exit) {
    constexpr std::int64_t start = 86400000;
    const Bar bars[] = {
        {48, 48, 48, 48, 8, start},
        {price, price, 63.75, price, 8, start + 60000},
        {72, 72, 72, 72, 8, start + 120000},
    };
    host.run(bars, 3, "1", "1");
    const std::size_t expected_trades = expected_exit ? 2 : 1;
    if (!host.last_error().empty() || host.closed_trade_count() != expected_trades) {
        std::fprintf(stderr, "FAIL %s (%s): expected %zu closed trades and no error, "
                     "got %zu and '%s'; risk exit NOT COMPARED\n",
                     name, when, expected_trades, host.closed_trade_count(), host.last_error().c_str());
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
    if (!expected_exit) {
        if (host.live_position_size() == lot && host.physical_position().lot_count == 1) return true;
        std::fprintf(stderr, "FAIL %s (%s): expected one open tail of %g, got %zu lots, size %g\n",
                     name, when, lot, host.physical_position().lot_count, host.live_position_size());
        return false;
    }
    const Trade tail = host.get_trade(1);
    if (tail.entry_id != "tail" || !tail.is_long || tail.close_cause != execution::CloseCause::RiskLimit
        || tail.qty != lot || tail.exit_price != *expected_exit || tail.exit_bar_index != 1) {
        std::fprintf(stderr, "FAIL %s (%s): expected risk sale of tail %g at %g on bar 1, "
                     "got %s %s %.17g at %.17g on bar %d, cause %d\n", name, when, lot, *expected_exit,
                     tail.entry_id.c_str(), tail.is_long ? "long" : "short", tail.qty,
                     tail.exit_price, tail.exit_bar_index, static_cast<int>(tail.close_cause));
        return false;
    }
    return true;
}

bool check_both(const char* name, Declare declare, double script_exit,
                std::optional<double> host_exit) {
    Cycle stored;
    declare(stored);
    bool ok = check(stored, name, "before run", host_exit);
    Cycle live(declare);
    ok &= check(live, name, "on bar", script_exit);
    return ok;
}

bool check_both(const char* name, Declare declare, double expected_exit = price) {
    return check_both(name, declare, expected_exit, expected_exit);
}

bool check_next_run() {
    Cycle host;
    host.set_pine_risk_max_intraday_loss(5, false);
    host.every_bar = [](Host& h) { h.set_pine_risk_max_drawdown(5, false); };
    bool ok = check(host, "script drawdown", "first run", price);
    // The host's daily limit still applies at the low. A stale drawdown
    // would sell at the open instead, before the first price change.
    host.every_bar = [](Host& h) { h.set_pine_risk_max_drawdown(2, true); };
    ok &= check(host, "host daily loss only reached", "second run", 63.75);
    return ok;
}

// The host can replace one unit without disturbing the other. A script
// can only tighten the limit, and only for the run making the call.
class LossAccount final : public Host {
public:
    using Setter = void (Host::*)(double, bool);

    explicit LossAccount(Setter setter) : setter_(setter) {
        source::PineStrategyConfig config{};
        config.initial_capital = 1000;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 30;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
    }

    void limit(double amount, bool percent) { (this->*setter_)(amount, percent); }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 1) {
            if (script_percent) limit(*script_percent, true);
            strategy_order("ten", true, 10);
        } else if (bar >= 2 && bar <= 5) {
            strategy_order("trim", false, 1);
        }
    }

    std::optional<double> script_percent;

private:
    Setter setter_;
};

bool check_stop(LossAccount& host, bool stream, const char* rule, const char* scenario, int bar) {
    std::array<Bar, 8> bars{};
    for (int i = 0; i < 8; ++i)
        bars[i] = {100, 100, 100, 100, 10, 86'400'000LL + i * 60'000LL};
    bool fed = true;
    if (stream) {
        fed = host.stream_begin(bars.data(), 1, "1", "1");
        for (int i = 1; fed && i < 8; ++i) fed = host.stream_push_bar(bars[i]);
        fed = fed && host.stream_end();
    } else {
        host.run(bars.data(), 8, "1", "1");
    }
    const char* mode = stream ? "stream" : "batch";
    const int trims = bar - 2;
    if (!fed || host.last_run_status() || !host.last_error().empty() || host.trade_count() != trims + 1) {
        std::fprintf(stderr, "FAIL %s %s (%s): expected feed 1, status 0, no error, %d trades; "
                     "got %d, %d, '%s', %d; risk exit NOT COMPARED\n", rule, scenario, mode,
                     trims + 1, fed, host.last_run_status(), host.last_error().c_str(), host.trade_count());
        return false;
    }
    const Trade sale = host.get_trade(trims);
    if (sale.close_cause != execution::CloseCause::RiskLimit || sale.entry_id != "ten"
        || sale.entry_bar_index != 2 || sale.exit_bar_index != bar || sale.qty != 10 - trims
        || host.live_position_size() != 0) {
        std::fprintf(stderr, "FAIL %s %s (%s): expected risk sale of %d on bar %d and flat; "
                     "got %s %.17g on bar %d, cause %d, position %.17g\n", rule, scenario, mode,
                     10 - trims, bar, sale.entry_id.c_str(), sale.qty, sale.exit_bar_index,
                     static_cast<int>(sale.close_cause), host.live_position_size());
        return false;
    }
    return true;
}

// The buy on bar 2 costs 30. At the four trims on bars 3 through 6,
// drawdown sees fees of 60, 90, 120, 150; daily loss sees 30, 60, 90,
// 120 before the current trim posts. No price change adds another look.
bool check_settings(LossAccount::Setter setter, const char* rule, bool stream, int first) {
    LossAccount wider(setter);
    wider.limit(5, true);
    bool ok = check_stop(wider, stream, rule, "initial 5%", first);
    wider.limit(10, true);
    ok &= check_stop(wider, stream, rule, "replaced by 10%", first + 2);

    LossAccount tighter(setter);
    tighter.limit(5, true);
    ok &= check_stop(tighter, stream, rule, "before script", first);
    tighter.limit(10, true);
    tighter.script_percent = 5;
    ok &= check_stop(tighter, stream, rule, "script 5%", first);
    tighter.script_percent.reset();
    ok &= check_stop(tighter, stream, rule, "host 10% again", first + 2);

    // 75 cash and 7.5% each trip one trim after 5% and one before 10%.
    LossAccount cash(setter);
    cash.limit(5, true);
    cash.limit(75, false);
    cash.limit(10, true);
    ok &= check_stop(cash, stream, rule, "cash retained", first + 1);
    LossAccount percent(setter);
    percent.limit(50, false);
    percent.limit(7.5, true);
    percent.limit(100, false);
    ok &= check_stop(percent, stream, rule, "percent retained", first + 1);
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
    // The fees exceed 5 cash and 0.125% of 4096 (5.12), but neither
    // 32 cash nor 2%. Only the script keeps the smaller first declaration.
    // expectation corrected: host 2 -> 1 closed trades, because 6.25 is below 32.
    bool ok = check_both("drawdown cash twice", [](Host& host) {
        host.set_pine_risk_max_drawdown(5, false);
        host.set_pine_risk_max_drawdown(32, false);
    }, price, std::nullopt);
    // expectation corrected: host 2 -> 1 closed trades, because 6.25 is below 2% (81.92).
    ok &= check_both("drawdown percent twice", [](Host& host) {
        host.set_pine_risk_max_drawdown(0.125, true);
        host.set_pine_risk_max_drawdown(2, true);
    }, price, std::nullopt);
    // expectation corrected: host 2 -> 1 closed trades, because the low costs 6.3125, below 32.
    ok &= check_both("daily loss cash twice", [](Host& host) {
        host.set_pine_risk_max_intraday_loss(5, false);
        host.set_pine_risk_max_intraday_loss(32, false);
    }, 63.75, std::nullopt);
    Cycle increasing;
    increasing.every_bar = [](Host& host) {
        host.set_pine_risk_max_intraday_loss(0.125, true);
        host.set_pine_risk_max_intraday_loss(2, true);
    };
    ok &= check(increasing, "daily loss percent small first", "every bar", 63.75);
    Cycle decreasing;
    decreasing.every_bar = [](Host& host) {
        host.set_pine_risk_max_intraday_loss(2, true);
        host.set_pine_risk_max_intraday_loss(0.125, true);
    };
    ok &= check(decreasing, "daily loss percent large first", "every bar", 63.75);
    // expectation corrected: host 2 -> 1 closed trades, because na removes the cash limit.
    ok &= check_both("drawdown then na", [](Host& host) {
        host.set_pine_risk_max_drawdown(5, false);
        host.set_pine_risk_max_drawdown(std::numeric_limits<double>::quiet_NaN(), false);
    }, price, std::nullopt);
    // expectation corrected: host 2 -> 1 closed trades, because infinity leaves daily cash unlimited.
    ok &= check_both("daily loss then infinity", [](Host& host) {
        host.set_pine_risk_max_intraday_loss(5, false);
        host.set_pine_risk_max_intraday_loss(std::numeric_limits<double>::infinity(), false);
    }, 63.75, std::nullopt);
    ok &= check_next_run();
    for (bool stream : {false, true}) {
        ok &= check_settings(&Host::set_pine_risk_max_drawdown, "drawdown", stream, 3);
        ok &= check_settings(&Host::set_pine_risk_max_intraday_loss, "daily loss", stream, 4);
    }
    ok &= check_both("drawdown percent then cash", [](Host& host) {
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
