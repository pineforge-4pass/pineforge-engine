// SPDX-License-Identifier: Apache-2.0
// The rows of an accepted or replaced order, of a close's binding, of a child's arming and of a fill
// that ends its order are only noted until somebody reads them. Whenever a program looks, and however
// it asks, it finds the same events as in a run that writes each of them at once, and the run goes on
// as if nobody had looked.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"
#include "native_order_full_fold.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {

// Each event's number and a digest of all that it says.
using Rows = std::vector<std::pair<std::uint64_t, std::uint64_t>>;
using Look = std::function<Rows(const Host&)>;

Rows all_rows(const Host& h) {
    Rows rows;
    for (const auto& row : h.native_events(0))
        if (row.command) rows.emplace_back(row.ordinal, full_fold::value(*row.command));
    return rows;
}

// One event after the other by its number, those that the run still has.
template <class Number>
Rows by_number(const Host& h, Number first, Number last) {
    const auto& core = NativeExecutionConsumer::bound(h).request_core();
    Rows rows;
    for (; first != last; ++first)
        if (const auto* event = core.event_at({core.identity(), first->first}))
            rows.emplace_back(first->first, full_fold::value(*event));
    return rows;
}

// Where a program is called, and can look.
enum class When { Calculation, Fill, SmallerBar };
struct Orders {
    no::RequestHandle stop, target, other;
    std::vector<no::RequestHandle> many;
    int bar = 0; // in which `other` was sent last
};
using Program = std::function<void(Host&, Orders&, When)>;

struct Player : Host {
    std::function<void(Host&)> smaller_bar;
    void on_native_sub_bar(const Bar&, const NativeDecisionContext&) override {
        enter();
        if (smaller_bar) smaller_bar(*this);
        --depth;
    }
};

struct Played {
    Rows read;                          // by the one look
    std::vector<std::uint64_t> digests; // behind each calculation, and of the run
    int calls = 0;
};

// Plays the program, which looks at its call number `at`, or when the run is over. `heard`: it has a
// hook for its fills.
Played play(const Program& program, const NativeRunSpec& setup, const std::vector<Bar>& bars, int at,
            const Look& look, bool heard = true) {
    Player host;
    NativeExecutionConsumer::bound(host).declare_hook(NativeExecutionConsumer::HostHook::Applied, heard);
    Orders orders;
    Played out;
    const auto call = [&](Host& h, When when) {
        program(h, orders, when);
        if (out.calls++ == at) out.read = look(h);
        if (when == When::Calculation) out.digests.push_back(h.native_continuation_hash());
    };
    host.calculation = [&](Host& h) { call(h, When::Calculation); };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) { call(h, When::Fill); };
    host.smaller_bar = [&](Host& h) { call(h, When::SmallerBar); };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
    out.digests.push_back(host.broker_state_hash());
    if (at < 0) out.read = look(host);
    return out;
}

