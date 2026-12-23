// SPDX-License-Identifier: Apache-2.0
// A trail on an order that names units waits for no lot: its best price runs from the
// first price after its call, whatever is held. Where its stop is met it closes at most
// what is held on the other side there; with nothing there, or with lots on its own side
// alone, it ends without effect. It never opens (docs/pages/native-engine.md, "Brackets
// and trailing").
//
// Every row runs as a long and as its mirror image about 100.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace r4_test;

// Distances from 100 in the direction of the position.
struct Way {
    double open, best, worst, close;
};
constexpr Way still{0, 0, 0, 0};
// The nearer extreme comes first: 0, -7, 8.5, 0.
constexpr Way swing{0, 8.5, -7, 0};

struct Book final : Host {
    explicit Book(double way) : way(way) {}

    const double way;

    double at(double offset) const { return 100 + way * offset; }
    double held() const { return way * physical_position().signed_units; }
};

// Units above zero close what the row holds, units below zero its other side.
no::Request trailing(const Book& book, double units, double distance,
                     std::optional<double> start = std::nullopt) {
    no::Trail trail{distance};
    if (start) trail.arm_price = book.at(*start);
    auto request = tx(-book.way * units, "trail");
    request.trigger = trail;
    return request;
}

Bar bar_of(const Book& book, const Way& way, std::int64_t time) {
    const double best = book.at(way.best), worst = book.at(way.worst);
    return {book.at(way.open), std::max(best, worst), std::min(best, worst), book.at(way.close), 1, time};
}

// One chart bar for each way. In smaller bars it is three, one for each stretch. In whole
// ticks every level, print and fill counts on a tick of 1.
void play(Book& book, const std::vector<Way>& ways, bool smaller = false, bool whole_ticks = false) {
    auto setup = spec("trail-units");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    if (whole_ticks) {
        setup.price_tick = 1;
        setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
        setup.grid_rounding = NativeGridRounding::Directional;
    }
    const std::int64_t length = smaller ? 180000 : 60000;
    IntrabarPath::lower_tf path;
    path.tf = "1";
    std::vector<Bar> bars;
    for (const auto& way : ways) {
        const auto time = T + static_cast<std::int64_t>(bars.size()) * length;
        bars.push_back(bar_of(book, way, time));
        const double halts[] = {way.open, way.worst, way.best, way.close};
        for (int i = 0; smaller && i < 3; ++i) {
            const double from = halts[i], to = halts[i + 1];
            path.bars.push_back(bar_of(book, {from, std::max(from, to), std::min(from, to), to},
                                       time + i * 60000));
        }
    }
    if (smaller) {
        setup.input_tf = setup.script_tf = "3";
        setup.intrabar.value = path;
    }
    REQUIRE(book.configure_native(setup).status == NativeSetupStatus::Applied);
    book.run(bars.data(), static_cast<int>(bars.size()));
    completed(book);
}

// The units that a fill closes and opens, and its price.
struct Traded {
    no::RequestHandle order;
    double closed, opened, offset;
};

std::vector<no::ExecutionAppliedEvent> check_fills(const Book& book, const std::vector<Traded>& expected) {
    auto fills = events<no::ExecutionAppliedEvent>(book);
    if (fills.size() != expected.size())
        std::printf("  %s: %zu fills, expected %zu\n", scenario, fills.size(), expected.size());
    REQUIRE(fills.size() == expected.size());
    for (std::size_t i = 0; i < fills.size(); ++i) {
        CHECK(fills[i].handle() == expected[i].order);
        near(fills[i].closed_units, expected[i].closed);
        near(fills[i].opened_units, book.way * expected[i].opened);
        near(fills[i].resolved_price, book.at(expected[i].offset));
    }
    return fills;
}

