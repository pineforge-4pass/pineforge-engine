// SPDX-License-Identifier: Apache-2.0
// The machine keeps "the orders that wait for another one to open, by the number of that
// one and in the order of their calls. Until it opens, such an order has no place, joins
// no group and counts for nothing." (docs/order-machine.md) A fill arms or ends its own
// children in that order, one that was sent again behind the others, and a price between
// the orders is quiet beside a child that waits. The links between them stand in memory
// until their orders have gone.
//
// The prices are our own. The rows through a run are played with purchases and,
// mirrored about 100, with sales.
#include "native_current_fixture.hpp"
#include "../src/native_execution_consumer.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::order_machine::storage {
struct NameReads {
    static std::uint64_t count(const Pool& pool) { return pool.file_.backing_reads(); }
};
} // namespace pineforge::order_machine::storage

namespace {
using namespace r4_test;
namespace om = pineforge::order_machine;
using Numbers = std::vector<om::Ticket>;

struct Book : om::Machine {
    Book() : Machine({1, 1}) { start_calculation(100); }
};

Numbers waiting(const om::State& state, om::Ticket parent) {
    Numbers out;
    for (auto child = state.children.first(parent); child; child = state.children.next(child)) {
        CHECK(state.children.parent(child) == parent);
        out.push_back(child);
    }
    return out;
}

// 11, 12 and 13 wait for 10, and 14 waits for 13. One that is sent again goes behind
// the others, also when it changes its parent.
void order_of_the_calls() {
    Book book;
    for (const om::Ticket child : {11, 12, 13}) book.wait_for_parent(child, 10);
    book.wait_for_parent(21, 20);
    book.wait_for_parent(14, 13);
    CHECK((waiting(book.state(), 10) == Numbers{11, 12, 13}));
    CHECK((waiting(book.state(), 20) == Numbers{21}));
    CHECK((waiting(book.state(), 13) == Numbers{14}));
    CHECK(waiting(book.state(), 11).empty());
    book.wait_for_parent(11, 10);
    CHECK((waiting(book.state(), 10) == Numbers{12, 13, 11}));
    book.wait_for_parent(21, 10);
    CHECK((waiting(book.state(), 10) == Numbers{12, 13, 11, 21}));
    CHECK(waiting(book.state(), 20).empty());
    CHECK((waiting(book.state(), 13) == Numbers{14}));
}

// Whoever leaves, the others keep their order, and its own child stays with it.
void one_leaves(om::Ticket gone, const Numbers& left) {
    Book book;
    for (const om::Ticket child : {11, 12, 13}) book.wait_for_parent(child, 10);
    book.wait_for_parent(14, gone);
    CHECK(book.leave_parent(gone));
    CHECK(!book.leave_parent(gone));
    CHECK(waiting(book.state(), 10) == left);
    CHECK((waiting(book.state(), gone) == Numbers{14}));
    for (const auto child : left) CHECK(book.leave_parent(child));
    CHECK(waiting(book.state(), 10).empty());
    CHECK((waiting(book.state(), gone) == Numbers{14}));
}

// Once nobody waits any more, there is no link to look for.
void nobody_waits() {
    om::Children children;
    children.add(2, 1);
    CHECK(children.remove(2) && children.empty());
    const auto before = children.searched();
    for (om::Ticket number = 101; number <= 200; ++number)
        CHECK(!children.first(number) && !children.parent(number) && !children.remove(number));
    const auto looks = children.searched() - before;
    if (looks) std::printf(" %llu looks for a link\n", static_cast<unsigned long long>(looks));
    CHECK(looks == 0);
}

// Of 300 brothers every third one leaves. 300 - 100 = 200 stay, in their order. Those that
// come back wait behind them.
void many_brothers() {
    Book book;
    Numbers left, back;
    for (om::Ticket child = 1; child <= 300; ++child) book.wait_for_parent(child, 1000);
    for (om::Ticket child = 1; child <= 300; ++child) {
        (child % 3 ? left : back).push_back(child);
        if (child % 3 == 0) CHECK(book.leave_parent(child));
    }
    CHECK(left.size() == 200);
    CHECK(waiting(book.state(), 1000) == left);
    for (const auto child : back) book.wait_for_parent(child, 1000);
    left.insert(left.end(), back.begin(), back.end());
    CHECK(waiting(book.state(), 1000) == left);
}

// An entry with two targets, from the calls to its opening. The pool has no memory here,
// so every look into it reads its file.
void no_look_into_the_pool() {
    using pineforge::detail::ScratchRun;
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(0));
    om::Machine machine({1, 1});
    const auto& pool = machine.state().groups.pool();
    pool->configure(0);
    for (const om::Ticket child : {11, 12}) machine.wait_for_parent(child, 10);
    CHECK((waiting(machine.state(), 10) == Numbers{11, 12}));
    for (const om::Ticket child : {11, 12}) CHECK(machine.leave_parent(child));
    CHECK(waiting(machine.state(), 10).empty());
    const auto looks = om::storage::NameReads::count(*pool);
    if (looks) std::printf(" %llu looks into the pool\n", static_cast<unsigned long long>(looks));
    CHECK(looks == 0);
}

