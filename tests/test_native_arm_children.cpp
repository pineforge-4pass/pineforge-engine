// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

#include <pineforge/native_toolkit.hpp>

#include <optional>
#include <vector>

using namespace r4_test;
namespace tk = pineforge::native_toolkit;

namespace {

using First = no::NativeArmFirstMatch;
using Handle = no::RequestHandle;

Bar bar(int i, double open, double high, double low, double close) {
    return {open, high, low, close, 1, T + i * 60000};
}

std::vector<no::ExecutionAppliedEvent> play(Host& host, const std::vector<Bar>& bars) {
    auto settings = spec("arm-children");
    settings.price_tick = 0.25;
    settings.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(settings).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
    return events<no::ExecutionAppliedEvent>(host);
}

no::Request leg(no::Trigger trigger, double ticks, const char* label) {
    no::Request child{no::Reduce{no::OwnerOpenedUnits{}}, label, ""};
    child.trigger = trigger;
    child.anchor = no::FromOwnerFill{ticks, true};
    return child;
}

tk::BracketReceipt bracket(Host& host, Handle parent, double profit, double loss,
                           std::optional<no::Request> trail = {}) {
    tk::BracketSpec pair;
    pair.parent = parent;
    pair.take_profit = leg(no::Limit{}, profit, "limit");
    pair.stop_loss = leg(no::Stop{}, loss, "stop");
    pair.trail = trail;
    auto receipt = tk::submit_bracket(host, pair);
    REQUIRE(receipt.every_requested_leg_accepted());
    return receipt;
}

void first_leg(double side, bool stop_first) {
    Host host;
    tk::BracketReceipt pair;
    host.beginning = [&](Host& h) {
        pair = bracket(h, put(h, tx(side * 4)), side * 8, -side * 8);
    };
    // 40 +/- 8 * .25 = 42 and 38. Both cross; the nearer extreme comes first.
    const bool low_first = (side > 0) == stop_first;
    const auto fills = play(host, {bar(0, 40, low_first ? 44 : 42, low_first ? 38 : 36, 40)});
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == (stop_first ? *pair.stop_loss : *pair.take_profit));
    CHECK(fills[1].resolved_price == (low_first ? 38 : 42));
    CHECK(fills[1].closed_units == 4);
    const auto lost = events<no::CancelledEvent>(host);
    REQUIRE(lost.size() == 1);
    CHECK(lost[0].handle() == (stop_first ? *pair.take_profit : *pair.stop_loss));
    CHECK(lost[0].reason == no::CancelReason::Group);
}

struct Shift final : Host {
    std::optional<double> resolve_anchored_level(const NativeAnchoredLevelView& view) const override {
        return view.kernel_level - view.price_tick;
    }
};

void hook_price(bool stop) {
    Shift host;
    host.beginning = [&](Host& h) {
        auto child = stop ? leg(no::Stop{}, -6, "stop") : leg(no::Limit{}, 6, "limit");
        child.owner = no::WaitForApplied{put(h, tx(3))};
        put(h, child);
    };
    // 32 + (6 - 1) * .25 = 33.25; 32 + (-6 - 1) * .25 = 30.25.
    const auto fills = play(host, {stop ? bar(0, 32, 32, 29, 29) : bar(0, 32, 35, 32, 35)});
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].resolved_price == (stop ? 30.25 : 33.25));
    CHECK(fills[1].closed_units == 3);
}

