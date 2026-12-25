// SPDX-License-Identifier: Apache-2.0
// "The level of an order is a price, and a price is any finite number, below zero
// too; a distance isn't below zero. Anything else is refused with InvalidTrigger."
// "A leg whose level is no finite number, as when the sum overflows, ends alone:
// its owner has traded, and the run goes on." (docs/pages/native-engine.md)
//
// Version 1.16.0 refused such a level at the call, and ended the run where one came
// out at the fill of the entry.
//
// The price goes down through zero and comes back, each bar straight from its open to
// its close. An order sent at the close of a bar trades at the next open or later.
//
//   bar     1   2   3   4   5   6   7   8   9  10
//   open    3   3   3   1  -1  -3  -3  -1   1   3
//   close   3   3   1  -1  -3  -3  -1   1   3   3
//
// What is still held at the close of bar 9 is closed at the open of bar 10, at 3.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <optional>
#include <vector>

using namespace r4_test;

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kNan = std::numeric_limits<double>::quiet_NaN();

NativeRunSpec settings() {
    auto setup = spec("level-below-zero");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;  // takes bars below zero
    return setup;
}

void play(Host& host, const NativeRunSpec& setup) {
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    double open = 3;
    for (const double close : {3., 3., 1., -1., -3., -3., -1., 1., 3., 3.}) {
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        T + static_cast<std::int64_t>(bars.size()) * 60000});
        open = close;
    }
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
}

void traded(const no::ExecutionAppliedEvent& fill, int bar, double price) {
    const bool right = fill.interval_index() + 1 == bar && fill.resolved_price == price;
    if (!right) std::printf(" traded %d:%g, expected %d:%g\n", fill.interval_index() + 1,
                            fill.resolved_price, bar, price);
    CHECK(right);
}

// A close of one unit, sent with its entry.
struct Close {
    const char* name;
    double side;                    // of the entry
    int entry;                      // the bar at whose open it trades: 2 at 3, 5 at -1, 6 at -3
    no::Trigger trigger;
    std::optional<double> distance; // of the level from the entry's price; without one the trigger names it
    int bar;                        // where the close trades
    double price;
};

void a_close_has_its_level(const Close& row) {
    Host host;
    no::RequestHandle close;
    host.calculation = [&](Host& h) {
        if (h.calculations == row.entry - 1) {
            auto order = reduce(1);
            order.owner = no::WaitForApplied{put(h, tx(row.side))};
            order.trigger = row.trigger;
            if (row.distance) order.anchor = no::FromOwnerFill{*row.distance};
            close = put(h, order);
        }
        if (h.calculations == 9 && h.physical_position().signed_units != 0) {
            CHECK(h.cancel(close).status == no::CancelStatus::Cancelled);
            put(h, flat("rest"));
        }
    };
    play(host, settings());

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    traded(fills[0], row.entry, row.entry == 2 ? 3 : row.entry == 5 ? -1 : -3);
    traded(fills[1], row.bar, row.price);
    CHECK((fills[1].handle() == close) == (row.bar < 10));
}

// An entry of one unit at a price, sent at the close of a bar.
struct Entry {
    const char* name;
    double side;
    int sent;
    no::Trigger trigger;
    int bar;
    double price;
};

void an_entry_has_its_level(const Entry& row) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations != row.sent) return;
        auto order = tx(row.side);
        order.trigger = row.trigger;
        put(h, order);
    };
    play(host, settings());

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    traded(fills[0], row.bar, row.price);
    CHECK(fills[0].opened_units == row.side);
}

// The call asks for the size and the money of such an order as of any other.
void the_call_checks_size_and_money() {
    auto setup = settings();
    setup.initial_capital = 10;
    setup.initial_margin_fraction = 1;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        for (const double level : {2., -2.}) {
            // More units than the book can count.
            auto huge = tx(1e300);
            huge.trigger = no::Limit{level};
            const auto result = h.submit(huge);
            CHECK(result.status == no::SubmitStatus::Rejected);
            CHECK(result.reason == no::RequestRejectReason::InvalidQuantity);
            // The size is worked out here, for 100, and the account has 10.
            no::Request dear{no::Sized{no::Side::Long, no::CashValue{100}, no::SizeTime::AtAcceptance}, "dear", ""};
            dear.trigger = no::Limit{level};
            expect_placement_refusal(h, dear);
        }
        CHECK(h.native_working_requests().empty());
    };
    play(host, setup);
}

