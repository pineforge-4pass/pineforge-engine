// SPDX-License-Identifier: Apache-2.0
// reprice() gives a live limit or stop another price and nothing else. The order keeps its
// handle, the lots it closes, its group and what is left of it, so the stop of an open trade
// can follow the market. Like every replace it is a call of its own, with a ReplacedEvent, the
// place of the newest order and its age.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"
#include "native_order_full_fold.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <utility>
#include <variant>
#include <vector>

using namespace r4_test;

namespace {

no::Request at(no::Request request, no::Trigger trigger, no::Group group = {}) {
    request.trigger = trigger;
    request.group = group;
    return request;
}

// A close of the lot that this entry opens.
no::Request leg(no::Request request, const no::RequestHandle& entry) {
    request.owner = no::WaitForApplied{entry};
    return request;
}

// Each bar walks from its first price to its second.
void walk(Host& host, std::initializer_list<std::pair<double, double>> bars) {
    auto setup = spec("reprice");
    // Bars at zero and below it are bars like any other here.
    setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> rows;
    for (const auto& [from, to] : bars)
        rows.push_back({from, std::max(from, to), std::min(from, to), to, 1, T + int64_t(rows.size()) * 60000});
    host.run(rows.data(), int(rows.size()));
    completed(host);
}

void priced(Host& h, const no::RequestHandle& order, double price) {
    const auto result = h.reprice(order, price);
    REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
    CHECK(*result.successor == order && !result.reason);
}

// What the run says of its money and of each trade.
std::vector<double> report(const Host& host) {
    std::vector<double> out{host.net(), host.balance()};
    for (const auto& trade : host.rows())
        for (const double value : {double(trade.entry_time), double(trade.exit_time), trade.entry_price,
                                   trade.exit_price, trade.qty, trade.pnl, trade.pnl_pct, trade.max_runup,
                                   trade.max_drawdown, trade.commission, double(trade.entry_incarnation)})
            out.push_back(value);
    return out;
}

// One unit is bought at 100 with a stop and a target of its own. The stop gets three prices in
// one calculation, or in the notice of the entry's fill. At 97 it would trade on bar 3, at 92 it
// would sell lower. It sells at 95, its group ends the target, and the report is that of a
// program that has sent 95 at once.
void the_last_price_counts() {
    const auto played = [](double sent, std::initializer_list<double> prices, bool in_the_notice) {
        Host host;
        no::RequestHandle stop, target;
        const auto move = [&](Host& h) {
            for (const double price : prices) priced(h, stop, price);
        };
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) {
                const auto entry = put(h, tx(1));
                stop = put(h, leg(at(flat("stop"), no::Stop{sent}, no::Member{1, 1}), entry));
                target = put(h, leg(at(flat("target"), no::Limit{110}, no::Member{1, 2}), entry));
            }
            if (h.calculations == 2 && !in_the_notice) move(h);
        };
        host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
            if (in_the_notice && fill.opened_units > 0) move(h);
        };
        walk(host, {{100, 100}, {100, 100}, {100, 96}, {96, 91}});
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 2);
        CHECK(fills[1].handle() == stop && fills[1].closed_units == 1 && fills[1].resolved_price == 95);
        const auto gone = events<no::CancelledEvent>(host);
        REQUIRE(gone.size() == 1);
        CHECK(gone[0].handle() == target && gone[0].reason == no::CancelReason::Group);
        CHECK(events<no::ReplacedEvent>(host).size() == prices.size());
        return report(host);
    };
    const auto at_once = played(95, {}, false);
    CHECK(played(90, {97, 92, 95}, false) == at_once);
    CHECK(played(90, {97, 92, 95}, true) == at_once);
}