void first_print(bool later) {
    for (auto first : {First::AtArmPrint, First::AfterArmPrint}) {
        Shift host;
        host.beginning = [&](Host& h) {
            auto entry = tx(2);
            entry.trigger = no::Stop{52};
            auto child = leg(no::Limit{}, later ? 9 : 1, "offer");
            child.owner = no::WaitForApplied{put(h, entry), no::NativeArmVisibility::Working, first};
            put(h, child);
        };
        // On 50 -> 58 the buy fills 2/8 of the way up. The hook leaves
        // (9 - 1) * .25 = 2 more points, or (1 - 1) * .25 = 0.
        const auto fills = play(host, {bar(0, 50, 58, 50, 58)});
        REQUIRE(fills.size() == 2);
        CHECK(fills[0].resolved_price == 52);
        CHECK(fills[0].cursor.t == 0.25);
        if (later) {
            CHECK(fills[1].resolved_price == 54);
            CHECK(fills[1].cursor.point.ordinal == fills[0].cursor.point.ordinal);
            CHECK(fills[1].cursor.t == 0.5);
        } else if (first == First::AtArmPrint) {
            CHECK(fills[1].resolved_price == 52);
            CHECK(fills[1].cursor == fills[0].cursor);
        } else {
            // No recrossing on this way. The next one begins at the high, already past 52, and
            // there the child "is an order like any other" (native_order.hpp). It trades at the
            // beginning of that way, the place 0, as in 1.16.0.
            CHECK(fills[1].resolved_price == 58);
            CHECK(fills[1].cursor.point.ordinal > fills[0].cursor.point.ordinal);
            CHECK(fills[1].cursor.t == 0);
        }
    }
}

// The hook runs after the fills at each price, before the move goes on.
struct PrintHook final : Host {
    std::function<void(Host&, double)> print_end;
    void on_native_print_end(const NativeDecisionContext&) override {
        const auto point = current_execution_point();
        REQUIRE(point);
        print_end(*this, point->price);
    }
};

// On 50 -> 58 the parent fills at 54, and the child sells one tick below
// that. Derived from the page's rule on first matches, not measured: sent at
// 52 and armed at 54, the child trades there, or at the next print if it
// must wait for one. Sent at 54 itself, it comes after that print.
void sent_on_the_way(std::optional<First> armed) {
    PrintHook host;
    Handle parent, child;
    host.beginning = [&](Host& h) {
        auto early = tx(1, "early");
        early.trigger = no::Stop{52};
        put(h, early);
        auto entry = tx(2, "entry");
        entry.trigger = no::Stop{54};
        parent = put(h, entry);
    };
    host.print_end = [&](Host& h, double price) {
        if (child.incarnation || price != (armed ? 52 : 54)) return;
        auto offer = leg(no::Limit{}, -1, "offer");
        if (armed) {
            offer.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working, *armed};
        } else {
            offer = reduce(2, "offer");
            offer.trigger = no::Limit{53.75};
            offer.owner = no::BindOpening{parent, h.cycle()};
        }
        child = put(h, offer);
    };
    const auto fills = play(host, {bar(0, 50, 58, 50, 58)});
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].resolved_price == 52);
    CHECK(fills[1].handle() == parent && fills[1].resolved_price == 54);
    CHECK(fills[2].handle() == child && fills[2].closed_units == 2);
    if (armed == First::AtArmPrint) {
        CHECK(fills[2].resolved_price == 54);
        CHECK(fills[2].cursor == fills[1].cursor);
    } else {
        // At the beginning of the next way, as in first_print.
        CHECK(fills[2].resolved_price == 58);
        CHECK(fills[2].cursor.point.ordinal > fills[1].cursor.point.ordinal);
        CHECK(fills[2].cursor.t == 0);
    }
}

void two_halves() {
    Host host;
    Handle a_limit, b_stop;
    host.beginning = [&](Host& h) {
        const auto parent = put(h, tx(6));
        const auto half = [&](std::uint64_t group, no::Request child, std::int64_t which) {
            child.intent = no::Reduce{no::ExplicitUnits{3}};
            child.owner = no::WaitForApplied{parent};
            child.group = no::Member{group, which, no::GroupEffect::Cancel};
            return put(h, child);
        };
        a_limit = half(11, leg(no::Limit{}, 8, "a-limit"), 1);
        half(11, leg(no::Stop{}, -16, "a-stop"), 2);
        half(22, leg(no::Limit{}, 16, "b-limit"), 1);
        b_stop = half(22, leg(no::Stop{}, -8, "b-stop"), 2);
    };
    // 6 / 2 = 3 each. 60 -> 57 reaches B at 60 - 2, not A at 56.
    // Back up, A sells the other 3 at 60 + 2; B's 64 is gone.
    const auto fills = play(host, {bar(0, 60, 66, 57, 66)});
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].handle() == b_stop && fills[1].resolved_price == 58);
    CHECK(fills[2].handle() == a_limit && fills[2].resolved_price == 62);
    CHECK(fills[1].closed_units == 3 && fills[2].closed_units == 3);
    CHECK(host.physical_position().signed_units == 0);
}

