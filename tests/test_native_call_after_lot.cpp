#include <pineforge/native_host.hpp>

#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

// All positions are long. A negative change is a sale; only a broker
// liquidation also gets a margin notice, right behind the notice of its fill.
struct Fill {
    int bar;
    double price, change;
    double called = 0;
};

using Orders = std::vector<std::vector<no::Request>>;

struct Host final : NativeStrategyHost {
    explicit Host(const Orders& orders) : orders(orders) {}

    const Orders& orders;
    std::size_t next = 0;
    std::vector<Fill> fills;
    // The liquidation whose margin notice is still to come.
    std::string unreported;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (next < orders.size())
            for (const auto& order : orders[next++]) submit(order);
    }

    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext&) override {
        if (!unreported.empty()) throw std::logic_error("a fill between a liquidation and its notice");
        fills.push_back({event.interval_index(), event.resolved_price,
                         event.opened_units - event.closed_units});
        if (event.definition->origin == no::RequestOrigin::KernelLiquidation)
            unreported = event.request().label;
    }

    void on_native_margin_call(const no::MarginCallEvent& call) override {
        if (unreported != call.id || fills.back().price != call.fill_price)
            throw std::logic_error("a margin notice without its fill");
        fills.back().called = call.units;
        unreported.clear();
    }
};

bool check(const char* name, double capital, double fee, const std::vector<Bar>& bars,
           const Orders& orders, const std::vector<Fill>& through_call, double step = 1,
           NativeCloseExecution timing = NativeCloseExecution::NextEligiblePoint,
           bool nothing_after = false) {
    NativeRunSpec spec;
    spec.identity = {name, 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:MARGIN";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = capital;
    spec.point_value = spec.account_fx = spec.price_tick = 1;
    spec.quantity_grid = step;
    spec.close_execution = timing;
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = fee;
    spec.margin = NativeMarginModel{0.25, 0.25, 0.5, 0.5, 4};

    Host host(orders);
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "%s: setup failed: %s\n", name, host.last_error().c_str());
        return false;
    }
    host.run(bars.data(), static_cast<int>(bars.size()));
    for (std::size_t i = 0; i < host.fills.size(); ++i) {
        const auto& fill = host.fills[i];
        std::printf("%s: fill %zu bar %d, %g at %g (call %g)\n",
                    name, i, fill.bar, fill.change, fill.price, fill.called);
    }
    if (host.native_state().kind != NativeLifecycleKind::Completed) {
        std::fprintf(stderr, "%s: run failed: %s\n", name, host.last_error().c_str());
        return false;
    }
    if (!host.unreported.empty()) {
        std::fprintf(stderr, "%s: %s had no margin notice\n", name, host.unreported.c_str());
        return false;
    }
    if (nothing_after && host.fills.size() != through_call.size()) {
        std::fprintf(stderr, "%s: expected %zu fills, got %zu\n",
                     name, through_call.size(), host.fills.size());
        return false;
    }
    for (std::size_t i = 0; i < through_call.size(); ++i) {
        const auto& want = through_call[i];
        if (i == host.fills.size()) {
            std::fprintf(stderr, "%s: missing fill %zu at %g (call %g)\n",
                         name, i, want.price, want.called);
            return false;
        }
        const auto& got = host.fills[i];
        if (got.bar != want.bar || got.price != want.price || got.change != want.change
            || got.called != want.called) {
            std::fprintf(stderr, "%s: fill %zu: expected bar %d, %g at %g (call %g); "
                         "got bar %d, %g at %g (call %g)\n", name, i,
                         want.bar, want.change, want.price, want.called,
                         got.bar, got.change, got.price, got.called);
            return false;
        }
    }
    return true;
}

// Tick, point value and FX are 1. The step defaults to 1. For M > 0 take
// floor(4 * M / (price / 2) / step) steps, which can be none. Limit the
// request to the holding when the order is made.
//
// Source: docs/pages/native-engine.md: "A margin call sells the shortage times
// `margin_call_multiple`, cut to whole steps and at most what is held. If that
// leaves none, there is no call." The expectations corrected below follow from
// it: until then a call multiplied whole steps, and took one whole unit for a
// shortage below one step.
//
// The same page says when it trades: "A margin call trades at once, at the
// price at which the account's look finds the shortage: an open, a corner of the
// way, a close, a tick, the price of a fill." The account looks once at a price,
// behind all orders of the program that have traded there, with their fees.
//
// And it says what a call costs: "What each unit costs is taken off the margin that the
// unit requires." So where there is a call, a unit gives back price / 2 less its own fee.