// 100000 entries with a target each, one after the other, beside one that keeps waiting.
void the_gone_leave_nothing() {
    Book book;
    const auto& children = book.state().children;
    book.wait_for_parent(2, 1);
    std::size_t early = 0;
    for (om::Ticket entry = 10; entry != 200010; entry += 2) {
        book.wait_for_parent(entry + 1, entry);
        CHECK(book.leave_parent(entry + 1));
        if (entry == 1000) early = children.bytes();
    }
    CHECK(early != 0 && children.bytes() == early);
    CHECK((waiting(book.state(), 1) == Numbers{2}));
}

// A number that waits is no order: no place is given out, nothing is counted, no price
// is worth a look, and withdrawing all orders does not end it. A saved state keeps it.
void no_order_yet() {
    Book book;
    const auto tail = book.state().tail;
    book.wait_for_parent(11, 10);
    CHECK(book.orders().empty() && book.cover().empty() && book.state().groups.empty());
    CHECK(book.state().tail == tail);
    CHECK(book.quiet(100, 100));
    CHECK(book.cancel_all().empty());
    const auto saved = book.state();
    CHECK(book.leave_parent(11));
    CHECK((waiting(saved, 10) == Numbers{11}));
    book.restore(saved);
    CHECK((waiting(book.state(), 10) == Numbers{11}));
}

struct Played {
    std::vector<int> arms;           // the targets by their number below, as they arm
    std::vector<std::size_t> orders; // in the machine at each calculation
    std::vector<std::uint64_t> quiet, hashes;
};

// Three units are asked for ten points away, and the targets 0, 1 and 2 of one unit each
// wait for them. Target 0 is sent again under its old handle. One more unit is asked for
// thirty points away, and target 3 waits for that one.
Played play(double side, bool short_way) {
    Host host;
    Played out;
    std::vector<no::RequestHandle> targets;
    auto& consumer = NativeExecutionConsumer::bound(host);
    consumer.set_quiet_point_match(short_way);
    const auto at = [side](double distance) { return 100 + side * distance; };
    const auto entry = [&](double units, double distance) {
        auto request = tx(side * units);
        request.trigger = no::Limit{at(distance)};
        return request;
    };
    const auto target = [&](double distance, const no::RequestHandle& parent) {
        auto request = reduce(1);
        request.trigger = no::Limit{at(distance)};
        request.owner = no::WaitForApplied{parent};
        return request;
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            const auto near_entry = put(h, entry(3, -10));
            for (const double distance : {10., 12., 14.}) targets.push_back(put(h, target(distance, near_entry)));
            no::ReplaceOptions same_handle;
            same_handle.keep_handle = true;
            const auto again = h.replace(targets[0], target(11, near_entry), same_handle);
            REQUIRE(again.status == no::ReplaceStatus::Replaced && again.successor == targets[0]);
            targets.push_back(put(h, target(16, put(h, entry(1, -30)))));
        }
        out.orders.push_back(consumer.order_state()->orders.size());
        out.quiet.push_back(consumer.quiet_points());
        out.hashes.push_back(h.native_continuation_hash());
    };
    run(host, spec("children"), {100, 101, 99, at(-10), 100});
    completed(host);
    CHECK(host.physical_position().signed_units == side * 3);
    for (const auto& event : events<no::ArmedEvent>(host))
        for (std::size_t i = 0; i < targets.size(); ++i)
            if (event.definition->handle == targets[i]) out.arms.push_back(int(i));
    return out;
}

