#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {

using pineforge::Bar;
using pineforge::PositionSide;

constexpr double kTick = 0.01;
constexpr double kLimit = 100.00;
constexpr double kStop = 102.00;
constexpr double kNoPrice = std::numeric_limits<double>::quiet_NaN();
constexpr int kPenetration = 2;
constexpr int kProbeBar = 2;

enum class Form { Entry, Order, Exit, StopLimit, Market };

class LimitTickStrategy final : public pineforge::source::PineStrategyHost {
public:
    LimitTickStrategy(Form form, int penetration, double minimum_tick = kTick)
        : form_(form) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.backtest_fill_limits_assumption = penetration;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = minimum_tick;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            switch (form_) {
            case Form::Entry:     strategy_entry("E", true, kLimit, kNoPrice, 1.0); break;
            case Form::Order:     strategy_order("O", true, 1.0, kLimit, kNoPrice); break;
            case Form::StopLimit: strategy_entry("E", true, kLimit, kStop, 1.0); break;
            case Form::Exit:
            case Form::Market:    strategy_entry("E", true, kNoPrice, kNoPrice, 1.0); break;
            }
        } else if (form_ == Form::Exit && bar_index_ == 1
                   && position_side_ == PositionSide::LONG) {
            strategy_exit("X", "E", kLimit, kNoPrice);
        } else if (form_ != Form::Exit && bar_index_ == 3
                   && position_side_ == PositionSide::LONG) {
            strategy_close_all();
        }
    }

private:
    Form form_;
};

Bar bar(int index, double open, double high, double low, double close) {
    Bar b{};
    b.timestamp = 1'700'001'000'000LL + static_cast<std::int64_t>(index) * 900'000LL;
    b.open = open;
    b.high = high;
    b.low = low;
    b.close = close;
    b.volume = 1000.0;
    return b;
}

struct Excursion {
    const char* name;
    double buy_low;
    double sell_high;
    bool fills;
};

constexpr Excursion kExcursions[] = {
    {"touch",            100.00, 100.00, false},
    {"one tick beyond",   99.99, 100.01, false},
    {"two ticks beyond", 99.98, 100.02, true},
};

std::array<Bar, 5> bars_for(Form form, const Excursion& excursion) {
    if (form == Form::Exit) {
        return {bar(0, 99.00, 99.10, 98.90, 99.00),
                bar(1, 99.00, 99.10, 98.90, 99.00),
                bar(kProbeBar, 99.00, excursion.sell_high, 98.90, 99.00),
                bar(3, 99.00, 99.10, 98.90, 99.00),
                bar(4, 99.00, 99.10, 98.90, 99.00)};
    }
    // Only bar 1 can activate the stop; its entire range is above the limit.
    const double first_high = form == Form::StopLimit ? 102.20 : 101.10;
    return {bar(0, 100.50, 100.60, 100.40, 100.50),
            bar(1, 101.00, first_high, 100.90, 101.00),
            bar(kProbeBar, 101.00, 101.10, excursion.buy_low, 101.00),
            bar(3, 101.00, 101.10, 100.90, 101.00),
            bar(4, 101.00, 101.10, 100.90, 101.00)};
}

// A negative expected bar denotes no fill. A market close after an opening
// fill exposes its entry bar and price without traversing the limit again.
bool check_row(const char* name, const char* condition, LimitTickStrategy& strategy,
               bool exit_leg, int expected_bar, double expected_price,
               double expected_units) {
    const int status = strategy.last_run_status();
    if (status != 0) {
        std::fprintf(stderr, "NOT COMPARED %s / %s: expected run status 0, got %d\n",
                     name, condition, status);
        return false;
    }
    const int expected_trades = expected_bar < 0 ? 0 : 1;
    const auto trades = strategy.trade_count();
    const double units = strategy.live_position_size();
    const bool expected_book = trades == expected_trades && units == expected_units;
    if (!expected_book) {
        std::fprintf(stderr, "FAIL %s / %s: expected %d closed trades and %.17g open units;"
                             " got %lld and %.17g\n",
                     name, condition, expected_trades, expected_units,
                     static_cast<long long>(trades), units);
    }
    if (expected_trades == 1) {
        if (trades != 1) {
            std::fprintf(stderr, "NOT COMPARED %s / %s: fill bar and price need one closed trade;"
                                 " got %lld\n",
                         name, condition, static_cast<long long>(trades));
            return false;
        }
        const auto& trade = strategy.get_trade(0);
        const int fill_bar = exit_leg ? trade.exit_bar_index : trade.entry_bar_index;
        const double price = exit_leg ? trade.exit_price : trade.entry_price;
        if (fill_bar != expected_bar || price != expected_price) {
            std::fprintf(stderr, "FAIL %s / %s: expected fill on bar %d at %.17g;"
                                 " got bar %d at %.17g\n",
                         name, condition, expected_bar, expected_price, fill_bar, price);
            return false;
        }
    }
    return expected_book;
}

}  // namespace