// The target has sold one of two units. The stop keeps the other one, whether it says
// "everything" or names both.
void a_rest_stays_a_rest() {
    for (const bool all : {true, false}) {
        Host host;
        no::RequestHandle stop;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) {
                const auto entry = put(h, tx(2));
                put(h, leg(at(reduce(1, "target"), no::Limit{104}), entry));
                stop = put(h, leg(at(all ? flat("stop") : reduce(2, "stop"), no::Stop{90}), entry));
            }
            if (h.calculations == 3) priced(h, stop, 101);
        };
        walk(host, {{100, 100}, {100, 100}, {100, 105}, {105, 100}});
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 3);
        CHECK(fills[1].closed_units == 1 && fills[1].resolved_price == 104);
        CHECK(fills[2].handle() == stop && fills[2].closed_units == 1 && fills[2].resolved_price == 101);
        CHECK(host.physical_position().signed_units == 0);
    }
}

// The target takes one unit, and the group cuts the stop from three to two. After a replace the
// stop would close three again (ReplaceOptions). With a new price it closes the two it has left.
void what_its_group_took_stays_taken() {
    Host host;
    no::RequestHandle stop;
    host.calculation = [&](Host& h) {
        const auto member = [](std::int64_t cohort) { return no::Member{7, cohort, no::GroupEffect::Reduce}; };
        if (h.calculations == 1) put(h, tx(4));
        if (h.calculations == 2) {
            put(h, at(reduce(1, "target"), no::Limit{110}, member(1)));
            stop = put(h, at(reduce(3, "stop"), no::Stop{90}, member(2)));
        }
        if (h.calculations == 3) priced(h, stop, 95);
    };
    walk(host, {{100, 100}, {100, 100}, {100, 111}, {111, 94}});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[2].handle() == stop && fills[2].closed_units == 2 && fills[2].resolved_price == 95);
    CHECK(host.physical_position().signed_units == 1);
}

// Bar 3 would have met the stop at 1. Bar 4 passes the 0 and goes on to the last price.
void at_zero_and_below() {
    Host host;
    no::RequestHandle stop;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) stop = put(h, leg(at(flat("stop"), no::Stop{1}), put(h, tx(1))));
        if (h.calculations == 2) priced(h, stop, 0);
        if (h.calculations == 3) priced(h, stop, -1);
    };
    walk(host, {{2, 2}, {2, 2}, {2, 0.5}, {0.5, -2}});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == stop && fills[1].resolved_price == -1);
}

// The stop hangs five below the fill of its entry, which is 98. After that fill the new price is
// a level as written.
void a_level_from_the_fill() {
    Host host;
    no::RequestHandle stop;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto hangs = leg(at(flat("stop"), no::Stop{}), put(h, at(tx(1), no::Limit{98})));
            hangs.anchor = no::FromOwnerFill{-5.0};
            stop = put(h, hangs);
        }
        if (h.calculations == 2) priced(h, stop, 96.5);
    };
    walk(host, {{100, 100}, {100, 97}, {97, 92}});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == stop && fills[1].resolved_price == 96.5);
}

// A run on ticks. The entry buys at the print at 100, and in the notice of that fill a limit
// that sells at 110 gets the price 105. It is as old as that call, so the next print is the
// first price it meets, as for a limit that the notice sends, whether this very print has armed
// it or it has had its lots since the one before. "A print beyond a waiting limit fills it at
// that better price if it opens a bar or is the first price the limit meets; a later print that
// jumps over the limit fills it at the limit's own price" (docs/pages/native-engine.md). So all
// three sell at a print at 107. One at 104 sells nothing, and the 107 behind it sells at 105.
enum class Seller { ArmedThere, HadItsLots, SentThere };

