// SPDX-License-Identifier: Apache-2.0
// A child waits for its parent's fill. A parent can also end without one, or
// trade without opening a lot for the child. Then the child ends too, and after
// it everything that waits for the child. These rows read the order of those
// ends from the events of whole runs, each with the cause, the time and the bar
// it names. It is the order of version 1.16.0: the children of the order that
// ended first come first, and children of one order come as they were sent.
// Every row but the largest runs as a long and as its mirror image.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {
using Effect = no::GroupEffect;
using Handle = no::RequestHandle;
using Story = std::vector<std::string>;

// Orders sent by a calculation trade at the next opening.
NativeRunSpec settings() {
    auto setup = spec("child-ends");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.quantity_grid = 1;
    return setup;
}

void play(Host& host, std::initializer_list<double> prices) {
    run(host, settings(), prices);
    completed(host);
}

no::Request priced(no::Request request, no::Trigger trigger) {
    request.trigger = trigger;
    return request;
}

no::Request member(no::Request request, std::int64_t cohort, Effect effect) {
    request.group = no::Member{7, cohort, effect};
    return request;
}

// The orders of a row. All prices mirror around 100.
struct Orders {
    double side;

    double at(double distance) const { return 100 + side * distance; }
    // Entries of one unit, at the market or at a limit that no bar reaches.
    no::Request entry(const char* label) const { return tx(side, label); }
    no::Request resting(const char* label) const { return priced(entry(label), no::Limit{at(-50)}); }
    // Closes of one unit at a limit that no bar reaches.
    no::Request close(const char* label) const { return priced(reduce(1, label), no::Limit{at(50)}); }
    no::Request child(const Handle& parent, const char* label) const {
        auto request = close(label);
        request.owner = no::WaitForApplied{parent};
        return request;
    }
};

// Move an order that keeps its handle.
void reprice(Host& h, const Handle& order, const no::Request& request) {
    no::ReplaceOptions options;
    options.keep_handle = true;
    const auto result = h.replace(order, request, options);
    REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor == order);
}

void cancel(Host& h, const Handle& order) {
    REQUIRE(h.cancel(order).status == no::CancelStatus::Cancelled);
}

void refused_child(Host& h, const no::Request& request) {
    const auto result = h.submit(request);
    CHECK(result.status == no::SubmitStatus::Rejected && !result.handle);
    CHECK(result.reason == no::RequestRejectReason::InvalidOwner);
}

const char* word(no::CancelReason reason) {
    switch (reason) {
    case no::CancelReason::User: return " User";
    case no::CancelReason::Group: return " Group";
    case no::CancelReason::OwnerGone: return " OwnerGone";
    case no::CancelReason::UnsupportedRelation: return " UnsupportedRelation";
    case no::CancelReason::Superseded: return " Superseded";
    }
    return " ?";
}

struct Moment {
    std::string line;
    std::int64_t time;
    int bar; // below zero where the event names none
};

Moment moment(const no::Request& request, const char* what, const no::MatchCursor& cursor) {
    return {request.label + what, cursor.point.effective_time_ms, cursor.point.interval_index};
}

// One line for each event that opens, moves or ends an order, with the line of
// its cause in brackets. An end that the program asked for names itself. Every
// other end names an earlier event of its run, with that event's time and bar.
Story story(const Host& host) {
    Story lines;
    std::map<std::uint64_t, Moment> past;
    const auto tell = [&](std::uint64_t ordinal, Moment now, const no::EventId* cause) {
        std::string line = now.line;
        if (cause) {
            const auto found = past.find(cause->ordinal);
            line += " [" + (found == past.end() ? std::string("?") : found->second.line) + "]";
        }
        lines.push_back(std::move(line));
        past.emplace(ordinal, std::move(now));
    };
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        const auto& event = *row.command;
        if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&event)) {
            tell(fill->ordinal, moment(fill->request(), " filled", fill->cursor), nullptr);
        } else if (const auto* none = std::get_if<no::NoEffectEvent>(&event)) {
            tell(none->ordinal, moment(none->request(), " NoEffect", none->cursor), nullptr);
        } else if (const auto* refused = std::get_if<no::MatchRejectedEvent>(&event)) {
            tell(refused->ordinal, moment(refused->request(), " refused", refused->cursor), nullptr);
        } else if (const auto* sized = std::get_if<no::TermsResolvedEvent>(&event)) {
            // Told only as the cause of an end.
            past.emplace(sized->ordinal, moment(sized->request(), " sized", sized->cursor));
        } else if (const auto* moved = std::get_if<no::ReplacedEvent>(&event)) {
            const char* what = moved->kept_handle() ? " moved" : " replaced";
            tell(moved->ordinal,
                 {moved->predecessor_request().label + what, moved->successor_birth().decision_time_lower_bound, -1},
                 nullptr);
        } else if (const auto* armed = std::get_if<no::ArmedEvent>(&event)) {
            const auto* opening = std::get_if<no::EnrollmentFromApplied>(&armed->enrollment);
            REQUIRE(opening);
            tell(armed->ordinal, moment(armed->definition->request, " armed", opening->cursor), &opening->cause);
        } else if (const auto* gone = std::get_if<no::CancelledEvent>(&event)) {
            REQUIRE(gone->cause);
            CHECK(gone->cause->run == gone->handle().run);
            const bool asked = gone->cause->ordinal == gone->ordinal;
            CHECK(asked == (gone->reason == no::CancelReason::User));
            if (!asked) {
                const auto found = past.find(gone->cause->ordinal);
                REQUIRE(found != past.end());
                CHECK(gone->decision_time_ms == found->second.time);
                CHECK(found->second.bar < 0 || gone->decision_bar_index == found->second.bar);
            }
            tell(gone->ordinal,
                 {gone->request().label + word(gone->reason), gone->decision_time_ms, gone->decision_bar_index},
                 asked ? nullptr : &*gone->cause);
        }
    }
    return lines;
}

void same(const Story& actual, const Story& expected) {
    CHECK(actual == expected);
    if (actual == expected) return;
    for (const auto& line : expected) std::printf("  expected %s\n", line.c_str());
    for (const auto& line : actual) std::printf("  actual   %s\n", line.c_str());
}

// Two children of the parent, a child of each, and one more level below the
// first. The first branch is sent before the second.
void plant(Host& h, const Orders& o, const Handle& parent) {
    const auto a = put(h, o.child(parent, "A"));
    const auto a1 = put(h, o.child(a, "A1"));
    put(h, o.child(a1, "A1a"));
    const auto b = put(h, o.child(parent, "B"));
    put(h, o.child(b, "B1"));
}