// The trail ends alone on this bar, without a trade. The first bar is 0.
void check_no_effect(const Book& book, const no::RequestHandle& trail, double held, int bar) {
    const auto none = events<no::NoEffectEvent>(book);
    REQUIRE(none.size() == 1);
    CHECK(none[0].handle() == trail && none[0].cursor.point.interval_index == bar);
    CHECK(events<no::CancelledEvent>(book).empty());
    for (const auto& fill : events<no::ExecutionAppliedEvent>(book)) CHECK(!(fill.handle() == trail));
    CHECK(book.held() == held);
}

// One is held when the order is sent. The first price after that call is 0. The
// path goes on to -7, up to 8.5 and back to 0.
no::ExecutionAppliedEvent with_one_held(Book& book, const no::Request& request, double offset,
                                        bool smaller = false) {
    no::RequestHandle entry, trail;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(book.way, "entry"));
        if (h.calculations == 2) trail = put(h, request);
    };
    play(book, {still, still, swing}, smaller);
    CHECK(book.held() == 0);
    return check_fills(book, {{entry, 0, 1, 0}, {trail, 1, 0, offset}}).back();
}

// With no start the trail counts from 0 and sells at 0 - 3 = -3. Started at 2 it
// waits for the rise to 8.5 and sells at 8.5 - 3 = 5.5. Version 1.16.0 sells at
// these prices too. The events keep the order as it was sent.
void closes_what_is_held(double way, bool smaller) {
    for (const bool started : {false, true}) {
        Book book(way);
        const auto request = trailing(book, 1, 3, started ? std::optional<double>{2} : std::nullopt);
        const auto fill = with_one_held(book, request, started ? 5.5 : -3, smaller);
        const auto* sent = std::get_if<no::Transact>(&fill.request().intent);
        CHECK(sent && sent->signed_units == -way);
        CHECK(fill.terminal && fill.terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
    }
}

// A run on prints. The body hands them over, one at a time.
void on_prints(Book& book, const std::function<void(const std::function<void(double)>&)>& body) {
    auto setup = spec("trail-units-ticks");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(book.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar warmup{100, 100, 100, 100, 1, T - 60000};
    REQUIRE(book.stream_begin(&warmup, 1, "1", "1"));
    std::uint64_t count = 0;
    body([&](double offset) {
        ++count;
        REQUIRE(book.stream_push_tick({T + static_cast<std::int64_t>(count), count, book.at(offset), 1}));
    });
    REQUIRE(book.stream_end(false));
    CHECK(book.last_error().empty());
}

// The same path as single prices. One that is at the level reaches it.
void closes_on_ticks(double way) {
    for (const bool started : {false, true}) {
        Book book(way);
        no::RequestHandle entry, trail;
        on_prints(book, [&](const auto& print) {
            print(0);
            entry = put(book, tx(way, "entry"));
            print(0);
            trail = put(book, trailing(book, 1, 3, started ? std::optional<double>{2} : std::nullopt));
            for (const double offset : {0.0, -3.0, -7.0, 8.5, 5.5, 0.0}) print(offset);
        });
        check_fills(book, {{entry, 0, 1, 0}, {trail, 1, 0, started ? 5.5 : -3}});
        CHECK(book.held() == 0);
    }
}

// Three are asked for and one is held: the trail closes that one, opens nothing
// and ends.
void larger_than_what_is_held(double way) {
    Book book(way);
    const auto fill = with_one_held(book, trailing(book, 3, 3), -3);
    near(fill.filled_working, 1);
    CHECK(fill.terminal && fill.terminal_reason == no::AppliedTerminalReason::TargetExhausted);
}

// A trail on a close that names no side trades as it did.
void closes_without_a_side(double way) {
    for (auto request : {reduce(1), flat()}) {
        request.trigger = no::Trail{3};
        Book book(way);
        with_one_held(book, request, -3);
    }
}

// Nothing is held when the trail is sent, and the entry is only sent a bar later. "It waits
// for no lot: its best price runs from the first price after its call, whatever is held"
// (docs/pages/native-engine.md). It sells three behind the best price of both bars, as
// version 1.16.0 does. Two are asked for and one is held: it closes that one and ends.
// expectation corrected: no effect and one held -> sold at -3, because the trail waits for no lot.
void nothing_held(double way, bool smaller) {
    struct Row {
        double best, bought;
    };
    for (const auto& row : {Row{0, 0}, Row{0.3, 0}, Row{8, 6}}) {
        for (const double units : {1.0, 2.0}) {
            Book book(way);
            no::RequestHandle entry, trail;
            book.calculation = [&](Host& h) {
                if (h.calculations == 1) trail = put(h, trailing(book, units, 3));
                if (h.calculations != 2) return;
                const auto state = h.trail_state(trail);
                REQUIRE(state && state->activated);
                near(state->best_price, book.at(row.best));
                near(state->current_level, book.at(row.best - 3));
                entry = put(h, tx(way, "entry"));
            };
            play(book, {still, {0, row.best, -0.2, row.bought}, {row.bought, row.bought, -4, -4}}, smaller);
            check_fills(book, {{entry, 0, 1, row.bought}, {trail, 1, 0, row.best - 3}});
            CHECK(events<no::NoEffectEvent>(book).empty() && book.held() == 0);
            CHECK(!book.native_working_request(trail));
        }
    }
}

// The same among prints: it has seen the one at 8 when the entry trades at 6.
void nothing_held_on_ticks(double way) {
    Book book(way);
    no::RequestHandle entry, trail;
    on_prints(book, [&](const auto& print) {
        print(0);
        trail = put(book, trailing(book, 1, 3));
        for (const double offset : {0.0, 8.0, 6.0}) print(offset);
        entry = put(book, tx(way, "entry"));
        for (const double offset : {6.0, 5.0}) print(offset);
    });
    check_fills(book, {{entry, 0, 1, 6}, {trail, 1, 0, 5}});
    CHECK(book.held() == 0);
}

// A limit takes everything at 10, and the notice of that fill finds nothing held. The trail
// "waits for no lot", so it has seen that print: 10 is its best price and 10 - 3 = 7 its
// stop. Moved with its state kept it goes on from there. It sells the lot of the next entry,
// bought at 8, at 7.
void told_with_nothing_held(double way) {
    for (const bool moved : {false, true}) {
        Book book(way);
        no::RequestHandle entry, target, trail, again;
        const auto check_told = [&] {
            const auto state = book.trail_state(trail);
            REQUIRE(state && state->activated);
            near(state->best_price, book.at(10));
            near(state->current_level, book.at(7));
        };
        book.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
            if (fill.handle() != target) return;
            CHECK(book.held() == 0);
            check_told();
            if (moved) {
                const auto result = h.replace(trail, trailing(book, 1, 3), no::ReplaceOptions{true});
                REQUIRE(result.successor);
                trail = *result.successor;
                check_told();
            }
            again = put(h, tx(way, "again"));
        };
        on_prints(book, [&](const auto& print) {
            print(0);
            entry = put(book, tx(way, "entry"));
            print(0);
            trail = put(book, trailing(book, 1, 3));
            print(4);
            auto close = flat("target");
            close.trigger = no::Limit{book.at(10)};
            target = put(book, close);
            for (const double offset : {10.0, 8.0, 7.0}) print(offset);
        });
        check_fills(book, {{entry, 0, 1, 0}, {target, 1, 0, 10}, {again, 0, 1, 8}, {trail, 1, 0, 7}});
        CHECK(book.held() == 0);
    }
}

// The first price it sees is 0.4, between two ticks, and nothing is held. "A trail's best price
// takes ... the next one on its favourable side with `Directional`" (docs/pages/native-engine.md):
// that is 1. A start at 0.6 stands on the same tick and is reached there too. The stop on
// 1 - 3 = -2 is met by the first price past -1 and trades on its tick. The entry trades at
// -0.9, on 0.
void best_between_two_ticks(double way) {
    for (const bool started : {false, true}) {
        Book book(way);
        no::RequestHandle entry, trail;
        book.calculation = [&](Host& h) {
            if (h.calculations == 1)
                trail = put(h, trailing(book, 1, 3, started ? std::optional<double>{0.6} : std::nullopt));
            if (h.calculations != 2) return;
            const auto state = h.trail_state(trail);
            REQUIRE(state && state->activated);
            near(state->best_price, book.at(1));
            near(state->current_level, book.at(-2));
            entry = put(h, tx(way, "entry"));
        };
        play(book, {still, {0.4, 0.4, -0.9, -0.9}, {-0.9, -0.9, -1.5, -1.5}}, false, true);
        check_fills(book, {{entry, 0, 1, 0}, {trail, 1, 0, -2}});
        CHECK(book.held() == 0);
    }
}

// Nothing is held where its stop is met, five behind 10 or behind 0. It ends there without
// effect, for "it never opens" (docs/pages/native-engine.md); version 1.16.0 opened with it.
// The entry sent behind that bar keeps its lot.
void nothing_held_at_its_stop(double way) {
    for (const auto& met : {Way{0, 10, 0, 5}, Way{0, 0, -6, -6}}) {
        for (const double units : {1.0, 2.0}) {
            Book book(way);
            no::RequestHandle trail;
            book.calculation = [&](Host& h) {
                if (h.calculations == 1) trail = put(h, trailing(book, units, 5));
                if (h.calculations != 2) return;
                CHECK(!h.native_working_request(trail));
                put(h, tx(way, "entry"));
            };
            play(book, {still, met, {met.close, 6, -6, -6}});
            check_no_effect(book, trail, 1, 1);
        }
    }
}

// With a distance of zero the stop rides the best price, while nothing is held too. The
// entry trades at 4. The first price below 6 ends the ride, on the way at 6.
void distance_of_zero(double way) {
    Book book(way);
    no::RequestHandle entry, trail;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) trail = put(h, trailing(book, 1, 0));
        if (h.calculations == 2) entry = put(h, tx(way, "entry"));
    };
    play(book, {still, {0, 4, 0, 4}, {4, 6, 0, 3}});
    check_fills(book, {{entry, 0, 1, 4}, {trail, 1, 0, 6}});
    CHECK(book.held() == 0);
}

