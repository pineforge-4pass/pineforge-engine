// SPDX-License-Identifier: Apache-2.0
// A program that keeps one working order can change its mind about the side.
// docs/pages/native-engine.md: "on success retire that live incarnation and
// birth a successor (new handle/priority, predecessor link). The successor can
// trade the other side."
// Every row runs as written and as its mirror image.
#include "native_current_fixture.hpp"

#include <pineforge/native_toolkit.hpp>

#include <optional>
#include <string>
#include <utility>

using namespace r4_test;

namespace {

// Prices mirror around 100.
double at(double side, double distance) { return 100 + side * distance; }

no::Request order(no::OrderIntent intent, const char* label, no::Trigger trigger) {
    no::Request request{std::move(intent), label, ""};
    request.trigger = std::move(trigger);
    return request;
}

void trade(Host& host, std::initializer_list<double> prices) {
    auto setup = spec("replace-direction");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, prices);
    completed(host);
}

no::RequestHandle change(Host& h, const no::RequestHandle& old, const no::Request& next,
                         no::ReplaceOptions options = {}) {
    const auto changed = h.replace(old, next, options);
    REQUIRE(changed.status == no::ReplaceStatus::Replaced && changed.successor);
    return *changed.successor;
}

// The price comes to the old order's level first, then to the new one's.
// expectation corrected: the replacement is refused and the old order trades ->
// only the new order trades, because "The successor can trade the other side".
void check_pair(const no::Request& old, const no::Request& next,
                double old_level, double new_level, double opened) {
    Host host;
    no::RequestHandle first, second;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        first = put(h, old);
        second = change(h, first, next);
        CHECK(!h.native_working_request(first) && h.native_working_request(second));
    };
    trade(host, {100, old_level, new_level});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].handle() == second && fills[0].closed_units == 0);
    near(fills[0].resolved_price, new_level);
    near(fills[0].opened_units, opened);
    near(host.physical_position().signed_units, opened);
}

// The close has met its lot and would sell it. The order in its place buys more.
void check_close_becomes_entry(double side) {
    Host host;
    no::RequestHandle close, entry;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side));
        if (h.calculations == 2) {
            close = put(h, order(no::Reduce{no::ExplicitUnits{1}}, "order", no::Limit{at(side, 2)}));
        } else if (h.calculations == 3) {
            CHECK(events<no::CloseBoundEvent>(h).size() == 1);
            entry = change(h, close, order(no::Transact{side}, "order", no::Limit{at(side, -2)}));
        }
    };
    trade(host, {100, 100, 100, at(side, 2), at(side, -2)});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == entry && fills[1].opened_units == side);
    near(fills[1].resolved_price, at(side, -2));
    near(host.physical_position().signed_units, 2 * side);
}

// The position is held. An order that adds to it and a ReverseTo that turns it
// take each other's place. The turn needs the position: such an order
// "require[s] an opposite book" (docs/pages/native-engine.md).
void check_add_and_turn(double side, bool turns) {
    const auto add = order(no::Transact{side}, "order", no::Limit{at(side, -2)});
    const auto turn = order(no::ReverseTo{-side}, "order", no::Limit{at(side, 2)});
    Host host;
    no::RequestHandle next;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side));
        if (h.calculations == 2) next = change(h, put(h, turns ? add : turn), turns ? turn : add);
    };
    const double old_level = at(side, turns ? -2 : 2), new_level = at(side, turns ? 2 : -2);
    trade(host, {100, 100, old_level, new_level});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == next);
    near(fills[1].resolved_price, new_level);
    near(fills[1].closed_units, turns ? 1 : 0);
    near(fills[1].opened_units, turns ? -side : side);
    near(host.physical_position().signed_units, turns ? -side : 2 * side);
}

// A child waits for the old order and ends with it. When the options keep the
// handle, the child stays and closes what the new order opens.
void check_child(double side, bool kept) {
    Host host;
    no::RequestHandle parent, child, next;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const no::Limit behind{at(side, -2)};
        parent = put(h, order(no::Transact{side}, "parent", behind));
        auto exit = order(no::Reduce{no::ExplicitUnits{1}}, "child", behind);
        exit.owner = no::WaitForApplied{parent};
        child = put(h, exit);
        no::ReplaceOptions options;
        options.keep_handle = kept;
        next = change(h, parent, order(no::Transact{-side}, "parent", no::Limit{at(side, 2)}), options);
        CHECK((next == parent) == kept);
        CHECK(h.native_working_request(child).has_value() == kept);
    };
    trade(host, {100, at(side, -2), at(side, 2), at(side, -2)});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(fills.size() == (kept ? 2u : 1u) && gone.size() == (kept ? 0u : 1u));
    CHECK(fills[0].handle() == next && fills[0].opened_units == -side);
    near(fills[0].resolved_price, at(side, 2));
    if (kept) {
        CHECK(fills[1].handle() == child && fills[1].closed_units == 1);
        near(fills[1].resolved_price, at(side, -2));
    } else {
        CHECK(gone[0].handle() == child && gone[0].reason == no::CancelReason::OwnerGone);
    }
    near(host.physical_position().signed_units, kept ? 0 : -side);
}

