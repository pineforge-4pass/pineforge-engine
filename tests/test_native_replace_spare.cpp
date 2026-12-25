// SPDX-License-Identifier: Apache-2.0
// An order that gets one price after the other asks for no new room: each definition takes
// that of one that has gone, and its text the memory of the old text. Each event still says
// the words before and after, also where a call brings another text, and a definition that a
// reader holds is never written over. A close that names its units is moved like one of
// everything, and a run is left as if each call had taken the order out and set it anew.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"
#include "native_order_full_fold.hpp"

#include <string>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {

constexpr int calls = 40;
constexpr std::size_t long_text = 100;
std::size_t made = 0, texts = 0;

// The only blocks of these sizes that these calls can ask for are definitions and their texts.
void look(std::size_t size) {
    constexpr auto words = sizeof(no::RequestDefinition);
    made += size >= words && size <= words + 64;
    texts += size == long_text + 1;
}

template <class T>
bool same(const T& a, const T& b) {
    full_fold::Fold x, y;
    full_fold::fold(x, a);
    full_fold::fold(y, b);
    return x.h == y.h;
}

no::Request at(no::Request request, no::Trigger trigger, no::Group group = {}) {
    request.trigger = trigger;
    request.group = group;
    return request;
}

// A stop and a target get a new price on every bar, two bars out of four under the number
// they have, and each call has a number of its own. With `comment` they have one more text for
// four bars, and none for the next four. Answers how many definitions the calls of the third
// such bar and later ones made.
std::size_t send_anew(bool hold, bool units, bool comment = false) {
    Host host;
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    no::RequestHandle orders[2];
    std::vector<no::DefinitionRef> held;
    std::vector<no::RequestDefinition> words;
    int sent = 0;
    const auto standing = [&](const no::RequestHandle& order) -> const no::DefinitionRef& {
        for (std::size_t i = 0;; ++i)
            if (core.live_at(i).handle() == order) return core.live_at(i).definition;
    };
    const auto again = [&](Host& h, no::RequestHandle& order, no::Request request) {
        const no::RequestDefinition before = *standing(order);
        if (hold) {
            held.push_back(standing(order));
            words.push_back(before);
        }
        request.call_ordinal = 1000 + sent;
        if (comment && sent / 8 % 2) request.comment.assign(long_text, 'c');
        no::ReplaceOptions options;
        options.keep_handle = sent / 2 % 4 < 2;
        global_allocation::recording = sent >= 4;
        const auto result = h.replace(order, request, options);
        global_allocation::recording = false;
        ++sent;
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        const auto* event = std::get_if<no::ReplacedEvent>(&core.history().back());
        REQUIRE(event);
        CHECK(same(*event->predecessor_definition, before));
        const auto& after = *event->successor_definition;
        CHECK(event->successor_definition == standing(*result.successor));
        CHECK(after.handle == *result.successor && after.birth.acceptance_ordinal == result.event_ordinal);
        CHECK(same(after.request, request));
        CHECK((after.handle == before.handle) == options.keep_handle);
        CHECK((after.priority != 0) == options.keep_handle);
        CHECK(after.predecessor == (options.keep_handle ? before.predecessor : before.handle));
        CHECK(after.root == (options.keep_handle || before.root ? before.root : before.handle));
        order = *result.successor;
    };
    // A program's own closes name their units and end each other. Each has a long text.
    const std::string low(long_text, 's'), high(long_text, 't');
    const auto stop = [&](double price) {
        return units ? at(reduce(1, low.c_str()), no::Stop{price}, no::Member{7, 2}) : at(flat(low.c_str()), no::Stop{price});
    };
    const auto target = [&](double price) {
        return units ? at(reduce(1, high.c_str()), no::Limit{price}, no::Member{7, 1}) : at(flat(high.c_str()), no::Limit{price});
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
        if (h.calculations == 2) {
            orders[0] = put(h, stop(90));
            orders[1] = put(h, target(110));
        }
        if (h.calculations < 3) return;
        again(h, orders[0], stop(90 + 0.01 * h.calculations));
        again(h, orders[1], target(110 - 0.01 * h.calculations));
    };
    made = texts = 0;
    global_allocation::on_recorded = look;
    auto s = spec("replace-spare");
    // The events of a bar go when it is over.
    s.event_retention = NativeEventRetention::Window;
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (int i = 0; i < 2 + calls / 2; ++i) bars.push_back({100, 100, 100, 100, 1, T + i * 60000});
    host.run(bars.data(), int(bars.size()));
    global_allocation::on_recorded = nullptr;
    completed(host);
    CHECK(sent == calls && held.size() == (hold ? std::size_t(calls) : 0));
    for (std::size_t i = 0; i < held.size(); ++i) CHECK(same(*held[i], words[i]));
    return made;
}