void sells_behind_the_call(double side, Seller kind, bool below) {
    Host host;
    no::RequestHandle entry, limit;
    const auto away = [side](double distance) { return 100 + side * distance; };
    const auto sells = [&](double distance) { return at(reduce(1, "limit"), no::Limit{away(distance)}); };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != entry) return;
        if (kind == Seller::SentThere) limit = put(h, sells(5));
        else priced(h, limit, away(5));
    };
    REQUIRE(host.configure_native(spec("reprice")).status == NativeSetupStatus::Applied);
    const Bar warmup{100, 100, 100, 100, 1, T};
    REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));
    std::uint64_t prints = 0;
    const auto print = [&](double distance) {
        ++prints;
        REQUIRE(host.stream_push_tick({T + 60000 + std::int64_t(prints), prints, away(distance), 1}));
    };
    if (kind == Seller::HadItsLots) {
        put(host, tx(side, "before"));
        limit = put(host, sells(10));
    }
    print(0);
    entry = put(host, tx(side, "entry"));
    if (kind == Seller::ArmedThere) limit = put(host, leg(sells(10), entry));
    print(0);
    const auto bought = events<no::ExecutionAppliedEvent>(host).size();
    if (below) print(4);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == bought);
    print(7);
    REQUIRE(host.stream_end(false));
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == bought + 1);
    CHECK(fills.back().handle() == limit && fills.back().closed_units == 1);
    near(fills.back().resolved_price, away(below ? 5 : 7));
}

void as_old_as_the_call() {
    for (const double side : {1., -1.})
        for (const bool below : {false, true})
            for (const auto kind : {Seller::ArmedThere, Seller::HadItsLots, Seller::SentThere})
                sells_behind_the_call(side, kind, below);
}

// Of an order that nobody has traded with yet, a replace that keeps the handle and says the old
// words changes the price alone as well. So both calls leave the same run: each event, each
// order that works at a bar, each digest and the report. A child that waits for its entry is
// moved, one of a group is, and one gets the price that it has.
void an_entry_moves_as_with_a_replace() {
    std::vector<std::uint64_t> left[2];
    std::vector<double> reports[2];
    for (const bool now : {false, true}) {
        Host host;
        const auto& core = NativeExecutionConsumer::bound(host).request_core();
        auto& words = left[now];
        no::RequestHandle first, second, stop, above;
        const auto move = [&](Host& h, const no::RequestHandle& order, double price, const no::Request& request) {
            if (now) return priced(h, order, price);
            no::ReplaceOptions options;
            options.keep_handle = true;
            const auto result = h.replace(order, request, options);
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            CHECK(*result.successor == order);
        };
        const auto below = [](const char* label, double price) { return at(tx(1, label), no::Limit{price}); };
        const auto over = [](double price) { return at(tx(1, "above"), no::Stop{price}, no::Member{1, 1}); };
        const auto guard = [&](double price) { return leg(at(flat("stop"), no::Stop{price}), first); };
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) {
                first = put(h, below("first", 96));
                second = put(h, below("second", 95));
                stop = put(h, guard(90));
                above = put(h, over(105));
                put(h, at(tx(1, "beside"), no::Stop{106}, no::Member{1, 2}));
            }
            if (h.calculations == 2) {
                move(h, first, 95, below("first", 95));
                move(h, stop, 91, guard(91));
                move(h, above, 107, over(107));
            }
            if (h.calculations == 3) {
                move(h, above, 104, over(104));
                move(h, above, 104, over(104));
            }
            for (std::size_t i = 0; i < core.live_size(); ++i) words.push_back(full_fold::value(core.live_at(i)));
            words.push_back(h.native_continuation_hash());
        };
        walk(host, {{100, 100}, {100, 100}, {100, 102}, {102, 94}, {94, 105}, {105, 90}});
        for (const auto& event : core.history()) words.push_back(full_fold::value(event));
        words.push_back(host.broker_state_hash());
        reports[now] = report(host);
        // Both buy at 95, and the one that came there last is the second to trade.
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 4);
        CHECK(fills[0].handle() == second && fills[1].handle() == first);
        CHECK(fills[2].handle() == above && fills[2].resolved_price == 104);
        CHECK(fills[3].handle() == stop && fills[3].resolved_price == 91);
        for (const auto& event : events<no::ReplacedEvent>(host)) {
            CHECK(event.kept_handle() && event.predecessor() == event.successor());
            CHECK(event.successor_birth().acceptance_ordinal == event.ordinal);
        }
    }
    CHECK(left[0] == left[1]);
    CHECK(reports[0] == reports[1]);
}