NativeRunSpec window() {
    auto setup = spec("noted-rows");
    setup.event_retention = NativeEventRetention::Window;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

// Bars that open and close at 100, each with its own low.
std::vector<Bar> lows(std::initializer_list<double> prices) {
    std::vector<Bar> bars;
    for (const double low : prices) bars.push_back({100, 101, low, 100, 1, T + int64_t(bars.size()) * 60000});
    return bars;
}

// A run that keeps all its events writes each at once.
void reads_the_same(const Program& program, const std::vector<Bar>& bars,
                    const NativeRunSpec& setup = window(), bool heard = true) {
    auto keeps = setup;
    keeps.event_retention = NativeEventRetention::Full;
    const auto whole = play(program, keeps, bars, -1, all_rows, heard).read;
    const auto unread = play(program, setup, bars, -1, all_rows, heard);
    const auto among_them = [&](const Rows& read) {
        return std::includes(whole.begin(), whole.end(), read.begin(), read.end());
    };
    // Read when the run is over: what its last bar has left.
    CHECK(among_them(unread.read));
    int looks = 0;
    for (int at = 0; at < unread.calls; ++at) {
        const auto seen = play(program, setup, bars, at, all_rows, heard);
        CHECK(seen.digests == unread.digests);
        if (seen.read.empty()) continue;
        ++looks;
        const auto from = std::find(whole.begin(), whole.end(), seen.read.front());
        CHECK(std::size_t(whole.end() - from) >= seen.read.size()
              && std::equal(seen.read.begin(), seen.read.end(), from));
        const auto oldest_first = play(program, setup, bars, at, [&](const Host& h) {
            return by_number(h, whole.begin(), whole.end());
        }, heard);
        CHECK(oldest_first.read == seen.read);
        CHECK(oldest_first.digests == unread.digests);
        auto newest_first = play(program, setup, bars, at, [&](const Host& h) {
            return by_number(h, whole.rbegin(), whole.rend());
        }, heard);
        std::reverse(newest_first.read.begin(), newest_first.read.end());
        CHECK(newest_first.read == seen.read);
        CHECK(newest_first.digests == unread.digests);
        // A reader that comes in here and stays takes what is new at each call.
        Rows taken;
        std::uint64_t newest = 0;
        int call = 0;
        const auto stays = play([&](Host& h, Orders& o, When when) {
            program(h, o, when);
            if (call++ < at) return;
            for (const auto& row : h.native_events(newest)) {
                if (row.command) taken.emplace_back(row.ordinal, full_fold::value(*row.command));
                newest = row.ordinal;
            }
        }, setup, bars, -1, all_rows, heard);
        CHECK(taken.size() >= seen.read.size() && among_them(taken));
        CHECK(stays.digests == unread.digests);
    }
    CHECK(looks >= int(bars.size()));
}

no::Request at(no::Request request, no::Trigger trigger) {
    request.trigger = trigger;
    return request;
}
no::Request stop(double price) { return at(flat("stop"), no::Stop{price}); }
no::Request target(double price) { return at(flat("target"), no::Limit{price}); }
no::Request entry(double price) { return at(tx(1, "entry"), no::Limit{price}); }

// Answers the number of the event.
std::uint64_t send_anew(Host& h, no::RequestHandle& order, const no::Request& request,
                        no::ReplaceOptions options = {}) {
    const auto sent = h.replace(order, request, options);
    REQUIRE(sent.status == no::ReplaceStatus::Replaced && sent.successor);
    order = *sent.successor;
    return sent.event_ordinal;
}

// A position from bar 2 on. Its stop and its target are there from that bar's calculation on.
bool protects(Host& h, Orders& o, When when) {
    if (when != When::Calculation) return false;
    if (h.calculations == 1) put(h, tx(20));
    if (h.calculations == 2) {
        o.stop = put(h, stop(70));
        o.target = put(h, target(130));
    }
    return h.calculations > 2;
}

void two_closes_at_each_bar() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (!protects(h, o, when)) return;
        send_anew(h, o.stop, stop(70 + h.calculations));
        send_anew(h, o.target, target(130 - h.calculations));
    }, lows({99, 99, 99, 99, 99, 99}));
}

// The stop keeps its number, the target its lots: its next opening writes no event.
void under_the_same_number() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (!protects(h, o, when)) return;
        no::ReplaceOptions number, lots;
        number.keep_handle = h.calculations % 3 != 0;
        lots.keep_binding = h.calculations % 2 == 0;
        send_anew(h, o.stop, stop(70 + h.calculations), number);
        send_anew(h, o.target, target(130 - h.calculations), lots);
    }, lows({99, 99, 99, 99, 99, 99}));
}

void several_prices_in_one_bar() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (!protects(h, o, when)) return;
        no::ReplaceOptions number;
        number.keep_handle = h.calculations % 2 == 0;
        send_anew(h, o.stop, stop(70 + h.calculations));
        send_anew(h, o.target, target(130 - h.calculations));
        send_anew(h, o.stop, stop(71 + h.calculations), number);
        send_anew(h, o.stop, stop(72 + h.calculations));
    }, lows({99, 99, 99, 99, 99}));
}

// A call that keeps what the trigger has seen takes the long way.
void behind_a_call_that_keeps_more() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (!protects(h, o, when)) return;
        for (int i = 0; i < 3; ++i) {
            no::ReplaceOptions options;
            options.retain_trigger_state = i == 1;
            send_anew(h, o.stop, stop(70 + h.calculations + i), options);
        }
    }, lows({99, 99, 99, 99, 99}));
}

