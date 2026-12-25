#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include "native_current_fixture.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace r4_test;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Row {
    const char* name;
    int units, exits;
    double early, late, expected;
};
// The best price since the position was opened. docs/pages/live-surface.md: the high since
// the fill for a long, the low for a short. What a trail has seen since its own start does
// not matter.
// expectation corrected: nan, nan, 106, nan, 108 -> 110, because the position opened at
// 110 and no price up to the row "same" is higher.
constexpr Row rows[] = {
    {"before the entry", 0, 0, none, none, none},
    {"no trail", 2, 0, none, none, 110},
    {"waiting", 2, 1, none, none, 110},
    {"one started", 2, 2, 106, none, 110},
    {"different", 2, 2, 106, 104, 110},
    {"same", 2, 2, 108, 108, 110},
    {"new high", 2, 2, 112, 112, 112},
    {"turned", -2, 0, none, none, 100},
    {"closed", 0, 0, none, none, none},
    {"zero", -2, 1, 0, none, 0},
};
constexpr int zero_row = 9;

bool same(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }

void observe(BacktestEngine& host, int i, int count, double early, double late,
             const source::PendingIntentView* pending = nullptr) {
    const auto& row = rows[i];
    const auto units = host.live_position_size();
    const char* route = pending ? "source" : "native";
    if (units != row.units || count != row.exits ||
        !same(early, row.early) || !same(late, row.late)) {
        std::cerr << "NOT COMPARED: " << route << ' ' << row.name << " units " << units << '/' << row.units
                  << ", exits " << count << '/' << row.exits << ", bests " << early << '/'
                  << row.early << " and " << late << '/' << row.late << '\n';
        ++failures;
        return;
    }
    const auto check = [&](const char* reader, double actual) {
        if (same(actual, row.expected)) return;
        std::cerr << "FAIL: " << route << ' ' << row.name << ' ' << reader
                  << " got " << actual << ", expected " << row.expected << '\n';
        ++failures;
    };
    if (pending) check("pending", pending->trail_best_price());
    check("host", host.trail_best_price());
    check("observer", host.observe_trail_best_price_v1());
    check("C", strategy_trail_best_price(&host));
}

struct Source final : source::PineStrategyHost {
    explicit Source(bool buy) : buy(buy) {
        configure_pine_strategy({});
        set_syminfo_mintick(1);
    }
    bool buy;
    int seen = 0;

    void read(int i) {
        const int count = pending_order_count();
        const auto best = [&](int index) {
            double stop = none, limit = none, start = none;
            if (index < count)
                REQUIRE(pending_order_effective_levels(index, &stop, &limit, &start) == 0);
            return stop + (buy ? 20 : -20);
        };
        observe(*this, i, count, best(0), best(1), &pending_intent_view());
        ++seen;
    }

    void on_source_bar(const Bar&) override {
        const auto bar = pine_bar_index();
        if (buy && bar <= 1) read(bar);
        if (bar == 0) strategy_entry("entry", buy, none, none, 2);
        if (bar == 1 || (buy && bar == 2))
            strategy_exit(bar == 1 ? "early" : "late", "entry", none, none,
                          none, 20, buy ? 101 : 0, 50);
        if (buy && bar > 0) read(bar + 1);
        if (!buy && bar == 2) read(zero_row);
        if (bar == 5) {
            strategy_cancel_all();
            strategy_entry("turn", false, none, none, 2);
        }
        if (bar == 6) strategy_close_all();
    }
};

