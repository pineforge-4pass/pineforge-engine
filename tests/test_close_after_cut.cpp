#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Phase = NativePathPhase;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

// The phase names the point or the stretch. Where the stretch matters
// the row also gives the price and how much of the stretch was passed.
struct Fill {
    std::string label;
    int bar;
    Phase phase;
    double closed, opened;
    double price = omitted, passed = omitted;
};

bool same(double got, double want) { return std::isnan(want) || got == want; }

struct Lot {
    const char* label;
    double units;
};

Bar flat(double price) { return {price, price, price, price, 1, 0}; }

class Book final : public source::PineStrategyHost {
public:
    using Orders = std::function<void(Book&, int)>;

    Book(double step, source::PineStrategyConfig config, const Orders& orders, int cap = 3,
         bool at_close = false)
        : orders_(orders) {
        attach_pine_execution_adapter();
        config.pyramiding = cap;
        config.process_orders_on_close = at_close;
        configure_pine_strategy(config);
        set_syminfo_mintick(.25);
        set_syminfo_pointvalue(1);
        if (step > 0) set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 4) at_call_ = live_position_size();
        if (bar == 5) after_fill_ = live_position_size();
        orders_(*this, bar);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills_.push_back({e.request().label, e.interval_index(), e.cursor.point.path_phase,
                          e.closed_units, e.opened_units, e.resolved_price, e.cursor.t});
    }

    bool check(const char* name, std::vector<Bar> bars, double at_call, double after_fill,
               std::initializer_list<Lot> lots, std::initializer_list<Fill> expected,
               double within = 0.0) {
        const auto off = [&](double got, double want) { return !(std::abs(got - want) <= within); };
        int count = 0;
        for (auto& bar : bars) bar.timestamp = ++count * 60'000;
        run(bars.data(), count, "1", "1");
        if (last_run_status() || !last_error().empty() || script_bars_processed() != count
            || off(at_call_, at_call)) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/%d, "
                         "position at call %.17g/%.17g\n", name, last_run_status(),
                         last_error().c_str(), static_cast<long long>(script_bars_processed()),
                         count, at_call_, at_call);
            return false;
        }
        if (fills_.size() != expected.size()) {
            std::fprintf(stderr, "%s FAIL: fills %zu/%zu; sequence NOT COMPARED; "
                         "position after fill %.17g/%.17g; observed:", name, fills_.size(),
                         expected.size(), after_fill_, after_fill);
            for (const auto& f : fills_) std::fprintf(stderr, " %s@%d", f.label.c_str(), f.bar);
            std::fputc('\n', stderr);
            return false;
        }
        std::size_t i = 0;
        for (const auto& want : expected) {
            const auto& got = fills_[i++];
            if (got.label != want.label || got.bar != want.bar || got.phase != want.phase
                || off(got.closed, want.closed) || off(got.opened, want.opened)
                || !same(got.price, want.price) || !same(got.passed, want.passed)) {
                std::fprintf(stderr, "%s FAIL: fill %zu '%s'/'%s', bar %d/%d, phase %d/%d, "
                             "closed %.17g/%.17g, opened %.17g/%.17g, price %.17g/%.17g, "
                             "passed %.17g/%.17g\n", name, i,
                             got.label.c_str(), want.label.c_str(), got.bar, want.bar,
                             int(got.phase), int(want.phase), got.closed, want.closed,
                             got.opened, want.opened, got.price, want.price,
                             got.passed, want.passed);
                return false;
            }
        }
        double final_position = 0.0;
        for (const auto& lot : lots) final_position += lot.units;
        if (off(after_fill_, after_fill) || off(live_position_size(), final_position)
            || pyramid_entries_.size() != lots.size()) {
            std::fprintf(stderr, "%s FAIL: after fill %.17g/%.17g, final %.17g/%.17g, "
                         "lots %zu/%zu; lot details NOT COMPARED\n", name, after_fill_, after_fill,
                         live_position_size(), final_position, pyramid_entries_.size(), lots.size());
            return false;
        }
        int index = 0;
        for (const auto& lot : lots) {
            if (open_trade_entry_id(index) != lot.label || off(open_trade_size(index), lot.units)) {
                std::fprintf(stderr, "%s FAIL: lot %d '%s'/'%s', signed units %.17g/%.17g\n",
                             name, index, open_trade_entry_id(index).c_str(), lot.label,
                             open_trade_size(index), lot.units);
                return false;
            }
            ++index;
        }
        return true;
    }

private:
    Orders orders_;
    std::vector<Fill> fills_;
    double at_call_ = omitted, after_fill_ = omitted;
};

