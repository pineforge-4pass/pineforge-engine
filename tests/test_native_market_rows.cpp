// SPDX-License-Identifier: Apache-2.0
// An order at market that says nothing but its units waits in a short row, as long as no
// order of another kind waits beside it. No program can tell.
//
// Each program runs twice: once as it is, and once with every order given its whole row right
// behind the call that sent it. The state is folded behind every call and at every
// calculation. These values, the events and the closed trades have to be the same.
//
// What a program calls is thrown with dice, from the same start in both runs. Most calls send
// a plain order at market. The others are what a short row has to make way for: a cancel of
// any order, a replace at market and at a price, an order at a price, one of a group, one
// with a rank, one that joins the batch of a waiting one, a child of an order that has yet to
// trade, one taken at once and a cancel of all. They come at a calculation, and in the middle
// of a round when an order has just traded.
#include "native_terms_fixture.hpp"
#include "native_event_rows_fixture.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace r4_test;

namespace {

// The machine alone. It gives a call its short row or its whole one.
struct Alone : order_machine::Machine {
    Alone() : Machine({1, 1, 0}) { start_calculation(100); }
    using Machine::place_sent;
    using Machine::wait_at_market;
    using Machine::write_out;
};

// All that a whole row says. Every field has its name here, so a new one does not compile
// before it is compared as well.
auto every_field(const order_machine::Price& price) {
    const auto& [kind, level, limit] = price;
    return std::tuple(kind, level, limit);
}
auto every_field(const order_machine::Instruction& terms) {
    const auto& [key, lot, from, group, highest, once, funding, account, as_sent, through, batch, call, rank,
                 opened] = terms;
    const auto& [kind, name, subgroup] = group;
    const auto& [at, size] = funding;
    const auto& [open, path] = rank;
    return std::tuple(key, lot, from, kind, name, subgroup, highest, once, at, size, account, as_sent, through,
                      batch, call, open, path, opened);
}
auto every_field(const order_machine::Order::Target& close) {
    const auto& [id, set, closed_by, complete, bound] = *close;
    return std::tuple(close.enters(), close.has_value(), id, set, closed_by, complete, bound);
}
auto every_field(const order_machine::Order& order) {
    const auto& [terms, side, steps, price, close, place, armed, margin, start_ahead, team, first_leg, no_side,
                 lowered, sent, seed, joined, looked, began, spare] = order;
    return std::tuple(every_field(terms), side, steps, every_field(price), every_field(close), place, armed,
                      margin, start_ahead, team, first_leg, no_side, lowered, every_field(sent), seed, joined, looked,
                      began, spare);
}

// A short row that is written out is the whole row that its call would have made, field by
// field. A close of everything is sent as one that has no side yet; at market it has the one
// of its call until its turn.
void as_the_call_makes_it() {
    using Short = order_machine::State::AtMarket;
    using order_machine::Funding;
    using order_machine::Side;
    Alone kept, whole;
    order_machine::Ticket number = 0;
    for (const auto target : {Short::Plain, Short::Entry, Short::All})
        for (const auto at : {Funding::At::Call, Funding::At::Fill, Funding::At::Both})
            for (const auto size : {Funding::Size::Units, Funding::Size::Money}) {
                ++number;
                const auto side = number % 2 ? Side::Buy : Side::Sell;
                const std::uint64_t call = 10 * number;
                const order_machine::Steps units = 1 + number % 3;
                order_machine::Order::Target close;
                if (target == Short::Entry) close = order_machine::Order::Entry{};
                if (target == Short::All) {
                    order_machine::Scope all;
                    all.complete = true;
                    close = all;
                }
                CHECK(kept.wait_at_market(number, call, side, units, target, {at, size}));
                whole.place_sent({number, call, call, {}, {}, order_machine::From::ThisPoint, false, {at, size}},
                                 side, {}, units, std::move(close), target == Short::All, false, 0,
                                 std::nullopt, true);
            }
    REQUIRE(kept.state().at_market.size() == number);
    kept.write_out();
    REQUIRE(kept.state().orders.size() == number && whole.state().orders.size() == number);
    for (std::size_t i = 0; i < number; ++i)
        CHECK(every_field(kept.state().orders[i]) == every_field(whole.state().orders[i]));
}

// An exit can wait for an order that opens, whichever row that one has. It names the order by its number: an exit
// without a name counts on no order that goes by a number before that has traded (docs/order-machine.md, rule 9).
void an_exit_waits_for_it() {
    using order_machine::Price;
    using order_machine::Side;
    for (const bool whole : {false, true}) {
        Alone machine;
        REQUIRE(machine.wait_at_market(1, 1, Side::Buy, 1, order_machine::State::AtMarket::Plain, {}));
        if (whole) machine.write_out();
        machine.protect({{"exit", "exit"}, {order_machine::Name(1)}, QuantityIntent::all(), {{Price::Limit, 110}}});
        CHECK(machine.cover().size() == 1 && machine.orders().size() == 1);
        CHECK(machine.jump(100).size() == 1 && machine.lots().size() == 1);
        CHECK(machine.point(110).size() == 1 && machine.lots().empty());
    }
}

struct Program : r4_terms::TermsHost {
    Program(std::uint64_t dice, bool whole) : whole(whole), dice(dice) {
        resolver = [](const NativeExecutionTermsFacts& facts) {
            no::ExecutionTerms terms{facts.default_resolved_price, std::nullopt, no::OpeningShape::Transact};
            const auto* sized = std::get_if<no::HostSized>(&facts.definition->request.intent);
            if (sized && (sized->kind == no::HostSizedKind::Open || facts.scope_exposure_units > 0))
                terms.units = 1.0;
            return terms;
        };
    }