void compare(bool buy) {
    // The position opened at 110. Only the early trail sees 106 before
    // the late one reaches 104. Both then see 108 and 112. The position turns
    // at 100 and is closed there. A short gaps to zero.
    const Bar bars[] = {{110, 110, 110, 110, 1, T}, {110, 110, 100, 100, 1, T + 60000},
                        buy ? Bar{100, 106, 100, 100, 1, T + 120000}
                            : Bar{0, 0, 0, 0, 1, T + 120000},
                        {100, 104, 100, 100, 1, T + 180000}, {100, 108, 100, 100, 1, T + 240000},
                        {100, 112, 100, 100, 1, T + 300000}, {100, 100, 100, 100, 1, T + 360000},
                        {100, 100, 100, 100, 1, T + 420000}};
    const int n = buy ? 8 : 3;
    Source source_host(buy);
    source_host.run(bars, n, "1", "1");
    const int expected = buy ? 9 : 1;
    if (source_host.last_run_status() || source_host.seen != expected) {
        std::cerr << "NOT COMPARED: source status " << source_host.last_run_status()
                  << "/0, observations " << source_host.seen << '/' << expected << '\n';
        ++failures;
        return;
    }

    Host native;
    std::vector<no::RequestHandle> handles;
    native.calculation = [&](Host& h) {
        const int bar = h.calculations - 1;
        if (buy && bar <= 1) observe(h, bar, 0, none, none);
        if (bar == 0) put(h, tx(buy ? 2 : -2));
        if (bar == 1 || (buy && bar == 2)) {
            auto order = reduce(1, bar == 1 ? "early" : "late");
            // A short needs a positive arm; its first qualifying print is zero.
            order.trigger = no::Trail{20, buy ? 101.0 : 1.0};
            handles.push_back(put(h, order));
        }
        const auto best = [&](std::size_t index) {
            if (index >= handles.size()) return none;
            const auto state = h.trail_state(handles[index]);
            REQUIRE(state);
            return state->activated ? state->best_price : none;
        };
        if ((buy && bar > 0) || (!buy && bar == 2))
            observe(h, buy ? bar + 1 : zero_row, static_cast<int>(handles.size()), best(0), best(1));
        if (bar == 5) {
            REQUIRE(h.cancel_all() == 2);
            handles.clear();
            put(h, tx(-4));
        }
        if (bar == 6) put(h, flat());
    };
    auto setup = spec("position-trail-best");
    // The short's last bar trades at zero, as the script run allows.
    setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    REQUIRE(native.configure_native(setup).status == NativeSetupStatus::Applied);
    native.run(bars, n);
    completed(native);
    if (native.calculations != n) {
        std::cerr << "NOT COMPARED: native calculations " << native.calculations << '/' << n << '\n';
        ++failures;
    }
}

void older_lot(const char* route, BacktestEngine& host) {
    const double units = host.live_position_size(), average = strategy_position_avg_price(&host),
                 best = strategy_trail_best_price(&host);
    if (units == 1 && average == 100 && best == 130) return;
    std::cerr << "FAIL: " << route << " after the older lot left: units " << units << "/1 at "
              << average << "/100, best " << best << "/130\n";
    ++failures;
}

struct TwoLots final : source::PineStrategyHost {
    TwoLots() {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override {
        const auto bar = pine_bar_index();
        if (bar == 0) strategy_entry("older", true, none, none, 1);
        if (bar == 2) strategy_entry("younger", true, none, none, 1);
        if (bar == 3) strategy_close("older");
    }
};

// The older lot opened at 110, saw 130 and leaves at 105. The younger one opened at 100.
// The position is the same one all the time, and so is its best price.
void older_lot_leaves() {
    std::vector<Bar> bars;
    for (const double price : {110.0, 110.0, 130.0, 100.0, 105.0})
        bars.push_back({price, price, price, price, 1, T + static_cast<int64_t>(bars.size()) * 60000});
    const int n = static_cast<int>(bars.size());

    TwoLots script;
    script.run(bars.data(), n, "1", "1");
    older_lot("source", script);

    Host native;
    native.calculation = [](Host& h) {
        if (h.calculations == 1 || h.calculations == 3) put(h, tx(1));
        if (h.calculations == 4) put(h, reduce(1));
    };
    auto setup = spec("position-best-older-lot");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(native.configure_native(setup).status == NativeSetupStatus::Applied);
    native.run(bars.data(), n);
    completed(native);
    older_lot("native", native);
}

// One unit is held from 100. On the way up a sale of two at 105 turns the position, and
// after it no price is lower: the best price of the short is the one of its own fill.
void turns_on_the_way_up() {
    const Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 100, 100, 100, 1, T + 60000},
                        {100, 110, 100, 110, 1, T + 120000}};
    Host native;
    native.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
        if (h.calculations != 2) return;
        auto turn = tx(-2);
        turn.trigger = no::Limit{105};
        put(h, turn);
    };
    REQUIRE(native.configure_native(spec("position-best-turn")).status == NativeSetupStatus::Applied);
    native.run(bars, 3);
    completed(native);
    CHECK(native.live_position_size() == -1 && strategy_position_avg_price(&native) == 105);
    CHECK(strategy_trail_best_price(&native) == 105);
}
} // namespace

int main() {
    r4_test::test("staggered starts", [] { compare(true); });
    r4_test::test("zero best", [] { compare(false); });
    r4_test::test("older lot leaves", older_lot_leaves);
    r4_test::test("turns on the way up", turns_on_the_way_up);
    return r4_test::failures ? 1 : 0;
}
