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
    // rules :150 — collect the market buy on the flat book, before the reached buy stop.
    run_at_opens(host, {100, 110});
    const auto fills = applied(host, 2);
    CHECK(fills[0].request().label == "top-up" && fills[0].opened_units == 3);
    CHECK(fills[1].request().label == "stop" && fills[1].opened_units == 1);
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
    // rules :150 — the gap reaches both sells together. Take the harder limit, then look again.
    run_at_opens(host, {100, 100, 110});
    const auto fills = applied(host, 4);
    CHECK(fills[2].request().label == "hard" && fills[2].closed_units == 1);
    CHECK(fills[3].request().label == "easy" && fills[3].closed_units == 1);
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
    // rules :150, rules :186 — both buys are collected at 110. The two-unit fill
    // cannot erase the one-unit turn already collected on its side.
    run_at_opens(host, {100, 110});
    const auto position = host.physical_position();
    CHECK(position.signed_units == 3 && position.lot_count == 2);
}
} // namespace

int main() {
    using namespace r4_test;
    test("the machine collects a host-sized market buy before a reached buy stop", host_sized_market);
    test("the machine takes the harder sell limit first across selected openings", competing_selected_limits);
    test("the machine queues an armed closing stop-limit before a later equal limit", armed_closing_limit);
    test("the machine keeps a collected buy stop at full size through a group reduction", collected_group_stops);
    return failures == 0 ? 0 : 1;
}