// The units, the words and the kind of price are new as well, or the level that a child will
// get from its parent's fill. The parent never trades.
void more_than_the_price() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (when != When::Calculation) return;
        const int i = h.calculations;
        if (i == 1) o.stop = put(h, entry(40));
        const auto other = at(tx(1 + i % 3, i % 2 ? "odd" : "even"),
                              i % 4 ? no::Trigger{no::Limit{50. + i}} : no::Trigger{no::Stop{150. + i}});
        auto child = at(no::Request{no::Reduce{no::OwnerOpenedUnits{}}, "child", ""}, no::Limit{});
        child.owner = no::WaitForApplied{o.stop};
        child.anchor = no::FromOwnerFill{double(i)};
        if (i == 1) {
            o.other = put(h, other);
            o.target = put(h, child);
        } else {
            send_anew(h, o.other, other);
            send_anew(h, o.target, child);
        }
    }, lows({99, 99, 99, 99, 99, 99}));
}

// Other rows stand between them, and the stop ends behind its new price.
void cancelled_behind_its_price() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (!protects(h, o, when)) return;
        if (h.calculations < 5) send_anew(h, o.stop, stop(70 + h.calculations));
        if (h.calculations > 3) REQUIRE(h.cancel(o.other).status == no::CancelStatus::Cancelled);
        o.other = put(h, entry(50));
        if (h.calculations == 4) REQUIRE(h.cancel(o.stop).status == no::CancelStatus::Cancelled);
        send_anew(h, o.target, target(130 - h.calculations));
    }, lows({99, 99, 99, 99, 99, 99}));
}

// The stop trades in the bar whose opening has bound it, and the position's end ends the
// target: at that opening or on the way.
void traded_in_the_bar_that_bound_it(double price) {
    reads_the_same([price](Host& h, Orders& o, When when) {
        if (h.calculations < 5) {
            if (!protects(h, o, when)) return;
            send_anew(h, o.target, target(130 - h.calculations));
            send_anew(h, o.stop, stop(h.calculations == 4 ? price : 70));
        } else if (when == When::Calculation) {
            if (h.calculations == 5) o.other = put(h, entry(50));
            else send_anew(h, o.other, entry(50 + h.calculations));
        }
    }, lows({99, 99, 99, 99, 90, 99, 99}));
}

// A close and an entry at the market trade at the next opening. The fills end both, and the
// notices of the fills look at the rows.
void turned_at_each_opening() {
    reads_the_same([](Host& h, Orders&, When when) {
        if (when != When::Calculation) return;
        if (h.calculations > 1) put(h, flat());
        put(h, tx(1));
    }, lows({99, 99, 99, 99, 99, 99}));
}

// The entry's notice sends a stop and moves it. It trades on the way of the same bar, and its
// fill keeps what it was.
void sent_moved_and_traded_in_one_bar() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (when == When::Calculation) {
            REQUIRE(h.notified.size() == 2 * std::size_t(h.calculations - 1));
            put(h, tx(1));
        }
        if (when == When::Fill && h.notified.size() % 2) {
            o.stop = put(h, stop(90));
            send_anew(h, o.stop, stop(99.5));
        }
    }, lows({99, 99, 99, 99, 99, 99}));
}

// The entry's notice sends a stop and a target of one group and moves both. The stop trades on
// the way of the same bar, which ends the target. Its notice sends a close that finds nothing and
// an entry that is too large.
void ended_without_a_trade() {
    auto setup = window();
    setup.max_abs_units = 5;
    const Program program = [](Host& h, Orders& o, When when) {
        const auto grouped = [](no::Request request) {
            request.group = no::Member{1};
            return request;
        };
        if (when == When::Calculation) {
            REQUIRE(h.notified.size() == 2 * std::size_t(h.calculations - 1));
            put(h, tx(1));
        } else if (h.notified.size() % 2) {
            o.stop = put(h, grouped(stop(90)));
            o.target = put(h, grouped(target(130)));
            send_anew(h, o.target, grouped(target(131)));
            send_anew(h, o.stop, grouped(stop(99.5)));
        } else {
            put(h, flat("nothing"));
            put(h, tx(9, "too large"));
        }
    };
    const auto bars = lows({99, 99, 99, 99, 99, 99});
    auto keeps = setup;
    keeps.event_retention = NativeEventRetention::Full;
    int targets = 0, nothing = 0, refused = 0;
    play(program, keeps, bars, -1, [&](const Host& h) {
        for (const auto& event : events<no::CancelledEvent>(h)) targets += event.request().label == "target";
        nothing = int(events<no::NoEffectEvent>(h).size());
        refused = int(events<no::MatchRejectedEvent>(h).size());
        return Rows{};
    });
    // An order at the market waits for the next opening (docs/pages/native-engine.md, "Close
    // execution"), and behind the last bar there is none.
    CHECK(targets == 5 && nothing == 4 && refused == 4);
    reads_the_same(program, bars, setup);
}