// Sent from the notice of its entry, on the way down, it counts from the price at which
// the entry traded and sells at -2 - 1.5 = -3.5.
void sent_from_a_notice(double way) {
    Book book(way);
    no::RequestHandle entry, trail;
    book.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto request = tx(way, "entry");
        request.trigger = no::Limit{book.at(-2)};
        entry = put(h, request);
    };
    book.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == entry) trail = put(h, trailing(book, 1, 1.5));
    };
    play(book, {still, {0, 3, -4, 3}});
    check_fills(book, {{entry, 0, 1, -2}, {trail, 1, 0, -3.5}});
    CHECK(book.held() == 0);
}

// A stop for everything stands behind the trail while nothing is held. The trail takes
// nothing at that price: the stop has its turn there and ends without effect, and the
// trail sells the entry of a bar later.
void a_close_behind_it(double way) {
    Book book(way);
    no::RequestHandle entry, trail, stop;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            trail = put(h, trailing(book, 1, 3));
            auto close = flat("stop");
            close.trigger = no::Stop{book.at(-1)};
            stop = put(h, close);
        }
        if (h.calculations == 2) entry = put(h, tx(way, "entry"));
    };
    play(book, {still, still, swing});
    check_fills(book, {{entry, 0, 1, 0}, {trail, 1, 0, -3}});
    const auto none = events<no::NoEffectEvent>(book);
    REQUIRE(none.size() == 1);
    CHECK(none[0].handle() == stop && none[0].cursor.point.interval_index == 1);
    CHECK(book.held() == 0);
}

