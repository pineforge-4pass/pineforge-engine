// Bar magnifier, default percent-of-equity sizing: the size of each lot of a
// reversal and of a second lot placed on the same bar.
//
// Measured on TradingView with an owned script (2026-12-10): bar magnifier on,
// process_orders_on_close and calc_on_order_fills off, 30 % of equity,
// pyramiding 2, margins 100, no commission or slippage.
// - A market entry is sized from the equity and the close of the bar that
//   placed it.
// - A stop entry is sized from the equity at placement over its fill price.
// - A stop entry placed while an opposite position is open opens its own size
//   plus that position when another entry placed on the same bar turned the
//   position inside the next bar, after its open. When that turn was a market
//   reversal filled at the bar's open, it opens its own size only.
//
// Every row prints "<row name>: engine qty <q>, expected <e>". A row passes
// when the engine's quantity is within one quantity step of the expected one.
// All bars are invented: 5-minute sub-bars under 15-minute chart bars.

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

constexpr double kCapital = 1000000.0;
constexpr double kPercent = 30.0;
constexpr double kStep = 0.001;
constexpr double kD = 2.0;           // the stop distance d
constexpr double kMirror = 200.0;    // short rows use the prices 200 - x
constexpr int kFillBar = 3;          // every measured lot fills on chart bar 3
constexpr std::int64_t kStart = 1775088000000LL;
constexpr std::int64_t kSub = 300000LL;

// Shapes, placed on chart bar 2 (k); P is placed on bar 0 and fills at bar 1's open.
// A: flat; a market L1 and a stop L2 at close + d, both on the row's side.
// A0: A without L2.
// B: P open on the other side; a market R and a stop L2 at close + d.
// B0: B without L2.
// C: P open on the other side; a stop R at close + d and a stop L2 at close + 2d.
// C0: C without L2.
enum class Shape { A, A0, B, B0, C, C0 };

struct Fill {
    double units = 0.0;
    double price = 0.0;
    int bar = -1;
};

struct Sub {
    double o, h, l, c;
};

class Host final : public source::PineStrategyHost {
public:
    Host(Shape shape, bool buy) : shape_(shape), buy_(buy) {
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = kPercent;
        config.pyramiding = 2;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", kStep);
    }

    void on_source_bar(const Bar& bar) override {
        const int index = pine_bar_index();
        if (index == last_bar_) return;
        last_bar_ = index;
        const bool opposite_first = shape_ == Shape::B || shape_ == Shape::B0
            || shape_ == Shape::C || shape_ == Shape::C0;
        if (index == 0 && opposite_first) strategy_entry("P", !buy_);
        if (index != 2) return;
        const double level_d = buy_ ? bar.close + kD : bar.close - kD;
        const double level_2d = buy_ ? bar.close + 2 * kD : bar.close - 2 * kD;
        switch (shape_) {
        case Shape::A:
        case Shape::A0:
            strategy_entry("L1", buy_);
            if (shape_ == Shape::A) strategy_entry("L2", buy_, kNaN, level_d);
            break;
        case Shape::B:
        case Shape::B0:
            strategy_entry("R", buy_);
            if (shape_ == Shape::B) strategy_entry("L2", buy_, kNaN, level_d);
            break;
        case Shape::C:
        case Shape::C0:
            strategy_entry("R", buy_, kNaN, level_d);
            if (shape_ == Shape::C) strategy_entry("L2", buy_, kNaN, level_2d);
            break;
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.opened_units == 0.0) return;
        fills[fill.request().label] = {std::abs(fill.opened_units), fill.resolved_price,
                                       fill.interval_index()};
    }

    std::map<std::string, Fill> fills;

private:
    Shape shape_;
    bool buy_;
    int last_bar_ = -1;
};

double floor_step(double units) {
    return std::floor(units / kStep + 1e-9) * kStep;
}

// The long side's sub-bars; a short row mirrors every price around 100.
std::vector<Bar> make_bars(Shape shape, bool buy) {
    const std::vector<Sub> common{
        {100.0, 100.2, 99.8, 100.1}, {100.1, 100.3, 99.9, 100.0}, {100.0, 100.2, 99.8, 100.0},
        {100.0, 100.2, 99.8, 99.9}, {99.9, 100.0, 99.6, 99.7}, {99.7, 99.8, 99.4, 99.5},
        {99.5, 99.6, 99.1, 99.2}, {99.2, 99.4, 98.9, 99.1}, {99.1, 99.3, 98.9, 99.0}};
    // Bar 3 opens one point above bar 2's close; a stop at close + d is
    // reached inside its second sub-bar.
    const std::vector<Sub> gap{
        {100.0, 100.4, 99.9, 100.2}, {100.2, 101.6, 100.1, 101.4}, {101.4, 101.6, 101.1, 101.3}};
    // Bar 3 opens below every stop; close + d is reached inside its second
    // sub-bar and close + 2d inside its third.
    const std::vector<Sub> inside{
        {99.2, 99.6, 99.0, 99.5}, {99.5, 101.8, 99.4, 101.5}, {101.5, 103.6, 101.4, 103.2}};
    std::vector<Sub> path = common;
    const bool stop_turn = shape == Shape::C || shape == Shape::C0;
    for (const auto& sub : stop_turn ? inside : gap) path.push_back(sub);
    const double last = path.back().c;
    for (int i = 0; i < 3; ++i) path.push_back({last, last + 0.1, last - 0.1, last});
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const Sub& s = path[i];
        const auto time = kStart + static_cast<std::int64_t>(i) * kSub;
        if (buy) bars.push_back(Bar{s.o, s.h, s.l, s.c, 1000, time});
        else bars.push_back(Bar{kMirror - s.o, kMirror - s.l, kMirror - s.h, kMirror - s.c, 1000, time});
    }
    return bars;
}