// Both brackets are placed while the original lot is intact. Each
// reserves half, floored to whole steps, and fills at a different open.
bool brackets(const char* name, int side, double step, double units, double cut) {
    Book book(step, {}, [=](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", side > 0, omitted, omitted, units);
        if (bar == 1) {
            b.strategy_exit("first", "held", 100 + side, 100 - 5 * side, omitted, omitted, omitted, 50);
            b.strategy_exit("second", "held", 100 + 3 * side, 100 - 5 * side, omitted, omitted, omitted, 50);
        }
        if (bar == 4) b.strategy_close("held");
        if (bar == 5) b.strategy_entry("next", side < 0, omitted, omitted, 1);
    });
    // The book holds whole steps: the rest is counted in steps, not the
    // binary difference of the sizes. TradingView shows the same step.
    const double rest = std::round((units - cut - cut) / step) * step;
    const std::vector<Bar> bars{flat(100), flat(100), flat(100 + 2 * side), flat(100 + 4 * side),
                                flat(100), flat(100), flat(100)};
    return book.check(name, bars, side * rest, 0, {{"next", -1.0 * side}}, { // Measured on TradingView (2026-12-12): a close after a cut closes the rest.
        {"held", 1, Phase::Open, 0, side * units}, // Measured on TradingView (2026-12-12): a close after a cut closes the rest.
        {"first", 2, Phase::Open, cut, 0}, // Measured on TradingView (2026-12-12): a close after a cut closes the rest.
        {"second", 3, Phase::Open, cut, 0}, // Measured on TradingView (2026-12-12): a close after a cut closes the rest.
        {"__close__held", 5, Phase::Open, rest, 0}, // Measured on TradingView (2026-12-12): a close after a cut closes the rest.
        {"next", 6, Phase::Open, 0, -1.0 * side}, // Measured on TradingView (2026-12-12): a close after a cut closes the rest.
    });
}

// Opening size only, derived from recorded rule 18c.
// expectation corrected: literal 1.001 -> (1001 * 100000) * 1e-8,
// because each of the 1001 steps contributes 100000 hundred-millionths.
constexpr double opened_thousandths = (1001.0 * 100000.0) * 1e-8;

// The adverse gap costs 1.001 * .25. At half margin the shortfall is
// less than .001 of a unit on either side, so the call takes one unit.
bool margin(const char* name, int side) {
    source::PineStrategyConfig config;
    config.initial_capital = side > 0 ? 50.15 : 50.40;
    config.margin_long = config.margin_short = 50;
    Book book(.001, config, [=](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", side > 0, omitted, omitted, 1.001);
        if (bar == 4) b.strategy_close("held");
        if (bar == 5) b.strategy_entry("next", side < 0, omitted, omitted, .5);
    });
    // The book holds whole steps: the rest after the call is one step.
    constexpr double rest = .001;
    const std::vector<Bar> bars{flat(100), flat(100), flat(100 - side * .25), flat(100),
                                flat(100), flat(100), flat(100)};
    return book.check(name, bars, side * rest, 0, {{"next", -.5 * side}}, { // Measured on TradingView (2026-12-12): a close after a cut closes the rest.
        {"held", 1, Phase::Open, 0, side * opened_thousandths},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {"__margin_call__", 2, Phase::Open, 1, 0, 100 - side * .25, 0},
        {"__close__held", 5, Phase::Open, rest, 0}, // Measured on TradingView (2026-12-12): a close after a cut closes the rest.
        {"next", 6, Phase::Open, 0, -.5 * side}, // Measured on TradingView (2026-12-12): a close after a cut closes the rest.
    });
}

// A short at 99 needs 1060 at the high against 964. Buying one at
// 107 fits (9 * 107 = 963). At that fill the other nine have only
// 1034 - 9 * 8 = 962, so another call trades after the calculation.
bool call_at_close() {
    source::PineStrategyConfig config;
    config.initial_capital = 1034;
    config.slippage = 4;
    Book book(1, config, [](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", false, omitted, omitted, 10);
        if (bar == 4) b.strategy_close("held");
    });
    const std::vector<Bar> bars{flat(100), flat(100), flat(100), flat(100),
                                {100, 106, 99, 100, 1, 0}, flat(100)};
    return book.check("cut at close", bars, -9, 1, {{"__close__held", 1}}, { // Measured on TradingView (2026-12-12): a close keeps the units of its call.
        {"held", 1, Phase::Open, 0, -10}, // Measured on TradingView (2026-12-12): a close keeps the units of its call.
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {"__margin_call__", 4, Phase::High, 1, 0, 107, 0},
        {"__margin_call__", 4, Phase::Close, 1, 0, 101},
        {"__close__held", 5, Phase::Open, 8, 1}, // Measured on TradingView (2026-12-12): a close keeps the units of its call.
    });
}

// Derived, not measured: both held lots set the close size, but FIFO
// takes the second share from the older intervening lot.
bool separated_lots() {
    Book book(.001, {}, [](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", true, omitted, omitted, 1.001);
        if (bar == 1) b.strategy_order("cut", false, 1);
        if (bar == 2) b.strategy_entry("other", true, omitted, omitted, .5);
        if (bar == 3) b.strategy_entry("held", true, omitted, omitted, .062);
        if (bar == 4) b.strategy_close("held");
    });
    // Derived from the rule, not measured: one step, 500 steps and 62 steps.
    // expectation corrected: .5 - .062 -> 438 * step, because FIFO takes 62 of 500.
    constexpr double step = .001;
    const std::vector<Bar> bars(6, flat(100));
    return book.check("separated lots", bars, 563 * step, 500 * step,
                      {{"other", 438 * step}, {"held", 62 * step}}, {
        {"held", 1, Phase::Open, 0, opened_thousandths},
        {"cut", 2, Phase::Open, 1, 0},
        {"other", 3, Phase::Open, 0, .5},
        {"held", 4, Phase::Open, 0, .062},
        {"__close__held", 5, Phase::Open, 63 * step, 0},
    });
}