// The new order stands behind the one that already works at its price. The
// cancel group of the old order goes on with it.
void check_place_and_group(double side) {
    const auto member = [](no::Request request, std::int64_t cohort) {
        request.group = no::Member{7, cohort, no::GroupEffect::Cancel};
        return request;
    };
    Host host;
    no::RequestHandle peer, other, next;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const no::Limit level{at(side, 2)};
        const auto old = put(h, member(order(no::Transact{side}, "order", no::Limit{at(side, -2)}), 1));
        peer = put(h, member(order(no::Transact{side}, "peer", no::Limit{at(side, -4)}), 2));
        other = put(h, order(no::Transact{-side}, "other", level));
        next = change(h, old, member(order(no::Transact{-side}, "order", level), 1));
        CHECK(h.native_working_request(peer));
    };
    trade(host, {100, at(side, 2)});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == other && fills[1].handle() == next);
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == peer && gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[1].ordinal);
}

// One order per name: the buy leaves the market when the program sends a sale
// under its name.
void check_by_name(double side) {
    Host host;
    std::optional<pineforge::native_toolkit::OrderBook<std::string>> book;
    no::RequestHandle next;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        book.emplace(h);
        REQUIRE(book->submit_or_replace("order", order(no::Transact{side}, "order", no::Limit{at(side, -2)})));
        const auto changed = book->submit_or_replace_outcome(
            "order", order(no::Transact{-side}, "order", no::Limit{at(side, 2)}));
        REQUIRE(changed.replaced() && changed.handle());
        next = *changed.handle();
        CHECK(book->handle("order") == next);
        CHECK(h.native_working_requests().size() == 1);
    };
    trade(host, {100, at(side, -2), at(side, 2)});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].handle() == next && fills[0].opened_units == -side);
    near(fills[0].resolved_price, at(side, 2));
}

} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string label = side > 0 ? "buy, then sell: " : "sell, then buy: ";
        const auto check = [&](const char* name, const no::Request& old, const no::Request& next,
                               double old_level, double new_level, double opened) {
            test((label + name).c_str(), [&] { check_pair(old, next, old_level, new_level, opened); });
        };
        const double behind = at(side, -2), ahead = at(side, 2);
        check("market", tx(side), tx(-side), 100, 100, -side);
        check("limit", order(no::Transact{side}, "order", no::Limit{behind}),
              order(no::Transact{-side}, "order", no::Limit{ahead}), behind, ahead, -side);
        check("stop", order(no::Transact{side}, "order", no::Stop{ahead}),
              order(no::Transact{-side}, "order", no::Stop{behind}), ahead, behind, -side);
        test((label + "the added order becomes a turn").c_str(), [&] { check_add_and_turn(side, true); });
        test((label + "the turn becomes an added order").c_str(), [&] { check_add_and_turn(side, false); });
        // At the fill 40 percent of 10000 buys 50 units at 80 and sells 32 units at 125.
        // At the call it is 40 units at the 100 of the moment, whatever the limit.
        // expectation corrected: 50 and -32 -> 40 and -40 there (docs/pages/native-engine.md,
        // "The sizing price", and 1.16.0).
        const double from = side > 0 ? 80 : 125, to = side > 0 ? 125 : 80;
        for (const auto time : {no::SizeTime::AtAcceptance, no::SizeTime::AtMatch}) {
            const auto sized = [&](double direction, double level) {
                const auto way = direction > 0 ? no::Side::Long : no::Side::Short;
                return order(no::Sized{way, no::EquityFraction{0.4}, time}, "order", no::Limit{level});
            };
            const bool at_fill = time == no::SizeTime::AtMatch;
            check(at_fill ? "size by equity at the fill" : "size by equity at the call",
                  sized(side, from), sized(-side, to), from, to, !at_fill ? -side * 40 : side > 0 ? -32 : 50);
        }
        test((label + "a close becomes an entry").c_str(), [&] { check_close_becomes_entry(side); });
        test((label + "a child ends with the old order").c_str(), [&] { check_child(side, false); });
        test((label + "a child stays with the handle").c_str(), [&] { check_child(side, true); });
        test((label + "place and group").c_str(), [&] { check_place_and_group(side); });
        test((label + "by name").c_str(), [&] { check_by_name(side); });
    }
    return failures == 0 ? 0 : 1;
}
