// SPDX-License-Identifier: Apache-2.0
// An order that is sent anew with nothing new but its price keeps its definition, and the call
// is written over it. So is each reprice() of an order but the first, which leaves it another
// definition, and so is the price that a child gets from the fill of its entry. Nobody can tell.
// Each event says what the order said at its time, however late in the bar it is read: that of a
// call, of an acceptance, of a binding or of a refusal. Whoever has seen a definition keeps the
// words that he saw, and nobody else has it any longer than before.
//
// So a run whose calls are written over each other tells the same as one in which somebody has
// seen each definition before the next call, which then gets a place of its own. It also tells
// the same as one whose journal lies in a file, where each call has a place of its own, too.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"
#include "native_order_full_fold.hpp"
#include <pineforge/pineforge.h>

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace r4_test;

namespace {

std::uint64_t words_of(const no::RequestDefinition& definition) {
    full_fold::Fold f;
    full_fold::fold(f, definition);
    f.u(definition.request.call_ordinal); // the fold leaves it out
    return f.h;
}

using Words = std::vector<std::uint64_t>;

void tell(Words& told, const no::CommandEvent& event) {
    told.push_back(full_fold::value(event));
    std::visit([&](const auto& row) {
        using Row = std::decay_t<decltype(row)>;
        if constexpr (std::is_same_v<Row, no::ReplacedEvent>) {
            told.push_back(words_of(*row.predecessor_definition));
            told.push_back(words_of(*row.successor_definition));
        } else if constexpr (std::is_same_v<Row, no::ReplaceRejectedEvent>) {
            told.push_back(words_of(*row.live_definition));
        } else if constexpr (std::is_same_v<Row, no::AcceptedEvent> || std::is_same_v<Row, no::CloseBoundEvent>
                             || std::is_same_v<Row, no::CancelledEvent>) {
            told.push_back(words_of(*row.definition));
        }
    }, event);
}

struct Order {
    no::Request request;
    double level; // its prices lie less than a point above
    no::RequestHandle handle;
};

// The calls of a program, each with a number and mostly a price of its own.
class Calls {
public:
    void ask(Order& order) {
        order.request.call_ordinal = ++number_;
        const double price = order.level + 0.01 * static_cast<double>(number_ % 97);
        if (auto* stop = std::get_if<no::Stop>(&order.request.trigger)) stop->price = price;
        else std::get<no::Limit>(order.request.trigger).price = price;
    }
    void send(Host& host, Order& order) {
        ask(order);
        order.handle = put(host, order.request);
    }
    void send_anew(Host& host, Order& order) {
        ask(order);
        const auto result = host.replace(order.handle, order.request);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        order.handle = *result.successor;
    }
    void reprice(Host& host, Order& order) {
        ask(order);
        const auto* stop = std::get_if<no::Stop>(&order.request.trigger);
        const auto result = host.reprice(
            order.handle, stop ? stop->price : std::get<no::Limit>(order.request.trigger).price);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        CHECK(*result.successor == order.handle);
    }
    void refused(Host& host, const Order& order) {
        auto request = order.request;
        request.trigger = no::Stop{std::numeric_limits<double>::infinity()};
        CHECK(host.replace(order.handle, request).status == no::ReplaceStatus::ReplaceRejected);
    }
    void cancel(Host& host, const Order& order) {
        REQUIRE(host.cancel(order.handle).status == no::CancelStatus::Cancelled);
    }

private:
    std::uint64_t number_ = 0;
};

no::Request with(no::Request request, no::Trigger trigger, no::Group group = {}) {
    request.trigger = trigger;
    request.group = group;
    return request;
}

// The journal of a run with so little memory keeps 32 events there. The others are in its file.
void limit_memory(Host& host) {
    const pf_cache_policy_entry_v1 total{PF_CACHE_KIND_TOTAL_MEMORY, 0, 1 << 20};
    const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &total, {}};
    REQUIRE(strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&host), &policy) == 0);
}

// The events of a bar go when it is over, unless the run keeps them all.
void play_bars(NativeStrategyHost& host, int bars, NativeEventRetention keeps = NativeEventRetention::Window) {
    auto s = spec("replace-in-place");
    s.event_retention = keeps;
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    std::vector<Bar> prices;
    for (int i = 0; i < bars; ++i) prices.push_back({100, 100, 100, 100, 1, T + i * 60000});
    host.run(prices.data(), bars);
}

