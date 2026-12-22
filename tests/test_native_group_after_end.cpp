// SPDX-License-Identifier: Apache-2.0
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

enum class Case { Limit, Opening, OtherCohort, Cancel, CancelWhere, Shared, Separate, Outside };

void expect_count(const char* what, std::size_t actual, std::size_t expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "NOT COMPARED %s: %s expected %zu, got %zu\n",
                 scenario, what, expected, actual);
    ++failures;
    throw Stop{};
}

void group_after_end(double side, Case which) {
    Host host;
    const bool opening = which == Case::Opening;
    const bool command = which == Case::Cancel || which == Case::CancelWhere;
    const bool spared = which == Case::Limit || opening;
    // Mirror every price about 100. The trail arms at 105 (95) and a
    // two-point retreat reaches 105 - 2 = 103 (95 + 2 = 97).
    const double arm = 100 + 5 * side, hit = arm - 2 * side;
    const double limit = 100 + 10 * side, stop = 100 + 12 * side;
    no::RequestHandle oldest, trail, peer;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            oldest = put(h, tx(side, "first"));
            put(h, tx(side, "second"));
            put(h, tx(side, "third"));
        } else if (h.calculations == 2) {
            // Three one-unit lots at 100. One shared exit balance, with
            // a trail claim on each lot, leaves two claims after one cut.
            REQUIRE(h.lots().size() == 3);
            CHECK(h.physical_position().signed_units == 3 * side);
            auto other = opening ? tx(side, "add") : reduce(1, "limit");
            if (opening) other.trigger = no::StopLimit{stop, limit};
            else other.trigger = no::Limit{limit};
            other.group = no::Member{1, which == Case::OtherCohort ? 2 : 1, no::GroupEffect::Cancel};
            peer = put(h, other);
            auto exit = reduce(1, "trail");
            exit.comment = "selected";
            exit.trigger = no::Trail{2, arm};
            exit.group = no::Member{1, 1, no::GroupEffect::Cancel};
            trail = put(h, exit);
        } else if (h.calculations == 3) {
            const auto* book = NativeExecutionConsumer::settlement_book(h);
            REQUIRE(book && book->exit_count() == 3);
            CHECK(book->working_units(peer.incarnation) == 1);
            if (which == Case::Cancel)
                CHECK(h.cancel(trail).status == no::CancelStatus::Cancelled);
            if (which == Case::CancelWhere)
                CHECK(h.cancel_where("selected") == 1);
        } else if (h.calculations == 4) {
            const auto* book = NativeExecutionConsumer::settlement_book(h);
            REQUIRE(book);
            CHECK(!h.native_working_request(trail));
            CHECK(book->working_units(trail.incarnation) == 0);
            const auto working = h.native_working_requests();
            CHECK(working.size() == (spared ? 1u : 0u));
            if (spared) CHECK(!working.empty() && working.front().definition->handle == peer);
            CHECK(book->working_units(peer.incarnation) == (spared ? 1 : 0));
            CHECK(h.physical_position().signed_units == (command ? 3 : 2) * side);
        } else if (opening && h.calculations == 5) {
            // The stop has armed, but 112 is above the buy limit (88 below the sell limit).
            CHECK(h.native_working_request(peer));
            CHECK(h.physical_position().signed_units == 2 * side);
        }
    };
    auto setup = spec("group-after-end");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    if (opening) run(host, setup, {100, 100, arm, hit, stop, limit});
    else run(host, setup, {100, 100, arm, hit, limit});
    completed(host);
    expect_count("calculations", host.calculations, opening ? 6 : 5);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto ended = events<no::CancelledEvent>(host);
    CHECK(host.native_working_requests().empty());

    if (command) {
        // Cases 4 and 5, from the host-command rule: single cancel and
        // cancel_where each select just the trail. One User + one Group
        // event, no exit fill: the three entry units all remain.
        expect_count("cancellations", ended.size(), 2);
        CHECK(ended[0].handle() == trail && ended[0].reason == no::CancelReason::User);
        CHECK(ended[1].handle() == peer && ended[1].reason == no::CancelReason::Group);
        CHECK(ended[1].cause && ended[1].cause->ordinal == ended[0].ordinal);
        expect_count("fills", fills.size(), 3);
        CHECK(host.physical_position().signed_units == 3 * side);
        return;
    }

    // Three entries + one terminal FIFO trail fill, then only a spared peer trades.
    expect_count("fills", fills.size(), spared ? 5 : 4);
    CHECK(fills[3].handle() == trail && fills[3].terminal);
    CHECK(fills[3].closed_units == 1 && fills[3].resolved_price == hit);
    expect_count("closed trades", host.rows().size(), which == Case::Limit ? 2 : 1);
    CHECK(host.rows()[0].entry_incarnation == oldest.incarnation);
    if (!spared) {
        // Case 3, from the fill rule: a different cohort gets exactly one
        // Group cancellation caused by the fill. Only 3 - 1 = 2 remain.
        expect_count("cancellations", ended.size(), 1);
        CHECK(ended[0].handle() == peer && ended[0].reason == no::CancelReason::Group);
        CHECK(ended[0].cause && ended[0].cause->ordinal == fills[3].ordinal);
        CHECK(host.physical_position().signed_units == 2 * side);
        return;
    }
    // Case 1, from the fill-once rule: the same-cohort limit sells (buys)
    // one at 110 (90), leaving 3 - 1 - 1 = 1.
    // Case 2, from the same rule: the opening stop at 112 (88) arms but
    // cannot trade until 110 (90). That adds one: 3 - 1 + 1 = 3.
    CHECK(ended.empty());
    CHECK(fills[4].handle() == peer && fills[4].terminal);
    CHECK(fills[4].resolved_price == limit);
    CHECK(fills[4].opened_units == (opening ? side : 0));
    CHECK(fills[4].closed_units == (opening ? 0 : 1));
    CHECK(host.physical_position().signed_units == (opening ? 3 : 1) * side);
}