// An older limit takes everything at 5. No fill before its stop ends the trail: it goes on
// from its best price, which is 6, and sells the lot of the next entry at 6 - 3 = 3.
void stands_behind_a_limit(double way) {
    Book book(way);
    no::RequestHandle entry, target, trail, again;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(way, "entry"));
        if (h.calculations == 2) {
            auto close = flat("target");
            close.trigger = no::Limit{book.at(5)};
            target = put(h, close);
            trail = put(h, trailing(book, 1, 3));
        }
        if (h.calculations == 3) again = put(h, tx(way, "again"));
    };
    play(book, {still, still, {0, 6, -0.5, 4}, {4, 4.2, 1, 1}});
    check_fills(book, {{entry, 0, 1, 0}, {target, 1, 0, 5}, {again, 0, 1, 4}, {trail, 1, 0, 3}});
    CHECK(events<no::CancelledEvent>(book).empty() && events<no::NoEffectEvent>(book).empty());
    CHECK(book.held() == 0);
}

// The open at -5 meets an older stop at -1 and the trail's own at 0 - 3 = -3. The older one
// takes what is held, and the trail finds nothing there. It ends without effect, with no
// owner whose end it would name.
void meets_its_stop_behind_a_close(double way) {
    Book book(way);
    no::RequestHandle entry, stop, trail;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(way, "entry"));
        if (h.calculations != 2) return;
        auto close = flat("stop");
        close.trigger = no::Stop{book.at(-1)};
        stop = put(h, close);
        trail = put(h, trailing(book, 1, 3));
    };
    play(book, {still, still, still, {-5, -5, -5, -5}});
    check_fills(book, {{entry, 0, 1, 0}, {stop, 1, 0, -5}});
    check_no_effect(book, trail, 0, 3);
}