// All of it ends level by level, and on each level in the order of the calls.
Story tree_ends(std::string parent, const std::string& reason) {
    parent.resize(std::min(parent.size(), parent.find(" [")));
    const std::string a = "A " + reason, b = "B " + reason;
    return {a + " [" + parent + "]", b + " [" + parent + "]", "A1 OwnerGone [" + a + "]",
            "B1 OwnerGone [" + b + "]", "A1a OwnerGone [A1 OwnerGone]"};
}

// One way for a parent to end without a lot for its children: the order sent
// right before it, the parent, and what the program does in the same
// calculation and in the next one. The story goes as far as the parent's end.
struct Way {
    const char* name;
    bool held; // one unit is held when the parent is sent
    std::optional<no::Request> ahead;
    std::function<no::Request(Host&, const Handle& before)> parent;
    std::function<void(Host&, const Handle& parent)> at_once, next;
    Story story;
    const char* children = "OwnerGone";
};

std::vector<Way> ways(const Orders& o) {
    const auto just = [](no::Request request) {
        return [request](Host&, const Handle&) { return request; };
    };
    const auto money = [&o](double cash) {
        return no::Request{no::Sized{o.side > 0 ? no::Side::Long : no::Side::Short, no::CashValue{cash}}, "P", ""};
    };
    const no::Request turn{no::ReverseTo{o.side}, "P", ""};
    const auto trade = [](Host& h, const Handle& parent) { h.execute_current(command(parent)); };
    const auto close_all = [](Host& h, const Handle&) { put(h, flat("F")); };
    return {
        {"cancelled", false, {}, just(o.resting("P")), {}, cancel, {"P User"}},
        {"sent again", false, {}, just(o.resting("P")), {},
         [o](Host& h, const Handle& parent) {
             CHECK(h.replace(parent, o.resting("P")).status == no::ReplaceStatus::Replaced);
         },
         {"P replaced"}},
        // "a child waiting on it keeps waiting" (native_order.hpp, ReplaceOptions).
        {"moved, then cancelled", false, {}, just(o.resting("P")), {},
         [o](Host& h, const Handle& parent) {
             reprice(h, parent, o.resting("P"));
             CHECK(h.native_working_requests().size() == 6);
             cancel(h, parent);
         },
         {"P moved", "P User"}},
        {"nothing to reverse", false, {}, just(turn), {}, {}, {"P refused"}},
        {"nothing to reverse, at once", false, {}, just(turn), trade, {}, {"P refused"}},
        {"money for less than one unit", false, {}, just(money(50)), {}, {}, {"P refused"}},
        {"nothing to close", false, {}, just(flat("P")), {}, {}, {"P NoEffect"}},
        {"nothing to close, at once", false, {}, just(flat("P")), trade, {}, {"P NoEffect"}},
        {"cancelled by its group", false, member(o.entry("Q"), 1, Effect::Cancel),
         just(member(o.resting("P"), 2, Effect::Cancel)), {}, {}, {"Q filled", "P Group [Q filled]"}},
        {"lowered to nothing by its group", false, member(o.entry("Q"), 1, Effect::Reduce),
         just(member(o.resting("P"), 2, Effect::Reduce)), {}, {}, {"Q filled", "P Group [Q filled]"}},
        // Its money buys one unit, and the fill ahead of it has taken one.
        {"lowered to nothing at its turn", false, member(o.entry("Q"), 1, Effect::Reduce),
         just(member(money(100), 2, Effect::Reduce)), {}, {}, {"Q filled", "P Group [P sized]"}},
        {"its entry's lot is closed", false, o.entry("E"),
         [o](Host&, const Handle& entry) { return o.child(entry, "P"); }, {}, close_all,
         {"E filled", "P armed [E filled]", "F filled", "P OwnerGone [F filled]"}},
        {"the lot it names is closed", true, {},
         [o](Host& h, const Handle& entry) {
             auto request = o.close("P");
             request.owner = no::BindOpening{entry, h.cycle()};
             return request;
         },
         {}, close_all, {"E filled", "F filled", "P OwnerGone [F filled]"}},
        {"the position is closed", true, {}, just(o.close("P")), {}, close_all,
         {"E filled", "F filled", "P OwnerGone [F filled]"}},
        // "With nothing held at that turn it ends with NoEffectEvent"
        // (docs/pages/native-engine.md).
        // expectation corrected: P OwnerGone [C filled] -> P NoEffect, because its turn
        // comes behind that of C, which was sent before it.
        {"another close trades first", true, priced(reduce(1, "C"), no::Limit{o.at(2)}),
         just(priced(reduce(1, "P"), no::Limit{o.at(2)})), {}, {}, {"E filled", "C filled", "P NoEffect"}},
        {"it closes", true, {}, just(reduce(1, "P")), {}, {}, {"E filled", "P filled"}, "UnsupportedRelation"},
        {"it closes at once", true, {}, just(reduce(1, "P")), trade, {}, {"E filled", "P filled"},
         "UnsupportedRelation"},
    };
}

void parent_ends(const Way& way, const Orders& o) {
    Host host;
    Handle before, parent;
    const int sent = way.held ? 2 : 1;
    host.calculation = [&](Host& h) {
        if (way.held && h.calculations == 1) before = put(h, o.entry("E"));
        if (h.calculations == sent) {
            if (way.ahead) before = put(h, *way.ahead);
            parent = put(h, way.parent(h, before));
            plant(h, o, parent);
            if (way.at_once) way.at_once(h, parent);
        }
        if (h.calculations == sent + 1 && way.next) way.next(h, parent);
    };
    play(host, {100, 100, o.at(5), o.at(5)});
    auto expected = way.story;
    const auto tree = tree_ends(way.story.back(), way.children);
    expected.insert(expected.end(), tree.begin(), tree.end());
    same(story(host), expected);
}

// "A child counts from its own call ... and a replaced order from the replace"
// (docs/pages/native-engine.md). So A ends behind C, which was sent after the
// old A, and A1 ends with the order it waited for. B goes to the end as well,
// but it keeps its handle, so B1 waits on.
void children_sent_again(const Orders& o) {
    Host host;
    Handle p, a, b;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            p = put(h, o.resting("P"));
            a = put(h, o.child(p, "A"));
            put(h, o.child(a, "A1"));
            b = put(h, o.child(p, "B"));
            put(h, o.child(b, "B1"));
            const auto c = put(h, o.child(p, "C"));
            put(h, o.child(c, "C1"));
        }
        if (h.calculations != 2) return;
        CHECK(h.replace(a, o.child(p, "A")).status == no::ReplaceStatus::Replaced);
        reprice(h, b, o.child(p, "B"));
        cancel(h, p);
    };
    play(host, {100, 100, 100});
    same(story(host), {"A replaced", "A1 OwnerGone [A replaced]", "B moved", "P User", "C OwnerGone [P User]",
                       "A OwnerGone [P User]", "B OwnerGone [P User]", "C1 OwnerGone [C OwnerGone]",
                       "B1 OwnerGone [B OwnerGone]"});
    // All of it happens in one calculation. The end behind the replace says so too.
    const auto gone = events<no::CancelledEvent>(host);
    for (const auto& end : gone) CHECK(end.decision_bar_index == gone.back().decision_bar_index);
}