struct Run {
    std::map<std::string, Fill> fills;
    std::string error;
};

Run run(Shape shape, bool buy) {
    const auto bars = make_bars(shape, buy);
    Host host(shape, buy);
    host.run(bars.data(), static_cast<int>(bars.size()), "5", "15", true);
    return {host.fills, host.last_error()};
}

// One row: the lot `lot` of the shape's run against its expected quantity.
bool row(const char* name, const Run& r, const std::string& lot, double expected) {
    const auto found = r.fills.find(lot);
    if (!r.error.empty() || found == r.fills.end() || found->second.bar != kFillBar) {
        std::printf("NOT COMPARED %s: expected %s to fill on chart bar %d; run error '%s', filled: %s\n",
                    name, lot.c_str(), kFillBar, r.error.c_str(),
                    found == r.fills.end() ? "no" : "on another bar");
        return false;
    }
    const double engine = found->second.units;
    std::printf("%s: engine qty %.6f, expected %.6f\n", name, engine, expected);
    if (std::abs(engine - expected) < kStep) return true;
    std::printf("FAIL %s: off by %.1f steps\n", name, (engine - expected) / kStep);
    return false;
}

bool side_rows(bool buy) {
    const std::string side = buy ? " long" : " short";
    const auto price = [buy](double long_price) { return buy ? long_price : kMirror - long_price; };
    const double close0 = price(100.0);   // bar 0's close: P's placement
    const double fill0 = price(100.0);    // bar 1's open: P's fill
    const double close_k = price(99.0);   // bar 2's close: every other placement
    const double level_d = buy ? close_k + kD : close_k - kD;
    const double level_2d = buy ? close_k + 2 * kD : close_k - 2 * kD;
    const double fraction = kPercent / 100.0;
    // P, from flat: the equity and close of its bar (its fill has no gap).
    const double held = floor_step(fraction * kCapital / close0);
    // The equity at bar 2's close: P marked there; P is on the other side.
    const double held_sign = buy ? -1.0 : 1.0;
    const double equity_held = kCapital + held_sign * (close_k - fill0) * held;
    const double equity_flat = kCapital;

    bool ok = true;
    const Run a = run(Shape::A, buy);
    const Run a0 = run(Shape::A0, buy);
    const Run b = run(Shape::B, buy);
    const Run b0 = run(Shape::B0, buy);
    const Run c = run(Shape::C, buy);
    const Run c0 = run(Shape::C0, buy);

    // Market lots: the equity and close at placement. Bar 3 opens a point
    // away from bar 2's close, so the fill price would give about 1 % less.
    ok &= row(("A L1" + side).c_str(), a, "L1", floor_step(fraction * equity_flat / close_k));
    ok &= row(("A0 L1" + side).c_str(), a0, "L1", floor_step(fraction * equity_flat / close_k));
    ok &= row(("B0 R" + side).c_str(), b0, "R", floor_step(fraction * equity_held / close_k));
    // Stop lots: the equity at placement over the fill price (the stop level).
    ok &= row(("A L2" + side).c_str(), a, "L2", floor_step(fraction * equity_flat / level_d));
    ok &= row(("C R" + side).c_str(), c, "R", floor_step(fraction * equity_held / level_d));
    ok &= row(("C0 R" + side).c_str(), c0, "R", floor_step(fraction * equity_held / level_d));
    // B: the market reversal filled at bar 3's open, so L2 opens its own size.
    ok &= row(("B L2" + side).c_str(), b, "L2", floor_step(fraction * equity_held / level_d));
    // C: the stop reversal filled inside bar 3, so L2 opens its own size plus
    // the opposite position it was placed against.
    ok &= row(("C L2" + side).c_str(), c, "L2",
              floor_step(fraction * equity_held / level_2d) + held);
    return ok;
}
} // namespace

int main() {
    bool ok = side_rows(true);
    ok &= side_rows(false);
    return ok ? 0 : 1;
}