void through_a_run(double side) {
    const auto quick = play(side, true), full = play(side, false);
    for (const auto* played : {&quick, &full}) {
        CHECK((played->arms == std::vector<int>{1, 2, 0}));
        // The two entries. Then the far one and the three targets.
        CHECK((played->orders == std::vector<std::size_t>{2, 2, 2, 4, 4}));
    }
    // 101 and 99 reach nothing: both bars take the short way, and the run is the same.
    REQUIRE(quick.quiet.size() == 5 && full.quiet.size() == 5);
    CHECK(quick.quiet[1] > quick.quiet[0] && quick.quiet[2] > quick.quiet[1]);
    CHECK(full.quiet[4] == 0);
    CHECK(quick.hashes == full.hashes);
}

// One fill answers its children in the order of their calls. The first and the third are
// armed. The second only closes what a sale has opened (or, mirrored, a purchase), so it
// ends between them, and its own child ends behind them all.
void one_fill(double side) {
    using Reason = no::CancelReason;
    using Told = std::pair<std::size_t, std::optional<Reason>>; // the child, and why it ended
    Host host;
    std::vector<no::RequestHandle> children;
    const auto at = [side](double distance) { return 100 + side * distance; };
    const auto wait = [&](Host& h, no::Request request, no::Trigger trigger, const no::RequestHandle& parent) {
        request.trigger = trigger;
        request.owner = no::WaitForApplied{parent};
        children.push_back(put(h, request));
    };
    host.beginning = [&](Host& h) {
        const auto entry = put(h, tx(side * 2));
        wait(h, reduce(1), no::Limit{at(10)}, entry);
        wait(h, tx(side), no::Trail{3, at(5)}, entry);
        wait(h, reduce(1), no::Limit{at(12)}, entry);
        wait(h, reduce(1), no::Limit{at(14)}, children[1]);
    };
    run(host, spec("one-fill"), {100, 100});
    completed(host);
    std::vector<Told> told;
    const auto tell = [&](const no::RequestHandle& handle, std::optional<Reason> ended) {
        for (std::size_t i = 0; i < children.size(); ++i)
            if (children[i] == handle) told.push_back({i, ended});
    };
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* armed = std::get_if<no::ArmedEvent>(&*row.command)) tell(armed->definition->handle, {});
        if (const auto* gone = std::get_if<no::CancelledEvent>(&*row.command)) tell(gone->handle(), gone->reason);
    }
    CHECK((told == std::vector<Told>{{0, std::nullopt}, {1, Reason::UnsupportedRelation},
                                     {2, std::nullopt}, {3, Reason::OwnerGone}}));
    CHECK(host.physical_position().signed_units == side * 2);
}