// A replace can send a child to another parent. It ends with that one.
void another_parent(const Orders& o, bool keep) {
    Host host;
    Handle p, q, a;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            p = put(h, o.resting("P"));
            q = put(h, o.resting("Q"));
            a = put(h, o.child(p, "A"));
            put(h, o.child(a, "A1"));
            put(h, o.child(p, "B"));
        }
        if (h.calculations != 2) return;
        if (keep) reprice(h, a, o.child(q, "A"));
        else CHECK(h.replace(a, o.child(q, "A")).status == no::ReplaceStatus::Replaced);
        cancel(h, p);
        cancel(h, q);
    };
    play(host, {100, 100, 100});
    if (keep)
        same(story(host), {"A moved", "P User", "B OwnerGone [P User]", "Q User", "A OwnerGone [Q User]",
                           "A1 OwnerGone [A OwnerGone]"});
    else
        same(story(host), {"A replaced", "A1 OwnerGone [A replaced]", "P User", "B OwnerGone [P User]", "Q User",
                           "A OwnerGone [Q User]"});
}

// One sale closes the lot of an open child, ends the other member of its group,
// and trades without a lot for its own child. The orders below them follow in
// the order in which those three ended. The program hears of the sale after all
// of it: "notification follows the Account record and group/owner/dependency
// drains" (docs/pages/native-engine.md).
void one_fill_ends_many(const Orders& o) {
    Host host;
    Story heard;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            const auto entry = put(h, o.entry("E"));
            const auto b = put(h, o.child(entry, "B"));
            const auto b1 = put(h, o.child(b, "B1"));
            put(h, o.child(b, "B2"));
            put(h, o.child(b1, "B1a"));
        }
        if (h.calculations != 2) return;
        const auto g = put(h, member(o.resting("G"), 1, Effect::Cancel));
        put(h, o.child(g, "G1"));
        put(h, o.child(g, "G2"));
        const auto f = put(h, member(flat("F"), 2, Effect::Cancel));
        const auto f1 = put(h, o.child(f, "F1"));
        put(h, o.child(f1, "F1a"));
        put(h, o.child(f1, "F1b"));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label == "F") heard = story(h);
    };
    play(host, {100, 100, 100});
    const Story expected{"E filled", "B armed [E filled]", "F filled", "G Group [F filled]",
                         "F1 UnsupportedRelation [F filled]", "B OwnerGone [F filled]", "G1 OwnerGone [G Group]",
                         "G2 OwnerGone [G Group]", "F1a OwnerGone [F1 UnsupportedRelation]",
                         "F1b OwnerGone [F1 UnsupportedRelation]", "B1 OwnerGone [B OwnerGone]",
                         "B2 OwnerGone [B OwnerGone]", "B1a OwnerGone [B1 OwnerGone]"};
    same(story(host), expected);
    same(heard, expected);
}

// One sale closes two lots. The closes that were sent for them end in the order
// of their calls, whichever of the two each one names.
void closes_of_two_lots(const Orders& o) {
    Host host;
    Handle first, second;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            first = put(h, o.entry("first"));
            second = put(h, o.entry("second"));
            put(h, o.entry("third"));
        }
        if (h.calculations != 2) return;
        const auto close = [&](const Handle& opening, const char* label) {
            auto request = o.close(label);
            request.owner = no::BindOpening{opening, h.cycle()};
            put(h, request);
        };
        close(second, "A");
        close(first, "B");
        close(second, "C");
        put(h, tx(-2 * o.side, "sale"));
    };
    play(host, {100, 100, 100});
    same(story(host), {"first filled", "second filled", "third filled", "sale filled", "A OwnerGone [sale filled]",
                       "B OwnerGone [sale filled]", "C OwnerGone [sale filled]"});
}

// "OwnerGone ... an owner without lots left" (include/pineforge/native_order.hpp).
// A close on a list stands while one of its lots is held. The youngest of the
// three leaves first, by an order of its own. A sale then closes the other two,
// and the close ends with them. A lot that is not on the list stays.
void close_of_a_list(const Orders& o) {
    Host host;
    std::vector<Handle> listed;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            for (const char* label : {"first", "second", "third"}) listed.push_back(put(h, o.entry(label)));
            put(h, o.entry("outside"));
        }
        if (h.calculations == 2) {
            auto list = o.close("list");
            list.owner = no::BindOpenings{listed, h.cycle(), {}};
            put(h, list);
            auto leave = flat("leave");
            leave.owner = no::BindOpening{listed.back(), h.cycle()};
            put(h, leave);
        }
        if (h.calculations == 3) put(h, tx(-2 * o.side, "sale"));
    };
    play(host, {100, 100, 100, 100});
    same(story(host), {"first filled", "second filled", "third filled", "outside filled", "leave filled",
                       "sale filled", "list OwnerGone [sale filled]"});
}

// One purchase opens a lot for the two closes that wait for it. A trail that
// names units on the purchase's own side finds nothing to close in that lot. It
// was sent between the two closes, so it ends between their openings.
void one_child_finds_no_lot(const Orders& o) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto p = put(h, tx(2 * o.side, "P"));
        put(h, o.child(p, "A"));
        auto trail = priced(o.entry("X"), no::Trail{5});
        trail.owner = no::WaitForApplied{p};
        const auto x = put(h, trail);
        put(h, o.child(x, "X1"));
        put(h, o.child(p, "B"));
    };
    play(host, {100, 100});
    same(story(host), {"P filled", "A armed [P filled]", "X UnsupportedRelation [P filled]", "B armed [P filled]",
                       "X1 OwnerGone [X UnsupportedRelation]"});
}

// Three entries stand in one group, and their children are sent in another
// order. The first entry trades, which ends the other two. Then its children
// open, and the children of the other two end with their own parents.
void entries_in_one_group(const Orders& o, Effect effect) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto p1 = put(h, member(o.entry("P1"), 1, effect));
        const auto p2 = put(h, member(o.resting("P2"), 2, effect));
        const auto p3 = put(h, member(o.resting("P3"), 3, effect));
        put(h, o.child(p3, "C"));
        const auto b = put(h, o.child(p2, "B"));
        put(h, o.child(p1, "A"));
        put(h, o.child(b, "B1"));
        put(h, o.child(p2, "BB"));
        put(h, o.child(p1, "AA"));
    };
    play(host, {100, 100});
    same(story(host), {"P1 filled", "P2 Group [P1 filled]", "P3 Group [P1 filled]", "A armed [P1 filled]",
                       "AA armed [P1 filled]", "B OwnerGone [P2 Group]", "BB OwnerGone [P2 Group]",
                       "C OwnerGone [P3 Group]", "B1 OwnerGone [B OwnerGone]"});
}