int main() {
    const struct {
        Form form;
        const char* name;
    } limits[] = {
        {Form::Entry, "strategy.entry limit"},
        {Form::Order, "strategy.order limit"},
        {Form::Exit, "strategy.exit limit leg"},
        {Form::StopLimit, "activated stop-limit"},
    };

    bool passed = true;
    for (const auto& limit : limits) {
        const bool exit_leg = limit.form == Form::Exit;
        for (const auto& excursion : kExcursions) {
            const auto bars = bars_for(limit.form, excursion);
            LimitTickStrategy strategy(limit.form, kPenetration);
            strategy.run(bars.data(), static_cast<int>(bars.size()));
            if (check_row(limit.name, excursion.name, strategy, exit_leg,
                          excursion.fills ? kProbeBar : -1, kLimit,
                          exit_leg && !excursion.fills ? 1.0 : 0.0)) {
                std::printf("PASS %s / %s\n", limit.name, excursion.name);
            } else {
                passed = false;
            }
        }
    }

    const auto market_bars = bars_for(Form::Market, kExcursions[0]);
    bool market_passed = true;
    for (int n : std::array<int, 2>{0, kPenetration}) {
        LimitTickStrategy strategy(Form::Market, n);
        strategy.run(market_bars.data(), static_cast<int>(market_bars.size()));
        if (!check_row("market entry", n == 0 ? "N = 0" : "N = 2", strategy, false,
                       1, market_bars[1].open, 0.0)) {
            market_passed = false;
        }
    }
    if (market_passed) {
        std::printf("PASS market entry / N = 0 and N = 2\n");
    }

    const auto check_entry = [&](const char* name, const std::array<Bar, 5>& bars,
                                 int n, double minimum_tick, int expected_bar) {
        LimitTickStrategy strategy(Form::Entry, n, minimum_tick);
        strategy.run(bars.data(), static_cast<int>(bars.size()));
        if (check_row("strategy.entry limit", name, strategy, false,
                      expected_bar, kLimit, 0.0)) {
            std::printf("PASS strategy.entry limit / %s\n", name);
        } else {
            passed = false;
        }
    };
    check_entry("open four ticks beyond with fifty required",
                {bar(0, 101.00, 101.25, 100.75, 101.00),
                 bar(1, 101.00, 101.25, 98.75, 98.75),
                 bar(2, 99.00, 101.25, 98.75, 101.00),
                 bar(3, 101.00, 101.25, 100.75, 101.00),
                 bar(4, 101.00, 101.25, 100.75, 101.00)},
                50, 0.25, -1);
    check_entry("intrabar fifty-five ticks beyond with fifty required",
                {bar(0, 101.00, 101.25, 100.75, 101.00),
                 bar(1, 101.00, 101.25, 100.75, 101.00),
                 bar(2, 101.00, 101.25, 86.25, 101.00),
                 bar(3, 101.00, 101.25, 100.75, 101.00),
                 bar(4, 101.00, 101.25, 100.75, 101.00)},
                50, 0.25, kProbeBar);

    // Two quarter ticks are required even below the boundary. The first low
    // rounds back to the limit; the second reaches the required price.
    constexpr double minimum_tick = 0.25;
    constexpr double thresholds[] = {kLimit};
    constexpr double ticks[] = {0.0625, minimum_tick};
    const struct {
        const char* name;
        double low;
        int expected_bar;
    } tick_table_rows[] = {
        {"two finest steps below the limit", 99.875, -1},
        {"two minimum ticks below the limit", 99.50, kProbeBar},
    };
    for (const auto& row : tick_table_rows) {
        const std::array<Bar, 5> bars = {
            bar(0, 101.00, 101.25, 100.75, 101.00),
            bar(1, 101.00, 101.25, 100.75, 101.00),
            bar(kProbeBar, 101.00, 101.25, row.low, 101.00),
            bar(3, 101.00, 101.25, 100.75, 101.00),
            bar(4, 101.00, 101.25, 100.75, 101.00),
        };
        LimitTickStrategy strategy(Form::Entry, kPenetration);
        strategy.set_syminfo_mintick(minimum_tick);
        strategy.set_price_tick_table(thresholds, ticks, 1);
        strategy.run(bars.data(), static_cast<int>(bars.size()));
        constexpr const char* name = "strategy.entry limit with a tick table";
        if (check_row(name, row.name, strategy, false, row.expected_bar, kLimit, 0.0)) {
            std::printf("PASS %s / %s\n", name, row.name);
        } else {
            passed = false;
        }
    }
    return passed && market_passed ? 0 : 1;
}
