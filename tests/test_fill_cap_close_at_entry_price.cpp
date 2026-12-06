// TradingView closes the trade at its entry price on the entry bar when
// strategy.risk.max_intraday_filled_orders stops the strategy on the bar the
// entry fills (#1364): the trade shows the same entry and exit price, with the
// exit signal "Close Position (Max number of filled orders in one day)".
//
// Here the capped entry is a market order that fills at a bar open lying
// between two ticks, so the fill is booked at the open's nearest tick. The
// cap's close must still book that entry price, not the bar's high (long) or
// low (short).

#include <cstdint>
#include <cstdio>
#include <string>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

namespace {

constexpr std::int64_t kT0 = 1743379200000LL;  // 2025-03-31 00:00 UTC
constexpr std::int64_t kBar = 900'000LL;       // 15 minutes
constexpr double kTick = 0.25;

int failures = 0;

void check(bool ok, const char* expression, int line) {
    if (ok) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
    ++failures;
}

#define CHECK(expr) check((expr), #expr, __LINE__)

Bar make_bar(double open, double high, double low, double close, std::int64_t timestamp) {
    Bar bar{};
    bar.open = open;
    bar.high = high;
    bar.low = low;
    bar.close = close;
    bar.volume = 1.0;
    bar.timestamp = timestamp;
    return bar;
}

class FillCapEntryPriceStrategy final : public source::PineStrategyHost {
public:
    explicit FillCapEntryPriceStrategy(bool is_long) : is_long_(is_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 1000000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 4;
        configure_pine_strategy(cfg);
        set_syminfo_mintick(kTick);
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_intraday_filled_orders(3);
        if (bar_index_ == 0) {
            strategy_entry("first", is_long_);
        } else if (bar_index_ == 4) {
            strategy_close("first");
        } else if (bar_index_ == 8) {
            strategy_entry("capped", is_long_);
        }
    }

private:
    bool is_long_;
};

void check_cap_close_books_entry_price(bool is_long) {
    // Fills of the day: "first" at bar 1's open, its close at bar 5's open,
    // and "capped" at bar 9's open, the third fill, which reaches the cap.
    // Bar 9 opens between ticks: 2420.2 and 2420.3 both book 2420.25.
    const double capped_open = is_long ? 2420.2 : 2420.3;
    const Bar bars[] = {
        make_bar(2400.0, 2400.0, 2400.0, 2400.0, kT0 + 0 * kBar),
        make_bar(2400.0, 2402.0, 2398.0, 2401.0, kT0 + 1 * kBar),
        make_bar(2401.0, 2403.0, 2400.0, 2402.0, kT0 + 2 * kBar),
        make_bar(2402.0, 2406.0, 2401.0, 2405.0, kT0 + 3 * kBar),
        make_bar(2405.0, 2409.0, 2404.0, 2408.0, kT0 + 4 * kBar),
        make_bar(2410.0, 2412.0, 2409.0, 2411.0, kT0 + 5 * kBar),
        make_bar(2411.0, 2414.0, 2410.0, 2413.0, kT0 + 6 * kBar),
        make_bar(2413.0, 2416.0, 2412.0, 2415.0, kT0 + 7 * kBar),
        make_bar(2415.0, 2419.0, 2414.0, 2418.0, kT0 + 8 * kBar),
        make_bar(capped_open, 2424.0, 2416.0, 2422.0, kT0 + 9 * kBar),
        make_bar(2422.0, 2425.0, 2420.0, 2423.0, kT0 + 10 * kBar),
        make_bar(2423.0, 2426.0, 2421.0, 2425.0, kT0 + 11 * kBar),
    };
    FillCapEntryPriceStrategy strategy(is_long);
    strategy.run(bars, 12);

    CHECK(strategy.last_error().empty());
    const int count = strategy.trade_count();
    CHECK(count == 2);
    if (count != 2) {
        std::fprintf(stderr, "NOT COMPARED (%s): expected 2 closed trades, got %d\n",
                     is_long ? "long" : "short", count);
        return;
    }
    const Trade capped = strategy.get_trade(1);
    CHECK(capped.entry_id == "capped");
    CHECK(capped.is_long == is_long);
    CHECK(capped.exit_comment == "Close Position (Max number of filled orders in one day)");
    CHECK(capped.entry_time == kT0 + 9 * kBar);
    CHECK(capped.exit_time == kT0 + 9 * kBar);
    CHECK(capped.entry_price == 2420.25);
    CHECK(capped.exit_price == capped.entry_price);
    if (capped.exit_price != capped.entry_price) {
        std::fprintf(stderr, "%s: cap close booked %.6f, entry %.6f\n",
                     is_long ? "long" : "short", capped.exit_price, capped.entry_price);
    }
}

}  // namespace

int main() {
    check_cap_close_books_entry_price(/*is_long=*/true);
    check_cap_close_books_entry_price(/*is_long=*/false);
    if (failures == 0) std::printf("test_fill_cap_close_at_entry_price: all passed\n");
    return failures == 0 ? 0 : 1;
}