void writes_two_in_turn() {
    CHECK(send_anew(false, false) == 0);
    CHECK(texts == 0);
}
void leaves_what_is_held() {
    CHECK(send_anew(true, false) == calls - 4);
    CHECK(texts == calls - 4);
}
void moves_a_close_of_so_many_units() {
    CHECK(send_anew(false, true) == 0);
    CHECK(texts == 0);
    CHECK(send_anew(true, true) == calls - 4);
}
void says_another_text() {
    CHECK(send_anew(false, false, true) == 0);
    // Each order has two places in turn, and each place takes memory for the comment once.
    CHECK(texts == 4);
}

// What a call has to write hangs on what the calls before it said. So any three kinds of calls
// follow each other here, a refused one among them, and each time the order says the words of
// the last call that was accepted and no others. The third order has a number that looks for
// its room where the first one has its own.
void says_what_its_last_call_said() {
    enum Kind { Price, Text, Units, Group, Priority, Trigger, Repriced, Refused, kinds };
    std::vector<int> rows;
    for (int i = 0; i < kinds * kinds * kinds; ++i)
        for (const int kind : {i / kinds / kinds, i / kinds % kinds, i % kinds}) rows.push_back(kind);
    struct Order {
        no::Request said;
        no::RequestHandle handle;
    };
    std::vector<Order> orders;
    Host host;
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    const auto call = [&](Host& h, Order& order, int kind, int number) {
        auto asked = order.said;
        const auto price = [&]() -> double& {
            auto* stop = std::get_if<no::Stop>(&asked.trigger);
            return stop ? stop->price : std::get<no::Limit>(asked.trigger).price;
        };
        if (kind == Price || kind == Repriced) price() = std::floor(price()) + number % 50 * 0.01;
        if (kind == Text) {
            asked.label.assign(number % 40 + 1, 'l');
            asked.comment.assign(number % 3 * 20, 'c');
        }
        if (kind == Units) {
            const double units = number % 7 < 3 ? 1 : 2;
            if (std::holds_alternative<no::Transact>(asked.intent)) asked.intent = no::Transact{units};
            else asked.intent = no::Reduce{no::ExplicitUnits{units}};
        }
        if (kind == Trigger) {
            const double other = 200 - std::floor(price());
            if (std::holds_alternative<no::Stop>(asked.trigger)) asked.trigger = no::Limit{other};
            else asked.trigger = no::Stop{other};
        }
        // The refused call has other words as well.
        if (kind == Group || kind == Refused) {
            const auto* member = asked.group_member();
            asked.group = no::Member{member && member->group == 7 ? 8u : 7u, member ? member->cohort : 3};
        }
        if (kind == Priority || kind == Refused) asked.fill_priority.open ^= 1;
        if (kind == Refused) price() = std::numeric_limits<double>::infinity();
        if (kind != Repriced) asked.call_ordinal = number;
        no::ReplaceOptions options;
        options.keep_handle = number % 5 < 2;
        const auto result = kind == Repriced ? h.reprice(order.handle, price())
                                             : h.replace(order.handle, asked, options);
        if (kind == Refused) {
            CHECK(result.status == no::ReplaceStatus::ReplaceRejected);
        } else {
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            order = {asked, *result.successor};
        }
        for (std::size_t i = 0; i < core.live_size(); ++i) {
            if (core.live_at(i).handle() != order.handle) continue;
            const auto& now = core.live_at(i).request();
            CHECK(same(now, order.said));
            CHECK(now.call_ordinal == order.said.call_ordinal);
            CHECK(now.fill_priority.open == order.said.fill_priority.open);
        }
    };
    int number = 0;
    host.calculation = [&](Host& h) {
        const auto add = [&](const no::Request& request) { orders.push_back({request, put(h, request)}); };
        if (h.calculations == 1) put(h, tx(5));
        if (h.calculations == 2) {
            add(at(reduce(1), no::Stop{50}, no::Member{7, 1}));
            add(at(reduce(1), no::Limit{150}, no::Member{7, 2}));
            for (int i = 2; i < 64; ++i)
                REQUIRE(h.cancel(put(h, at(flat(), no::Stop{50}))).status == no::CancelStatus::Cancelled);
            add(at(tx(1), no::Limit{50}));
        }
        if (h.calculations < 3) return;
        CHECK(core.live_size() == orders.size());
        for (std::size_t i = 0; i < orders.size(); ++i)
            call(h, orders[i], rows[(h.calculations + i) % rows.size()], ++number);
    };
    auto s = spec("replace-words");
    // Only what is over gives its room to a later call.
    s.event_retention = NativeEventRetention::Window;
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < rows.size() + 5; ++i)
        bars.push_back({100, 100, 100, 100, 1, T + std::int64_t(i) * 60000});
    host.run(bars.data(), int(bars.size()));
    completed(host);
    CHECK(orders.size() == 3 && number == 3 * int(rows.size() + 3));
}