// The opening's notice sends an entry with two children, and in every second bar moves the second.
// The way of the same bar reaches the entry, whose fill gives each child a level that it was sent
// without. No price reaches these levels.
void armed_in_the_bar_that_sent_it() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (when == When::Calculation) {
            REQUIRE(h.notified.size() == 2 * std::size_t(h.calculations - 1));
            put(h, tx(1));
        }
        if (when != When::Fill || h.notified.size() % 2 == 0) return;
        o.other = put(h, entry(99.5));
        auto child = at(no::Request{no::Reduce{no::OwnerOpenedUnits{}}, "child", ""}, no::Limit{});
        child.owner = no::WaitForApplied{o.other};
        child.anchor = no::FromOwnerFill{30};
        put(h, child);
        child.anchor = no::FromOwnerFill{10};
        o.target = put(h, child);
        child.anchor = no::FromOwnerFill{20};
        if (h.calculations % 2) send_anew(h, o.target, child);
    }, lows({99, 99, 99, 99, 99, 99}));
}

// A close that waits for its parent's fill, at a price of its own or so far from that fill.
no::Request child_of(const no::RequestHandle& parent, no::Request request, no::Trigger trigger,
                     std::optional<double> distance) {
    request.trigger = trigger;
    request.owner = no::WaitForApplied{parent};
    if (distance) request.anchor = no::FromOwnerFill{*distance};
    return request;
}
const no::Request opened_units{no::Reduce{no::OwnerOpenedUnits{}}, "child", ""};

// The child of the opening was sent in the bar before. The opening's notice sends an entry with
// four more: with the units that its fill opens or with their own, for its lot or for the whole
// position. The way of the same bar reaches the entry and then the first of them. That ends the
// second, which is of its group, and the third, which has lost its lot.
void children_of_every_kind() {
    const Program program = [](Host& h, Orders&, When when) {
        if (when == When::Calculation) {
            REQUIRE(h.notified.size() == 3 * std::size_t(h.calculations - 1));
            put(h, child_of(put(h, tx(1)), opened_units, no::Limit{}, 30));
        } else if (h.notified.size() % 3 == 1) {
            const auto parent = put(h, entry(99.5));
            auto first = child_of(parent, opened_units, no::Stop{}, -.25);
            auto second = child_of(parent, opened_units, no::Limit{130}, {});
            first.group = second.group = no::Member{1};
            auto whole = child_of(parent, reduce(1), no::Stop{}, -50);
            std::get<no::WaitForApplied>(whole.owner).scope = no::NativeArmScope::Book;
            put(h, first);
            put(h, second);
            put(h, child_of(parent, reduce(1), no::Stop{}, -50));
            put(h, whole);
        }
    };
    const auto bars = lows({99, 99, 99, 99, 99, 99});
    auto keeps = window();
    keeps.event_retention = NativeEventRetention::Full;
    std::size_t armed = 0, counted = 0, ended = 0;
    play(program, keeps, bars, -1, [&](const Host& h) {
        armed = events<no::ArmedEvent>(h).size();
        counted = events<no::QuantityBoundEvent>(h).size();
        ended = events<no::CancelledEvent>(h).size();
        return Rows{};
    });
    CHECK(armed == 5 * 5 && counted == 5 * 3 && ended == 5 * 2); // in each bar but the first
    reads_the_same(program, bars);
}

// One fill arms more children than are noted at a time.
void many_children() {
    reads_the_same([](Host& h, Orders&, When when) {
        if (when != When::Calculation || h.calculations > 4) return;
        const auto parent = put(h, tx(1));
        for (int i = 0; i < 40; ++i) put(h, child_of(parent, opened_units, no::Stop{}, -20. - i));
    }, lows({99, 99, 99, 99, 99}));
}

// The opening gives two children their prices, and its notice moves the first of them twice.
void moved_behind_its_price() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (when == When::Calculation) {
            const auto parent = put(h, tx(1));
            o.stop = put(h, child_of(parent, opened_units, no::Stop{}, -30));
            put(h, child_of(parent, opened_units, no::Limit{}, 30));
            return;
        }
        for (const double price : {60., 61.})
            REQUIRE(h.reprice(o.stop, price + h.calculations).status == no::ReplaceStatus::Replaced);
    }, lows({99, 99, 99, 99, 99, 99}));
}