// Refused is a price that is no number, and an order without one price of its own: a market
// order, a stop-limit, a trail, and a child whose level hangs on a fill that has not come. Each
// works on as it was.
void refused_it_works_on() {
    Host host;
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    const auto living = [&] {
        std::vector<std::uint64_t> words;
        for (std::size_t i = 0; i < core.live_size(); ++i) words.push_back(full_fold::value(core.live_at(i)));
        return words;
    };
    const auto refused = [&](Host& h, const no::RequestHandle& order, double price) {
        const auto before = living();
        const auto result = h.reprice(order, price);
        CHECK(result.status == no::ReplaceStatus::ReplaceRejected && !result.successor);
        CHECK(result.reason == no::RequestRejectReason::InvalidTrigger);
        CHECK(living() == before);
        const auto* event = std::get_if<no::ReplaceRejectedEvent>(&core.history().back());
        REQUIRE(event);
        CHECK(event->ordinal == result.event_ordinal && event->target() == order);
        CHECK(event->reason == no::RequestRejectReason::InvalidTrigger);
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
        if (h.calculations != 2) return;
        const auto limit = put(h, at(tx(1, "limit"), no::Limit{90}));
        constexpr double far = std::numeric_limits<double>::infinity();
        for (const double price : {far, -far, std::numeric_limits<double>::quiet_NaN()}) refused(h, limit, price);
        auto hangs = leg(at(flat("hangs"), no::Stop{}), limit);
        hangs.anchor = no::FromOwnerFill{-5.0};
        refused(h, put(h, hangs), 80);
        refused(h, put(h, at(tx(1, "both"), no::StopLimit{110, 111})), 112);
        refused(h, put(h, at(flat("trail"), no::Trail{1.0, 120.0})), 121);
        refused(h, put(h, tx(1, "market")), 101);
    };
    walk(host, {{100, 100}, {100, 100}});
}

// An order that has traded, one that was cancelled and one that never was don't work, and a
// handle of another run or without a number is none. The event names no request: the call has
// given none.
void handles_without_an_order() {
    Host host;
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    const auto answers = [&](Host& h, const no::RequestHandle& order, no::ReplaceStatus status) {
        const auto result = h.reprice(order, 95);
        CHECK(result.status == status && !result.successor && !result.reason);
        const auto says = [&](const auto* event) {
            REQUIRE(event);
            CHECK(event->ordinal == result.event_ordinal && event->target == order && !event->attempted);
        };
        const auto& event = core.history().back();
        if (status == no::ReplaceStatus::NotWorking) says(std::get_if<no::NotWorkingEvent>(&event));
        else says(std::get_if<no::InvalidHandleEvent>(&event));
    };
    no::RequestHandle traded;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) traded = put(h, tx(1));
        if (h.calculations != 2) return;
        const auto gone = put(h, at(tx(1), no::Limit{90}));
        REQUIRE(h.cancel(gone).status == no::CancelStatus::Cancelled);
        answers(h, traded, no::ReplaceStatus::NotWorking);
        answers(h, gone, no::ReplaceStatus::NotWorking);
        answers(h, {gone.run, gone.incarnation + 100}, no::ReplaceStatus::NotWorking);
        answers(h, {{"another", 1}, gone.incarnation}, no::ReplaceStatus::InvalidHandle);
        answers(h, {gone.run, 0}, no::ReplaceStatus::InvalidHandle);
    };
    walk(host, {{100, 100}, {100, 100}});
}

} // namespace

int main() {
    test("the last of three prices counts", the_last_price_counts);
    test("a rest stays a rest", a_rest_stays_a_rest);
    test("what its group took stays taken", what_its_group_took_stays_taken);
    test("at zero and below", at_zero_and_below);
    test("a level from the fill", a_level_from_the_fill);
    test("as old as the call that gives the price", as_old_as_the_call);
    test("an entry moves as with a replace", an_entry_moves_as_with_a_replace);
    test("refused, it works on", refused_it_works_on);
    test("handles without an order", handles_without_an_order);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
