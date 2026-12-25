// SPDX-License-Identifier: Apache-2.0
// A native program is asked about every fill that would open a lot, before the
// run's own limits and before the money, and its answer counts.
//
// docs/pages/native-engine.md, "Terms, reversal, precommit, FX curve": "The
// kernel asks for the money after the host", "The run's own limits come after
// the host too", "no verdict lifts a limit". Version 1.16.0 has the same order.
//
// The order comes to its fill at 100. A capital of 50 pays for one unit at 50,
// where the order is sent, and not at 100.
//
// Red before: the program never heard of an opening that a limit of the run
// refused, and its own refusal of such a fill got the limit's name. The rows
// about the money were green.
#include "native_terms_fixture.hpp"

#include <cstdio>
#include <string>

using namespace r4_test;
using namespace r4_terms;

namespace {

using Reason = no::MatchRejectReason;
using Verdict = NativePrecommitVerdict;

struct Refusal {
    const char* name;
    Reason reason;
    bool held;  // One unit is open when the order comes to its fill.
    void (*limit)(NativeRunSpec&, double side);
};

const Refusal refusals[] = {
    {"one fill a day", Reason::RiskLimit, true,
     [](NativeRunSpec& setup, double) { setup.risk.emplace().max_fills_per_day = 1; }},
    {"the other side alone", Reason::OpeningDirection, false,
     [](NativeRunSpec& setup, double side) {
         setup.allowed_open_directions = side > 0 ? NativeOpenDirections::Short : NativeOpenDirections::Long;
     }},
    {"one unit at most", Reason::MaxAbsUnits, true,
     [](NativeRunSpec& setup, double) { setup.max_abs_units = 1; }},
    {"one lot at most", Reason::MaxOpenLots, true,
     [](NativeRunSpec& setup, double) { setup.max_open_lots = 1; }},
    {"money for one unit at 50", Reason::InitialMargin, false,
     [](NativeRunSpec& setup, double) {
         setup.initial_capital = 50;
         setup.initial_margin_fraction = 1;
     }},
    // Two units need 200 at 100. The account has 170 there, or 70 on the short side.
    // A limit of the run comes before the money.
    {"one unit at most and no money for two", Reason::MaxAbsUnits, true,
     [](NativeRunSpec& setup, double) {
         setup.max_abs_units = 1;
         setup.initial_capital = 120;
         setup.initial_margin_fraction = 1;
     }},
};

enum class Way { NextOpen, SizedByTheHost, AtOnce };

void opening(const Refusal& row, double side, Way way, Verdict verdict) {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        no::ExecutionTerms terms;
        terms.resolved_price = facts.default_resolved_price;
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) terms.units = 1;
        return terms;
    };
    host.validator = [verdict](const NativePrecommitView& view) {
        return view.definition->request.label == "order" ? verdict : Verdict::Admit;
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1 && row.held) put(h, tx(side, "held"));
        if (h.calculations != (way == Way::AtOnce ? 3 : 2)) return;
        const auto order = put(h, way == Way::SizedByTheHost
            ? host_open(side > 0 ? no::Side::Long : no::Side::Short, "order") : tx(side, "order"));
        if (way == Way::AtOnce) (void)h.execute_current(command(order));
    };
    auto setup = spec("host-before-limits");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    row.limit(setup, side);
    run(host, setup, {50, 50, 100});
    completed(host);

    std::vector<NativePrecommitView> asked;
    for (const auto& view : host.precommit_views)
        if (view.definition->request.label == "order") asked.push_back(view);
    REQUIRE(asked.size() == 1);
    CHECK(asked.front().resolved_price == 100 && asked.front().inspected_opened_units == side);

    // The host's margin stands for the money alone.
    const bool filled = row.reason == Reason::InitialMargin && verdict == Verdict::AdmitWithHostMargin;
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(refused.size() == (filled ? 0u : 1u));
    if (!filled) {
        CHECK(refused.front().request().label == "order");
        CHECK(refused.front().reason == (verdict == Verdict::Refuse ? Reason::HostPrecommit : row.reason));
    }
    // One unit is held or was opened, or nothing is there. A refusal is no fill.
    const std::size_t fills = row.held || filled ? 1 : 0;
    CHECK(host.physical_position().signed_units == (fills ? side : 0));
    CHECK(host.notified.size() == fills);
    CHECK(host.native_working_requests().empty());
}

}  // namespace

int main() {
    const std::pair<Way, const char*> ways[] = {
        {Way::NextOpen, "at the next open"}, {Way::SizedByTheHost, "sized by the host"}, {Way::AtOnce, "at once"}};
    const std::pair<Verdict, const char*> verdicts[] = {
        {Verdict::Admit, "admitted"}, {Verdict::Refuse, "refused"},
        {Verdict::AdmitWithHostMargin, "with the host's margin"}};
    for (const auto& row : refusals)
        for (const double side : {1.0, -1.0})
            for (const auto& way : ways)
                for (const auto& verdict : verdicts) {
                    const auto name = std::string(row.name) + (side > 0 ? ", long, " : ", short, ")
                        + way.second + ", " + verdict.second;
                    test(name.c_str(), [&] { opening(row, side, way.first, verdict.first); });
                }
    std::printf("native host before limits: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
