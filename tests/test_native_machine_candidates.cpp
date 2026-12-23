// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

#include <initializer_list>
#include <iostream>
#include <variant>
#include <vector>

namespace {
using namespace r4_test;

std::vector<no::ExecutionAppliedEvent> applied(const Host& host, std::size_t expected) {
    auto fills = events<no::ExecutionAppliedEvent>(host);
    if (fills.size() != expected) {
        std::cerr << "NOT COMPARED " << scenario << ": expected " << expected
                  << " fills, got " << fills.size() << '\n';
        ++failures;
        throw Stop{};
    }
    return fills;
}

void run_at_opens(Host& host, std::initializer_list<double> prices) {
    auto setup = spec(scenario);
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.price_tick = 1;
    setup.quantity_grid = 1;
    run(host, setup, prices);
    const auto state = host.native_state().kind;
    if (state != NativeLifecycleKind::Completed || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED " << scenario << ": expected completed run without error, got "
                  << static_cast<int>(state) << " '" << host.last_error() << "'\n";
        ++failures;
        throw Stop{};
    }
}

struct TopUpHost final : Host {
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            return {facts.default_resolved_price, 3 - facts.position.signed_units};
        return NativeStrategyHost::resolve_execution_terms(facts);
    }
};

void host_sized_market() {
    TopUpHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, {no::Transact{1}, "stop", "", no::Stop{105}});
        put(h, {no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "top-up", ""});
    };
    // The open at 110 has reached the stop, and it was sent first. "The program
    // hears of each fill in on_native_applied before the next order is taken"
    // (docs/pages/native-engine.md), so the market buy counts one unit held.
    // expectation corrected: top-up 3, then stop 1 -> stop 1, then top-up 3 - 1 = 2,
    // because the one sent first has its turn first, as in version 1.16.0.
    run_at_opens(host, {100, 110});
    const auto fills = applied(host, 2);
    CHECK(fills[0].request().label == "stop" && fills[0].opened_units == 1);
    CHECK(fills[1].request().label == "top-up" && fills[1].opened_units == 2);
}

void competing_selected_limits() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(1, "first"));
            put(h, tx(1, "second"));
        } else if (h.calculations == 2) {
            const auto lots = applied(h, 2);
            const no::BindOpenings both{{lots[0].handle(), lots[1].handle()}, lots[0].cycle_after, {}};
            auto easy = reduce(1, "easy");
            easy.owner = both;
            easy.trigger = no::Limit{105};
            put(h, easy);
            auto hard = reduce(1, "hard");
            hard.owner = both;
            hard.trigger = no::Limit{108};
            put(h, hard);
        }
    };
    // The gap reaches both sells together: "the one that was sent first, whatever
    // its kind, its side and the distance of its price" (docs/pages/native-engine.md).
    // expectation corrected: hard, easy -> easy, hard, because the easy one was
    // sent first, as in version 1.16.0.
    run_at_opens(host, {100, 100, 110});
    const auto fills = applied(host, 4);
    CHECK(fills[2].request().label == "easy" && fills[2].closed_units == 1);
    CHECK(fills[3].request().label == "hard" && fills[3].closed_units == 1);
}

void armed_closing_limit() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(2, "long"));
        } else if (h.calculations == 2) {
            auto close = reduce(1, "armed");
            close.trigger = no::StopLimit{95, 98};
            put(h, close);
        } else if (h.calculations == 3) {
            put(h, {no::Transact{-1}, "later", "", no::Limit{98}});
        }
    };
    // rules :151 — the open at 94 arms the sell limit at 98 but cannot fill it.
    // rules :150 — at equal prices it precedes the sell submitted at that bar's close.
    run_at_opens(host, {100, 100, 94, 100});
    const auto fills = applied(host, 3);
    CHECK(fills[1].request().label == "armed" && fills[1].interval_index() == 3);
    CHECK(fills[2].request().label == "later" && fills[2].interval_index() == 3);
}

void collected_group_stops() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto first = tx(2, "higher");
        first.trigger = no::Stop{108};
        first.group = no::Member{7, 1, no::GroupEffect::Reduce};
        put(h, first);
        auto second = tx(1, "lower");
        second.trigger = no::Stop{105};
        second.group = no::Member{7, 2, no::GroupEffect::Reduce};
        put(h, second);
    };
    // Both buys are collected at 110. "A fill in a reduce group takes its units
    // off every other order of the group, whatever its side, also of one that
    // the same price has reached" (docs/pages/native-engine.md). The second buy
    // has one unit, and the first fill takes two.
    run_at_opens(host, {100, 110});
    // expectation corrected: 3 units in 2 lots -> 2 units in 1 lot, because no
    // unit is left of the second buy, as in version 1.16.0.
    const auto position = host.physical_position();
    CHECK(position.signed_units == 2 && position.lot_count == 1);
}
} // namespace

int main() {
    using namespace r4_test;
    test("a host-sized market buy counts what an older stop has bought", host_sized_market);
    test("the older of two reached sell limits trades first across selected openings", competing_selected_limits);
    test("the machine queues an armed closing stop-limit before a later equal limit", armed_closing_limit);
    test("a group reduction reaches a buy stop that the machine has collected", collected_group_stops);
    return failures == 0 ? 0 : 1;
}