// "A child can name a group at submit, but it does not join while it waits for
// its owner" (docs/pages/native-engine.md). A fill in that group leaves both
// children, and they end with their parent. In version 1.16.0 the fill ended
// them.
void members_that_wait(const Orders& o, Effect effect) {
    Host host;
    Handle p;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            p = put(h, o.resting("P"));
            const auto a = put(h, member(o.child(p, "A"), 1, effect));
            put(h, member(o.child(p, "B"), 2, effect));
            put(h, o.child(a, "A1"));
            put(h, member(o.entry("Q"), 3, effect));
        }
        if (h.calculations == 2) cancel(h, p);
    };
    play(host, {100, 100, 100});
    same(story(host), {"Q filled", "P User", "A OwnerGone [P User]", "B OwnerGone [P User]",
                       "A1 OwnerGone [A OwnerGone]"});
}

// Once the parent has traded they are members. The first one that trades ends
// the other, and the orders below the two end after that.
void members_that_opened(const Orders& o, Effect effect) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto p = put(h, o.entry("P"));
        const auto a = put(h, member(priced(o.child(p, "A"), no::Limit{o.at(2)}), 1, effect));
        const auto b = put(h, member(priced(o.child(p, "B"), no::Stop{o.at(-2)}), 2, effect));
        put(h, o.child(a, "A1"));
        const auto b1 = put(h, o.child(b, "B1"));
        put(h, o.child(b1, "B1a"));
    };
    play(host, {100, 100, o.at(5)});
    same(story(host), {"P filled", "A armed [P filled]", "B armed [P filled]", "A filled", "B Group [A filled]",
                       "A1 UnsupportedRelation [A filled]", "B1 OwnerGone [B Group]", "B1a OwnerGone [B1 OwnerGone]"});
}

no::Request child_of(const Handle& parent, no::Request request) {
    request.owner = no::WaitForApplied{parent};
    return request;
}

// What a run tells when its calculations send what `sent` says.
void told(std::initializer_list<double> prices, const std::function<void(Host&)>& sent, const Story& expected) {
    Host host;
    host.calculation = sent;
    play(host, prices);
    same(story(host), expected);
}

// "Group comes first: the fill of another member ended it, also by taking its lots
// or its parent. OwnerGone is for what no group has ended"
// (include/pineforge/native_order.hpp). Version 1.16.0 gives the same words.
// L closes the lot of S here. S closes everything, so it has no units to lose, and
// the end of its lot is the end that L brings it. "Members of one cohort leave each
// other alone": with L in the cohort of S no group has ended S.
void lot_closed_by_a_member(const Orders& o, std::int64_t cohort) {
    told({100, 100, o.at(5)}, [&](Host& h) {
        if (h.calculations != 1) return;
        const auto entry = put(h, o.entry("E"));
        put(h, member(child_of(entry, priced(flat("S"), no::Stop{o.at(-4)})), 1, Effect::Cancel));
        put(h, member(child_of(entry, priced(flat("L"), no::Limit{o.at(4)})), cohort, Effect::Reduce));
    }, {"E filled", "S armed [E filled]", "L armed [E filled]", "L filled",
        cohort == 1 ? "S OwnerGone [L filled]" : "S Group [L filled]"});
}

// The same for a trail, and L is no child here.
void trail_of_a_closed_lot(const Orders& o) {
    told({100, 100, o.at(5)}, [&](Host& h) {
        if (h.calculations == 1) {
            const auto entry = put(h, o.entry("E"));
            put(h, member(child_of(entry, priced(flat("T"), no::Trail{20})), 1, Effect::Reduce));
        }
        if (h.calculations == 2) put(h, member(priced(flat("L"), no::Limit{o.at(4)}), 2, Effect::Reduce));
    }, {"E filled", "T armed [E filled]", "L filled", "T Group [L filled]"});
}

// The fill of Q ends P. C and G wait below P, and that fill ends members like them.
void parent_ended_by_a_member(const Orders& o) {
    told({100, 100}, [&](Host& h) {
        if (h.calculations != 1) return;
        const auto p = put(h, member(o.resting("P"), 1, Effect::Cancel));
        const auto c = put(h, member(o.child(p, "C"), 2, Effect::Cancel));
        put(h, member(o.child(c, "G"), 3, Effect::Cancel));
        put(h, member(o.entry("Q"), 4, Effect::Cancel));
    }, {"Q filled", "P Group [Q filled]", "C Group [Q filled]", "G Group [Q filled]"});
}

// The fill of Q takes one unit from each member and so ends P, which has one. It would
// leave A 1 - 1 = 0 units, and C closes everything. B would have 2 - 1 = 1 left, and
// what D and W close is known only when P trades. These three end with P.
void parent_lowered_to_nothing(const Orders& o) {
    told({100, 100}, [&](Host& h) {
        if (h.calculations != 1) return;
        const auto p = put(h, member(o.resting("P"), 1, Effect::Reduce));
        const auto child = [&](const no::Request& request, std::int64_t cohort) {
            put(h, member(child_of(p, priced(request, no::Limit{o.at(50)})), cohort, Effect::Reduce));
        };
        child(reduce(1, "A"), 2);
        child(reduce(2, "B"), 3);
        child(flat("C"), 4);
        child({no::Reduce{no::ScopeFraction{0.5}}, "D", ""}, 5);
        child({no::Reduce{no::OwnerOpenedUnits{}}, "W", ""}, 6);
        put(h, member(o.entry("Q"), 7, Effect::Reduce));
    }, {"Q filled", "P Group [Q filled]", "A Group [Q filled]", "B OwnerGone [P Group]", "C Group [Q filled]",
        "D OwnerGone [P Group]", "W OwnerGone [P Group]"});
}

// X trades and opens no lot for the three orders below it. Its fill ends members like
// Y, which has one unit. W has no units yet: a cancel ends it all the same, a cut
// doesn't. Z has no group.
void parent_is_the_member(const Orders& o, Effect effect) {
    told({100, 100, o.at(5)}, [&](Host& h) {
        if (h.calculations != 1) return;
        const auto entry = put(h, o.entry("E"));
        const auto x = put(h, member(child_of(entry, priced(flat("X"), no::Limit{o.at(4)})), 1, effect));
        put(h, member(o.child(x, "Y"), 2, effect));
        const no::Request opened{no::Reduce{no::OwnerOpenedUnits{}}, "W", ""};
        put(h, member(child_of(x, priced(opened, no::Limit{o.at(50)})), 3, effect));
        put(h, o.child(x, "Z"));
    }, {"E filled", "X armed [E filled]", "X filled", "Y Group [X filled]",
        effect == Effect::Cancel ? "W Group [X filled]" : "W UnsupportedRelation [X filled]",
        "Z UnsupportedRelation [X filled]"});
}