void what_is_no_price_is_refused() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto refused = [&](const no::Trigger& trigger) {
            auto order = reduce(1);
            order.trigger = trigger;
            const auto result = h.submit(order);
            CHECK(result.status == no::SubmitStatus::Rejected);
            CHECK(result.reason == no::RequestRejectReason::InvalidTrigger);
        };
        for (const double level : {kNan, kInf, -kInf}) {
            refused(no::Limit{level});
            refused(no::Stop{level});
            refused(no::StopLimit{level, -1});
            refused(no::StopLimit{-1, level});
            refused(no::Trail{1, level});
            refused(no::Trail{1, std::nullopt, std::nullopt, level});
        }
        refused(no::Trail{-1});  // a distance
    };
    play(host, settings());
}

// "A level beyond every count of ticks stays the number it is." 1e307 is 1e309 ticks of
// 0.01, more than a double can hold.
void a_level_beyond_every_count_rests() {
    Host host;
    no::RequestHandle target;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto order = reduce(1);
            order.owner = no::WaitForApplied{put(h, tx(1))};
            order.trigger = no::Limit{};
            order.anchor = no::FromOwnerFill{1e307, false, no::NativeAnchorRounding::HalfUp};
            target = put(h, order);
        }
        if (h.calculations == 9) CHECK(h.cancel(target).status == no::CancelStatus::Cancelled);
    };
    play(host, settings());

    const auto armed = events<no::ArmedEvent>(host);
    REQUIRE(armed.size() == 1);
    const auto* limit = std::get_if<no::Limit>(&armed[0].definition->request.trigger);
    CHECK(limit && limit->price == 1e307);  // 3 + 1e307
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 1);
}

struct Answering : Host {
    std::function<std::optional<double>(const NativeAnchoredLevelView&)> answer;
    std::optional<double> resolve_anchored_level(const NativeAnchoredLevelView& leg) const override {
        return answer(leg);
    }
};

// A leg whose level is no finite number at the fill of its entry.
struct Lost {
    const char* name;
    no::Trigger trigger;
    no::FromOwnerFill anchor;
    std::optional<double> answer; // of the program, which can name another level
};

// The entry has traded, and the stop beside the lost leg stands. What waits for that leg ends behind it.
void a_leg_without_a_level_ends_alone(const Lost& row) {
    Answering host;
    no::RequestHandle lost, behind, stop;
    host.answer = [&](const NativeAnchoredLevelView& leg) {
        return leg.leg == lost ? row.answer : std::nullopt;
    };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto leg = [&](const no::RequestHandle& owner, const no::Trigger& trigger,
                             const no::TriggerAnchor& anchor) {
            auto order = reduce(1);
            order.owner = no::WaitForApplied{owner};
            order.trigger = trigger;
            order.anchor = anchor;
            return put(h, order);
        };
        const auto entry = put(h, tx(1));
        lost = leg(entry, row.trigger, row.anchor);
        behind = leg(lost, no::Stop{1}, no::Absolute{});
        stop = leg(entry, no::Stop{}, no::FromOwnerFill{-4});
    };
    play(host, settings());

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    traded(fills[0], 2, 3);
    traded(fills[1], 4, -1);  // 3 - 4
    CHECK(fills[1].handle() == stop);
    const auto armed = events<no::ArmedEvent>(host);
    REQUIRE(armed.size() == 1);
    CHECK(armed[0].definition->handle == stop);
    const auto ends = events<no::CancelledEvent>(host);
    REQUIRE(ends.size() == 2);
    CHECK(ends[0].handle() == lost && ends[0].reason == no::CancelReason::UnsupportedRelation);
    CHECK(ends[0].cause && ends[0].cause->ordinal == fills[0].ordinal);
    CHECK(ends[1].handle() == behind && ends[1].reason == no::CancelReason::OwnerGone);
    CHECK(ends[1].cause && ends[1].cause->ordinal == ends[0].ordinal);
}

} // namespace

