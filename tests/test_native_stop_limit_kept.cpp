// SPDX-License-Identifier: Apache-2.0
// "replace(handle, request, ReplaceOptions{/*retain_trigger_state=*/true})
// instead carries the predecessor's live trigger state -- a tracking trail's
// best, an already active stop -- into the successor."
// (docs/pages/native-engine.md)
//
// A buy stop-limit has its stop two points above 100 and its limit one point
// above. The price rises by 2.5, which meets the stop, and stays at 1.5. There
// the order is replaced. Then the price moves between 1.9 and 0.9. With the
// state kept the new order waits for its limit alone, whatever it says about
// its stop, its units or its side, as in version 1.16.0. After a plain replace
// it waits for its stop again, and the price does not come there any more.
// A sale is the mirror image about 100.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

// All prices are points from 100, counted upwards for a purchase and downwards
// for a sale.
struct Prices {
    double open, best, worst, close;
};

const Prices path[] = {
    {0, 0, 0, 0},          // the position that a close needs is sent
    {0, 0, 0, 0},          // the stop-limit is sent
    {0, 2.5, 0, 1.5},      // its stop is met, its limit is not
    {1.5, 1.5, 1.5, 1.5},  // it is replaced
    {1.5, 1.9, 0.9, 1.3},
};

// An opening, or a close that takes back one of two units: of everything held,
// of the first opening, of both by name, or of a roster with the first one.
// The last one waited for the first opening when it was sent.
enum class Kind { Opening, Close, OfOneOpening, OfTwoOpenings, OfRoster, Child };

struct Terms {
    double units, stop, limit;
};

struct Row {
    const char* name;
    Kind kind;
    Terms sent, moved;
};

const Row rows[] = {
    {"an opening, its limit moved", Kind::Opening, {1, 2, 1}, {1, 2, 1.2}},
    {"an opening, its stop moved", Kind::Opening, {1, 2, 1}, {1, 3, 1}},
    {"an opening, its units changed", Kind::Opening, {1, 2, 1}, {2, 2, 1}},
    // It trades the other way now, and the price comes to its limit from below.
    {"an opening, its side changed", Kind::Opening, {1, 2, 1}, {-1, 0.5, 1.8}},
    // No price has come to this stop, so there is nothing to keep.
    {"an opening that has not met its stop", Kind::Opening, {1, 3, 1}, {1, 3, 1.2}},
    {"a close, its limit moved", Kind::Close, {1, 2, 1}, {1, 2, 1.2}},
    {"a close, its stop moved", Kind::Close, {1, 2, 1}, {1, 3, 1}},
    {"a close, its units changed", Kind::Close, {1, 2, 1}, {2, 2, 1}},
    {"a close of one opening", Kind::OfOneOpening, {1, 2, 1}, {1, 2, 1.2}},
    {"a close of two openings", Kind::OfTwoOpenings, {1, 2, 1}, {1, 2, 1.2}},
    {"a close of a roster", Kind::OfRoster, {1, 2, 1}, {1, 2, 1.2}},
    {"a child of a filled order", Kind::Child, {1, 2, 1}, {1, 2, 1.2}},
};

enum class Keeps { State, StateAndHandle, Nothing };
enum class Way { Whole, Resumed };

// The host closes everything that its roster holds at the match.
struct Program final : Host {
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
};

no::Request of_roster(no::CohortHandle roster) {
    no::Request request{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""};
    request.owner = no::BindCohort{roster};
    return request;
}

no::RequestHandle replaced(Host& host, const no::RequestHandle& order, const no::Request& next, Keeps keeps) {
    no::ReplaceOptions options;
    options.retain_trigger_state = keeps != Keeps::Nothing;
    options.keep_handle = keeps == Keeps::StateAndHandle;
    const auto result = host.replace(order, next, options);
    REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
    return *result.successor;
}

// A resumed run has read the bar that meets the stop as history. The replace
// comes with the next bar.
void drive(Host& host, double side, Way way) {
    auto setup = spec("stop-limit-kept");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& p : path) {
        const double best = 100 + side * p.best, worst = 100 + side * p.worst;
        bars.push_back({100 + side * p.open, std::max(best, worst), std::min(best, worst),
                        100 + side * p.close, 1, T + std::int64_t(bars.size()) * 60000});
    }
    if (way == Way::Resumed) {
        REQUIRE(host.stream_begin(bars.data(), 3, "1", "1"));
        for (std::size_t i = 3; i < bars.size(); ++i) REQUIRE(host.stream_push_bar(bars[i]));
        REQUIRE(host.stream_end(false));
    } else {
        host.run(bars.data(), int(bars.size()));
    }
    completed(host);
}