// Behind the entry and its fee of 45 the look at 100 misses 46, and a unit costs 4.50:
// floor(4 * 46 / 45.5) = 4.
// expectation corrected: 1 at 100 and 1 at 98 -> 3 at 100.
// expectation corrected: 3 -> 4, because a call also covers its own fee.
bool opening_lot() {
    return check("opening-lot", 499, 4.5,
                 {{100, 100, 100, 100, 1, 0}, {100, 101, 98, 100, 1, 60000}},
                 {{{no::Transact{10}, "entry"}}},
                 {{1, 100, 10}, {1, 100, -4, 4}});
}

// One bought at 200 and sold at 100, 29 bought at 100, with fees of 10, 5 and 145.
// Behind both orders at 100 the 29 need 1450 against 1655 - 160 - 100 = 1395:
// floor(4 * 55 / 45) = 4. At 90 the 25 left need 1125 against 1395 - 20 - 250 = 1125.
// expectation corrected: 16 at 90 -> 17 at 90.
// expectation corrected: 17 at 90 -> 4 at 100, because the account looks at the
// price of the fills and sells there.
bool two_between_halts() {
    return check("two-between-halts", 1655, 5,
                 {{200, 200, 200, 200, 1, 0}, {200, 200, 98, 98, 1, 60000},
                  {98, 104, 90, 98, 1, 120000}},
                 {{{no::Transact{1}, "old"}},
                  {{no::Transact{29}, "buy", "", no::Stop{100}},
                   {no::Transact{-1}, "sell", "", no::Limit{100}}}},
                 {{1, 200, 1}, {2, 100, 29}, {2, 100, -1}, {2, 100, -4, 4}}, 1,
                 NativeCloseExecution::NextEligiblePoint, true);
}

// The entry's fee of 101 leaves 1011. At the open the 20 units need 1000 against
// 991: floor(4 * 9 / 50) = 0, no call. Behind the purchase at 102 and its fee of
// 5.10 the 21 units need 1071 against 1025.90: floor(4 * 45.10 / 45.90) = 3.
// expectation corrected: 1 at 100 and 4 at 96 -> 2 at 103.
// expectation corrected: 2 at 103 -> 3 at 102, because the call no longer waits
// for the high.
bool stop_after_opening_call() {
    return check("stop-after-opening-call", 1112, 5,
                 {{101, 101, 101, 101, 1, 0}, {101, 101, 101, 101, 1, 60000},
                  {100, 103, 96, 100, 1, 120000}},
                 {{{no::Transact{20}, "entry"}},
                  {{no::Transact{1}, "buy", "", no::Stop{102}}}},
                 {{1, 101, 20}, {2, 102, 1}, {2, 102, -3, 3}});
}

// At 100 the ten units need 500 against 609 - 55 - 100 = 454: floor(4 * 46 / 45) = 4.
// expectation corrected: 1 -> 3.
// expectation corrected: 3 -> 4, because a call also covers its own fee.
bool low_to_close() {
    return check("low-to-close", 609, 5,
                 {{110, 110, 110, 110, 1, 0}, {110, 111, 100, 102, 1, 60000}},
                 {{{no::Transact{10}, "entry"}}},
                 {{1, 110, 10}, {1, 100, -4, 4}});
}

// B ends covered: 4 * 50 = 200. The next open needs 4 * 49 = 196
// against 200 - 4 * 2 = 192. floor(4 * 4 / 49) = 0, no call. The low needs
// 192 against 184: floor(4 * 8 / 48) = 0, no call either.
// expectation corrected: 1 at 98 -> no call.
bool below_a_step_at_open() {
    return check("below-a-step-at-open", 200, 0,
                 {{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60000},
                  {98, 99, 96, 98, 1, 120000}},
                 {{{no::Transact{4}, "entry"}}},
                 {{1, 100, 4}}, 1, NativeCloseExecution::NextEligiblePoint, true);
}