void play(Host& host, int bars, NativeEventRetention keeps = NativeEventRetention::Window) {
    play_bars(host, bars, keeps);
    completed(host);
}

// A stop, a target and an entry are sent anew on every bar. On each third one there are more
// calls, others before and between them, and then everything is read: each event of the bar,
// each order and the run's digest. The journal gets a new page behind 32 events, so the later
// bars have it at each of these calls once. Behind a reader the next bar writes its events at
// once, and the one after it is the one where nobody looks. The entry is also played alone: a
// report point keeps an order that has never met a lot in fewer words.
enum class Way { Replace, Reprice, Both };
Words told_by_a_run(Way way, bool alone, bool seen, bool in_a_file = false) {
    Words told;
    Calls calls;
    Host host;
    if (in_a_file) limit_memory(host);
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    std::vector<Order> orders;
    if (!alone) {
        orders.push_back({with(reduce(1, "stop"), no::Stop{}, no::Member{7, 1}), 50, {}});
        orders.push_back({with(reduce(1, "target"), no::Limit{}, no::Member{7, 2}), 150, {}});
    }
    orders.push_back({with(tx(1, "entry"), no::Limit{}), 40, {}});
    auto& entry = orders.back();
    int asked = 0;
    const auto anew = [&](Host& h, Order& order) {
        if (seen) (void)core.live().back();
        // Two of one kind and two of the other, so each kind comes behind both.
        if (way == Way::Reprice || (way == Way::Both && ++asked % 4 < 2)) calls.reprice(h, order);
        else calls.send_anew(h, order);
    };
    host.calculation = [&](Host& h) {
        const int bar = h.calculations;
        if (bar == 1) { put(h, tx(1)); return; }
        if (bar == 2) {
            for (auto& order : orders) calls.send(h, order);
            return;
        }
        if (bar % 3) {
            const auto places = core.call_work().places;
            for (auto& order : orders) anew(h, order);
            // An order that changes the kind of its call gets another definition.
            if (bar % 3 == 2 && way != Way::Both)
                CHECK(core.call_work().places - places == (seen || in_a_file ? orders.size() : 0));
            return;
        }
        const int round = bar / 3;
        for (int i = 0; i < round; ++i) {
            auto other = entry;
            calls.send(h, other);
            calls.cancel(h, other);
        }
        for (int i = 0; i < 12 + round % 4 * 10; ++i) {
            anew(h, orders[i % orders.size()]);
            if (i == 7 && round % 2) calls.refused(h, orders[0]);
        }
        calls.cancel(h, entry);
        calls.send(h, entry);
        anew(h, entry);
        anew(h, entry);
        for (const auto& event : core.history()) tell(told, event);
        for (const auto& row : core.live()) {
            told.push_back(full_fold::value(row));
            told.push_back(words_of(*row.definition));
        }
        told.push_back(h.native_continuation_hash());
    };
    play(host, 3 * 16 + 1);
    told.push_back(host.broker_state_hash());
    return told;
}

void says_the_words_of_its_time() {
    for (const auto way : {Way::Replace, Way::Reprice, Way::Both})
        for (const bool alone : {false, true}) {
            const auto told = told_by_a_run(way, alone, false);
            CHECK(told.size() > 16 * 32);
            CHECK(told == told_by_a_run(way, alone, true));
            CHECK(told == told_by_a_run(way, alone, false, true));
        }
}

const no::DefinitionRef& successor(const no::CommandEvent& event) {
    return std::get<no::ReplacedEvent>(event).successor_definition;
}