// The program says how far it has read. The rows behind that stay for its next look.
void a_part_of_them_stays() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (!protects(h, o, when)) return;
        const auto first = send_anew(h, o.stop, stop(70 + h.calculations));
        send_anew(h, o.target, target(130 - h.calculations));
        h.native_acknowledge_events(first);
    }, lows({99, 99, 99, 99, 99, 99}));
}

// More of them than are noted at a time: closes that one opening binds, or entries.
void many_orders(int count, bool closes) {
    reads_the_same([=](Host& h, Orders& o, When when) {
        if (when != When::Calculation) return;
        const auto request = [&](int i) {
            const double price = 50 + h.calculations + i * .25;
            return !closes ? entry(price) : at(i % 2 ? flat() : reduce(1), no::Stop{price});
        };
        if (h.calculations == 1) put(h, tx(20));
        if (h.calculations == 2)
            for (int i = 0; i < count; ++i) o.many.push_back(put(h, request(i)));
        if (h.calculations > 2)
            for (int i = 0; i < count; ++i) send_anew(h, o.many[i], request(i));
    }, lows({99, 99, 99, 99, 99}));
}

// Memory holds 4096 waiting orders. The one with a new price is the last of them, so the
// next order that is sent takes its place there. The digest reads it back from the disk
// while the row of one more new price is noted.
void in_a_book_that_is_full() {
    reads_the_same([](Host& h, Orders& o, When when) {
        if (when != When::Calculation) return;
        if (h.calculations == 1) {
            o.other = put(h, entry(50));
            o.target = put(h, entry(50));
            while (NativeExecutionConsumer::bound(h).request_core().live_size() < 4096) put(h, entry(50));
        } else {
            send_anew(h, o.other, entry(50 + h.calculations));
            put(h, entry(50));
            send_anew(h, o.target, entry(50 + h.calculations));
        }
    }, lows({99, 99, 99}));
}

// Bars of two minutes from bars of one. A close that is sent between the two is bound by the
// second opening, the others by the first. Behind the last of these openings the stop trades.
void two_openings_in_one_bar() {
    auto setup = window();
    setup.input_tf = setup.script_tf = "2";
    IntrabarPath::lower_tf smaller;
    smaller.tf = "1";
    smaller.bars = lows({99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 70});
    setup.intrabar.value = smaller;
    auto bars = lows({99, 99, 99, 99, 99, 70});
    for (std::size_t i = 0; i < bars.size(); ++i) bars[i].timestamp = T + int64_t(i) * 120000;
    reads_the_same([](Host& h, Orders& o, When when) {
        if (when == When::SmallerBar && h.calculations > 1 && o.bar < h.calculations) {
            const auto late = at(flat("late"), no::Stop{60. + h.calculations});
            if (h.calculations == 2) o.other = put(h, late);
            else send_anew(h, o.other, late);
            o.bar = h.calculations;
        }
        if (when == When::Calculation && h.calculations == 6) {
            put(h, entry(50));
        } else if (protects(h, o, when)) {
            send_anew(h, o.stop, stop(70 + h.calculations));
            send_anew(h, o.target, target(130 - h.calculations));
        }
    }, bars, setup);
}

