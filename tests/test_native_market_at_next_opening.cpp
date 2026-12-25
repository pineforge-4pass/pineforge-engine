// SPDX-License-Identifier: Apache-2.0
// An order at market that is sent at a bar's close trades at the next opening. Such a request
// "waits for a later eligible matching point (next modeled opening, observed print, or carried
// open)" (docs/pages/native-engine.md, "Close execution"). Nothing that was in the queue before
// takes this turn from it.
//
// A bar that comes to none of the levels waited for goes by without a look at the orders. So the
// machine has to know an order that leaves as the one that came, also if it has become another
// kind in between. In each case one such order comes and goes first:
//   - a close at market on a roster, which has no side before the roster gets its first lot,
//   - a stop-limit that has met its stop and is cancelled as a limit,
//   - a trail that has started, and trades at its stop,
//   - a stop that a replace turns into an order at market under the same handle,
//   - a child that gets its level from the fill of its parent.
// From then on the program sends one order at market at every close. The first opens a unit in a
// flat book, the next one closes it, and so on. Behind no bar is one left that was there before
// its opening. Each case runs as a long and as its mirror image.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

using namespace r4_test;

namespace {

enum class Kind { RosterClose, StopLimit, Trail, Replaced, Child };

struct Case {
    const char* name;
    Kind kind;
    int first;                    // the calculation that sends the first order at market
    std::optional<double> trades; // the distance at which the order before them has traded
};
const Case cases[] = {
    {"a close on an empty roster", Kind::RosterClose, 2, 0},
    {"a stop-limit behind its stop", Kind::StopLimit, 2, {}},
    {"a trail that has started", Kind::Trail, 3, 5},
    {"a stop that becomes an order at market", Kind::Replaced, 2, {}},
    {"a child with a level from its parent", Kind::Child, 2, 5},
};

// Distances count from 100, in favour of a position on this side. Each bar goes straight from
// one to the other, and from the third on all openings differ.
struct Stretch {
    double from, to;
};
const Stretch bars[] = {{0, 0}, {0, 6}, {6, 1}, {1, 3}, {3, 2}, {2, 2}};
constexpr int bar_count = sizeof bars / sizeof *bars;

double at(double side, double distance) { return 100 + side * distance; }

// A close on a roster takes all that the roster holds.
struct RosterHost : Host {
    no::ExecutionTerms resolve_execution_terms(
        const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
};

// The order that comes first, with the entry that it closes if it is a close.
no::RequestHandle send(Host& h, Kind kind, double side) {
    auto order = tx(side, "entry");
    switch (kind) {
    case Kind::RosterClose: {
        const auto roster = h.cohort_open();
        h.cohort_add(roster, put(h, order));
        order = {no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""};
        order.owner = no::BindCohort{roster};
        break;
    }
    case Kind::StopLimit:
        order.trigger = no::StopLimit{at(side, 4), at(side, 2)};
        break;
    case Kind::Trail:
        put(h, order);
        order = reduce(1);
        order.trigger = no::Trail{1, at(side, 4)};
        break;
    case Kind::Replaced:
        order.trigger = no::Stop{at(side, 50)};
        break;
    case Kind::Child: {
        const auto parent = put(h, order);
        order = reduce(1);
        order.owner = no::WaitForApplied{parent};
        order.trigger = no::Limit{};
        order.anchor = no::FromOwnerFill{side * 5};
        break;
    }
    }
    return put(h, order);
}

void check(const Case& c, double side) {
    RosterHost host;
    no::RequestHandle before;
    std::vector<no::RequestHandle> markets; // as they were sent
    std::size_t left_over = 0;
    host.calculation = [&](Host& h) {
        // All of these were sent before the bar that ends here has opened.
        for (const auto& order : markets) left_over += h.native_working_request(order).has_value();
        if (h.calculations == 1) before = send(h, c.kind, side);
        if (h.calculations < c.first || h.calculations == bar_count) return;
        const auto next = tx(markets.size() % 2 ? -side : side, "market");
        if (h.calculations == c.first && c.kind == Kind::Replaced) {
            no::ReplaceOptions options;
            options.keep_handle = true;
            const auto done = h.replace(before, next, options);
            REQUIRE(done.status == no::ReplaceStatus::Replaced && done.successor == before);
            markets.push_back(before);
            return;
        }
        if (h.calculations == c.first && c.kind == Kind::StopLimit) {
            const auto row = h.native_working_request(before);
            REQUIRE(row && std::holds_alternative<no::StopLimitLive>(row->trigger_state));
            REQUIRE(h.cancel(before).status == no::CancelStatus::Cancelled);
        }
        markets.push_back(put(h, next));
    };

    auto setup = spec("market-at-next-opening");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> tape;
    for (const auto& bar : bars) {
        const double open = at(side, bar.from), close = at(side, bar.to);
        tape.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        T + std::int64_t(tape.size()) * 60000});
    }
    host.run(tape.data(), int(tape.size()));
    completed(host);
    REQUIRE(host.calculations == bar_count);

    CHECK(left_over == 0);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills.size() == markets.size() + (c.trades ? 2 : 0));
    const auto price_of = [&](const no::RequestHandle& order) {
        const auto fill = std::find_if(fills.begin(), fills.end(),
                                       [&](const auto& row) { return row.handle() == order; });
        REQUIRE(fill != fills.end());
        return fill->resolved_price;
    };
    if (c.trades) near(price_of(before), at(side, *c.trades));
    // The calculation of the first bar is number 1, and the bar behind it is bars[1].
    for (std::size_t i = 0; i < markets.size(); ++i)
        near(price_of(markets[i]), at(side, bars[c.first + int(i)].from));
}

} // namespace

int main() {
    for (const auto& c : cases)
        test(c.name, [&] {
            check(c, 1);
            check(c, -1);
        });
    std::printf("checks=%d failures=%d\n", checks, failures);
    return failures != 0;
}
