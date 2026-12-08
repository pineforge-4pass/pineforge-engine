/*
 * test_counter_start_limit_entry_alive.cpp — the first order of a run, placed
 * after a long stretch of bars with no order at all, stays working.
 *
 * The script keeps its own step counter: -1 until the first bar at or after a
 * fixed anchor time, then 0, 1, 2, ... one per bar. On step 0 it places one
 * limit entry a few ticks away from that bar's close (close -/+ ticks *
 * mintick, put on the tick ladder); on a later step it cancels
 * that id and then closes the position, unconditionally. No earlier bar
 * carries any order. The run sets no trading start (trade_start_time stays at
 * its default), so only the engine's own order handling decides whether the
 * entry lives.
 *
 * Expected, for a long and a short entry and for a fill assumption of 0 and of
 * N ticks: exactly one closed trade, entered on the first bar after the
 * counter's start that reaches the limit, at the limit price, and closed at
 * the open of the bar after the cancel step. The reaching bar goes three ticks
 * past the N-tick band, so the exact-equality boundary (pinned by
 * tests/test_limit_fill_penetration.cpp) is not this test's target, and the
 * bars between the placement and the reaching bar never touch the limit.
 * No TradingView side: the first order after this invented idle prefix
 * was not measured for these sides and fill assumptions.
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
constexpr int kQuietBars = 1500;   // bars before the counter starts: no order at all
constexpr int kOffsetTicks = 7;    // the entry's distance from the step-0 close
constexpr int kReachStep = 3;      // first step whose bar reaches the limit
constexpr int kCancelStep = 9;     // the script cancels the id and closes here
constexpr int kTailBars = 4;       // bars after the exit bar
constexpr double kMid = 60.0;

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

// The counter's anchor: half a day before the first bar it starts on, so the
// start is "the first bar at or after the anchor", not a bar stamped on it.
constexpr std::int64_t kAnchorMs =
    kBaseMs + static_cast<std::int64_t>(kQuietBars) * kDayMs - kDayMs / 2;

class CounterStartLimitScript final : public pineforge::source::PineStrategyHost {
public:
    CounterStartLimitScript(bool is_long, int n_ticks) : is_long_(is_long) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 1;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption",
                             static_cast<double>(n_ticks));
    }

    int start_bar() const { return start_bar_; }
    double placed_limit() const { return limit_; }

    void on_source_bar(const Bar& bar) override {
        if (step_ == -1 && bar.timestamp >= kAnchorMs) {
            step_ = 0;
            start_bar_ = bar_index_;
        } else if (step_ >= 0) {
            ++step_;
        }
        if (step_ == 0) {
            // Put on the tick ladder: tick rounding of a level is not this
            // test's target.
            limit_ = on_ladder(is_long_ ? bar.close - kOffsetTicks * syminfo_mintick_
                                        : bar.close + kOffsetTicks * syminfo_mintick_);
            strategy_entry("E", is_long_, limit_, kNaN, 1.0);
        }
        if (step_ == kCancelStep) {
            strategy_cancel("E");
            strategy_close("E");
        }
    }

private:
    bool is_long_;
    int step_ = -1;
    int start_bar_ = -1;
    double limit_ = kNaN;
};

// Bars: kQuietBars quiet bars, the counter's start bar, steps 1 .. kReachStep - 1
// that stay clear of the limit, the reaching bar, flat bars through the cancel
// step, the exit bar (its open is the expected exit price) and a short tail.
std::vector<Bar> make_bars(bool is_long, int n_ticks, double exit_open) {
    const double limit = on_ladder(is_long ? kMid - kOffsetTicks * kTick
                                           : kMid + kOffsetTicks * kTick);
    const double reach = on_ladder(is_long ? limit - (n_ticks + 3) * kTick
                                           : limit + (n_ticks + 3) * kTick);
    std::vector<Bar> bars;
    int index = 0;
    for (; index < kQuietBars; ++index) {
        bars.push_back(mk_bar(index, kMid, kMid + 0.20, kMid - 0.20, kMid));
    }
    bars.push_back(mk_bar(index++, kMid, kMid + 0.05, kMid - 0.05, kMid));  // step 0
    for (int step = 1; step < kReachStep; ++step) {
        bars.push_back(mk_bar(index++, kMid, kMid + 0.03, kMid - 0.03, kMid));
    }
    if (is_long) {
        bars.push_back(mk_bar(index++, kMid, kMid + 0.05, reach, kMid));
    } else {
        bars.push_back(mk_bar(index++, kMid, reach, kMid - 0.05, kMid));
    }
    for (int step = kReachStep + 1; step <= kCancelStep; ++step) {
        bars.push_back(mk_bar(index++, kMid, kMid + 0.03, kMid - 0.03, kMid));
    }
    bars.push_back(mk_bar(index++, exit_open, exit_open + 0.05, exit_open - 0.05, exit_open));
    for (int tail = 0; tail < kTailBars; ++tail) {
        bars.push_back(mk_bar(index++, exit_open, exit_open + 0.05, exit_open - 0.05,
                              exit_open));
    }
    return bars;
}

void test_first_limit_entry_after_quiet_bars_fills() {
    std::printf("test_first_limit_entry_after_quiet_bars_fills\n");
    struct Case {
        bool is_long;
        int n_ticks;
    };
    const Case cases[] = {{true, 0}, {true, 5}, {false, 0}, {false, 5}};
    for (const Case& c : cases) {
        const double exit_open = c.is_long ? kMid + 0.30 : kMid - 0.30;
        const std::vector<Bar> bars = make_bars(c.is_long, c.n_ticks, exit_open);
        const double want_limit = on_ladder(c.is_long ? kMid - kOffsetTicks * kTick
                                                      : kMid + kOffsetTicks * kTick);

        CounterStartLimitScript host(c.is_long, c.n_ticks);
        host.run(bars.data(), static_cast<int>(bars.size()));

        std::printf("  %s N=%d -> %d trade(s)\n", c.is_long ? "long" : "short",
                    c.n_ticks, host.trade_count());
        CHECK(host.start_bar() == kQuietBars);
        CHECK(near(host.placed_limit(), want_limit));
        CHECK(host.trade_count() == 1);
        if (host.trade_count() == 1) {
            const Trade& t = host.get_trade(0);
            CHECK(t.is_long == c.is_long);
            CHECK(t.entry_bar_index == kQuietBars + kReachStep);
            CHECK(near(t.entry_price, want_limit));
            CHECK(t.exit_bar_index == kQuietBars + kCancelStep + 1);
            CHECK(near(t.exit_price, exit_open));
        }
    }
}

}  // namespace

int main() {
    test_first_limit_entry_after_quiet_bars_fills();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