    const order_machine::State& queue() { return NativeExecutionConsumer::bound(*this).orders_->state(); }

    // Behind every call.
    void look() {
        if (!queue().at_market.empty()) {
            ++short_rows;
            if (whole) NativeExecutionConsumer::bound(*this).orders_->machine_.write_out();
        }
        states.push_back(native_continuation_hash());
    }

    std::uint64_t roll(std::uint64_t sides) {
        dice ^= dice << 13;
        dice ^= dice >> 7;
        dice ^= dice << 17;
        return dice % sides;
    }

    // An order at market of any size, that opens, turns or closes.
    no::Request plain() {
        const double units = 1.0 + static_cast<double>(roll(3));
        const bool buys = roll(2);
        const auto side = buys ? no::Side::Long : no::Side::Short;
        switch (roll(9)) {
        case 0: return flat();
        case 1: return reduce(units);
        case 2: return {no::Reduce{no::ScopeFraction{0.5}}, "half", ""};
        case 3: return r4_terms::reverse(buys ? units : -units);
        case 4: return {no::Sized{side, no::CashValue{250}}, "cash", ""};
        case 5: return r4_terms::host_open(side);
        case 6: return r4_terms::host_close();
        default: return tx(buys ? units : -units);
        }
    }

    // One of the last orders sent. It can have traded.
    no::RequestHandle any() { return sent[sent.size() - 1 - roll(std::min<std::size_t>(sent.size(), 4))]; }

    template<class Result>
    void heard(const Result& result, const std::optional<no::RequestHandle>& order) {
        if (order) {
            sent.push_back(*order);
            last_call = result.event_ordinal;
        }
        look();
    }

    void act(double price) {
        auto request = plain();
        const no::Limit near{price - 2 + static_cast<double>(roll(5))};
        switch (roll(18)) {
        case 0: request.trigger = near; break;
        case 1:
            request.group = no::Member{1, static_cast<std::int64_t>(roll(3)),
                                       roll(2) ? no::GroupEffect::Cancel : no::GroupEffect::Reduce};
            break;
        case 2: request.fill_priority = {1 + roll(3), 1 + roll(3)}; break;
        case 3: request.batch = last_call; break;
        case 4:
            if (sent.empty()) break;
            request = reduce(1, "child");
            request.owner = no::WaitForApplied{any()};
            if (roll(2)) request.trigger = near;
            break;
        case 5:
        case 6:
            if (!sent.empty()) cancel(any());
            return look();
        case 7:
        case 8: {
            if (sent.empty()) return;
            if (roll(2)) request.trigger = near;
            const auto moved = replace(any(), request);
            return heard(moved, moved.successor);
        }
        case 9: {
            const auto taken = submit(request);
            heard(taken, taken.handle);
            if (taken.handle) execute_current(command(*taken.handle));
            return look();
        }
        case 10:
            cancel_all();
            return look();
        default: break;
        }
        const auto accepted = submit(request);
        heard(accepted, accepted.handle);
    }