// The open reaches an older stop, which takes what is held. The trail counts from that
// open and sells the entry of a bar later at -3 - 3 = -6.
void behind_a_close(double way) {
    Book book(way);
    no::RequestHandle entry, stop, trail, again;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(way, "entry"));
        if (h.calculations == 2) {
            auto close = flat("stop");
            close.trigger = no::Stop{book.at(-1)};
            stop = put(h, close);
        }
        if (h.calculations == 3) trail = put(h, trailing(book, 1, 3));
        if (h.calculations == 4) again = put(h, tx(way, "again"));
    };
    play(book, {still, still, still, {-3, -3, -3, -3}, {-3, -3, -7, -7}});
    check_fills(book, {{entry, 0, 1, 0}, {stop, 1, 0, -3}, {again, 0, 1, -3}, {trail, 1, 0, -6}});
    CHECK(events<no::NoEffectEvent>(book).empty() && book.held() == 0);
}

// The entry stands behind the trail in one calculation. The trail starts at 2 and
// sells at 8.5 - 3 = 5.5.
void entry_behind_it(double way) {
    Book book(way);
    no::RequestHandle entry, trail;
    book.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        trail = put(h, trailing(book, 1, 3, 2));
        entry = put(h, tx(way, "entry"));
    };
    play(book, {still, swing});
    check_fills(book, {{entry, 0, 1, 0}, {trail, 1, 0, 5.5}});
    CHECK(events<no::NoEffectEvent>(book).empty() && book.held() == 0);
}

// The trail buys, and the entry behind it opens a long: that is nothing that the
// trail could close, and it adds nothing to it. It ends where its stop is met, at
// -7 + 3 = -4, and not before.
void entry_on_its_own_side(double way) {
    Book book(way);
    no::RequestHandle trail;
    book.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        trail = put(h, trailing(book, -1, 3));
        put(h, tx(way, "entry"));
    };
    play(book, {still, still, swing});
    check_no_effect(book, trail, 1, 2);
}

// The same with the long already held.
void its_own_side_held(double way) {
    Book book(way);
    no::RequestHandle trail;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(way, "entry"));
        if (h.calculations == 2) trail = put(h, trailing(book, -1, 3));
    };
    play(book, {still, still, still, swing});
    check_no_effect(book, trail, 1, 3);
}

