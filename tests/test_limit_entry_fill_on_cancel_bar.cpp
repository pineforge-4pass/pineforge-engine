/*
 * test_limit_entry_fill_on_cancel_bar.cpp — a resting limit entry still fills
 * on the bar whose own script run cancels it at the close.
 *
 * A bar's resting orders are matched along that bar's path first; the script
 * body runs at the bar's close after them. So when the first bar that reaches
 * a resting limit entry is also the bar whose script run calls
 * strategy.cancel(id) and then strategy.close(id), the entry has already
 * filled on that bar: the cancel finds no working order, and the close in the
 * same run exits the new position at the next bar's open.
 *
 * The script places one limit entry a few ticks away from a bar's close
 * (close -/+ ticks * mintick, put on the tick ladder), keeps it resting over
 * bars that never reach it,
 * and on a fixed later bar cancels the id and closes the position
 * unconditionally. That later bar is the first one that reaches the limit.
 * Expected, long and short, fill assumption 0: exactly one closed trade,
 * entered on the cancel bar at the limit price, closed at the next bar's open.
 * No TradingView side: the fill and cancel on the same invented bar
 * were not measured for these rows.
 *
 * NDEBUG-PROOF: every assertion uses the returning CHECK macro.
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

namespace {

int g_pass = 0;
int g_fail = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);\
            ++g_fail;                                                          \
        } else {                                                               \
            ++g_pass;                                                          \
        }                                                                      \
    } while (0)

bool near(double a, double b, double tol = 1e-9) {
    return std::fabs(a - b) <= tol;
}

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kTick = 0.01;                    // mintick; prices below are on its ladder
constexpr std::int64_t kDayMs = 86'400'000LL;     // one bar per day
constexpr std::int64_t kBaseMs = 946'684'800'000LL;  // a UTC midnight
constexpr int kPlaceBar = 2;       // the entry is placed at this bar's close
constexpr int kCancelBar = 9;      // first bar reaching the limit; its run cancels and closes
constexpr int kTailBars = 3;       // bars after the exit bar
constexpr int kOffsetTicks = 6;    // the entry's distance from the placing close
constexpr double kMid = 40.0;

// A price on the 0.01 ladder (the decimal spelling a script's literal has).
double on_ladder(double price) {
    return static_cast<double>(std::llround(price * 100.0)) / 100.0;
}

Bar mk_bar(int index, double o, double h, double l, double c) {
    Bar b;
    b.open = o;
    b.high = h;
    b.low = l;
    b.close = c;
    b.volume = 1000.0;
    b.timestamp = kBaseMs + static_cast<std::int64_t>(index) * kDayMs;
    return b;
}

class CancelBarFillScript final : public pineforge::source::PineStrategyHost {
public:
    explicit CancelBarFillScript(bool is_long) : is_long_(is_long) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 1;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption", 0.0);
    }

    double placed_limit() const { return limit_; }

    void on_source_bar(const Bar& bar) override {
        if (bar_index_ == kPlaceBar) {
            // Put on the tick ladder: tick rounding of a level is not this
            // test's target.
            limit_ = on_ladder(is_long_ ? bar.close - kOffsetTicks * syminfo_mintick_
                                        : bar.close + kOffsetTicks * syminfo_mintick_);
            strategy_entry("E", is_long_, limit_, kNaN, 1.0);
        }
        if (bar_index_ == kCancelBar) {
            strategy_cancel("E");
            strategy_close("E");
        }
    }

private:
    bool is_long_;
    double limit_ = kNaN;
};

// Bars 0 .. kCancelBar - 1 stay clear of the limit; bar kCancelBar opens on
// the safe side and reaches two ticks through it; the exit bar's open is the
// expected exit price.
std::vector<Bar> make_bars(bool is_long, double exit_open) {
    const double limit = on_ladder(is_long ? kMid - kOffsetTicks * kTick
                                           : kMid + kOffsetTicks * kTick);
    const double reach = on_ladder(is_long ? limit - 2 * kTick : limit + 2 * kTick);
    std::vector<Bar> bars;
    int index = 0;
    for (; index < kCancelBar; ++index) {
        bars.push_back(mk_bar(index, kMid, kMid + 0.04, kMid - 0.04, kMid));
    }
    if (is_long) {
        bars.push_back(mk_bar(index++, kMid, kMid + 0.04, reach, kMid));
    } else {
        bars.push_back(mk_bar(index++, kMid, reach, kMid - 0.04, kMid));
    }
    bars.push_back(mk_bar(index++, exit_open, exit_open + 0.05, exit_open - 0.05, exit_open));
    for (int tail = 0; tail < kTailBars; ++tail) {
        bars.push_back(mk_bar(index++, exit_open, exit_open + 0.05, exit_open - 0.05,
                              exit_open));
    }
    return bars;
}

void test_fill_stands_when_the_same_bar_cancels_at_close() {
    std::printf("test_fill_stands_when_the_same_bar_cancels_at_close\n");
    for (const bool is_long : {true, false}) {
        const double exit_open = is_long ? kMid + 0.25 : kMid - 0.25;
        const std::vector<Bar> bars = make_bars(is_long, exit_open);
        const double want_limit = on_ladder(is_long ? kMid - kOffsetTicks * kTick
                                                    : kMid + kOffsetTicks * kTick);

        CancelBarFillScript host(is_long);
        host.run(bars.data(), static_cast<int>(bars.size()));

        std::printf("  %s -> %d trade(s)\n", is_long ? "long" : "short", host.trade_count());
        CHECK(near(host.placed_limit(), want_limit));
        CHECK(host.trade_count() == 1);
        if (host.trade_count() == 1) {
            const Trade& t = host.get_trade(0);
            CHECK(t.is_long == is_long);
            CHECK(t.entry_bar_index == kCancelBar);
            CHECK(near(t.entry_price, want_limit));
            CHECK(t.exit_bar_index == kCancelBar + 1);
            CHECK(near(t.exit_price, exit_open));
        }
    }
}

}  // namespace

int main() {
    test_fill_stands_when_the_same_bar_cancels_at_close();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
