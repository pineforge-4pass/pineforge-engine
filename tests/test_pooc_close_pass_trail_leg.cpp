#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kEntryPrice = 72.0;
constexpr double kTick = 0.25;
constexpr double kUnits = 3.0;
constexpr int kReissueBar = 2;

int failed = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        ++failed; std::printf("FAIL line %d: %s\n", __LINE__, #expr); \
    } \
} while (0)

Bar flat_bar(double price) {
    Bar bar{};
    bar.open = price; bar.high = price; bar.low = price; bar.close = price;
    bar.volume = 200.0;
    return bar;
}

struct ReissuedTrailStrategy final : source::PineStrategyHost {
    explicit ReissuedTrailStrategy(bool long_side) : is_long(long_side) {
        source::PineStrategyConfig config;
        config.initial_capital = 4000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = kUnits;
        config.pyramiding = 1;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(kTick);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", is_long, kNaN, kNaN, kUnits);
        else if (live_position_size() == 0.0) return;
        const double trail = pine_bar_index() < kReissueBar ? 6.25 : 0.625;
        const double stop = kEntryPrice + (is_long ? -9.0 : 9.0);
        strategy_exit("X", "E", kNaN, stop, trail, trail);
    }

    void run_fixture(std::vector<Bar> bars) {
        for (size_t i = 0; i < bars.size(); ++i) {
            bars[i].timestamp = 2400000LL + i * 60000;
        }
        run(bars.data(), static_cast<int>(bars.size()));
    }

    bool is_long;
};

// Long and short with a written stop: derived from the rule, not measured.
// The earlier trail cannot arm on this path. Only the reissue on the flat
// bar reaches activation, and its offset floors to zero. The following
// bar opens at a different price, so an exit deferred there is visible.
void test_reissued_trail_fills_at_close(bool is_long) {
    const double side = is_long ? 1.0 : -1.0;
    const double close = kEntryPrice + side * 2 * kTick;
    ReissuedTrailStrategy strategy(is_long);
    strategy.run_fixture({flat_bar(kEntryPrice), flat_bar(kEntryPrice),
                          flat_bar(close), flat_bar(kEntryPrice - side * kTick)});
    if (!strategy.last_error().empty() || strategy.closed_trade_count() != 1) {
        std::printf("NOT COMPARED %s: trades %zu (want 1), error '%s' (want empty)\n",
                    is_long ? "long" : "short", strategy.closed_trade_count(),
                    strategy.last_error().c_str());
        ++failed;
        return;
    }
    const Trade& trade = strategy.get_trade(0);
    CHECK(trade.is_long == is_long);
    CHECK(trade.entry_bar_index == 0);
    CHECK(trade.exit_bar_index == kReissueBar);
    CHECK(std::abs(trade.exit_price - close) < 1e-9);
    CHECK(trade.exit_id == "X");
    CHECK(trade.qty == kUnits);
    CHECK(strategy.live_position_size() == 0.0);
}

void test_reissued_trail_rests_short_of_activation() {
    ReissuedTrailStrategy strategy(true);
    strategy.run_fixture({flat_bar(kEntryPrice), flat_bar(kEntryPrice),
                          flat_bar(kEntryPrice), flat_bar(kEntryPrice - kTick)});
    CHECK(strategy.last_error().empty());
    CHECK(strategy.closed_trade_count() == 0);
    CHECK(strategy.live_position_size() == kUnits);
}
}  // namespace

int main() {
    test_reissued_trail_fills_at_close(true);
    test_reissued_trail_fills_at_close(false);
    test_reissued_trail_rests_short_of_activation();
    return failed ? 1 : 0;
}