// Of two closes at one price the one with the earlier place trades. A child "gets its place
// at that opening, before the program hears of the fill" (docs/order-machine.md), also one
// that does not see the price of the fill. So it goes ahead of a brother called behind it,
// and of an order that the program sends once the fill is told.
void its_place(double side, bool brother) {
    Host host;
    no::RequestHandle child;
    const double price = 100 + side * 10;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        const auto entry = put(h, tx(side));
        auto close = reduce(1);
        close.trigger = no::Limit{price};
        auto waits = close;
        no::WaitForApplied parent{entry};
        parent.first_match = no::NativeArmFirstMatch::AfterArmPrint;
        waits.owner = parent;
        child = put(h, waits);
        if (brother) {
            waits.owner = no::WaitForApplied{entry};
            put(h, waits);
        } else {
            apply(h, entry);
            put(h, close);
        }
    };
    run(host, spec("its-place"), {100, 100, price});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].opened_units == side && fills[0].resolved_price == 100);
    CHECK(fills[1].handle() == child && fills[1].resolved_price == price);
    CHECK(host.physical_position().signed_units == 0);
}

no::Request child_at(double price, const no::RequestHandle& entry, no::NativeArmFirstMatch first) {
    auto request = reduce(1);
    request.trigger = no::Limit{price};
    request.owner = no::WaitForApplied{entry, no::NativeArmVisibility::Working, first};
    return request;
}

// One bar stands at 100. The next one goes 100, 99, 110, 105, or mirrored 100, 101, 90, 95.
void there_and_back(Host& host, double side) {
    REQUIRE(host.configure_native(spec("there-and-back")).status == NativeSetupStatus::Applied);
    const double near_end = 100 - side, far_end = 100 + side * 10;
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, std::max(near_end, far_end), std::min(near_end, far_end), 100 + side * 5, 1,
                         T + 60'000}};
    host.run(bars, 2);
    completed(host);
}

// The entry trades at 106 on that way, beyond the child's limit at 104. "With `AfterArmPrint`
// a child sees only the way behind the price at which its entry trades"
// (docs/pages/native-engine.md), so it leaves at the corner, 110. A trade that the notice of
// the entry's fill makes at once has a point of its own and changes nothing for the child.
void a_trade_in_between(double side) {
    Host host;
    no::RequestHandle entry, child;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        auto request = tx(side);
        request.trigger = no::Stop{100 + side * 6};
        entry = put(h, request);
        child = put(h, child_at(100 + side * 4, entry, no::NativeArmFirstMatch::AfterArmPrint));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == entry) apply(h, put(h, tx(side)));
    };
    there_and_back(host, side);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].resolved_price == 100 + side * 6);
    CHECK(fills[2].handle() == child && fills[2].resolved_price == 100 + side * 10);
}

// The child is sent at 103 on that way. Its limit at 108 is not reached when its entry trades
// at 106, and the notice of that fill moves it to 104 under its handle, with a replace or with
// reprice(). "Like every replace it is a call of its own" (native_host.hpp), and "an order at a
// price that is sent inside a stretch of the way, at a price already beyond its level, is not
// traded there; it is met on the rest of that stretch at exactly its level, or from the next
// corner on" (docs/pages/native-engine.md): at 110.
void moved_as_its_entry_trades(double side, bool price_alone) {
    Host host;
    no::RequestHandle first, entry, child;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        auto request = tx(side);
        request.trigger = no::Stop{100 + side * 3};
        first = put(h, request);
        request.trigger = no::Stop{100 + side * 6};
        entry = put(h, request);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == first)
            child = put(h, child_at(100 + side * 8, entry, no::NativeArmFirstMatch::AtArmPrint));
        if (fill.handle() != entry) return;
        const double price = 100 + side * 4;
        auto close = reduce(1);
        close.trigger = no::Limit{price};
        no::ReplaceOptions same_handle;
        same_handle.keep_handle = true;
        const auto moved = price_alone ? h.reprice(child, price) : h.replace(child, close, same_handle);
        REQUIRE(moved.status == no::ReplaceStatus::Replaced && moved.successor == child);
    };
    there_and_back(host, side);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[2].handle() == child && fills[2].resolved_price == 100 + side * 10);
}