// Even the sum of the held lot and one more step can be off grid.
// Derived, not measured: the turn closes the remainder and opens
// exactly the one step requested for the new lot.
bool turn(int side) {
    Book book(.001, {}, [=](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", side > 0, omitted, omitted, 1.001);
        if (bar == 2) b.strategy_order("cut", side < 0, 1);
        if (bar == 4) b.strategy_entry("turn", side < 0, omitted, omitted, .001);
    });
    // The book holds whole steps: the rest after the cut is one step.
    constexpr double rest = .001;
    return book.check(side > 0 ? "turn from long" : "turn from short",
                      std::vector<Bar>(6, flat(100)), side * rest, -side * .001, {{"turn", -side * .001}}, {
        {"held", 1, Phase::Open, 0, side * opened_thousandths},
        {"cut", 3, Phase::Open, 1, 0},
        {"turn", 5, Phase::Open, rest, -side * .001},
    });
}

// A strategy on TradingView (its trade list read on 2026-12-13) holds a
// short that two margin calls have cut to these units. One calculation
// closes it and calls a long. The whole rest closes and the long opens at
// the same open. Here two orders make the cuts. This row, its mirror image
// and the rows below are derived, not measured. At these sizes the opening
// less its cuts can end one binary64 place below the units still held.
bool close_and_next(const char* name, int side, double next, int cap, bool at_close) {
    source::PineStrategyConfig config;
    config.initial_capital = 2e9;
    Book book(.01, config, [=](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", side > 0, omitted, omitted, 8487252.95);
        if (bar == 1) b.strategy_order("first", side < 0, 3395.08);
        if (bar == 2) b.strategy_order("second", side < 0, 282812.88);
        if (bar == 4) {
            b.strategy_close("held");
            b.strategy_entry("next", next > 0, omitted, omitted, std::abs(next));
        }
    }, cap, at_close);
    constexpr double rest = 8201044.99;
    const int wait = at_close ? 0 : 1;
    const Phase phase = at_close ? Phase::Close : Phase::Open;
    // The sizes are compared to a tenth of a step, because each side of a
    // compare may be its own sum.
    return book.check(name, std::vector<Bar>(7, flat(100)), side * rest, next, {{"next", next}}, {
        {"held", 0 + wait, phase, 0, side * 8487252.95},
        {"first", 1 + wait, phase, 3395.08, 0},
        {"second", 2 + wait, phase, 282812.88, 0},
        {"__close__held", 4 + wait, phase, rest, 0},
        {"next", 4 + wait, phase, 0, next},
    }, .001);
}

// Without a declared step there are no steps to count. A close that leaves
// a small part of the position is still not a whole close: the entry behind
// it takes the rest out and opens its own units. Derived, not measured.
bool rest_without_step(const char* name, int side) {
    Book book(0, {}, [=](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", side > 0, omitted, omitted, 2);
        if (bar == 1) b.strategy_entry("rest", side > 0, omitted, omitted, .0001);
        if (bar == 4) {
            b.strategy_close("held");
            b.strategy_entry("next", side < 0, omitted, omitted, 1);
        }
    });
    return book.check(name, std::vector<Bar>(7, flat(100)), side * 2.0001, -side, {{"next", -1.0 * side}}, {
        {"held", 1, Phase::Open, 0, 2.0 * side},
        {"rest", 2, Phase::Open, 0, .0001 * side},
        {"__close__held", 5, Phase::Open, 2, 0},
        {"next", 5, Phase::Open, .0001, -1.0 * side},
    }, 1e-9);
}
} // namespace

int main() {
    bool ok = true;
    for (int side : {1, -1}) {
        ok &= brackets(side > 0 ? "fine below long" : "fine below short", side, .001, 2.001, 1);
        ok &= brackets(side > 0 ? "fine above long" : "fine above short", side, .001, 4.001, 2);
        ok &= brackets(side > 0 ? "coarse below long" : "coarse below short", side, .1, 4.1, 2);
        ok &= brackets(side > 0 ? "coarse above long" : "coarse above short", side, .1, 2.1, 1);
        ok &= margin(side > 0 ? "margin long" : "margin short", side);
        ok &= turn(side);
    }
    ok &= close_and_next("turn from short", -1, 8391379.83, 1, false);
    ok &= close_and_next("turn from long", 1, -8391379.83, 1, false);
    // The close frees the only slot for an entry on the same side.
    ok &= close_and_next("short again", -1, -1, 1, false);
    ok &= close_and_next("short again at the close", -1, -1, 1, true);
    ok &= close_and_next("turn from short at the close", -1, 8391379.83, 1, true);
    ok &= rest_without_step("long without a step", 1);
    ok &= rest_without_step("short without a step", -1);
    ok &= separated_lots();
    ok &= call_at_close();
    return ok ? 0 : 1;
}