    const bool whole;
    std::uint64_t dice;
    std::vector<no::RequestHandle> sent;
    std::uint64_t last_call = 0;
    std::vector<std::uint64_t> states;
    int short_rows = 0; // so many calls left one behind
};

NativeRunSpec setup(NativeCloseExecution when) {
    auto s = spec("market-rows");
    s.close_execution = when;
    s.quantity_grid = 1;
    s.initial_capital = 3000; // for about 30 units: the account refuses some of the orders
    s.initial_margin_fraction = 1;
    return s;
}

void walk(Program& program, const NativeRunSpec& s, int length) {
    std::vector<Bar> bars;
    for (int i = 0; i < length; ++i) {
        const double open = 100 + i * 7 % 5, close = 100 + i * 3 % 7;
        bars.push_back({open, std::max(open, close) + 1, std::min(open, close) - 1, close, 1,
                        T + std::int64_t{i} * 60000});
    }
    REQUIRE(program.configure_native(s).status == NativeSetupStatus::Applied);
    program.run(bars.data(), length);
}

void nobody_can_tell(std::uint64_t dice, NativeCloseExecution when) {
    Program kept(dice, false), whole(dice, true);
    for (Program* program : {&kept, &whole}) {
        program->calculation = [program](Host& h) {
            program->look();
            const double price = 100 + (h.calculations - 1) * 3 % 7; // the close
            for (auto calls = 1 + program->roll(4); calls; --calls) program->act(price);
        };
        program->notification = [program](Host& h, const no::ExecutionAppliedEvent& fill) {
            program->look();
            // An order taken at once is told inside the call that takes it.
            if (h.depth == 1 && !program->roll(4)) program->act(fill.resolved_price);
        };
        walk(*program, setup(when), 200);
        CHECK(program->last_error().empty());
        CHECK(program->native_state().kind == NativeLifecycleKind::Completed);
    }
    const auto a = event_rows::record(kept.native_events(0));
    const auto b = event_rows::record(whole.native_events(0));
    std::printf("%s, dice %llu: %zu states, %llu events, %zu fills, %zu trades, short rows behind %d calls\n",
                scenario, static_cast<unsigned long long>(dice), kept.states.size(),
                static_cast<unsigned long long>(a.rows), kept.notified.size(), kept.rows().size(),
                kept.short_rows);
    const auto same = std::mismatch(kept.states.begin(), kept.states.end(),
                                    whole.states.begin(), whole.states.end());
    if (same.first != kept.states.end())
        std::printf(" the first other state is number %td\n", same.first - kept.states.begin());
    CHECK(kept.states == whole.states);
    CHECK(a.rows == b.rows && a.digest == b.digest);
    CHECK(kept.broker_state_hash() == whole.broker_state_hash());
    CHECK(kept.short_rows > 0 && !kept.rows().empty());
}

// A close and an opening on every bar have no whole row. A limit beside them brings all of
// them theirs, in the places they have, and once these have left the next two are short again.
void a_turn_needs_no_whole_row(NativeCloseExecution when) {
    Program program(1, false);
    program.calculation = [&](Host& h) {
        const auto& queue = program.queue();
        CHECK(queue.orders.empty() && queue.at_market.empty());
        put(h, flat());
        const auto opening = put(h, tx(h.calculations % 2 ? 1 : -1));
        CHECK(queue.orders.empty());
        REQUIRE(queue.at_market.size() == 2);
        const auto place = queue.at_market.back().place;
        CHECK(queue.at_market.back().number == opening.incarnation && queue.at_market.front().place < place);
        if (h.calculations != 5) return;
        auto far = tx(1, "far");
        far.trigger = no::Limit{10};
        const auto limit = put(h, far);
        CHECK(queue.at_market.empty());
        REQUIRE(queue.orders.size() == 3);
        CHECK(queue.orders[1].place == place);
        REQUIRE(h.cancel(limit).status == no::CancelStatus::Cancelled);
        CHECK(queue.at_market.empty() && queue.orders.size() == 2);
    };
    walk(program, setup(when), 12);
    CHECK(program.last_error().empty());
    // The first close finds nothing to close. The last bar's orders find no open.
    const std::size_t turns = when == NativeCloseExecution::AfterCalculation ? 12 : 11;
    CHECK(program.notified.size() == 2 * turns - 1);
}

// They count for the cap like any others, and one too many ends the run with the same words.
void one_too_many() {
    std::string said[2];
    for (const bool whole : {false, true}) {
        Program program(1, whole);
        program.calculation = [&](Host& h) {
            put(h, tx(1));
            program.look();
            put(h, tx(1));
            program.look();
            h.submit(tx(1));
        };
        auto s = setup(NativeCloseExecution::NextEligiblePoint);
        s.max_unfilled_orders = 2;
        walk(program, s, 3);
        said[whole] = program.last_error();
        CHECK(program.short_rows == (whole ? 1 : 2));
    }
    CHECK(said[0].find("max_unfilled_orders") != std::string::npos);
    CHECK(said[0] == said[1]);
}

} // namespace

int main() {
    for (const auto when : {NativeCloseExecution::NextEligiblePoint, NativeCloseExecution::AfterCalculation}) {
        const bool now = when == NativeCloseExecution::AfterCalculation;
        test(now ? "a turn at the close" : "a turn at the open", [&] { a_turn_needs_no_whole_row(when); });
        for (std::uint64_t dice = 1; dice <= 8; ++dice)
            test(now ? "at the close" : "at the open", [&] { nobody_can_tell(dice, when); });
    }
    test("one too many", one_too_many);
    test("as the call makes it", as_the_call_makes_it);
    test("an exit waits for it", an_exit_waits_for_it);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