// A stop trades at 103 on that way, and the notice of its fill trades the entry at once, at
// that price, beyond the limit at 102 of the entry's child. Both words of the first match
// "mean the same for an entry that `execute_current` trades" (docs/pages/native-engine.md):
// the default child leaves at 103, the other one at the corner, 110.
void traded_at_once_on_the_way(double side, no::NativeArmFirstMatch first, double distance) {
    Host host;
    no::RequestHandle before, entry, child;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        auto request = tx(side);
        request.trigger = no::Stop{100 + side * 3};
        before = put(h, request);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != before) return;
        entry = put(h, tx(side));
        child = put(h, child_at(100 + side * 2, entry, first));
        apply(h, entry);
    };
    there_and_back(host, side);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].handle() == entry && fills[1].resolved_price == 100 + side * 3);
    CHECK(fills[2].handle() == child && fills[2].resolved_price == 100 + side * distance);
}

// In a run on ticks a bar opens with a print at 100, and a second one follows. An entry at
// market trades at the first print, in its round or at once. Its child is sent in the hook of
// the bar, in the hook of the print or in the notice of another fill there: it "is an order
// from its entry's opening on, wherever it was sent" (docs/pages/native-engine.md).
// The default child can trade "at that very cursor if the print already satisfies its level",
// and it has met that print: "a later print that jumps over the limit fills it at the limit's
// own price" (the same page). With `AfterArmPrint` the second print is the first price that
// the child sees, also where 100 has reached its limit already. "A trail without a start
// begins at its entry's price": with a distance of 3 its stop is at 97.
// A child at market trades in the round in which its entry has had its turn. One whose entry
// traded at once waits for the next print. 1.16.0 did both.
// Behind the closing calculation of that bar the orders trade at 100 as well, and the
// second print opens the next bar. Where 100 is the bar's only print, "they look at the last
// print once more" there. A child at a price with `AfterArmPrint` "does not see it there
// either, and waits for the next print" (the same page). 1.16.0 sold it at 100.
enum class SentIn { TheBarsHook, ThePrintsHook, ANotice, TheCalculation, ANoticeBehindTheCalculation };

struct PrintHooks : Host {
    std::function<void(Host&)> opening, printed;
    void on_native_bar_open(const Bar&, const NativeDecisionContext& now) override {
        if (opening && now.coordinate.interval_index == 1) opening(*this);
    }
    void on_native_tick(const Bar&, const NativeTickContext& now) override {
        if (printed && now.sequence == 1) printed(*this);
    }
};