// The fill of O opens the position and ends C, a close at a price that was sent behind
// it. C meets its lots at its own turn, and it has had none.
void opening_ends_a_close(const Orders& o, Effect effect) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        put(h, member(o.entry("O"), 1, effect));
        put(h, member(o.close("C"), 2, effect));
    };
    play(host, {100, 100});
    same(story(host), {"O filled", "C Group [O filled]"});
    // expectation corrected: C bound once -> never, because "A close without an owner meets
    // its lots at its first turn" (docs/pages/native-engine.md), as in version 1.16.0.
    CHECK(events<no::CloseBoundEvent>(host).empty());
}

// R turns the position and ends C, a close at a price. A CloseBoundEvent says that a close has
// met its lots, and it does that at its own turn. Sent ahead of R, C has had one and was bound
// to the lot that R closes. Sent behind R it has had none, and no event binds it: behind a fill
// the members of its group come first, as in version 1.16.0.
void bound_only_at_its_turn(const Orders& o, Effect effect, bool ahead) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, o.entry("E"));
        if (h.calculations != 2) return;
        if (ahead) put(h, member(o.close("C"), 2, effect));
        put(h, member(tx(-2 * o.side, "R"), 1, effect));
        if (!ahead) put(h, member(o.close("C"), 2, effect));
    };
    play(host, {100, 100, 100});
    same(story(host), {"E filled", "R filled", "C Group [R filled]"});
    CHECK(host.physical_position().signed_units == -o.side);
    const auto bound = events<no::CloseBoundEvent>(host);
    REQUIRE(bound.size() == (ahead ? 1u : 0u));
    if (!ahead) return;
    CHECK(bound[0].definition->request.label == "C");
    CHECK(bound[0].ordinal < events<no::ExecutionAppliedEvent>(host).back().ordinal);
}

// L takes one of the two units of S, so S has one left and the group has not ended
// it. It ends because its lot is gone.
void units_left_without_a_lot(const Orders& o) {
    told({100, 100, 100, o.at(5)}, [&](Host& h) {
        if (h.calculations == 1) put(h, o.entry("E"));
        if (h.calculations != 2) return;
        put(h, member(priced(reduce(2, "S"), no::Stop{o.at(-4)}), 1, Effect::Reduce));
        put(h, member(priced(reduce(1, "L"), no::Limit{o.at(4)}), 2, Effect::Reduce));
    }, {"E filled", "L filled", "S OwnerGone [L filled]"});
}

// F takes everything at the opening at which S and T have their first turn. They have
// met no lot that F could take from them. "With nothing held at that turn it ends with
// NoEffectEvent" (docs/pages/native-engine.md). In version 1.16.0 the group ended both.
void first_turn_behind_a_member(const Orders& o) {
    told({100, 100, 100}, [&](Host& h) {
        if (h.calculations == 1) put(h, o.entry("E"));
        if (h.calculations != 2) return;
        put(h, member(flat("F"), 1, Effect::Reduce));
        put(h, member(priced(flat("S"), no::Stop{o.at(-4)}), 2, Effect::Reduce));
        put(h, member(priced(flat("T"), no::Trail{20}), 3, Effect::Reduce));
    }, {"E filled", "F filled", "S NoEffect", "T NoEffect"});
}

// S sells two units where one is held. A, B and C are for that unit alone and can get no
// other: A waits for a price far away, B is at market behind S, and C is a trail that has
// had no price yet. All three end with the fill of S, before their own turns and in the
// order of their calls. They name the lot, or they are children for the whole position,
// which opens at the price at which S trades.
void closes_behind_the_sale(const Orders& o, bool children) {
    Host host;
    Handle entry;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, o.entry("E"));
        if (h.calculations != (children ? 1 : 2)) return;
        const auto close = [&](no::Request request) {
            if (children)
                request.owner = no::WaitForApplied{entry, no::NativeArmVisibility::Working,
                                                   no::NativeArmFirstMatch::AtArmPrint, no::NativeArmScope::Book};
            else
                request.owner = no::BindOpening{entry, h.cycle()};
            put(h, request);
        };
        close(o.close("A"));
        put(h, tx(-2 * o.side, "S"));
        close(flat("B"));
        close(priced(flat("C"), no::Trail{5}));
    };
    play(host, {100, 100, 100, 100});
    Story expected{"E filled"};
    if (children) expected.insert(expected.end(), {"A armed [E filled]", "B armed [E filled]", "C armed [E filled]"});
    expected.insert(expected.end(), {"S filled", "A OwnerGone [S filled]", "B OwnerGone [S filled]",
                                     "C OwnerGone [S filled]"});
    same(story(host), expected);
    CHECK(host.physical_position().signed_units == -o.side);
}

// One child closes the lot that its entry opens, the other one the whole position.
void lot_and_position(Host& h, const Orders& o, const Handle& entry) {
    put(h, child_of(entry, priced({no::Reduce{no::OwnerOpenedUnits{}}, "lot", ""}, no::Stop{o.at(-5)})));
    auto all = child_of(entry, priced(flat("all"), no::Limit{o.at(3)}));
    std::get<no::WaitForApplied>(all.owner).scope = no::NativeArmScope::Book;
    put(h, all);
}

// "Once any other close has met its lots, it ends when their position goes flat or turns"
// (docs/pages/native-engine.md). One order turns the position, and the children of the old
// entry end with it. None goes over to the new position, not even the one that closes
// everything or a trail that has started. Version 1.16.0 does the same.
void old_children_at_a_turn(const Orders& o) {
    told({100, 100, 100}, [&](Host& h) {
        if (h.calculations == 1) {
            const auto entry = put(h, tx(2 * o.side, "E"));
            lot_and_position(h, o, entry);
            put(h, child_of(entry, priced(reduce(1, "trail"), no::Trail{2})));
        }
        if (h.calculations == 2) put(h, {no::ReverseTo{-o.side}, "turn", ""});
    }, {"E filled", "lot armed [E filled]", "all armed [E filled]", "trail armed [E filled]", "turn filled",
        "lot OwnerGone [turn filled]", "all OwnerGone [turn filled]", "trail OwnerGone [turn filled]"});
}