void third_leg(bool threshold) {
    Host host;
    tk::BracketReceipt pair;
    host.beginning = [&](Host& h) {
        no::Request trail{no::Reduce{no::OwnerOpenedUnits{}}, "trail", ""};
        trail.trigger = no::Trail{1, std::nullopt};
        if (threshold) trail.anchor = no::FromOwnerFill{8, true};
        pair = bracket(h, put(h, tx(5)), 32, -24, trail);
    };
    // The 78 limit and 64 stop stay out of reach. Starting at 70 gives
    // 70 - 1 = 69 on the first dip. Starting at 70 + 8 * .25 = 72
    // skips that dip and follows the high to 74 - 1 = 73.
    const auto fills = play(host, {bar(0, 70, 74, 68.5, 70)});
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == *pair.trail);
    CHECK(fills[1].resolved_price == (threshold ? 73 : 69));
    CHECK(fills[1].closed_units == 5);
    const auto lost = events<no::CancelledEvent>(host);
    REQUIRE(lost.size() == 2);
    for (const auto& row : lost) CHECK(row.reason == no::CancelReason::Group);
}

void gapped_entry() {
    Host host;
    tk::BracketReceipt pair;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) pair = bracket(h, put(h, tx(3)), 20, -6);
    };
    // Called at 84 but bought at 89: 89 - 6 * .25 = 87.5, not 82.5.
    const auto fills = play(host, {bar(0, 84, 84, 84, 84), bar(1, 89, 90, 86, 86)});
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].resolved_price == 89);
    CHECK(fills[1].handle() == *pair.stop_loss && fills[1].resolved_price == 87.5);
    CHECK(fills[1].closed_units == 3);
}

void own_lot() {
    Host host;
    tk::BracketReceipt older, newer;
    host.beginning = [&](Host& h) {
        older = bracket(h, put(h, tx(2, "first")), 24, -20);
        newer = bracket(h, put(h, tx(3, "second")), 32, -8);
    };
    // Down to 87 only the newer lot stops (90 - 8 * .25 = 88).
    // The older 2 survive to sell at 90 + 24 * .25 = 96.
    const auto fills = play(host, {bar(0, 90, 97, 87, 97)});
    REQUIRE(fills.size() == 4);
    CHECK(fills[2].handle() == *newer.stop_loss && fills[2].resolved_price == 88);
    CHECK(fills[2].closed_units == 3);
    CHECK(fills[3].handle() == *older.take_profit && fills[3].resolved_price == 96);
    CHECK(fills[3].closed_units == 2);
    REQUIRE(host.rows().size() == 2);
    CHECK(host.rows()[0].entry_incarnation == newer.parent.incarnation);
    CHECK(host.rows()[1].entry_incarnation == older.parent.incarnation);
}

} // namespace

int main() {
    test("long stop first", [] { first_leg(1, true); });
    test("long limit first", [] { first_leg(1, false); });
    test("short stop first", [] { first_leg(-1, true); });
    test("short limit first", [] { first_leg(-1, false); });
    test("restated limit", [] { hook_price(false); });
    test("restated stop", [] { hook_price(true); });
    test("reached at the arm", [] { first_print(false); });
    test("reached later on the same leg", [] { first_print(true); });
    test("sent before its parent on the same leg", [] { sent_on_the_way(First::AtArmPrint); });
    test("sent before its parent, next print", [] { sent_on_the_way(First::AfterArmPrint); });
    test("sent as its parent fills", [] { sent_on_the_way(std::nullopt); });
    test("two half brackets", two_halves);
    test("trail from the opening", [] { third_leg(false); });
    test("trail from a later start", [] { third_leg(true); });
    test("distance from a gapped entry", gapped_entry);
    test("each bracket spends its own lot", own_lot);
    return failures == 0 ? 0 : 1;
}