// The same, and the position turns while the trail stands. At -7 + 3 = -4 it closes the
// short.
void position_turned_before_its_stop(double way) {
    Book book(way);
    no::RequestHandle entry, turn, trail;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(way, "entry"));
        if (h.calculations == 2) trail = put(h, trailing(book, -1, 3));
        if (h.calculations == 3) turn = put(h, tx(-2 * way, "turn"));
    };
    play(book, {still, still, still, swing});
    check_fills(book, {{entry, 0, 1, 0}, {turn, 1, -1, 0}, {trail, 1, 0, -4}});
    CHECK(events<no::NoEffectEvent>(book).empty() && book.held() == 0);
}

// The market order ahead of the trail sells two of one held and leaves a short.
// At its stop the trail, which sells too, finds nothing to close.
void position_turned_before_its_turn(double way) {
    Book book(way);
    no::RequestHandle trail;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(way, "entry"));
        if (h.calculations != 2) return;
        put(h, tx(-2 * way, "turn"));
        trail = put(h, trailing(book, 1, 3));
    };
    play(book, {still, still, still, swing});
    check_no_effect(book, trail, -1, 3);
}

// A child works from the fill of its entry on: started at 2, it sells at
// 8.5 - 3 = 5.5. A child on the entry's own side ends with that fill, like a
// child whose parent has opened nothing.
void child_of_an_entry(double way) {
    for (const double units : {1.0, -1.0}) {
        Book book(way);
        no::RequestHandle entry, trail;
        book.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            entry = put(h, tx(way, "entry"));
            auto request = trailing(book, units, 3, 2);
            request.owner = no::WaitForApplied{entry};
            trail = put(h, request);
        };
        play(book, {still, swing});
        const auto gone = events<no::CancelledEvent>(book);
        if (units > 0) {
            check_fills(book, {{entry, 0, 1, 0}, {trail, 1, 0, 5.5}});
            CHECK(gone.empty() && book.held() == 0);
            REQUIRE(book.rows().size() == 1);
            CHECK(book.rows()[0].close_cause == ex::CloseCause::Bracket);
            continue;
        }
        const auto fills = check_fills(book, {{entry, 0, 1, 0}});
        REQUIRE(gone.size() == 1);
        CHECK(gone[0].handle() == trail && gone[0].reason == no::CancelReason::UnsupportedRelation);
        CHECK(gone[0].cause && gone[0].cause->ordinal == fills[0].ordinal);
        CHECK(book.held() == 1);
    }
}

// Two are held. One trail sells one at 0 - 3 = -3, the other at 0 - 5 = -5.
void two_trails(double way) {
    Book book(way);
    no::RequestHandle entry, near_trail, far_trail;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(2 * way, "entry"));
        if (h.calculations != 2) return;
        near_trail = put(h, trailing(book, 1, 3));
        far_trail = put(h, trailing(book, 1, 5));
    };
    play(book, {still, still, swing});
    check_fills(book, {{entry, 0, 2, 0}, {near_trail, 1, 0, -3}, {far_trail, 1, 0, -5}});
    CHECK(book.held() == 0);
}

// One is held, and both trails of a group have their stop at 0 - 3 = -3. The older one closes
// it. "`GroupEffect::Reduce` takes the units of each fill off every one of them"
// (docs/pages/native-engine.md): the younger one has none left and ends with its group.
void two_of_one_group(double way) {
    Book book(way);
    no::RequestHandle entry, older, younger;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(way, "entry"));
        if (h.calculations != 2) return;
        auto request = trailing(book, 1, 3);
        request.group = no::Member{7, 1, no::GroupEffect::Reduce};
        older = put(h, request);
        request.group = no::Member{7, 2, no::GroupEffect::Reduce};
        younger = put(h, request);
    };
    play(book, {still, still, swing});
    const auto fills = check_fills(book, {{entry, 0, 1, 0}, {older, 1, 0, -3}});
    const auto gone = events<no::CancelledEvent>(book);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == younger && gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[1].ordinal);
    CHECK(events<no::NoEffectEvent>(book).empty() && book.held() == 0);
}