// An order that waits for another one to open "counts for nothing" until then
// (docs/order-machine.md). So the children of P stay while the position turns, and what P
// does at its own price decides about them. One unit closes a part of the new position and
// opens no lot. Three units turn it back and open one. Version 1.16.0 does the same.
void children_wait_through_a_turn(const Orders& o, bool back) {
    Story expected{"E filled", "turn filled", "P filled", "lot UnsupportedRelation [P filled]",
                   "all UnsupportedRelation [P filled]"};
    if (back)
        expected = {"E filled", "turn filled", "P filled", "lot armed [P filled]", "all armed [P filled]",
                    "lot filled", "all OwnerGone [lot filled]"};
    told({100, 100, 100, o.at(-4), o.at(-6)}, [&](Host& h) {
        if (h.calculations == 1) put(h, o.entry("E"));
        if (h.calculations != 2) return;
        lot_and_position(h, o, put(h, priced(tx((back ? 3 : 1) * o.side, "P"), no::Limit{o.at(-3)})));
        put(h, {no::ReverseTo{-2 * o.side}, "turn", ""});
    }, expected);
}

enum class Wide { Comment, CommentMoved, Label, Everything, EverythingMoved };

// "cancel_all returns how many requests left the book (one CancelledEvent each,
// dependants included); cancel_where cancels the live requests carrying that
// comment and returns how many of them it cancelled" (native_host.hpp). A child
// that ended with its parent is no longer there to be cancelled by its comment.
// A moved order stands behind its children, so cancel_all, which walks the orders
// as they stand, cancels the children before it, as version 1.16.0 does.
void wide_cancel(const Orders& o, Wide what) {
    const auto named = [](no::Request request) {
        request.comment = "named";
        return request;
    };
    Host host;
    Handle p, a;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            p = put(h, o.resting("P"));
            a = put(h, named(o.child(p, "A")));
            put(h, o.child(p, "B"));
            put(h, named(o.child(a, "A1")));
            const auto q = put(h, named(o.resting("Q")));
            put(h, o.child(q, "C"));
        }
        if (h.calculations != 2) return;
        if (what == Wide::Label) CHECK(h.cancel_where("A", NativeRequestField::Label) == 1);
        if (what == Wide::Comment) CHECK(h.cancel_where("named") == 2);
        if (what == Wide::CommentMoved) {
            reprice(h, a, named(o.child(p, "A")));
            CHECK(h.cancel_where("named") == 3);
        }
        if (what == Wide::EverythingMoved) reprice(h, p, o.resting("P"));
        if (what == Wide::Everything || what == Wide::EverythingMoved) {
            CHECK(h.cancel_all() == 6);
            CHECK(h.native_working_requests().empty());
        }
    };
    play(host, {100, 100, 100});
    const auto told = story(host);
    switch (what) {
    case Wide::Comment:
        return same(told, {"A User", "A1 OwnerGone [A User]", "Q User", "C OwnerGone [Q User]"});
    case Wide::CommentMoved:
        return same(told, {"A moved", "A1 User", "Q User", "C OwnerGone [Q User]", "A User"});
    case Wide::Label:
        return same(told, {"A User", "A1 OwnerGone [A User]"});
    case Wide::Everything:
        return same(told, {"P User", "A OwnerGone [P User]", "B OwnerGone [P User]", "A1 OwnerGone [A OwnerGone]",
                           "Q User", "C OwnerGone [Q User]"});
    case Wide::EverythingMoved:
        // expectation corrected: P first with its children gone -> each child for
        // itself, because cancel_all "walks the live book once" (docs/pages/native-engine.md)
        // and a move with keep_handle "takes its request to the back" (native_order.hpp).
        return same(told, {"P moved", "A User", "A1 OwnerGone [A User]", "B User", "Q User",
                           "C OwnerGone [Q User]", "P User"});
    }
}

// In the notice of the entry its children are open. The program cancels them
// one by one, and each takes along what waits for it, also a child that was
// sent in this notice. The entry has traded, so no new child can wait for it.
void notice_of_the_parent(const Orders& o) {
    Host host;
    Handle p, a, b;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        p = put(h, o.entry("P"));
        a = put(h, o.child(p, "A"));
        put(h, o.child(a, "A1"));
        b = put(h, o.child(p, "B"));
        put(h, o.child(b, "B1"));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        cancel(h, a);
        refused_child(h, o.child(p, "X"));
        put(h, o.child(b, "B2"));
        cancel(h, b);
    };
    play(host, {100, 100});
    same(story(host), {"P filled", "A armed [P filled]", "B armed [P filled]", "A User", "A1 OwnerGone [A User]",
                       "B User", "B1 OwnerGone [B User]", "B2 OwnerGone [B User]"});
    CHECK(host.physical_position().signed_units == o.side);
}

// In the notice of another order the parent still stands. It gets a new child,
// an old one is sent again, and then the program cancels it.
void notice_while_the_parent_stands(const Orders& o) {
    Host host;
    Handle p, a;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        p = put(h, o.resting("P"));
        a = put(h, o.child(p, "A"));
        put(h, o.child(a, "A1"));
        put(h, o.child(p, "B"));
        put(h, o.entry("Q"));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        put(h, o.child(p, "C"));
        CHECK(h.replace(a, o.child(p, "A")).status == no::ReplaceStatus::Replaced);
        cancel(h, p);
    };
    play(host, {100, 100});
    same(story(host), {"Q filled", "A replaced", "A1 OwnerGone [A replaced]", "P User", "B OwnerGone [P User]",
                       "C OwnerGone [P User]", "A OwnerGone [P User]"});
}

// The fill that the program hears of has ended the parent through its group.
// Nobody can wait for it or for its child any more, and neither can be cancelled.
void notice_after_the_parent(const Orders& o) {
    Host host;
    Handle p, a;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        p = put(h, member(o.resting("P"), 1, Effect::Cancel));
        a = put(h, o.child(p, "A"));
        put(h, member(o.entry("Q"), 2, Effect::Cancel));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        for (const auto& order : {p, a}) {
            refused_child(h, o.child(order, "X"));
            CHECK(h.cancel(order).status == no::CancelStatus::NotWorking);
        }
    };
    play(host, {100, 100});
    same(story(host), {"Q filled", "P Group [Q filled]", "A OwnerGone [P Group]"});
}

// The opening at 5 beyond the entry has reached both children. "The program
// hears of each fill in on_native_applied before the next order is taken ... So
// it can still cancel or move the orders that this price has reached"
// (docs/pages/native-engine.md). It cancels the second child, so one of the two
// units stays.
void notice_of_a_sibling(const Orders& o) {
    Host host;
    Handle b;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto p = put(h, tx(2 * o.side, "P"));
        const auto a = put(h, priced(o.child(p, "A"), no::Limit{o.at(2)}));
        put(h, o.child(a, "A1"));
        b = put(h, priced(o.child(p, "B"), no::Limit{o.at(3)}));
        put(h, o.child(b, "B1"));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label == "A") cancel(h, b);
    };
    play(host, {100, 100, o.at(5), o.at(5)});
    same(story(host), {"P filled", "A armed [P filled]", "B armed [P filled]", "A filled",
                       "A1 UnsupportedRelation [A filled]", "B User", "B1 OwnerGone [B User]"});
    CHECK(host.physical_position().signed_units == o.side);
}