void cancel_by_field(double side, Case which) {
    Host host;
    no::RequestHandle first, second, peer, other;
    const double price = 100 - 10 * side;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto order = [&](const char* label, std::uint64_t group) {
            auto request = tx(side, label);
            request.trigger = no::Limit{price};
            request.group = no::Member{group, 1, no::GroupEffect::Cancel};
            return put(h, request);
        };
        first = order("selected", 1);
        if (which != Case::Outside)
            second = order("selected", which == Case::Shared ? 1 : 2);
        // Put the second group's peer first so withdrawal order cannot pick the cause.
        if (which == Case::Separate) other = order("other", 2);
        peer = order("peer", which == Case::Outside ? 2 : 1);
        const auto count = h.cancel_where("selected", NativeRequestField::Label);
        CHECK(count == (which == Case::Outside ? 1u : 2u));
        CHECK(h.native_working_request(peer).has_value() == (which == Case::Outside));
    };
    run(host, spec("cancel-by-field"), {100, price});
    completed(host);
    const auto ended = events<no::CancelledEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (which == Case::Outside) {
        // Only one label matches. Its group has no peer, so just one User
        // event. The other group's one unit fills at 100 - 10 = 90 for a
        // buy or 100 + 10 = 110 for a sell, taking zero to +1 or -1.
        expect_count("cancellations", ended.size(), 1);
        CHECK(ended[0].handle() == first && ended[0].reason == no::CancelReason::User);
        expect_count("fills", fills.size(), 1);
        CHECK(fills[0].handle() == peer && fills[0].resolved_price == price);
        CHECK(host.physical_position().signed_units == side);
        return;
    }
    // Shared group: both selected orders count and get User events. The
    // first takes the sole outside peer, so 2 + 1 = 3 events and no fill.
    // Separate groups: each selected order takes its own peer, so 2 + 2 = 4
    // events and no fill. Neither group withdrawal adds to the count of two.
    expect_count("cancellations", ended.size(), which == Case::Shared ? 3 : 4);
    CHECK(fills.empty());
    CHECK(host.native_working_requests().empty());
    CHECK(ended[0].handle() == first && ended[0].reason == no::CancelReason::User);
    const auto& first_peer = ended[1].handle() == peer ? ended[1] : ended[2];
    const auto& second_user = ended[1].handle() == second ? ended[1] : ended[2];
    CHECK(first_peer.handle() == peer && first_peer.reason == no::CancelReason::Group);
    CHECK(first_peer.cause && first_peer.cause->ordinal == ended[0].ordinal);
    CHECK(second_user.handle() == second && second_user.reason == no::CancelReason::User);
    if (which == Case::Separate) {
        CHECK(ended[3].handle() == other && ended[3].reason == no::CancelReason::Group);
        CHECK(ended[3].cause && ended[3].cause->ordinal == second_user.ordinal);
    }
}
} // namespace

int main() {
    std::size_t compared = 0;
    for (double side : {1.0, -1.0}) {
        const auto run_case = [&](Case which, const char* name, void (*run)(double, Case) = group_after_end) {
            const std::string label = std::string(side > 0 ? "long " : "short ") + name;
            test(label.c_str(), [&] {
                run(side, which);
                ++compared;
            });
        };
        run_case(Case::Limit, "limit after trail");
        run_case(Case::Opening, "opening after trail");
        run_case(Case::OtherCohort, "other cohort after trail");
        run_case(Case::Cancel, "cancel trail");
        run_case(Case::CancelWhere, "cancel trail by comment");
        run_case(Case::Shared, "two targets in one group", cancel_by_field);
        run_case(Case::Separate, "two groups with separate causes", cancel_by_field);
        run_case(Case::Outside, "other group still trades", cancel_by_field);
    }
    if (compared != 16) {
        std::fprintf(stderr, "NOT COMPARED: expected 8 cases x 2 sides, got %zu rows\n", compared);
        return 1;
    }
    return failures ? 1 : 0;
}
