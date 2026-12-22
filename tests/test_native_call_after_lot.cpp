#include <pineforge/native_host.hpp>

#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

// All positions are long. A negative change is a sale; only a broker
// liquidation also gets a margin notice, at settlement before the reply.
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
    std::vector<no::MarginCallEvent> calls;
    std::size_t reported = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (next < orders.size())
            for (const auto& order : orders[next++]) submit(order);
    }

    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext&) override {
        Fill fill{event.interval_index(), event.resolved_price, event.opened_units - event.closed_units};
        // Several fills can be waiting for one halt. Only the liquidation
        // consumes its own notice, even when a regular sale precedes it.
        if (event.definition->origin == no::RequestOrigin::KernelLiquidation) {
            if (reported == calls.size() || calls[reported].id != event.request().label
                || calls[reported].fill_price != fill.price)
                throw std::logic_error("liquidation missing its settlement notice");
            fill.called = calls[reported++].units;
        }
        fills.push_back(fill);
    }

    void on_margin_call(const no::MarginCallEvent& call) override {
        calls.push_back(call);
    }
};

bool check(const char* name, double capital, double fee, const std::vector<Bar>& bars,
           const Orders& orders, const std::vector<Fill>& through_call, double step = 1,
           NativeCloseExecution timing = NativeCloseExecution::NextEligiblePoint) {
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
    if (host.reported != host.calls.size()) {
        std::fprintf(stderr, "%s: NOT COMPARED: %zu liquidation fills for %zu notices\n",
                     name, host.reported, host.calls.size());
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
// 4 * floor(M / (price / 2) / step) steps, one unit if zero. Limit the
// request to the holding at the look, and again when the order is made.

    // derived: page rule 21 :700-:701 / :708-:709 / :716-:717, rules :145 / :213 / :215 / :238
bool opening_lot() {
    return check("opening-lot", 499, 4.5,
                 {{100, 100, 100, 100, 1, 0}, {100, 101, 98, 100, 1, 60000}},
                 {{{no::Transact{10}, "entry"}}},
                 {{1, 100, 10}, {1, 100, -1, 1}, {1, 98, -1, 1}});
}

    // derived: page rule 21 :700-:701 / :708-:709 / :716-:717, rules :145 / :213 / :215 / :238
bool two_between_halts() {
    return check("two-between-halts", 1655, 5,
                 {{200, 200, 200, 200, 1, 0}, {200, 200, 98, 98, 1, 60000},
                  {98, 104, 90, 98, 1, 120000}},
                 {{{no::Transact{1}, "old"}},
                  {{no::Transact{29}, "buy", "", no::Stop{100}},
                   {no::Transact{-1}, "sell", "", no::Limit{100}}}},
                 {{1, 200, 1}, {2, 100, 29}, {2, 100, -1}, {2, 90, -16, 16}});
}

    // derived: page rule 21 :700-:701 / :708-:709 / :716-:717, rules :145 / :213 / :215 / :238
bool stop_after_opening_call() {
    return check("stop-after-opening-call", 1112, 5,
                 {{101, 101, 101, 101, 1, 0}, {101, 101, 101, 101, 1, 60000},
                  {100, 103, 96, 100, 1, 120000}},
                 {{{no::Transact{20}, "entry"}},
                  {{no::Transact{1}, "buy", "", no::Stop{102}}}},
                 {{1, 101, 20}, {2, 100, -1, 1}, {2, 102, 1}, {2, 96, -4, 4}});
}

    // derived: page rule 21 :700-:701 / :708-:709 / :716-:717, rules :145 / :213 / :215 / :238
bool low_to_close() {
    return check("low-to-close", 609, 5,
                 {{110, 110, 110, 110, 1, 0}, {110, 111, 100, 102, 1, 60000}},
                 {{{no::Transact{10}, "entry"}}},
                 {{1, 110, 10}, {1, 100, -1, 1}});
}

// derived: rules :207, :213-215, :704-709
// B ends covered: 4 * 50 = 200. The next open needs 4 * 49 = 196
// against 200 - 4 * 2 = 192. floor(4 / 49) = 0; one unit is one step.
bool whole_unit_at_open() {
    return check("whole-unit-at-open", 200, 0,
                 {{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60000},
                  {98, 99, 96, 98, 1, 120000}},
                 {{{no::Transact{4}, "entry"}}},
                 {{1, 100, 4}, {2, 98, -1, 1}});
}

// derived: docs/order-machine.md, "The margin call": one whole unit if the
// floor is zero, and "either at most as what is held at that look".
// At 100 the shortfall of 0.00001 asks for one unit, but 0.50 are held. The add
// at 104 and the high at 106 are covered, so the request keeps its size and one
// hundredth stays.
// expectation corrected: 0.51 -> 0.50, because the cap holds at the look.
bool whole_unit_capped_at_look() {
    return check("whole-unit-capped-at-look", 24.99999, 0,
                 {{98, 98, 98, 98, 1, 0}, {98, 106, 88, 100, 1, 60000}},
                 {{{no::Transact{0.5}, "entry", "", no::Stop{100}},
                   {no::Transact{0.01}, "add", "", no::Stop{104}}}},
                 {{1, 100, 0.5}, {1, 104, 0.01}, {1, 106, -0.5, 0.5}}, 0.000001);
}

    // derived: page rule 21 :700-:701 / :708-:709 / :716-:717, rules :145 / :213 / :215 / :238
bool last_halt_to_open() {
    return check("last-halt-to-open", 1000, 0,
                 {{92, 92, 92, 92, 1, 0}, {92, 106, 90, 94, 1, 60000},
                  {96, 97, 95, 96, 1, 120000}},
                 {{{no::Transact{20}, "entry", "", no::StopLimit{104, 100}}}},
                 {{1, 100, 20}, {1, 94, -4, 4}});
}

    // derived: page rule 21 :700-:701 / :708-:709 / :716-:717, rules :145 / :213 / :215 / :238
bool last_halt_whole_unit_to_open() {
    return check("last-halt-whole-unit-to-open", 1000, 0,
                 {{92, 92, 92, 92, 1, 0}, {92, 106, 90, 98, 1, 60000},
                  {100, 101, 99, 100, 1, 120000}},
                 {{{no::Transact{20}, "entry", "", no::StopLimit{104, 100}}}},
                 {{1, 100, 20}, {1, 98, -1, 1}});
}

// derived: docs/order-machine.md, "The margin call": one whole unit if the
// floor is zero, and "either at most as what is held at that look".
// At 100 the lot needs 37.50 against 36: less than a step is missing. One unit is
// asked for, but 0.75 are held. The request survives the add at 190, 95 against
// 36 + 67.50 - 7.50 = 96, and the high at 200, 100 against 101.25.
// Selling 0.75 leaves 36 + 75 - 7.50 - 15 = 88.50 and 0.25 bought at 190. At 20
// that is 88.50 - 42.50 - 4.75 = 41.25. The closing entry needs 7.25 * 5 = 36.25
// and pays 14. The look needs 72.50 against 27.25: 4 * floor(45.25 / 10 / 0.25)
// steps are 18 units, but 7.25 are held. All of them go at the next open.
// expectation corrected: at 200 1 -> 0.75, and at 16 1, then 5 -> 7.25 at once,
// because the cap holds at the look.
bool n1_closing_count_at_open() {
    return check("n1-closing-count-at-open", 36, 10,
                 {{98, 98, 98, 98, 1, 0}, {98, 200, 20, 20, 1, 60000},
                  {16, 17, 15, 16, 1, 120000}},
                 {{{no::Transact{0.75}, "entry", "", no::Stop{100}},
                   {no::Transact{0.25}, "add", "", no::Stop{190}}},
                  {{no::Transact{7}, "next"}}},
                 {{1, 100, 0.75}, {1, 190, 0.25}, {1, 200, -0.75, 0.75},
                  {1, 20, 7}, {2, 16, -7.25, 7.25}}, 0.25,
                 NativeCloseExecution::AfterCalculation);
}

// derived: docs/order-machine.md, "The margin call".
// The closing entry pays 14. The look needs 70 against 67.25: sell one.
// At 16 that sale leaves six needing 48 against 67.25 - 28 - 1.60 = 37.65.
// The new look counts 4 * floor(10.35 / 8 / 0.25) steps, or five units.
bool closing_call_then_opening_call() {
    return check("closing-call-then-opening-call", 81.25, 10,
                 {{20, 20, 20, 20, 1, 0}, {16, 17, 15, 16, 1, 60000}},
                 {{{no::Transact{7}, "next"}}},
                 {{0, 20, 7}, {1, 16, -1, 1}, {1, 16, -5, 5}}, 0.25,
                 NativeCloseExecution::AfterCalculation);
}
} // namespace

int main() {
    bool ok = opening_lot();
    ok &= two_between_halts();
    ok &= stop_after_opening_call();
    ok &= low_to_close();
    ok &= whole_unit_at_open();
    ok &= whole_unit_capped_at_look();
    ok &= last_halt_to_open();
    ok &= last_halt_whole_unit_to_open();
    ok &= n1_closing_count_at_open();
    ok &= closing_call_then_opening_call();
    return ok ? 0 : 1;
}