// Two closes trade at one opening. The notice of the first finds the ends that
// its own fill brought, and nothing of the second.
void notices_in_turn(const Orders& o) {
    Host host;
    std::vector<std::size_t> heard;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(2 * o.side, "E"));
        if (h.calculations != 2) return;
        const auto first = put(h, reduce(1, "C1"));
        const auto a = put(h, o.child(first, "A"));
        put(h, o.child(a, "A1"));
        const auto second = put(h, reduce(1, "C2"));
        put(h, o.child(second, "B"));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) { heard.push_back(story(h).size()); };
    play(host, {100, 100, 100});
    same(story(host), {"E filled", "C1 filled", "A UnsupportedRelation [C1 filled]",
                       "A1 OwnerGone [A UnsupportedRelation]", "C2 filled", "B UnsupportedRelation [C2 filled]"});
    CHECK((heard == std::vector<std::size_t>{1, 4, 6}));
}

// A child can wait for any order that still stands, and for no other. An order
// that has traded or ended is gone, and so is a replaced one. A handle of
// another run names nothing here, even with the number of an order that stands.
void who_can_be_a_parent(const Orders& o) {
    Host host;
    Handle refused, idle, filled, grouped, armed;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            refused = put(h, {no::ReverseTo{o.side}, "refused", ""});
            idle = put(h, flat("idle"));
        }
        if (h.calculations == 2) {
            CHECK(events<no::MatchRejectedEvent>(h).size() == 1 && events<no::NoEffectEvent>(h).size() == 1);
            filled = put(h, member(o.entry("filled"), 1, Effect::Cancel));
            grouped = put(h, member(o.resting("grouped"), 2, Effect::Cancel));
            armed = put(h, o.child(filled, "armed"));
        }
        if (h.calculations != 3) return;
        CHECK(events<no::ExecutionAppliedEvent>(h).size() == 1 && events<no::CancelledEvent>(h).size() == 1);
        const auto standing = put(h, o.resting("standing"));
        const auto waiting = put(h, o.child(standing, "waiting"));
        const auto closing = put(h, o.close("closing"));
        const auto cancelled = put(h, o.resting("cancelled"));
        cancel(h, cancelled);
        const auto replaced = put(h, o.resting("replaced"));
        const auto successor = h.replace(replaced, o.resting("replaced")).successor;
        REQUIRE(successor);
        const auto moved = put(h, o.resting("moved"));
        reprice(h, moved, o.resting("moved"));
        // The move has taken the next number for its place in the queue.
        auto place = moved;
        ++place.incarnation;
        // A close at the market of a roster that holds no lot.
        no::Request empty{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "roster", ""};
        empty.owner = no::BindCohort{h.cohort_open()};
        const auto roster = put(h, empty);

        Handle last;
        for (const auto& parent : {standing, waiting, closing, *successor, moved, armed, roster})
            last = put(h, o.child(parent, "child"));
        // The number that the next child would take itself, and one far ahead.
        auto own = last, ahead = last;
        own.incarnation += 1;
        ahead.incarnation += 1000;
        auto other_run = standing, other_session = standing, zero = standing;
        ++other_run.run.run_number;
        other_session.run.session_key = "another-session";
        zero.incarnation = 0;
        for (const auto& parent : {refused, idle, filled, grouped, cancelled, replaced, place, own, ahead, other_run,
                                   other_session, zero, Handle{}})
            refused_child(h, o.child(parent, "child"));

        // An order that waits stays as it is when it is sent to itself, or to
        // an order that is gone.
        for (const bool keep : {false, true}) {
            for (const auto& parent : {waiting, cancelled}) {
                no::ReplaceOptions options;
                options.keep_handle = keep;
                const auto result = h.replace(waiting, o.child(parent, "waiting"), options);
                CHECK(result.status == no::ReplaceStatus::ReplaceRejected && !result.successor);
                CHECK(result.reason == no::RequestRejectReason::InvalidOwner);
            }
        }
        CHECK(h.native_working_request(waiting));
    };
    play(host, {100, 100, 100});
}

enum class Shape { Wide, Deep, Mixed };

