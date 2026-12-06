// Three exits of one long entry of 3 contracts, one contract each (#1392).
// The first exit has a limit; the second gains its limit once the first
// has filled; the runner's stop moves up once only one contract is left.
//
// Three rows pin TradingView measurements: first captures (2026-12-06) of
// one owned diagnostic script of this shape on a 15-minute futures chart,
// run with calc_on_order_fills on and off. The bars below are synthetic,
// with the same path order and the same levels relative to the entry:
//   - "later bar": the gained limit lies beyond the fill bar's high; it
//     fills on a later bar at its limit;
//   - "entry bar": the gained limit is passed on the leg where the first
//     exit filled; it fills at the next point of the path, the bar's high;
//   - "bar close only" (calc_on_order_fills off): every gained limit or
//     moved stop first applies on the next bar.
// The two "after stop reissue" rows (the same shapes one bar later, after
// the stops were issued again at a bar close) match a second TradingView
// export (2026-12-06) of an owned diagnostic script with these three legs
// on a 15-minute chart: after such a reissue, once the first exit has
// filled, the second still gains its limit and fills at it on a later bar,
// or at the bar's high when that bar's path passes it; the runner's stop
// then moves up.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double absent = std::numeric_limits<double>::quiet_NaN();

class ThreeExits final : public source::PineStrategyHost {
public:
    explicit ThreeExits(bool recalculate) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.calc_on_order_fills = recalculate;
        config.process_orders_on_close = false;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("entry", true, absent, absent, 3.0);
        const double held = signed_position_size();
        if (held <= 0) return;
        const double avg = position_avg_price();
        if (held == 3) leg("first", avg + 5, avg - 40);
        if (held >= 2) leg("second", held == 2 ? avg + 12 : absent, avg - 40);
        leg("runner", absent, held == 1 ? avg + 6 : avg - 40);
    }

private:
    void leg(const char* id, double limit, double stop) {
        strategy_exit(id, "entry", limit, stop, absent, absent, absent, 100.0, {}, 1.0);
    }
};

struct Prices { double open, high, low, close; };
struct Exit { const char* id; int bar; double price; };

bool check(const char* name, bool recalculate,
           std::initializer_list<Prices> tape, const std::array<Exit, 3>& expected) {
    ThreeExits host(recalculate);
    std::vector<Bar> bars;
    std::int64_t stamp = 1'735'689'600'000LL;
    for (const Prices& p : tape) {
        bars.push_back({p.open, p.high, p.low, p.close, 1000.0, stamp});
        stamp += 900'000;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (host.last_run_status() != 0 || !host.last_error().empty()) {
        std::fprintf(stderr, "%s NOT COMPARED: expected status 0, got %d: %s\n",
                     name, host.last_run_status(), host.last_error().c_str());
        return false;
    }

    std::array<int, 3> counts{};
    bool ok = true;
    for (int i = 0; i < host.trade_count(); ++i) {
        const Trade& t = host.get_trade(i);
        std::size_t j = 0;
        while (j < expected.size() && t.exit_id != expected[j].id) ++j;
        if (j == expected.size()) {
            std::fprintf(stderr, "FAIL %s: unexpected exit '%s', bar %d, qty %g at %g\n",
                         name, t.exit_id.c_str(), t.exit_bar_index, t.qty, t.exit_price);
            ok = false;
            continue;
        }
        const Exit& e = expected[j];
        ++counts[j];
        if (t.open_at_end || !t.is_long || t.entry_id != "entry" || t.entry_bar_index != 1
            || t.entry_price != 100 || t.qty != 1 || t.exit_bar_index != e.bar
            || t.exit_price != e.price) {
            std::fprintf(stderr, "FAIL %s/%s: expected long entry bar 1 at 100, 1 closed on "
                         "bar %d at %g; got %s bar %d at %g, long=%d open=%d, %g on bar %d at %g\n",
                         name, e.id, e.bar, e.price, t.entry_id.c_str(), t.entry_bar_index,
                         t.entry_price, t.is_long, t.open_at_end, t.qty, t.exit_bar_index, t.exit_price);
            ok = false;
        }
    }
    for (std::size_t j = 0; j < expected.size(); ++j) {
        if (counts[j] != 1) {
            std::fprintf(stderr, "FAIL %s/%s: expected 1 exit on bar %d at %g, got %d\n",
                         name, expected[j].id, expected[j].bar, expected[j].price, counts[j]);
            ok = false;
        }
    }
    if (ok) std::printf("PASS %s\n", name);
    return ok;
}
} // namespace

int main() {
    const Prices signal{100, 100, 100, 100};
    const Prices quiet{100, 101, 99, 100};
    const Prices first_only{100, 108, 86, 93};
    const Prices both_targets{100, 124, 94, 112};
    const Prices next_open{113, 135, 99, 125};

    // Bar 1 opens three at 100 and runs 100 -> 108 -> 86 -> 93. One
    // sells at 105; its fill adds 112, beyond 108. Bar 2 walks 94 -> 80
    // -> 134 -> 127, so the resting limit sells one at 112. The runner
    // cannot use the earlier low of 80; bar 3 first crosses its new 106.
    bool ok = check("later bar", true,
        {signal, first_only, {94, 134, 80, 127}, {126, 130, 102, 109}},
        {{{"first", 1, 105}, {"second", 2, 112}, {"runner", 3, 106}}});
    // With a quiet entry bar the stop is reissued at its close, before
    // bar 2 sells the first unit. Bar 3 rises through 112 and this time
    // falls back through 106: both remaining units must close separately.
    ok &= check("later bar after stop reissue", true,
        {signal, quiet, first_only, {94, 134, 80, 105}},
        {{{"first", 2, 105}, {"second", 3, 112}, {"runner", 3, 106}}});

    // Bar 1 opens three at 100 and runs 100 -> 94 -> 124 -> 112. One
    // sells at 105 on the rise. The recalculation adds the 112 limit;
    // the next path point is 124, so it sells one at 124. The low of 94
    // is already past. Bar 2 goes from 113 down to 99, crossing 106.
    ok &= check("entry bar", true,
        {signal, both_targets, next_open},
        {{{"first", 1, 105}, {"second", 1, 124}, {"runner", 2, 106}}});
    // The same rise after the stop has been reissued still has 124 as its
    // next print after 105. Only the bars of the three exits move by one.
    ok &= check("same bar after stop reissue", true,
        {signal, quiet, both_targets, next_open},
        {{{"first", 2, 105}, {"second", 2, 124}, {"runner", 3, 106}}});

    // Same entry and first two paths, but exits are first issued at bar
    // 1's close. Bar 2 opens above 105 and sells one at 113. Only its
    // close adds 112: bar 3 opens above it and sells one at 125. Bar 3's
    // close raises the stop to 106; bar 4 goes 132 -> 135 -> 83 -> 93
    // and sells the last unit at 106 on the way down.
    ok &= check("bar close only", false,
        {signal, both_targets, next_open, {125, 137, 115, 132}, {132, 135, 83, 93}},
        {{{"first", 2, 113}, {"second", 3, 125}, {"runner", 4, 106}}});
    return ok ? 0 : 1;
}