// The best price so far is 8. Sent again 6 behind, the trail that keeps it sells
// at 8 - 6 = 2. Else it counts from the next opening and sells at 6 - 6 = 0. The
// entry has opened its lot before all that, or only opens it now, at 6.
void replaced(double way) {
    for (const bool held : {true, false}) {
        for (const bool keeps : {true, false}) {
            Book book(way);
            no::RequestHandle entry, trail;
            book.calculation = [&](Host& h) {
                if (h.calculations == (held ? 1 : 3)) entry = put(h, tx(way, "entry"));
                if (h.calculations == 2) trail = put(h, trailing(book, 1, 9));
                if (h.calculations != 3) return;
                const auto result = h.replace(trail, trailing(book, 1, 6), no::ReplaceOptions{keeps});
                REQUIRE(result.successor);
                trail = *result.successor;
            };
            play(book, {still, still, {0, 8, 0, 8}, {6, 6, -1, -1}});
            check_fills(book, {{entry, 0, 1, held ? 0.0 : 6.0}, {trail, 1, 0, keeps ? 2.0 : 0.0}});
            CHECK(book.held() == 0);
        }
    }
}

// 1e12 units are 1e20 steps of 1e-8, more than the book can count, and 2^64 units
// are too many in every unit. Such a trail closes what is held, as any other close.
// expectation corrected: refused at the call -> one sold at -3, because a close is
// never refused for its size (docs/pages/native-engine.md, "What a host gets from a
// quantity").
void more_than_the_book_can_count(double way) {
    for (const double units : {1e12, 0x1p64}) {
        Book book(way);
        const auto fill = with_one_held(book, trailing(book, units, 3), -3);
        near(fill.filled_working, 1);
        CHECK(fill.terminal && fill.terminal_reason == no::AppliedTerminalReason::TargetExhausted);
    }
}
} // namespace

int main() {
    for (const double way : {1., -1.}) {
        const auto row = [&](const std::string& name, const std::function<void(double)>& body) {
            const std::string label = (way > 0 ? "long, " : "short, ") + name;
            test(label.c_str(), [&] { body(way); });
        };
        row("closes what is held", [](double w) { closes_what_is_held(w, false); });
        row("closes what is held, smaller bars", [](double w) { closes_what_is_held(w, true); });
        row("closes what is held, ticks", closes_on_ticks);
        row("larger than what is held", larger_than_what_is_held);
        row("closes that name no side", closes_without_a_side);
        row("nothing held", [](double w) { nothing_held(w, false); });
        row("nothing held, smaller bars", [](double w) { nothing_held(w, true); });
        row("nothing held, ticks", nothing_held_on_ticks);
        row("nothing held in a notice", told_with_nothing_held);
        row("its first price between two ticks", best_between_two_ticks);
        row("nothing held at its stop", nothing_held_at_its_stop);
        row("a distance of zero", distance_of_zero);
        row("sent from a notice", sent_from_a_notice);
        row("a close behind it", a_close_behind_it);
        row("an older limit takes everything", stands_behind_a_limit);
        row("an older stop takes everything where its own is met", meets_its_stop_behind_a_close);
        row("behind a close of everything", behind_a_close);
        row("an entry behind it", entry_behind_it);
        row("an entry on its own side", entry_on_its_own_side);
        row("its own side held", its_own_side_held);
        row("the position turned before its stop", position_turned_before_its_stop);
        row("the position turned before its turn", position_turned_before_its_turn);
        row("a child of an entry", child_of_an_entry);
        row("two trails", two_trails);
        row("two trails of one group", two_of_one_group);
        row("sent again", replaced);
        row("more than the book can count", more_than_the_book_can_count);
    }
    std::printf("native trail that names units: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