void play(double side, const Row& row, Keeps keeps, Way way) {
    Program host;
    const bool closes = row.kind != Kind::Opening;
    no::RequestHandle first, second, order;
    no::CohortHandle roster{};
    const auto request = [&](const Terms& terms) {
        auto next = closes ? reduce(terms.units) : tx(side * terms.units);
        if (row.kind == Kind::OfRoster) next = of_roster(roster);
        if (row.kind == Kind::OfOneOpening || row.kind == Kind::Child)
            next.owner = no::BindOpening{first, host.cycle()};
        if (row.kind == Kind::OfTwoOpenings) {
            no::BindOpenings both;
            both.openings = {first, second};
            both.cycle = host.cycle();
            next.owner = both;
        }
        next.trigger = no::StopLimit{100 + side * terms.stop, 100 + side * terms.limit};
        return next;
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1 && closes) {
            first = put(h, tx(-side, "first"));
            second = put(h, tx(-side, "second"));
            if (row.kind == Kind::OfRoster) {
                roster = h.cohort_open();
                h.cohort_add(roster, first);
            }
            if (row.kind == Kind::Child) {
                auto child = request(row.sent);
                child.owner = no::WaitForApplied{first};
                order = put(h, child);
            }
        } else if (h.calculations == 2 && row.kind != Kind::Child) {
            order = put(h, request(row.sent));
        } else if (h.calculations == 4) {
            const auto next = replaced(h, order, request(row.moved), keeps);
            CHECK((next == order) == (keeps == Keeps::StateAndHandle));
            order = next;
        }
    };
    drive(host, side, way);

    const bool met = row.sent.stop < 2.5;
    CHECK(events<no::ActivatedEvent>(host).size() == (met ? 1u : 0u));
    CHECK(events<no::CancelledEvent>(host).empty() && events<no::NoEffectEvent>(host).empty());
    const bool trades = met && keeps != Keeps::Nothing;
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == (closes ? 2u : 0u) + (trades ? 1u : 0u));
    near(host.physical_position().signed_units,
         side * ((closes ? -2 : 0) + (trades ? row.moved.units : 0)));
    if (!trades) return;
    CHECK(fills.back().handle() == order && fills.back().terminal);
    near(fills.back().resolved_price, 100 + side * row.moved.limit);
}

// "A close on a roster stands until it has traded its units, [...] also while
// nothing of the roster is held" (the same page, "Cohorts"). Its stop is met
// with the first lot. The first lot leaves behind the replace at 1.5, and the
// next one comes a bar later at the same price. The close takes that one at its
// limit, and it does not wait for its stop again.
void next_lot_of_a_roster(double side) {
    Program host;
    no::RequestHandle first, next, close;
    no::CohortHandle roster{};
    const auto request = [&](double limit) {
        auto order = of_roster(roster);
        order.trigger = no::StopLimit{100 + side * 2, 100 + side * limit};
        return order;
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            first = put(h, tx(-side, "first"));
            roster = h.cohort_open();
            h.cohort_add(roster, first);
        } else if (h.calculations == 2) {
            close = put(h, request(1));
        } else if (h.calculations == 3) {
            close = replaced(h, close, request(1.2), Keeps::State);
            auto leave = flat("leave");
            leave.owner = no::BindOpening{first, h.cycle()};
            put(h, leave);
        } else if (h.calculations == 4) {
            CHECK(h.physical_position().signed_units == 0);
            next = put(h, tx(-side, "next"));
            h.cohort_add(roster, next);
        }
    };
    drive(host, side, Way::Whole);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 4);
    CHECK(fills[2].handle() == next && fills[3].handle() == close);
    near(fills[2].resolved_price, 100 + side * 1.5);
    near(fills[3].resolved_price, 100 + side * 1.2);
    CHECK(events<no::ActivatedEvent>(host).size() == 1);
    CHECK(host.physical_position().signed_units == 0);
}

}  // namespace

int main() {
    for (const double side : {1.0, -1.0}) {
        const std::string trades = side > 0 ? "buys: " : "sells: ";
        for (const auto& row : rows)
            for (const auto keeps : {Keeps::State, Keeps::StateAndHandle, Keeps::Nothing})
                for (const auto way : {Way::Whole, Way::Resumed}) {
                    std::string name = trades + row.name;
                    name += keeps == Keeps::State ? ", state kept"
                        : keeps == Keeps::Nothing ? ", nothing kept" : ", state and handle kept";
                    if (way == Way::Resumed) name += ", resumed";
                    test(name.c_str(), [&] { play(side, row, keeps, way); });
                }
        test((trades + "the next lot of a roster").c_str(), [&] { next_lot_of_a_roster(side); });
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