void at_the_first_print(double side, SentIn where, bool at_once, no::NativeArmFirstMatch first,
                        const no::Trigger& trigger, double second, double sold, bool only_print) {
    PrintHooks host;
    no::RequestHandle other, entry, child;
    const auto protect = [&](Host& h) {
        if (at_once) entry = put(h, tx(side));
        auto request = child_at(100, entry, first);
        request.trigger = trigger;
        child = put(h, request);
        if (at_once) apply(h, entry);
    };
    const bool closes = where == SentIn::TheCalculation || where == SentIn::ANoticeBehindTheCalculation;
    const bool behind_a_fill = where == SentIn::ANotice || where == SentIn::ANoticeBehindTheCalculation;
    const auto begin = [&](Host& h) {
        if (behind_a_fill) other = put(h, tx(side));
        if (!at_once) entry = put(h, tx(side));
        if (where == SentIn::TheBarsHook || where == SentIn::TheCalculation) protect(h);
    };
    if (closes) host.calculation = [&](Host& h) { if (h.calculations == 2) begin(h); };
    else host.opening = begin;
    if (where == SentIn::ThePrintsHook) host.printed = protect;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (behind_a_fill && fill.handle() == other) protect(h);
    };
    REQUIRE(host.configure_native(spec("at-the-first-print")).status == NativeSetupStatus::Applied);
    const Bar before{100, 100, 100, 100, 1, T};
    REQUIRE(host.stream_begin(&before, 1, "1", "1"));
    REQUIRE(host.stream_push_tick(TradeTick{T + 60'000, 1, 100, 1}));
    REQUIRE(host.stream_push_tick(TradeTick{closes || only_print ? T + 120'000 : T + 60'001, 2, second, 1}));
    REQUIRE(host.stream_end(false));
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const std::size_t entered = behind_a_fill ? 1 : 0;
    REQUIRE(fills.size() == entered + 2);
    CHECK(fills[entered].handle() == entry && fills[entered].resolved_price == 100);
    CHECK(fills[entered + 1].handle() == child && fills[entered + 1].resolved_price == sold);
}

void at_the_first_prints(double side) {
    using First = no::NativeArmFirstMatch;
    const auto at = [side](double distance) { return 100 + side * distance; };
    const struct {
        const char* name;
        SentIn where;
        bool at_once;
        First first;
        no::Trigger trigger;
        double second, sold;
        bool only_print = false; // of its bar
    } rows[] = {
        {"sent before the first print",
         SentIn::TheBarsHook, false, First::AtArmPrint, no::Limit{at(2)}, at(4), at(2)},
        {"sent before the first print, that print spent",
         SentIn::TheBarsHook, false, First::AfterArmPrint, no::Limit{at(2)}, at(4), at(4)},
        {"traded at once before the first print",
         SentIn::TheBarsHook, true, First::AtArmPrint, no::Limit{at(2)}, at(4), at(2)},
        {"traded at once before the first print, that print spent",
         SentIn::TheBarsHook, true, First::AfterArmPrint, no::Limit{at(2)}, at(4), at(4)},
        {"traded at once before the first print, reached there",
         SentIn::TheBarsHook, true, First::AtArmPrint, no::Limit{at(-2)}, at(4), at(0)},
        {"traded at once before the first print, reached there, that print spent",
         SentIn::TheBarsHook, true, First::AfterArmPrint, no::Limit{at(-2)}, at(4), at(4)},
        {"traded at once at the first print",
         SentIn::ThePrintsHook, true, First::AtArmPrint, no::Limit{at(2)}, at(4), at(2)},
        {"traded at once at the first print, that print spent",
         SentIn::ThePrintsHook, true, First::AfterArmPrint, no::Limit{at(2)}, at(4), at(4)},
        {"traded at once at the first print, reached there",
         SentIn::ThePrintsHook, true, First::AtArmPrint, no::Limit{at(-2)}, at(4), at(0)},
        {"traded at once at the first print, reached there, that print spent",
         SentIn::ThePrintsHook, true, First::AfterArmPrint, no::Limit{at(-2)}, at(4), at(4)},
        {"traded at once at the first print, a trail",
         SentIn::ThePrintsHook, true, First::AtArmPrint, no::Trail{3, std::nullopt}, at(-4), at(-4)},
        {"traded at once behind a fill",
         SentIn::ANotice, true, First::AtArmPrint, no::Limit{at(2)}, at(4), at(2)},
        {"traded at once behind a fill, that print spent",
         SentIn::ANotice, true, First::AfterArmPrint, no::Limit{at(2)}, at(4), at(4)},
        {"traded at once behind a fill, reached there",
         SentIn::ANotice, true, First::AtArmPrint, no::Limit{at(-2)}, at(4), at(0)},
        {"traded at once behind a fill, reached there, that print spent",
         SentIn::ANotice, true, First::AfterArmPrint, no::Limit{at(-2)}, at(4), at(4)},
        {"traded at once behind a fill, a trail",
         SentIn::ANotice, true, First::AtArmPrint, no::Trail{3, std::nullopt}, at(-4), at(-4)},
        {"traded at once behind a fill, at market",
         SentIn::ANotice, true, First::AtArmPrint, no::Market{}, at(4), at(4)},
        {"sent behind a fill for an entry still to trade there, at market",
         SentIn::ANotice, false, First::AtArmPrint, no::Market{}, at(4), at(0)},
        {"sent behind a fill for an entry still to trade there, reached there",
         SentIn::ANotice, false, First::AtArmPrint, no::Limit{at(-2)}, at(4), at(0)},
        {"sent behind a fill for an entry still to trade there, reached there, that print spent",
         SentIn::ANotice, false, First::AfterArmPrint, no::Limit{at(-2)}, at(4), at(4)},
        {"sent before the only print, reached there, that print spent",
         SentIn::TheBarsHook, false, First::AfterArmPrint, no::Limit{at(-2)}, at(4), at(4), true},
        {"traded at once at the only print, a stop reached there, that print spent",
         SentIn::ThePrintsHook, true, First::AfterArmPrint, no::Stop{at(2)}, at(-4), at(-4), true},
        {"traded at once in the calculation, reached there",
         SentIn::TheCalculation, true, First::AtArmPrint, no::Limit{at(-2)}, at(4), at(0)},
        {"traded at once in the calculation, reached there, the last print spent",
         SentIn::TheCalculation, true, First::AfterArmPrint, no::Limit{at(-2)}, at(4), at(4)},
        {"traded at once behind the calculation, reached there",
         SentIn::ANoticeBehindTheCalculation, true, First::AtArmPrint, no::Limit{at(-2)}, at(4), at(0)},
        {"sent behind the calculation for an entry still to trade there, reached there",
         SentIn::ANoticeBehindTheCalculation, false, First::AtArmPrint, no::Limit{at(-2)}, at(4), at(0)},
    };
    for (const auto& row : rows)
        test(row.name, [&] {
            at_the_first_print(side, row.where, row.at_once, row.first, row.trigger, row.second, row.sold,
                               row.only_print);
        });
}

// `cancel_all` "walks the live book once" (docs/pages/native-engine.md) and cancels each
// order that still stands. A child behind its parent ends with it. One ahead of it is
// cancelled itself: an order moved under its handle goes "to the back"
// (include/pineforge/native_order.hpp), and its children stay where they are.
// `cancel_where` takes the same way and counts only what it cancelled itself. 1.16.0 did
// all of this. No price is met, so a purchase stands for both sides.
enum class Entry { Stays, Moves, IsReplaced };
using Ends = std::vector<std::pair<std::string, no::CancelReason>>;

void cancel_everything(Entry then, bool chain, const Ends& ends, std::size_t all, std::size_t named) {
    for (const bool everything : {true, false}) {
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations > 1) return;
            const auto at = [](no::Request request, no::Trigger trigger) {
                request.trigger = trigger;
                request.comment = "all three";
                return request;
            };
            const auto entry = put(h, at(tx(1, "entry"), no::Limit{98}));
            auto first = at(reduce(1, "first"), no::Stop{96});
            first.owner = no::WaitForApplied{entry};
            const auto before = put(h, first);
            auto second = at(reduce(1, "second"), no::Limit{104});
            second.owner = no::WaitForApplied{chain ? before : entry};
            put(h, second);
            if (then != Entry::Stays) {
                no::ReplaceOptions options;
                options.keep_handle = then == Entry::Moves;
                const auto moved = h.replace(entry, at(tx(1, "entry"), no::Limit{97}), options);
                REQUIRE(moved.status == no::ReplaceStatus::Replaced);
            }
            CHECK((everything ? h.cancel_all() : h.cancel_where("all three")) == (everything ? all : named));
            CHECK(h.native_working_requests().empty());
        };
        run(host, spec("cancel-everything"), {100, 96});
        completed(host);
        Ends ended;
        for (const auto& gone : events<no::CancelledEvent>(host))
            ended.push_back({gone.request().label, gone.reason});
        CHECK(ended == ends);
        CHECK(events<no::ExecutionAppliedEvent>(host).empty());
    }
}