using Closed = std::vector<std::pair<std::string, double>>;

// A call that keeps what its trigger has seen is no short one. None of these orders has been
// reached when it is sent anew, so there is nothing to keep and both calls ask for the same.
bool in_place = false;

void set_anew(Host& h, no::RequestHandle& order, const no::Request& request) {
    no::ReplaceOptions options;
    options.retain_trigger_state = !in_place;
    const auto result = h.replace(order, request, options);
    REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
    order = *result.successor;
}

// Plays a program with every order taken out and set anew, and once more in place. Each
// event, each order that works at a bar and each digest has to be the same. Answers which
// orders closed how many units.
template <class Program>
Closed played(std::initializer_list<double> prices, Program program) {
    std::vector<std::uint64_t> left[2];
    Closed closed;
    for (const bool now : {false, true}) {
        in_place = now;
        Host host;
        const auto& core = NativeExecutionConsumer::bound(host).request_core();
        auto& words = left[in_place];
        no::RequestHandle order;
        host.calculation = [&](Host& h) {
            program(h, order);
            for (std::size_t i = 0; i < core.live_size(); ++i) words.push_back(full_fold::value(core.live_at(i)));
            words.push_back(h.native_continuation_hash());
        };
        run(host, spec("replace-units"), prices);
        completed(host);
        for (const auto& event : core.history()) words.push_back(full_fold::value(event));
        words.push_back(host.broker_state_hash());
        closed.clear();
        for (const auto& fill : events<no::ExecutionAppliedEvent>(host))
            if (fill.closed_units > 0) closed.emplace_back(fill.request().label, fill.closed_units);
    }
    CHECK(left[0] == left[1]);
    return closed;
}

// Both closes stand at one price and no opening has bound them yet. The one that is sent
// anew takes the last turn, so the other one gets all units there are.
void moved_before_it_is_bound() {
    const auto closed = played({100, 100, 89, 89}, [](Host& h, no::RequestHandle& first) {
        if (h.calculations == 1) put(h, tx(2));
        if (h.calculations != 2) return;
        first = put(h, at(reduce(2, "first"), no::Stop{90}));
        put(h, at(reduce(2, "second"), no::Stop{90}));
        set_anew(h, first, at(reduce(2, "first"), no::Stop{91}));
        set_anew(h, first, at(reduce(2, "first"), no::Stop{90}));
    });
    CHECK(closed == (Closed{{"second", 2}}));
}

