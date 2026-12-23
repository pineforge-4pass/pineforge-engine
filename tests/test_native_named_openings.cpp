// SPDX-License-Identifier: Apache-2.0
// A close names one opening, a list or a roster. One opening and a list have to
// be held at the call. At its turn the program is told which openings are held
// and how many units that is, and the fill takes exactly their lots.
//
// Every row runs as a long and as its mirror image about 100, the rows on the
// turn with a list and with a roster.
#include "native_current_fixture.hpp"

#include <pineforge/cache_policy.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

namespace {
using namespace r4_test;

enum class Names { List, Roster };

// The program closes all that it is told of.
struct Program final : Host {
    mutable std::vector<no::SelectedExposure> told;
    mutable std::vector<double> units;
    no::CohortHandle roster{};

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = NativeStrategyHost::resolve_execution_terms(facts);
        if (const auto* named = std::get_if<no::SelectedExposure>(&facts.scope)) {
            told.push_back(*named);
            units.push_back(facts.scope_exposure_units);
            terms.units = facts.scope_exposure_units;
        }
        return terms;
    }

    no::RequestHandle close_named(Names names, std::vector<no::RequestHandle> members) {
        no::Request request{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""};
        if (names == Names::Roster) request.owner = no::BindCohort{roster};
        else request.owner = no::BindOpenings{std::move(members), cycle()};
        return put(*this, request);
    }

    void check_told(const std::vector<std::uint64_t>& openings, double held, std::int64_t position) const {
        REQUIRE(!told.empty());
        for (const auto& named : told)
            CHECK(named.cycle == position && named.incarnations == openings);
        for (const double sum : units) CHECK(sum == held);
    }
};

// "Bind to ONE already-live opening" (include/pineforge/native_order.hpp), and
// "Enrollment rejects the entire request if any member is invalid"
// (docs/pages/native-engine.md). The first lot leaves and the position goes on.
// Its opening cannot be named any more, neither alone nor beside one that is held.
void an_opening_that_has_left(double side) {
    Host host;
    host.calculation = [&](Host& h) {
        const auto first = put(h, tx(side, "first"));
        apply(h, first);
        const auto second = put(h, tx(2 * side, "second"));
        apply(h, second);
        const auto position = h.cycle();
        const auto close = [&](no::Owner owner) {
            auto request = flat();
            request.owner = std::move(owner);
            return h.submit(request);
        };
        const auto leaves = close(no::BindOpening{first, position});
        REQUIRE(leaves.handle);
        apply(h, *leaves.handle);
        REQUIRE(h.lots().size() == 1 && h.cycle() == position);
        for (const auto& refused : {close(no::BindOpening{first, position}),
                                    close(no::BindOpenings{{second, first}, position})}) {
            CHECK(refused.status == no::SubmitStatus::Rejected && !refused.handle);
            CHECK(refused.reason == no::RequestRejectReason::InvalidOwner);
        }
        const auto held = close(no::BindOpening{second, position});
        REQUIRE(held.handle);
        CHECK(apply(h, *held.handle).closed_units == 2);
        CHECK(h.lots().empty());
    };
    run(host, spec("an-opening-that-has-left"), {100});
    completed(host);
}

// The limit order was sent first and fills last, so its number is the lowest and
// its lot the youngest. The program reads the openings by their numbers, and the
// lots leave in the order of the book: "Accepted definitions use canonical
// handle order; execution still closes lots in physical FIFO order"
// (docs/pages/native-engine.md). The list and the roster are given the other way
// round. A lot that is not named lies between the two and stays.
void number_and_place_differ(double side, Names names) {
    Program host;
    no::RequestHandle early, later, outside, close;
    std::int64_t position = 0;
    host.calculation = [&](Host&) {
        if (host.calculations == 1) {
            auto waits = tx(2 * side, "early");
            waits.trigger = no::Limit{100 - 10 * side};
            early = put(host, waits);
            later = put(host, tx(side, "later"));
            outside = put(host, tx(3 * side, "outside"));
            host.roster = host.cohort_open();
            host.cohort_add(host.roster, later);
            host.cohort_add(host.roster, early);
        } else if (host.calculations == 2) {
            REQUIRE(host.lots().size() == 3);
            CHECK(host.lots()[0].entry_incarnation == later.incarnation);
            CHECK(host.lots()[1].entry_incarnation == outside.incarnation);
            CHECK(host.lots()[2].entry_incarnation == early.incarnation);
            CHECK(early.incarnation < later.incarnation);
            position = host.cycle();
            close = host.close_named(names, {later, early});
        }
    };
    run(host, spec("number-and-place"), {100, 100 - 10 * side});
    completed(host);
    const std::vector<std::uint64_t> numbers{early.incarnation, later.incarnation};
    host.check_told(numbers, 3, position);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 4);
    CHECK(fills.back().handle() == close && fills.back().terminal);
    CHECK(fills.back().closed_units == 3 && fills.back().opened_units == 0);
    const auto* taken = std::get_if<no::SelectedExposure>(&fills.back().scope);
    REQUIRE(taken);
    CHECK(taken->cycle == position && taken->incarnations == numbers);
    REQUIRE(host.rows().size() == 2);
    CHECK(host.rows()[0].entry_incarnation == later.incarnation);
    CHECK(host.rows()[1].entry_incarnation == early.incarnation);
    REQUIRE(host.lots().size() == 1);
    CHECK(host.lots()[0].entry_incarnation == outside.incarnation);
    CHECK(host.physical_position().signed_units == 3 * side);
}

// The window has room for one observation and the close names forty openings. A
// window bounds what stays in memory, never what a close takes: every opening is
// named once, and all forty lots go. One that is not named lies among them.
void more_than_the_window(double side, Names names) {
    constexpr std::size_t count = 40;
    Program host;
    CacheDefaults::NativeWindows windows;
    windows.match_cache_bytes = sizeof(no::OpeningObservation);
    CacheDefaults{}.apply_native(host, windows);
    no::RequestHandle outside;
    std::vector<no::RequestHandle> members;
    std::int64_t position = 0;
    host.calculation = [&](Host&) {
        if (host.calculations == 1) {
            host.roster = host.cohort_open();
            for (std::size_t i = 0; i < count; ++i) {
                members.push_back(put(host, tx(side, "member")));
                host.cohort_add(host.roster, members.back());
                if (i == count / 2) outside = put(host, tx(side, "outside"));
            }
        } else if (host.calculations == 2) {
            REQUIRE(host.lots().size() == count + 1);
            position = host.cycle();
            host.close_named(names, members);
        }
    };
    run(host, spec("more-than-the-window"), {100, 100});
    completed(host);
    std::vector<std::uint64_t> numbers;
    for (const auto& member : members) numbers.push_back(member.incarnation);
    host.check_told(numbers, static_cast<double>(count), position);
    REQUIRE(host.rows().size() == count);
    for (std::size_t i = 0; i < count; ++i) CHECK(host.rows()[i].entry_incarnation == numbers[i]);
    REQUIRE(host.lots().size() == 1);
    CHECK(host.lots()[0].entry_incarnation == outside.incarnation);
    CHECK(host.physical_position().signed_units == side);
}

} // namespace

int main() {
    for (const double side : {1.0, -1.0}) {
        test("an opening that has left", [&] { an_opening_that_has_left(side); });
        for (const auto names : {Names::List, Names::Roster}) {
            test("number and place differ", [&] { number_and_place_differ(side, names); });
            test("more openings than the window", [&] { more_than_the_window(side, names); });
        }
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