// The program may state the level of each child anew, before that child is armed. "A
// throwing hook latches `CallbackException`" (docs/pages/native-engine.md): here it throws
// at the second child, so the first is armed and the others are not.
struct Thrower : Host {
    mutable int asked = 0;
    std::optional<double> resolve_anchored_level(const NativeAnchoredLevelView&) const override {
        if (++asked == 2) throw std::runtime_error("no level today");
        return std::nullopt;
    }
};

void a_hook_that_throws() {
    Thrower host;
    std::vector<no::RequestHandle> children;
    host.beginning = [&](Host& h) {
        const auto entry = put(h, tx(3));
        for (const double distance : {10., 12., 14.}) {
            auto request = reduce(1);
            request.trigger = no::Limit{};
            request.anchor = no::FromOwnerFill{distance};
            request.owner = no::WaitForApplied{entry};
            children.push_back(put(h, request));
        }
    };
    run(host, spec("throwing-hook"), {100, 100});
    CHECK(host.asked == 2);
    const auto armed = events<no::ArmedEvent>(host);
    REQUIRE(armed.size() == 1);
    CHECK(armed[0].definition->handle == children[0]);
    const auto state = host.native_state();
    CHECK(state.kind == NativeLifecycleKind::Failed);
    CHECK(state.failure.code == NativeFailureCode::CallbackException);
    CHECK(state.failure.operation == NativeFailureOperation::Settlement);
    CHECK(host.last_error().find("no level today") != std::string::npos);
}
} // namespace

