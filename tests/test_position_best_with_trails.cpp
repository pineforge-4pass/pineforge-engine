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
constexpr Row rows[] = {
    {"no trail", 2, 0, none, none, none},
    {"waiting", 2, 1, none, none, none},
    {"one started", 2, 2, 106, none, 106},
    {"different", 2, 2, 106, 104, none},
    {"same", 2, 2, 108, 108, 108},
    {"zero", -2, 1, 0, none, 0},
};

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
        if (bar == 0) strategy_entry("entry", buy, none, none, 2);
        if (buy && bar == 1) read(0);
        if (bar == 1 || (buy && bar == 2))
            strategy_exit(bar == 1 ? "early" : "late", "entry", none, none,
                          none, 20, buy ? 101 : 0, 50);
        if (buy && bar > 0) read(bar);
        if (!buy && bar == 2) read(5);
    }
};

void compare(bool buy) {
    // The position opened at 110. Only the early trail sees 106 before
    // the late one reaches 104. Both then see 108. A short gaps to zero.
    const Bar bars[] = {{110, 110, 110, 110, 1, T}, {110, 110, 100, 100, 1, T + 60000},
                        buy ? Bar{100, 106, 100, 100, 1, T + 120000}
                            : Bar{0, 0, 0, 0, 1, T + 120000},
                        {100, 104, 100, 100, 1, T + 180000}, {100, 108, 100, 100, 1, T + 240000}};
    const int n = buy ? 5 : 3;
    Source source_host(buy);
    source_host.run(bars, n, "1", "1");
    const int expected = buy ? 5 : 1;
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
        if (bar == 0) put(h, tx(buy ? 2 : -2));
        if (buy && bar == 1) observe(h, 0, 0, none, none);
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
            observe(h, buy ? bar : 5, static_cast<int>(handles.size()), best(0), best(1));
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
} // namespace

int main() {
    r4_test::test("staggered starts", [] { compare(true); });
    r4_test::test("zero best", [] { compare(false); });
    return r4_test::failures ? 1 : 0;
}