int main() {
    constexpr auto none = std::nullopt;
    const Close closes[] = {
        // In at 3. The stop at 3 - 4 = -1 is met where bar 4 ends.
        {"long from 3, a stop 4 below", 1, 2, no::Stop{}, -4., 4, -1},
        // In at -1, and bar 5 goes on down to -3.
        {"long from -1, a stop 1 below", 1, 5, no::Stop{}, -1., 5, -2},
        {"long from -1, a stop 4 below", 1, 5, no::Stop{}, -4., 10, 3},
        {"short from -1, a limit 1 below", -1, 5, no::Limit{}, -1., 5, -2},
        {"short from -1, a limit 3 below", -1, 5, no::Limit{}, -3., 10, 3},
        // It starts at 0 on bar 8, and the price never comes back by 1.
        {"long from -1, a trail of 1 from 1 above", 1, 5, no::Trail{1}, 1., 10, 3},
        // It starts at -2 on bar 5. The best price is -3, so the stop stands at -2.
        {"short from -1, a trail of 1 from 1 below", -1, 5, no::Trail{1}, -1., 7, -2},
        // In at -3, where the price turns.
        {"long from -3, a stop 1 below", 1, 6, no::Stop{}, -1., 10, 3},
        {"long from -3, a limit 1 above", 1, 6, no::Limit{}, 1., 7, -2},
        {"long from -3, a trail of 1 from 1 above", 1, 6, no::Trail{1}, 1., 10, 3},
        {"short from -3, a stop 1 above", -1, 6, no::Stop{}, 1., 7, -2},
        {"short from -3, a limit 1 below", -1, 6, no::Limit{}, -1., 10, 3},
        {"short from -3, a trail of 1 from 1 below", -1, 6, no::Trail{1}, -1., 10, 3},
        // The same levels, written at the call.
        {"long from 3, a stop at -1", 1, 2, no::Stop{-1}, none, 4, -1},
        {"long from -1, a stop at -2", 1, 5, no::Stop{-2}, none, 5, -2},
        {"long from -1, a stop at -5", 1, 5, no::Stop{-5}, none, 10, 3},
        {"short from -3, a stop at -2", -1, 6, no::Stop{-2}, none, 7, -2},
        {"short from -1, a limit of -2", -1, 5, no::Limit{-2}, none, 5, -2},
        {"short from -1, a trail of 1 from -2", -1, 5, no::Trail{1, -2.}, none, 7, -2},
        // The stop is met on bar 5. The limit lies above it, and bar 7 comes back to it.
        {"long from -1, a stop at -2 with a limit of -1.5", 1, 5, no::StopLimit{-2, -1.5}, none, 7, -1.5},
        // The best price is the seed, above the entry's -1: -0.5 - 1.5 = -2 and 0 - 2 = -2.
        {"long from -1, a trail of 1.5 behind -0.5", 1, 5, no::Trail{1.5, none, none, -0.5}, none, 5, -2},
        {"long from -1, a trail of 2 behind 0", 1, 5, no::Trail{2, none, none, 0.}, none, 5, -2},
    };
    for (const auto& row : closes) test(row.name, [&] { a_close_has_its_level(row); });

    const Entry entries[] = {
        {"a purchase with a limit of -2", 1, 1, no::Limit{-2}, 5, -2},
        {"a sale with a stop at -2", -1, 1, no::Stop{-2}, 5, -2},
        {"a purchase with a stop at -2", 1, 5, no::Stop{-2}, 7, -2},
        {"a sale with a limit of -2", -1, 5, no::Limit{-2}, 7, -2},
        // The stop is met on bar 5, and bar 7 comes back to the limit.
        {"a sale with a stop at -2 and a limit of -1.5", -1, 1, no::StopLimit{-2, -1.5}, 7, -1.5},
    };
    for (const auto& row : entries) test(row.name, [&] { an_entry_has_its_level(row); });

    test("the call checks size and money", the_call_checks_size_and_money);
    test("what is no price is refused", what_is_no_price_is_refused);
    test("a level beyond every count of ticks rests", a_level_beyond_every_count_rests);

    const Lost legs[] = {
        {"a limit at minus infinity", no::Limit{}, {1}, -kInf},
        {"a stop at no number", no::Stop{}, {-1}, kNan},
        {"a trail from infinity", no::Trail{1}, {1}, kInf},
    };
    for (const auto& row : legs) test(row.name, [&] { a_leg_without_a_level_ends_alone(row); });

    std::printf("test_native_level_below_zero: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