int main() {
    test("the order of the calls", order_of_the_calls);
    test("the first of three leaves", [] { one_leaves(11, {12, 13}); });
    test("the second of three leaves", [] { one_leaves(12, {11, 13}); });
    test("the third of three leaves", [] { one_leaves(13, {11, 12}); });
    test("nobody waits", nobody_waits);
    test("many brothers", many_brothers);
    test("no look into the pool", no_look_into_the_pool);
    test("the gone leave nothing", the_gone_leave_nothing);
    test("no order yet", no_order_yet);
    test("through a run, purchases", [] { through_a_run(1); });
    test("through a run, sales", [] { through_a_run(-1); });
    test("one fill, a purchase", [] { one_fill(1); });
    test("one fill, a sale", [] { one_fill(-1); });
    test("a place ahead of a brother, a purchase", [] { its_place(1, true); });
    test("a place ahead of a brother, a sale", [] { its_place(-1, true); });
    test("a place ahead of the program's next order, a purchase", [] { its_place(1, false); });
    test("a place ahead of the program's next order, a sale", [] { its_place(-1, false); });
    for (const double side : {1., -1.}) {
        using First = no::NativeArmFirstMatch;
        test("a trade in between", [side] { a_trade_in_between(side); });
        test("moved as its entry trades", [side] { moved_as_its_entry_trades(side, false); });
        test("another price as its entry trades", [side] { moved_as_its_entry_trades(side, true); });
        test("traded at once on the way", [side] {
            traded_at_once_on_the_way(side, First::AtArmPrint, 3);
        });
        test("traded at once on the way, that price spent", [side] {
            traded_at_once_on_the_way(side, First::AfterArmPrint, 10);
        });
        at_the_first_prints(side);
    }
    const auto user = no::CancelReason::User, gone = no::CancelReason::OwnerGone;
    test("cancel everything", [&] {
        cancel_everything(Entry::Stays, false, {{"entry", user}, {"first", gone}, {"second", gone}}, 3, 1);
    });
    test("cancel everything, the entry moved behind its children", [&] {
        cancel_everything(Entry::Moves, false, {{"first", user}, {"second", user}, {"entry", user}}, 3, 3);
    });
    test("cancel everything, the entry moved behind a child and that one's child", [&] {
        cancel_everything(Entry::Moves, true, {{"first", user}, {"second", gone}, {"entry", user}}, 3, 2);
    });
    test("cancel everything, the entry replaced", [&] {
        cancel_everything(Entry::IsReplaced, false, {{"first", gone}, {"second", gone}, {"entry", user}}, 1, 1);
    });
    test("a hook that throws", a_hook_that_throws);
    if (failures) std::printf("%d of %d checks failed\n", failures, checks);
    return failures ? 1 : 0;
}