// Nobody hears of these fills. A bar of two minutes has two openings, and what is sent at its end
// trades at the next one: an entry, a part of the oldest lot with the whole of a later one, a turn to
// the other side, the close of everything. Between the two openings an entry is sent and moved, and
// trades at the second.
void fills_that_nobody_hears_of() {
    auto setup = window();
    setup.input_tf = setup.script_tf = "2";
    IntrabarPath::lower_tf smaller;
    smaller.tf = "1";
    smaller.bars = lows({99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99});
    setup.intrabar.value = smaller;
    auto bars = lows({99, 99, 99, 99, 99, 99});
    for (std::size_t i = 0; i < bars.size(); ++i) bars[i].timestamp = T + int64_t(i) * 120000;
    const Program program = [](Host& h, Orders& o, When when) {
        if (when == When::SmallerBar && h.calculations && o.bar < h.calculations) {
            o.other = put(h, entry(50));
            send_anew(h, o.other, entry(100.5));
            o.bar = h.calculations;
        }
        if (when != When::Calculation) return;
        if (h.calculations % 4 == 0) {
            put(h, flat());
        } else if (h.calculations % 4 == 1) {
            put(h, tx(3));
        } else if (h.calculations % 4 == 2) {
            auto lot = flat("lot");
            lot.owner = no::BindOpening{o.other, h.cycle()};
            put(h, reduce(1));
            put(h, lot);
        } else {
            put(h, tx(-9));
        }
    };
    auto keeps = setup;
    keeps.event_retention = NativeEventRetention::Full;
    int parts = 0, lots = 0, turned = 0, flattened = 0, moved = 0;
    play(program, keeps, bars, -1, [&](const Host& h) {
        for (const auto& fill : events<no::ExecutionAppliedEvent>(h)) {
            const bool one_lot = std::holds_alternative<execution::OpeningExposure>(fill.scope);
            lots += one_lot;
            parts += !one_lot && fill.closed_units == 1 && fill.opened_units == 0;
            turned += fill.closed_units != 0 && fill.opened_units != 0;
            flattened += !one_lot && fill.terminal_reason == no::AppliedTerminalReason::Flattened;
            moved += fill.request().label == "entry" && fill.definition->predecessor.has_value();
        }
        return Rows{};
    }, false);
    CHECK(parts && lots && turned && flattened && moved);
    reads_the_same(program, bars, setup, false);
}

// In a run that nobody reads only the order holds the words of its new price.
void nobody_reads_them() {
    Host host;
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    no::RequestHandle order;
    int alone = 0;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            order = put(h, entry(50));
        } else {
            send_anew(h, order, entry(50 + h.calculations));
            alone += core.live_at(0).definition.use_count() == 1;
        }
    };
    const auto bars = lows({99, 99, 99, 99, 99});
    REQUIRE(host.configure_native(window()).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
    CHECK(alone == 4);
}

// Behind the end of a run several threads can read it, so no reader has an event left to make. A
// program that breaks off in its calculation leaves the rows of that bar: two fills, a binding
// and two orders.
void nothing_is_left_to_make() {
    Host host;
    NativeExecutionConsumer::bound(host).declare_hook(NativeExecutionConsumer::HostHook::Applied, false);
    host.calculation = [](Host& h) {
        if (h.calculations > 1) put(h, flat());
        put(h, tx(1));
        if (h.calculations == 5) throw std::runtime_error("enough");
    };
    const auto bars = lows({99, 99, 99, 99, 99});
    REQUIRE(host.configure_native(window()).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    CHECK(!host.last_error().empty());
    order_action::TradeWork work;
    auto* const before = std::exchange(order_action::TradeWork::active, &work);
    const auto read = all_rows(host);
    order_action::TradeWork::active = before;
    CHECK(read.size() >= 4);
    CHECK(work.events_made == 0); // only a library that is built with assertions counts them
}

} // namespace

int main() {
    test("nobody reads them", nobody_reads_them);
    test("two closes at each bar", two_closes_at_each_bar);
    test("under the same number", under_the_same_number);
    test("several prices in one bar", several_prices_in_one_bar);
    test("behind a call that keeps more", behind_a_call_that_keeps_more);
    test("more than the price", more_than_the_price);
    test("cancelled behind its price", cancelled_behind_its_price);
    test("traded at the opening that bound it", [] { traded_in_the_bar_that_bound_it(100.5); });
    test("traded behind the opening that bound it", [] { traded_in_the_bar_that_bound_it(95); });
    test("turned at each opening", turned_at_each_opening);
    test("sent, moved and traded in one bar", sent_moved_and_traded_in_one_bar);
    test("ended without a trade", ended_without_a_trade);
    test("armed in the bar that sent it", armed_in_the_bar_that_sent_it);
    test("children of every kind", children_of_every_kind);
    test("forty children of one fill", many_children);
    test("moved behind its price", moved_behind_its_price);
    test("a part of them stays", a_part_of_them_stays);
    test("twenty closes", [] { many_orders(20, true); });
    test("forty closes", [] { many_orders(40, true); });
    test("forty entries", [] { many_orders(40, false); });
    test("in a book that is full", in_a_book_that_is_full);
    test("two openings in one bar", two_openings_in_one_bar);
    test("fills that nobody hears of", fills_that_nobody_hears_of);
    test("nothing is left to make", nothing_is_left_to_make);
    std::printf("test_native_noted_rows: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