// At 100 the shortfall of 0.00001 is .2 of a step, and four times that has no
// whole step. So no request waits for the high at 106, where the account is
// covered. At 88 the .51 units need 22.44 against 24.99999 - 6 - .16 = 18.83999:
// floor(4 * 3.60001 / 44 / 0.000001) = 327273 steps.
// expectation corrected: 0.51 at 106 -> 0.327273 at 88.
// expectation corrected: 32727300 * 1e-8 -> .327273, because a size reads as the double
// next to its decimal (docs/pages/native-engine.md, "How the account reckons").
bool below_a_step_at_look() {
    constexpr double called = .327273;
    return check("below-a-step-at-look", 24.99999, 0,
                 {{98, 98, 98, 98, 1, 0}, {98, 106, 88, 100, 1, 60000}},
                 {{{no::Transact{0.5}, "entry", "", no::Stop{100}},
                   {no::Transact{0.01}, "add", "", no::Stop{104}}}},
                 {{1, 100, 0.5}, {1, 104, 0.01}, {1, 88, -called, called}}, 0.000001);
}

// Behind the entry the four need 200 against 120: floor(4 * 80 / 50) = 6, and four
// are held. All four are sold there, so the next order opens alone. At 190 its unit
// needs 95 against 120, and at 200 it needs 100 against 130.
bool no_more_than_held() {
    return check("no-more-than-held", 120, 0,
                 {{98, 98, 98, 98, 1, 0}, {98, 200, 97, 200, 1, 60000}},
                 {{{no::Transact{4}, "entry", "", no::Stop{100}},
                   {no::Transact{1}, "add", "", no::Stop{190}}}},
                 {{1, 100, 4}, {1, 100, -4, 4}, {1, 190, 1}}, 1,
                 NativeCloseExecution::NextEligiblePoint, true);
}

// At the close the 20 units need 940 against 880: floor(4 * 60 / 47) = 5.
// expectation corrected: 4 at 94 -> 5 at 94.
bool last_halt_to_open() {
    return check("last-halt-to-open", 1000, 0,
                 {{92, 92, 92, 92, 1, 0}, {92, 106, 90, 94, 1, 60000},
                  {96, 97, 95, 96, 1, 120000}},
                 {{{no::Transact{20}, "entry", "", no::StopLimit{104, 100}}}},
                 {{1, 100, 20}, {1, 94, -5, 5}});
}

// At the close the 20 units need 980 against 960: floor(4 * 20 / 49) = 1.
bool last_halt_below_a_step_to_open() {
    return check("last-halt-below-a-step-to-open", 1000, 0,
                 {{92, 92, 92, 92, 1, 0}, {92, 106, 90, 98, 1, 60000},
                  {100, 101, 99, 100, 1, 120000}},
                 {{{no::Transact{20}, "entry", "", no::StopLimit{104, 100}}}},
                 {{1, 100, 20}, {1, 98, -1, 1}});
}

// The closing entry pays 14. The look behind it needs 70 against 67.25, and a unit
// gives back 10 less its fee of 2: 4 * 2.75 / 8 has five steps of .25, sell 1.25 at that
// close. At the next open the 5.75 left need 46 against 67.25 - 2.50 - 23 = 41.75, and
// 4 * 4.25 / (8 - 1.60) has ten steps, or 2.50 units.
// The account used to come to these 81.25 through a call of one whole unit,
// which a shortage below one step no longer makes. It starts with them now.
// expectation corrected: 1 and 5 at 16 -> 1 at 20 and 3.25 at 16, because the
// first call no longer waits for the next open.
// expectation corrected: 1 at 20 and 3.25 at 16 -> 1.25 at 20 and 2.50 at 16, because a
// call also covers its own fee.
bool n1_closing_count_at_open() {
    return check("n1-closing-count-at-open", 81.25, 10,
                 {{98, 98, 98, 98, 1, 0}, {98, 200, 20, 20, 1, 60000},
                  {16, 17, 15, 16, 1, 120000}},
                 {{}, {{no::Transact{7}, "next"}}},
                 {{1, 20, 7}, {1, 20, -1.25, 1.25}, {2, 16, -2.5, 2.5}}, 0.25,
                 NativeCloseExecution::AfterCalculation);
}
} // namespace

int main() {
    bool ok = opening_lot();
    ok &= two_between_halts();
    ok &= stop_after_opening_call();
    ok &= low_to_close();
    ok &= below_a_step_at_open();
    ok &= below_a_step_at_look();
    ok &= no_more_than_held();
    ok &= last_halt_to_open();
    ok &= last_halt_below_a_step_to_open();
    ok &= n1_closing_count_at_open();
    return ok ? 0 : 1;
}