// The target takes one unit and its group cuts the stop from three to two. Then the stop is
// sent anew, and closes the three that it names: ReplaceOptions says that what remains of an
// order starts again with each replace.
void moved_after_its_group_cut_it() {
    const auto closed = played({100, 100, 111, 89}, [](Host& h, no::RequestHandle& stop) {
        const auto member = [](std::int64_t cohort) { return no::Member{7, cohort, no::GroupEffect::Reduce}; };
        if (h.calculations == 1) put(h, tx(4));
        if (h.calculations == 2) {
            put(h, at(reduce(1, "target"), no::Limit{110}, member(1)));
            stop = put(h, at(reduce(3, "stop"), no::Stop{90}, member(2)));
        }
        if (h.calculations == 3) set_anew(h, stop, at(reduce(3, "stop"), no::Stop{95}, member(2)));
    });
    CHECK(closed == (Closed{{"target", 1}, {"stop", 3}}));
}

// Another close leaves two of four units. The stop is sent anew with the three it names and
// closes what is there.
void moved_after_a_part_was_closed() {
    const auto closed = played({100, 100, 100, 100, 89}, [](Host& h, no::RequestHandle& stop) {
        if (h.calculations == 1) put(h, tx(4));
        if (h.calculations == 2) stop = put(h, at(reduce(3, "stop"), no::Stop{90}));
        if (h.calculations == 3) put(h, reduce(2, "part"));
        if (h.calculations == 4) set_anew(h, stop, at(reduce(3, "stop"), no::Stop{95}));
    });
    CHECK(closed == (Closed{{"part", 2}, {"stop", 2}}));
}

// Both stops have met their lots, and the first one is sent anew on every bar at the price it
// has. Each time it goes behind the second one and meets its lots once more, so it gets what
// the second one leaves.
void moved_at_its_own_price() {
    const auto closed = played({100, 100, 100, 101, 99, 100, 89}, [](Host& h, no::RequestHandle& first) {
        if (h.calculations == 1) put(h, tx(3));
        if (h.calculations == 2) {
            first = put(h, at(reduce(2, "first"), no::Stop{90}));
            put(h, at(reduce(2, "second"), no::Stop{90}));
            put(h, at(flat("target"), no::Limit{110}));
        }
        if (h.calculations > 2 && h.calculations < 7) set_anew(h, first, at(reduce(2, "first"), no::Stop{90}));
    });
    CHECK(closed == (Closed{{"second", 2}, {"first", 1}}));
}

// An entry that is sent anew at its own price trades behind the other one there.
void an_entry_moved_at_its_own_price() {
    const auto closed = played({100, 100, 101, 99, 94, 111}, [](Host& h, no::RequestHandle& first) {
        if (h.calculations == 1) {
            first = put(h, at(tx(1, "first"), no::Limit{95}));
            put(h, at(tx(2, "second"), no::Limit{95}));
        }
        if (h.calculations > 1 && h.calculations < 5) set_anew(h, first, at(tx(1, "first"), no::Limit{95}));
        if (h.calculations == 5) put(h, at(flat("target"), no::Limit{110}));
    });
    CHECK(closed == (Closed{{"target", 3}}));
}

} // namespace

int main() {
    test("two definitions in turn", writes_two_in_turn);
    test("a held definition stays", leaves_what_is_held);
    test("a close of so many units", moves_a_close_of_so_many_units);
    test("a call with another text", says_another_text);
    test("the words of the last call", says_what_its_last_call_said);
    test("moved before it is bound", moved_before_it_is_bound);
    test("moved after its group cut it", moved_after_its_group_cut_it);
    test("moved after a part was closed", moved_after_a_part_was_closed);
    test("moved at its own price", moved_at_its_own_price);
    test("an entry moved at its own price", an_entry_moved_at_its_own_price);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