// A stop is sent anew on every bar, and all events are read when the run is over. Only the
// journal has the stop's first definition then, in memory or in the file.
Words told_afterwards(bool in_a_file) {
    Words told;
    Calls calls;
    Host host;
    if (in_a_file) limit_memory(host);
    Order stop{with(reduce(1, "stop"), no::Stop{}), 50, {}};
    std::weak_ptr<const no::RequestDefinition> first;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) { put(h, tx(1)); return; }
        if (h.calculations > 2) return calls.send_anew(h, stop);
        calls.send(h, stop);
        first = NativeExecutionConsumer::bound(h).request_core().find_live(stop.handle)->definition;
    };
    play(host, 200, NativeEventRetention::Full);
    CHECK(first.expired() == in_a_file);
    std::uint64_t number = 1;
    for (const auto& event : host.native_events(0)) {
        if (!event.command) continue;
        tell(told, *event.command);
        const auto* replaced = std::get_if<no::ReplacedEvent>(&*event.command);
        if (!replaced) continue;
        CHECK(replaced->predecessor_definition->request.call_ordinal == number);
        CHECK(replaced->successor_definition->request.call_ordinal == ++number);
    }
    CHECK(number == 199);
    told.push_back(host.broker_state_hash());
    return told;
}

void reads_the_same_from_the_file() {
    CHECK(told_afterwards(true) == told_afterwards(false));
}

// A program keeps the row of its order from the bar before and sends the order anew. On the
// other two of three bars nobody has seen what the order says, so the call is written over it.
void a_kept_row_says_the_old_price(bool by_price) {
    Host host;
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    Calls calls;
    Order order{with(tx(1), no::Limit{}), 50, {}};
    std::optional<NativeWorkingRequest> kept;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) return calls.send(h, order);
        const auto before = order;
        const auto places = core.call_work().places;
        if (by_price) calls.reprice(h, order);
        else calls.send_anew(h, order);
        if (h.calculations > 3) CHECK(core.call_work().places - places == (kept ? 1u : 0u));
        if (kept) {
            const auto price = [](const no::Request& words) { return std::get<no::Limit>(words.trigger).price; };
            CHECK(kept->definition->handle == before.handle);
            CHECK(price(kept->definition->request) == price(before.request));
            CHECK(price(before.request) != price(order.request));
        }
        kept.reset();
        if (h.calculations % 3) return;
        kept = h.native_working_request(order.handle);
        REQUIRE(kept);
    };
    play(host, 30);
}

// Each way to the definition of an order that works.
void keeps_what_was_seen(bool by_price) {
    Host host;
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    using Ask = std::function<no::DefinitionRef(Host&, const no::RequestHandle&)>;
    const std::pair<const char*, Ask> ways[]{
        {"seen by its rank", [&](auto&, auto&) { return core.live_at(0).definition; }},
        {"seen by its handle", [&](auto&, auto& order) { return core.find_live(order)->definition; }},
        {"seen in a held row", [&](auto&, auto& order) { return core.hold_live(order)->definition; }},
        {"seen in the queue", [&](auto&, auto&) { return core.live().begin()->definition; }},
        {"seen in a row held from the queue", [&](auto&, auto&) { return core.live().begin().hold()->definition; }},
        {"seen at the end of the queue", [&](auto&, auto&) { return core.live().back().definition; }},
        {"seen in a copy of the queue", [&](auto&, auto&) {
            const std::vector<no::LiveRequest> rows = core.live();
            return rows.front().definition;
        }},
        {"seen by the program", [&](Host& h, auto&) { return h.native_working_requests().front().definition; }},
        {"seen by the program under its handle",
         [&](Host& h, auto& order) { return h.native_working_request(order)->definition; }},
        {"shown to the program", [&](Host& h, auto&) {
            no::DefinitionRef found;
            h.native_visit_working_requests(&found, [](void* to, const NativeWorkingRequest& row) {
                *static_cast<no::DefinitionRef*>(to) = row.definition;
            });
            return found;
        }},
        {"seen in the journal", [&](auto&, auto&) { return successor(core.history().back()); }},
        {"seen in an event by its number",
         [&](auto&, auto&) { return successor(*core.event_at({core.identity(), core.last_ordinal()})); }},
        {"seen in an event by the program",
         [&](Host& h, auto&) { return successor(*h.native_events(core.last_ordinal() - 1).back().command); }},
    };
    Calls calls;
    Order order{with(tx(1), no::Limit{}), 50, {}};
    no::DefinitionRef held;
    std::size_t seen = 0;
    const auto anew = [&](Host& h) {
        if (by_price) calls.reprice(h, order);
        else calls.send_anew(h, order);
    };
    // Behind a reader of events two bars go by before a call is written over another one.
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) return calls.send(h, order);
        const int step = (h.calculations - 2) % 4;
        if (step == 3) {
            CHECK(held.use_count() == 1);
            held.reset();
        }
        const auto places = core.call_work().places;
        anew(h);
        if (step != 2) return;
        scenario = ways[seen].first;
        CHECK(core.call_work().places == places);
        held = ways[seen++].second(h, order.handle);
        REQUIRE(held && held->handle == order.handle);
        const auto words = words_of(*held);
        anew(h);
        CHECK(core.call_work().places > places);
        anew(h);
        CHECK(words_of(*held) == words);
    };
    play(host, 1 + 4 * static_cast<int>(std::size(ways)));
    CHECK(seen == std::size(ways));
}