// `count` children: of one parent, one below the other, or below orders taken at
// random. Some are then cancelled, sent again or moved, also to another parent,
// and at last every root is cancelled. The expected order comes from a plain
// list of who waits for whom: the children of an ended order by the place of
// their calls, then the children of the first of them, and so on. With `narrow`
// the run keeps one ended order in memory and the others in its file. The book
// keeps 4,096 orders in memory, and the newest beyond them in a file.
void forest(const Orders& o, Shape shape, int count = 300, bool narrow = false) {
    struct Node {
        Handle order;
        std::size_t parent;
        std::uint64_t place;
        bool stands;
    };
    // The order that ends and the one whose end it names, or 0 for the program.
    using Ends = std::vector<std::pair<std::uint64_t, std::uint64_t>>;
    constexpr auto none = std::numeric_limits<std::size_t>::max();
    const std::size_t roots = shape == Shape::Mixed ? 4 : 1;
    const int changes = shape == Shape::Deep ? 0 : 200;
    Host host;
    if (narrow) {
        CacheDefaults::NativeWindows windows;
        windows.match_cache_bytes = 1;
        CacheDefaults{}.apply_native(host, windows);
    }
    Ends expected;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        std::mt19937 random(20261222);
        const auto any = [&](std::size_t count) { return static_cast<std::size_t>(random() % count); };
        std::vector<Node> nodes;
        std::uint64_t place = 0;
        const auto end_children = [&](std::size_t top) {
            std::vector<std::size_t> ended{top};
            for (std::size_t i = 0; i < ended.size(); ++i) {
                const auto parent = ended[i];
                std::vector<std::size_t> children;
                for (std::size_t n = 0; n < nodes.size(); ++n)
                    if (nodes[n].stands && nodes[n].parent == parent) children.push_back(n);
                std::sort(children.begin(), children.end(),
                          [&](std::size_t x, std::size_t y) { return nodes[x].place < nodes[y].place; });
                for (const auto child : children) {
                    nodes[child].stands = false;
                    expected.emplace_back(nodes[child].order.incarnation, nodes[parent].order.incarnation);
                    ended.push_back(child);
                }
            }
        };
        const auto end = [&](std::size_t n) {
            cancel(h, nodes[n].order);
            nodes[n].stands = false;
            expected.emplace_back(nodes[n].order.incarnation, 0);
            end_children(n);
        };
        // Is `n` the order `top`, or does it wait below it?
        const auto below = [&](std::size_t n, std::size_t top) {
            while (n != none && n != top) n = nodes[n].parent;
            return n == top;
        };

        for (std::size_t i = 0; i < roots; ++i) nodes.push_back({put(h, o.resting("root")), none, ++place, true});
        for (int i = 0; i < count; ++i) {
            std::size_t parent = 0;
            if (shape == Shape::Deep) parent = nodes.size() - 1;
            if (shape == Shape::Mixed) parent = any(nodes.size());
            const auto order = put(h, o.child(nodes[parent].order, "child"));
            nodes.push_back({order, parent, ++place, true});
        }
        for (int i = 0; i < changes; ++i) {
            const auto n = roots + any(nodes.size() - roots), other = any(nodes.size());
            const auto what = any(4);
            if (!nodes[n].stands) continue;
            if (what == 0) {
                end(n);
                continue;
            }
            const auto parent = nodes[other].stands && !below(other, n) ? other : nodes[n].parent;
            const auto request = o.child(nodes[parent].order, "child");
            if (what == 1) {
                reprice(h, nodes[n].order, request);
            } else {
                const auto result = h.replace(nodes[n].order, request);
                REQUIRE(result.successor);
                end_children(n);
                nodes[n].order = *result.successor;
            }
            nodes[n].parent = parent;
            nodes[n].place = ++place;
        }
        CHECK(NativeExecutionConsumer::bound(h).request_core().book_spilled() == (count > 4096));
        for (std::size_t i = 0; i < roots; ++i) end(i);
        CHECK(h.native_working_requests().empty());
    };
    play(host, {100});
    if (narrow) CHECK(NativeExecutionConsumer::bound(host).request_core().native_window_stats().seeds.rows == 1);

    Ends actual;
    std::map<std::uint64_t, std::uint64_t> ended; // the event, and the order it ended
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* moved = std::get_if<no::ReplacedEvent>(&*row.command)) {
            if (!moved->kept_handle()) ended[moved->ordinal] = moved->predecessor().incarnation;
        } else if (const auto* gone = std::get_if<no::CancelledEvent>(&*row.command)) {
            const auto cause = gone->cause ? ended.find(gone->cause->ordinal) : ended.end();
            actual.emplace_back(gone->handle().incarnation, cause == ended.end() ? 0 : cause->second);
            ended[gone->ordinal] = gone->handle().incarnation;
        }
    }
    CHECK(actual == expected);
    if (actual == expected) return;
    std::size_t i = 0;
    while (i < actual.size() && i < expected.size() && actual[i] == expected[i]) ++i;
    std::printf("  %zu ends, expected %zu; the first difference is number %zu\n", actual.size(), expected.size(), i);
    for (const auto* list : {&expected, &actual})
        if (i < list->size())
            std::printf("  %s %llu after %llu\n", list == &expected ? "expected" : "actual  ",
                        static_cast<unsigned long long>((*list)[i].first),
                        static_cast<unsigned long long>((*list)[i].second));
}
} // namespace

int main() {
    for (const double side : {1.0, -1.0}) {
        const Orders o{side};
        const std::string way = side > 0 ? ", long" : ", short";
        const auto row = [&](const std::string& what, const auto& body) { test((what + way).c_str(), body); };
        for (const auto& end : ways(o))
            row(std::string("a parent, ") + end.name, [&] { parent_ends(end, o); });
        row("children sent again", [&] { children_sent_again(o); });
        row("a new parent after a move", [&] { another_parent(o, true); });
        row("a new parent after a replace", [&] { another_parent(o, false); });
        row("one fill ends many", [&] { one_fill_ends_many(o); });
        row("the closes of two lots", [&] { closes_of_two_lots(o); });
        row("a close of a list", [&] { close_of_a_list(o); });
        row("one child finds no lot", [&] { one_child_finds_no_lot(o); });
        for (const auto effect : {Effect::Cancel, Effect::Reduce}) {
            const std::string group = effect == Effect::Cancel ? ", cancel group" : ", lowering group";
            row("entries in one group" + group, [&] { entries_in_one_group(o, effect); });
            row("members that wait" + group, [&] { members_that_wait(o, effect); });
            row("members that opened" + group, [&] { members_that_opened(o, effect); });
            row("the parent is the member" + group, [&] { parent_is_the_member(o, effect); });
            row("an opening ends a close" + group, [&] { opening_ends_a_close(o, effect); });
            row("no CloseBoundEvent for a close that a turn ends before its own turn" + group,
                [&] { bound_only_at_its_turn(o, effect, false); });
            row("a CloseBoundEvent for a close that has had its turn" + group,
                [&] { bound_only_at_its_turn(o, effect, true); });
        }
        row("a lot closed by a member", [&] { lot_closed_by_a_member(o, 2); });
        row("a lot closed by the same cohort", [&] { lot_closed_by_a_member(o, 1); });
        row("the trail of a closed lot", [&] { trail_of_a_closed_lot(o); });
        row("a parent ended by a member", [&] { parent_ended_by_a_member(o); });
        row("a parent lowered to nothing", [&] { parent_lowered_to_nothing(o); });
        row("units left without a lot", [&] { units_left_without_a_lot(o); });
        row("a first turn behind a member", [&] { first_turn_behind_a_member(o); });
        row("closes of a lot behind its sale", [&] { closes_behind_the_sale(o, false); });
        row("children of a position behind its sale", [&] { closes_behind_the_sale(o, true); });
        row("children of the old entry at a turn", [&] { old_children_at_a_turn(o); });
        row("children wait through a turn, their entry closes a part", [&] { children_wait_through_a_turn(o, false); });
        row("children wait through a turn, their entry turns back", [&] { children_wait_through_a_turn(o, true); });
        row("cancel by comment", [&] { wide_cancel(o, Wide::Comment); });
        row("cancel by comment after a move", [&] { wide_cancel(o, Wide::CommentMoved); });
        row("cancel by label", [&] { wide_cancel(o, Wide::Label); });
        row("cancel everything", [&] { wide_cancel(o, Wide::Everything); });
        row("cancel everything after a move", [&] { wide_cancel(o, Wide::EverythingMoved); });
        row("the notice of the parent", [&] { notice_of_the_parent(o); });
        row("a notice while the parent stands", [&] { notice_while_the_parent_stands(o); });
        row("a notice after the parent has ended", [&] { notice_after_the_parent(o); });
        row("the notice of a sibling", [&] { notice_of_a_sibling(o); });
        row("two notices at one opening", [&] { notices_in_turn(o); });
        row("who can be a parent", [&] { who_can_be_a_parent(o); });
        row("many children of one parent", [&] { forest(o, Shape::Wide); });
        row("one below the other", [&] { forest(o, Shape::Deep); });
        row("a forest", [&] { forest(o, Shape::Mixed); });
        row("a forest in one row of memory", [&] { forest(o, Shape::Mixed, 300, true); });
        if (side > 0) row("more children than the book keeps in memory", [&] { forest(o, Shape::Wide, 5000); });
    }
    std::printf("native child ends: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