// Each bar sends an entry with a stop fifty points below its fill. Of every third stop the
// program has read what it says before the next opening gives it its price.
void a_child_keeps_what_was_seen() {
    Host host;
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    no::RequestHandle stop;
    no::DefinitionRef held;
    std::uint64_t places = 0;
    int seen = 0;
    host.calculation = [&](Host& h) {
        // Counted from the first look on. A stop that was seen gets another definition.
        if (h.calculations > 3) CHECK(core.call_work().places - places == (held ? 1u : 0u));
        if (held) {
            ++seen;
            CHECK(held->handle == stop && std::holds_alternative<no::FromOwnerFill>(held->request.anchor));
            CHECK(std::get<no::Stop>(held->request.trigger).price == 0);
            const auto now = h.native_working_request(stop);
            REQUIRE(now);
            CHECK(std::holds_alternative<no::Absolute>(now->definition->request.anchor));
            CHECK(std::get<no::Stop>(now->definition->request.trigger).price == 50);
        }
        held.reset();
        auto child = with(reduce(1, "stop"), no::Stop{});
        child.owner = no::WaitForApplied{put(h, tx(1))};
        child.anchor = no::FromOwnerFill{-50};
        stop = put(h, child);
        if (h.calculations % 3 == 0) held = h.native_working_request(stop)->definition;
        places = core.call_work().places;
    };
    play(host, 20);
    CHECK(seen == 6);
}

// At each turn of a close the program says how many units it has, and is shown there what the
// order says. It hears of no fill. The close trades the lot that is on its roster and waits for
// more. Another lot joins on every third bar. That call looks at the orders itself, so the close
// gets another price behind it, whose words only its turn shows, and one more two bars later.
struct Answering final : NativeStrategyHost {
    mutable std::vector<std::pair<no::DefinitionRef, std::uint64_t>> shown;
    no::CohortHandle roster;
    no::RequestHandle close;
    int bars = 0;

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = NativeStrategyHost::resolve_execution_terms(facts);
        if (facts.target != close) return terms;
        shown.emplace_back(facts.definition, words_of(*facts.definition));
        if (!std::holds_alternative<no::RemainingUnits>(facts.remaining)) terms.units = 100;
        return terms;
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (++bars == 1) roster = cohort_open();
        if (bars % 3 == 1) cohort_add(roster, submit(tx(1)).handle.value());
        if (bars == 1) {
            no::Request all{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "all", ""};
            all.trigger = no::Limit{50};
            all.owner = no::BindCohort{roster};
            close = submit(all).handle.value();
        }
        if (bars % 3 != 2) CHECK(reprice(close, 50 + bars).status == no::ReplaceStatus::Replaced);
        for (const auto& [definition, words] : shown) CHECK(words_of(*definition) == words);
    }
};

void keeps_what_its_turn_has_shown() {
    Answering host;
    play_bars(host, 20);
    CHECK(host.last_error().empty());
    REQUIRE(host.shown.size() > 2);
    CHECK(host.shown.front().first != host.shown.back().first);
}

} // namespace

int main() {
    test("the words of each event", says_the_words_of_its_time);
    test("a journal in a file", reads_the_same_from_the_file);
    test("a row from the bar before", [] { a_kept_row_says_the_old_price(false); });
    test("a row from the bar before a new price", [] { a_kept_row_says_the_old_price(true); });
    test("a definition that was seen", [] { keeps_what_was_seen(false); });
    test("a definition that was seen before a new price", [] { keeps_what_was_seen(true); });
    test("a child that was seen before its price", a_child_keeps_what_was_seen);
    test("an order that its turn has shown", keeps_what_its_turn_has_shown);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
