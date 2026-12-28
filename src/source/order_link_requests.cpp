// SPDX-License-Identifier: Apache-2.0
// The native orders that a host sends beside its script. They stand in the script's machine and
// move its account. The walk over the bar gives them their turns, the driver decides there, and
// their fills are written like those of the script's calls.
#include "order_link_run.hpp"
#include "pine_host_reads.hpp"
#include "../native_execution_consumer.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::source {
namespace {
using order_machine::Lot;
using order_machine::Order;
using order_machine::Price;
using order_machine::Scope;
using order_machine::Steps;
using order_machine::Ticket;

// One of the script's orders in the words of a request.
NativeWorkingRequest as_request(const OrderLink::StandingOrder& order, const native_order::RequestHandle& handle,
                                double tick) {
    using namespace native_order;
    auto definition = std::make_shared<RequestDefinition>();
    definition->handle = handle;
    auto& request = definition->request;
    request.label = std::string(order.id);
    request.comment = std::string(order.comment);
    request.call_ordinal = handle.incarnation;
    request.intent = Transact{order.buy ? order.units : -order.units};
    NativeWorkingRequest row;
    row.remaining = RemainingProjectionUnits{order.units};
    const bool limit = !std::isnan(order.limit), stop = !std::isnan(order.stop);
    if (limit && stop) {
        request.trigger = StopLimit{order.stop, order.limit};
        row.trigger_state = StopLimitPending{};
    } else if (limit) {
        request.trigger = Limit{order.limit};
        row.trigger_state = LimitReady{};
    } else if (stop) {
        request.trigger = Stop{order.stop};
        row.trigger_state = StopIdle{};
    } else if (!std::isnan(order.activation)) {
        request.trigger = Trail{order.trail_offset * tick, order.activation};
        row.trigger_state = TrailWaitArm{};
    }
    row.definition = std::move(definition);
    return row;
}

const native_order::WorkingRequestCore& journal_of(const PineStrategyHost& host) {
    return NativeExecutionConsumer::bound(host).request_core();
}

// What has just armed this child: a fill of the walk, or one that its host has traded at once. A
// child that is sent anew is an order like any other.
enum class Armed { No, OnTheWalk, AtOnce };
Armed armed(const native_order::LiveRequest& live) {
    using namespace native_order;
    const auto by = [&](const EventId& cause, const MatchCursor& at) {
        if (live.birth().acceptance_ordinal > cause.ordinal) return Armed::No;
        return at.point.provenance == NativePriceProvenance::CurrentExecution ? Armed::AtOnce : Armed::OnTheWalk;
    };
    if (!std::holds_alternative<WaitForApplied>(live.request().owner)) return Armed::No;
    if (const auto* lot = std::get_if<OpeningClose>(&live.authority)) {
        const auto* fill = std::get_if<EnrollmentFromApplied>(&lot->enrollment);
        return fill ? by(fill->cause, fill->cursor) : Armed::No;
    }
    const auto* book = std::get_if<BookClose>(&live.authority);
    return book ? by(book->binding_event, book->binding_cursor) : Armed::No;
}

} // namespace

// The walk comes to an order of either kind.

void OrderLink::Run::at_turn(const Order& order, double raw, double price,
                             const order_machine::Machine::Preferred& first,
                             const order_machine::Machine::Take& take, std::size_t) {
    const bool own = requested(order.terms);
    if (calls.begun) calls.turn = std::max(calls.turn.value_or(0), order.terms.batch);
    requests.shows(raw);
    // Of all others only the account's can belong to a batch of the host's, and these are closes.
    if (!requests.whole_batch)
        requests.whole_batch = own || ((order.margin || order.close) && requests.wait_in(order.terms.batch));
    if (own) return requests.give_turn(order.terms, &order, raw, price, &take);
    requests.tell_starts();
    if (!order.steps) return;
    // An order of the script trades as it was sent.
    if (!machine.follows(order)) return take_in(take(order.steps, price, first, order.terms.highest, {}));
    // What the program has called since this round began gets the size that it would have behind this fill.
    std::optional<order_machine::Fill> fill;
    machine.trade_first([&] {
        return !fill.emplace(take(order.steps, price, first, order.terms.highest, {})).refused;
    }, [&](const Order& close) { return for_all(close); }, /*here=*/&order);
    take_in(*fill);
}

bool OrderLink::Run::for_all(const Order& close) const {
    const auto call = machine.placement(close).origin;
    return std::isnan(call.requested_units) && std::isnan(call.requested_percent);
}

void OrderLink::Run::closed_nothing(const order_machine::Instruction& terms, Ticket place, double at, bool turn) {
    if (!requested(terms)) return;
    requests.hears->closed_nothing(terms, place, at, turn);
    // It ends ahead of whatever has a turn behind it.
    if (turn && requests.link->has_news()) requests.give_turn(terms, nullptr, at, at, nullptr);
}

bool OrderLink::Run::Requests::at_corner() const {
    return run.host.config_.calc_on_every_history_tick && run.on_the_way()
        && run.machine.state().here == run.destination;
}

bool OrderLink::Run::Requests::market_trades() const {
    return run.host.scheduler_.input_is_observed_ticks() || at_corner() || run.at_point;
}

bool OrderLink::Run::Requests::takes(const Order& order) const {
    const auto& terms = order.terms;
    const bool prints = run.host.scheduler_.input_is_observed_ticks();
    if (order.price.kind == Price::Market) {
        // One that has come since this price was reached waits for the next one. A child that is armed
        // there trades there, too.
        if (!market_trades() || (!at_corner() && order.place > before_round
                                 && terms.from != order_machine::From::ThisPoint)) return false;
    } else if (prints) {
        // What came at the last one waits for the next, but for a child that sees the price of its entry. So does a
        // trail that goes on for another one and runs from its call on.
        if (sent_here(order) && !run.machine.sees_opening(terms).value_or(false)) return false;
    } else if (run.closing || (run.at_point && sent_here(order))) {
        // Behind the closing calculation one at a price waits for the next opening. One that was sent at an
        // opening, or at a close of the chart's own, has its turn where the next stretch begins.
        return false;
    } else if (sent_on_way(order)) {
        // A trail without a start has no price to come to. The way has to come to that of any other behind its call.
        const auto level = met_at(order);
        if (!level || (std::isfinite(*level)
                       && (!stands_at(*level) || run.machine.first_place(order.place) > before_halt))) return false;
        // Nor has its limit seen the price at which its stop is met.
        if (order.armed && run.machine.first_place(order.place) != order.place) return false;
    }
    return link->time_has_come(order, run.point_of(terms).effective_time_ms);
}

// One that this price has armed or moved is as old as its request.
bool OrderLink::Run::Requests::sent_here(const Order& order) const {
    const auto& journal = journal_of(run.host);
    return order.place > before_round
        && journal.place_in_book({journal.identity(), order.terms.key.number()}) > before_round;
}

// Has the path come to this level?
bool OrderLink::Run::Requests::stands_at(double level) const {
    const auto& desk = run.machine;
    return desk.tick_or_price(level) == desk.tick_or_price(desk.state().here);
}

// The price at which one that was sent on the way has its turn there. A limit that needs extra ticks has none
// on a way back, until that way ends.
std::optional<double> OrderLink::Run::Requests::met_at(const Order& order) const {
    const auto& desk = run.machine;
    if (!order.has_side()) return order.sent.level;
    const auto due = desk.due_at(order);
    const bool rises = run.destination > run.so_far.close, back = due.reached_above(order.side) != rises;
    if (back && due.kind == Price::Limit && desk.limit_distance(order.terms) != 0
        && desk.state().here != run.destination) return {};
    return due.level;
}

// A child that sees the price at which it has been armed has its turn there. All others have not
// seen where they were sent. A stop-limit whose stop is met on the way takes another place there, and is
// as old as its request. A trail that runs goes with the path.
bool OrderLink::Run::Requests::sent_on_way(const Order& order) const {
    if (order.price.kind == Price::Market || (order.armed && order.price.kind != Price::StopLimit)) return false;
    // The way from an opening begins with the round behind it, where Run::phase still names the opening.
    const bool way = !run.closing && !run.at_point && !run.host.scheduler_.input_is_observed_ticks();
    if (!requested(order.terms) || !way || run.machine.first_place(order.place) <= before_way) return false;
    const auto sees = run.machine.sees_opening(order.terms);
    if (sees || !order.armed) return !sees.value_or(false);
    const auto& journal = journal_of(run.host);
    return journal.place_in_book({journal.identity(), order.terms.key.number()}) > before_way;
}

// A trail without a start begins with this price. If the way leaves its stop there, it has its turn ahead of
// the closes sent behind it, and these get at the next look what it has left. No other has a turn here. A
// close that finds nothing never gets what another order opens later on. One that was sent before the way of a bar
// has had its look in the last round, but for a lot that the host has bought at once behind that.
void OrderLink::Run::Requests::meet_lots(std::optional<double> onward) {
    auto& desk = run.machine;
    if (!in_turn || desk.state().tail <= before_way) return;
    const bool goes_on = onward && run.on_the_way();
    desk.take_sides([this, goes_on](const Order& order) {
        if (!order.has_side()) return sent_on_way(order) || (goes_on && requested(order.terms) && takes(order));
        return order.price.kind == Price::Trail && requested(order.terms) && takes(order);
    }, onward);
    for (const auto& order : desk.orders())
        if (order.price.kind == Price::Trail && order.has_side() && std::isnan(order.sent.level)
            && sent_on_way(order)) desk.start_trail(order.place, desk.state().here);
    tell_starts(); // ahead of whatever has its turn farther on
}

void OrderLink::Run::Requests::counts_lots() {
    if (in_turn) run.machine.counts_every_lot(run.host.scheduler_.input_is_observed_ticks());
}

void OrderLink::Run::Requests::bind_trails() {
    if (!in_turn || run.host.scheduler_.input_is_observed_ticks()) return;
    run.machine.bind_trails([this](const Order& order) { return takes(order); });
}

void OrderLink::Run::Requests::show_trails() {
    if (!in_turn || run.host.scheduler_.input_is_observed_ticks()) return;
    bind_trails();
    run.machine.show_new(run.machine.state().here);
    run.machine.stops_to_back();
}

void OrderLink::Run::Requests::opens() {
    before_round = run.machine.state().tail;
    if (in_turn) counted = {journal_of(run.host).last_ordinal(), before_round};
}

bool OrderLink::Run::Requests::begins() {
    show_trails();
    const std::pair now{journal_of(run.host).last_ordinal(), run.machine.state().tail};
    return std::exchange(counted, now) != now;
}

bool OrderLink::Run::Requests::sent() {
    const auto since = std::exchange(unsent, journal_of(run.host).last_incarnation() + 1);
    return NativeExecutionConsumer::bound(run.host).was_sent(since);
}

void OrderLink::Run::Requests::shows(double price) {
    if (std::exchange(first_turn, false)) run.machine.show_new(price);
}

std::optional<double> OrderLink::Run::Requests::halts_at(double to) {
    auto& desk = run.machine;
    std::optional<double> nearest;
    const double here = desk.state().here;
    const auto comes_to = [&](double level) {
        const double end = nearest.value_or(to);
        if (to > here ? here < level && level < end : end < level && level < here) nearest = level;
    };
    // The start of a trail that runs already, too: the way comes there for the first time (halted()).
    desk.each_trail([&](const Order& order) {
        if (order.start_ahead && order.has_side()) comes_to(desk.start_of(order, /*falls=*/to < here));
    });
    if (desk.state().tail <= before_way) return nearest;
    meet_lots(to);
    for (const auto& order : desk.orders()) {
        if (!sent_on_way(order) || !order.has_side()) continue;
        if (const auto met = met_at(order)) comes_to(desk.tick_or_price(*met));
    }
    return nearest;
}

// The account looks there as at the start of an exit's trail, and what it has waiting trades in one more round. At a
// single trade the trails have seen that trade itself.
bool OrderLink::Run::halted(double) {
    requests.before_halt = 0;
    const auto start = machine.comes_to_start(/*shows=*/!host.scheduler_.input_is_observed_ticks());
    if (start) machine.look(*start);
    return start.has_value();
}

bool OrderLink::Run::Requests::wait_in(std::uint64_t batch) const {
    const auto one = [&](const Order& order) { return requested(order.terms) && order.terms.batch == batch; };
    bool found = false;
    run.machine.each_collected([&](const Order& order) { found = found || one(order); });
    // One that this price hasn't reached has no turn here.
    const auto reached = [&](const Order& order) {
        return run.machine.due_at(order).reached(order.side, run.machine.state().here, run.market.tick);
    };
    const auto& orders = run.machine.orders();
    return found || std::any_of(orders.begin(), orders.end(), [&](const Order& order) {
        return one(order) && run.machine.can_trade(order, reached);
    });
}

// The row of a script's fill says where the way stands. A limit that needs some ticks more has traded at its
// own price then. At a print nobody has traded there.
double OrderLink::Run::Requests::traded_at(double raw) const {
    const bool at_level = told && !run.host.scheduler_.input_is_observed_ticks()
        && told->price_order.kind == Price::Limit && told->raw_price == told->price_order.level;
    return at_level ? told->raw_price : raw;
}

void OrderLink::Run::Requests::tell_turns() {
    NativeExecutionConsumer::bound(run.host).tell_turns(run.host, run.bar.index);
}

void OrderLink::Run::Requests::give_turn(const order_machine::Instruction& terms, const Order* order,
                                         double raw, double price, const order_machine::Machine::Take* take) {
    auto& consumer = NativeExecutionConsumer::bound(run.host);
    const auto at = run.point_of(terms);
    const bool way = run.on_the_way();
    const auto* current = consumer.current_point();
    const double print = current && at.provenance == NativePriceProvenance::ObservedPrint ? current->price
        : way ? run.destination : raw;
    consumer.take_turn(run.host, {at, print, run.so_far.close, way}, order, raw, price, take);
    run.make_calls_again();
    if (!requested(terms) && !whole_batch) tell_turns(); // a request's turn is told behind its batch
}

void OrderLink::Run::Requests::tell_starts() {
    if (!in_turn || !link->has_news()) return;
    const double here = run.machine.state().here;
    shows(here); // a stop that is met at a halt has had a turn there, also if nobody has traded
    give_turn({}, nullptr, here, here, nullptr);
}

void OrderLink::Run::Requests::tell_trades() {
    NativeExecutionConsumer::bound(run.host).tell_settled(run.host, run.bar.index);
}

void OrderLink::Run::Requests::calculation_begins() {
    before_calculation = journal_of(run.host).last_ordinal();
}

// The host sends an order.

void OrderLink::Run::Requests::catch_up() {
    if (in_turn) return;
    // What has traded before the host's first word is told first.
    run.walk.tell_rest();
    run.walk.ask();
    run.calls.kept = true;
    if (!std::exchange(in_turn, true)) arrived(); // all that it sends is newer than what stands here
    run.machine.halts_at_starts = true; // an exit's trail doesn't ask for this, only one that is an order
    counts_lots();
    // From here on each fill is written before the next one trades.
    run.host.bind_trade_account(run.account, run.machine, false, run.even_at_zero());
}

Ticket OrderLink::Run::Requests::called(Ticket next) {
    catch_up();
    // One count numbers all that stands here, and a place comes behind the number of its request.
    const auto number = std::max(next, run.machine.state().tail + 1);
    while (run.machine.state().tail < number)
        if (!run.machine.reserve_ticket())
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {}, "order identity exhausted");
    return number;
}

// Behind the last price of a bar, and at a print, the script calculates at the time of the driver. A
// calculation before that stands on the way of the bar, and what the host sends there has the time of
// that way, so it has its turn on the rest of it.
std::int64_t OrderLink::Run::Requests::time_of_call(std::int64_t driver) const {
    const bool way = run.script && !run.closing && !run.host.scheduler_.input_is_observed_ticks();
    return way ? run.bar.time_ms : driver;
}

void OrderLink::Run::Requests::takes_place(Turn& turn, const native_order::LiveRequest& live) const {
    turn.call = 0; // only the journal says how old a request is
    turn.as_sent = true; // the calls of the script count in ticks, a request doesn't
    // The batches of the host and of the script are counted together. A batch that the request
    // names lives as long as one of its orders waits.
    turn.batch = live.priority();
    const auto batch_of = [](const native_order::LiveRequest& of) {
        const auto named = of.request().batch;
        return named ? named : of.birth().acceptance_ordinal;
    };
    if (live.request().batch) {
        const auto& journal = journal_of(run.host);
        for (const auto& order : run.machine.orders()) {
            const auto number = order.terms.key.number();
            if (!number || number == live.handle().incarnation) continue;
            const auto* other = journal.find_live({journal.identity(), number});
            if (!other || batch_of(*other) != live.request().batch) continue;
            turn.batch = order.terms.batch;
            break;
        }
    }
    // An order at market waits for the next opening, as those of the script do. A child has its
    // turn where the walk has armed it, one at market only where such an order trades. Behind an
    // entry that has traded on the way it waits as well. At a corner it trades behind its entry also
    // if it doesn't see that price.
    const auto by = armed(live);
    const bool market = std::holds_alternative<native_order::Market>(live.request().trigger);
    if (by == Armed::No || (market && (by == Armed::AtOnce || !market_trades())))
        turn.from = order_machine::From::NextPoint;
    else if (market && at_corner()) turn.from = order_machine::From::ThisPoint;
}

void OrderLink::Run::Requests::placed(const native_order::LiveRequest& live) {
    // What the script calls from here on comes behind it, also while it waits for its entry and
    // has no place yet. No call counts on it before it trades.
    run.machine.batch = std::max(run.machine.state().tail, live.priority() + 1);
}

void OrderLink::Run::Requests::waits_for(Scope& scope) const {
    // The list of the trades knows which lots are left, and says when the last one has gone
    // (NativeOrderLink::lost_openings). So such a close waits like one of all that is held.
    if (!scope.complete) return; // it can still gain a lot
    scope.id = order_machine::Name();
    scope.set.reset();
}

std::shared_ptr<order_machine::Openings> OrderLink::Run::Requests::open_roster() const {
    auto roster = std::make_shared<order_machine::Openings>();
    roster->elsewhere = true;
    return roster;
}

void OrderLink::Run::Requests::traded_at_once() {
    // One that has found nothing has begun the book anew all the same (Machine::trade_at_once).
    run.take_calls_back();
    // Behind a round the next calculation starts a book of its own. In one it goes on with this.
    if (!run.machine.in_round()) run.machine.play_waiting();
    run.make_calls_again();
}

// The script's calls on the position that an order of the host has left (Calls).

#ifndef NDEBUG
// Is each row there again, and no other, with its number, its units and its price? What a price has done to one since
// then stays with it: a trail goes on, and a stop-limit that has met its stop is armed. So does the sleep into which a
// close of the account's has put an exit, as long as that one waits (`account_closes`).
bool OrderLink::Run::as_before(const JournalDesk::Stood& then, const JournalDesk::Stood& now, bool account_closes) {
    if (then.step != now.step) return true; // an order that has come since then has given the book another unit
    const auto all_of = [](const auto& a, const auto& b, const auto& same) {
        return std::equal(a.begin(), a.end(), b.begin(), b.end(), same);
    };
    const auto same_number = [](double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); };
    const auto same_origin = [&](const auto& a, const auto& b) {
        const auto& x = a.origin;
        const auto& y = b.origin;
        return a.sender == b.sender
            && x.bar == y.bar && x.position_side == y.position_side && x.position_cycle_seq == y.position_cycle_seq
            && same_number(x.equity, y.equity) && same_number(x.mark, y.mark) && same_number(x.rate, y.rate)
            && same_number(x.requested_units, y.requested_units) && same_number(x.frozen_units, y.frozen_units)
            && same_number(x.granted_units, y.granted_units) && same_number(x.carry, y.carry)
            && x.close_only == y.close_only && same_number(x.sizing_price, y.sizing_price)
            && same_number(x.requested_percent, y.requested_percent);
    };
    const auto same_label = [&](const auto& a, const auto& b) {
        return a.first == b.first && same_origin(a.second, b.second);
    };
    const auto same_leg = [&](const order_machine::Leg& a, const order_machine::Leg& b) {
        return a.kind == b.kind && same_number(a.level, b.level) && a.client_terms == b.client_terms;
    };
    const auto same_price = [](const order_machine::Working& a, const order_machine::Working& b) {
        return a.kind == b.kind && a.level == b.level && a.leg == b.leg && a.place == b.place && a.steps == b.steps
            && a.client_terms == b.client_terms && a.reservation == b.reservation && a.last_call == b.last_call;
    };
    const auto same_exit = [&](const order_machine::Exit& a, const order_machine::Exit& b) {
        const bool by_account = account_closes && b.asleep && !a.asleep;
        return a.number == b.number && a.cover == b.cover && a.plan == b.plan && a.made == b.made
            && (a.asleep == b.asleep || by_account) && all_of(a.legs, b.legs, same_leg)
            && (a.trail.place || by_account || all_of(a.work, b.work, same_price));
    };
    // An order that has met its stop has a new ticket where it stands (arm_limit()), and put_back() lays the rows by their
    // tickets. A turn goes by the ticket, so their sequence says nothing here: each order is asked for by itself.
    const auto label = [&](const auto& labels, order_machine::Ticket place) {
        return std::find_if(labels.begin(), labels.end(), [&](const auto& row) { return row.first == place; });
    };
    const auto stands = [&](const order_machine::Order& a) {
        const auto b = std::find_if(now.orders.begin(), now.orders.end(), [&](const order_machine::Order& order) {
            return order.place == a.place
                || (order.terms.key == a.terms.key && order.armed && !a.armed && order.place > a.place);
        });
        if (b == now.orders.end()) return false;
        const auto x = label(then.order_labels, a.place), y = label(now.order_labels, b->place);
        const bool labelled = x != then.order_labels.end();
        return a.terms.key == b->terms.key && a.terms.batch == b->terms.batch && a.steps == b->steps
            && a.lowered == b->lowered && same_number(a.sent.level, b->sent.level)
            && labelled == (y != now.order_labels.end()) && (!labelled || same_origin(x->second, y->second));
    };
    return then.orders.size() == now.orders.size() && std::all_of(then.orders.begin(), then.orders.end(), stands)
        && all_of(then.calls, now.calls, [&](const order_machine::Cover& a, const order_machine::Cover& b) {
               return a.number == b.number && a.terms.key == b.terms.key && a.scope.id == b.scope.id
                   && a.waiting == b.waiting && all_of(a.legs, b.legs, same_leg);
           })
        && all_of(then.lots, now.lots, [&](const auto& a, const auto& b) {
               return a.lot == b.lot && all_of(a.exits, b.exits, same_exit);
           })
        && all_of(then.call_labels, now.call_labels, same_label)
        && all_of(then.exit_labels, now.exit_labels, [&](const auto& a, const auto& b) {
               return same_label(a, b) && a.second.work == b.second.work;
           });
}
#endif

void OrderLink::Run::begin_calls() {
#ifndef NDEBUG
    machine.note(calls.all);
#endif
    machine.begin_changes(calls.before);
    calls.used = 0;
    calls.same.clear();
    calls.letters.clear();
    calls.declared.clear();
    calls.turn.reset();
    calls.looked = calls.lost = false;
    calls.here = machine.state().here;
    calls.price = here;
    calls.rate = rate;
    const auto* const point = detail::callback_point(host);
    calls.bar = point ? point->decision.coordinate.input_interval_index : bar.index;
    calls.begun = true;
}

OrderLink::Run::Calls::Call& OrderLink::Run::keep_call(Calls::Door door,
                                                       std::initializer_list<const std::string*> texts) {
    // Give the first calculation room for several calls. A converted run and a
    // renewal recorded entirely in the machine do not need this storage.
    if (calls.used == calls.made.size()) {
        if (!calls.made.capacity()) {
            calls.made.reserve(8);
            calls.letters.reserve(128);
        }
        calls.made.emplace_back();
    }
    auto& call = calls.made[calls.used];
    call.moment.reset();
    call.thrown = call.has_step = false;
    call.door = door;
    auto own = call.texts.begin();
    for (const auto* const text : texts) {
        own->at = static_cast<std::uint32_t>(calls.letters.size());
        own->size = text ? static_cast<std::uint32_t>(text->size()) : Calls::Call::Text::none;
        if (text && !text->empty()) calls.letters.append(text->data(), text->size());
        ++own;
    }
    call.steps = calls.before.steps.size();
    call.declared = calls.declared.empty() ? 0 : calls.declared.size() - 1;
    call.batch = machine.batch;
    call.bar = calls.bar;
    return call;
}

void OrderLink::Run::write_steps(Calls::Repeated said) {
    const double price = order_action::nearest_tick(calls.price, market.tick, 0, market.unit).mark;
    const pine::orders::Moment moment{price, account.equity(price), calls.rate};
    Calls::Rows<Calls::Call> all;
    all.reserve(calls.made.size() + said.size());
    std::size_t step = 0;
    const auto write_until = [&](std::size_t end) {
        for (; step < end; ++step) {
            auto& call = all.emplace_back();
            call.door = Calls::Door::SameExit;
            call.place = calls.same.size();
            calls.same.push_back(std::move(*said[step]));
            for (std::size_t i = 1; i < calls.declared.size() && calls.declared[i].steps <= step; ++i) call.declared = i;
            call.batch = calls.before.steps[step].batch;
            call.bar = calls.bar;
        }
    };
    for (auto& call : calls.made) {
        write_until(call.steps);
        step += call.has_step;
        all.push_back(std::move(call));
    }
    write_until(said.size());
    for (auto& call : all)
        if (!call.moment) call.moment = moment;
    for (auto& row : calls.declared) row.steps = 0; // all calls until here have a row
    calls.made = std::move(all);
    calls.used = calls.made.size();
}

void OrderLink::Run::take_calls_back() {
    if (calls.taken_back || !calls.begun || calls.lost) return;
    // Has the account sent an order since then? Then what waits is measured as it stands (trade_first).
    if (!machine.account_as(calls.before)) return;
    if (calls.used < calls.made.size()) calls.made.resize(calls.used);
    // Those ahead of it have had their turn, and what they have sent waits on.
    const auto waits = [&](const auto& call) { return !calls.turn || call.batch > *calls.turn; };
    const auto& steps = calls.before.steps;
    bool any = false;
    std::size_t next = 0; // of the steps. That of a call with a row is asked by its row.
    const auto ask_until = [&](std::size_t end) {
        for (; next < end; ++next) any = any || waits(steps[next]);
    };
    for (const auto& call : calls.made) {
        ask_until(call.steps);
        next += call.has_step;
        any = any || waits(call);
    }
    ask_until(steps.size());
    if (!any) return;
    calls.waited.clear();
    for (const auto& order : machine.orders())
        if (!order.margin && !order.close && !requested(order.terms))
            calls.waited.push_back({order.terms.key, order.place});
    calls.previous = machine.state().tail;
    calls.taken_back = true;
    Calls::Repeated said(steps.size());
    machine.go_back(calls.before, [&](std::size_t step, JournalDesk::SameExit&& words) { said[step] = std::move(words); });
#ifndef NDEBUG
    JournalDesk::Stood now;
    machine.note(now);
    assert(as_before(calls.all, now, machine.account_close_waits()));
#endif
    write_steps(std::move(said));
    const auto first = std::find_if(calls.made.begin(), calls.made.end(), waits);
    make_again(0, static_cast<std::size_t>(first - calls.made.begin()));
    calls.made.erase(calls.made.begin(), first);
    calls.used = calls.made.size();
}

void OrderLink::Run::make_again(std::size_t from, std::size_t to) {
    if (from == to) return;
    struct Now {
        Run& run;
        const pine::orders::Settings settings = run.settings;
        const pine::orders::RiskLimits limits = run.risk.limits();
        ~Now() {
            run.settings = settings;
            run.risk.declare(limits);
            run.machine.had_batch.reset();
            run.machine.changes_ = nullptr;
            run.calls.again = nullptr;
        }
    } now{*this};
    machine.call_anew(calls.here, calls.looked, [&] {
        for (; from != to; ++from) {
            auto& call = calls.made[from];
            calls.again = &call;
            if (!calls.declared.empty()) {
                settings = calls.declared[call.declared].settings;
                risk.declare(calls.declared[call.declared].limits);
            }
            machine.had_batch = call.batch;
            call.steps = calls.before.steps.size();
            try {
                make(call);
            } catch (const std::exception&) {
                if (!call.thrown) throw;
            }
            call.has_step = calls.before.steps.size() != call.steps;
        }
        machine.changes_ = nullptr; // the look behind them is no call
    });
}

void OrderLink::Run::make_calls_again() {
    if (!std::exchange(calls.taken_back, false)) return;
#ifndef NDEBUG
    machine.note(calls.all);
#endif
    machine.begin_changes(calls.before);
    machine.changes_ = &calls.before;
    // For the calls that the script still makes in this calculation. These here have their own.
    calls.price = here;
    calls.rate = rate;
    make_again(0, calls.made.size());
    calls.made_again = true;
    auto& accepted = machine.accepted_orders;
    accepted.cancelled();
    // In the journal an order that is called again under its id is the same one.
    auto& consumer = NativeExecutionConsumer::bound(host);
    if (!consumer.running()) return;
    for (const auto& order : machine.orders()) {
        if (order.margin || order.close || requested(order.terms)) continue;
        const auto same = std::find_if(calls.waited.begin(), calls.waited.end(),
            [&](const Calls::Waited& old) { return old.place && old.id == order.terms.key; });
        const auto old = same == calls.waited.end() ? 0 : std::exchange(same->place, 0);
        if (old == order.place) continue;
        NativeExecutionConsumer::OrderSource source{};
        if (old && accepted.count(old)) {
            accepted.requeue(old, order.place);
        } else if (const auto kept = old ? consumer.take_order_acceptance(host, old, &source) : nullptr) {
            accepted.set(order.place, kept, source.label, source.steps);
        } else if (const auto ref = machine.sender(order).ref; order.place > calls.previous) {
            consumer.stage_order_acceptance(placement(order, ref), {ref, order.steps});
        } else {
            // The calls have taken this older one away the first time, and now they don't. It is a new one there.
            const auto anew = placement(order, ref);
            anew->handle.incarnation = anew->request.call_ordinal = machine.reserve_ticket();
            consumer.publish_accepted_order(host, anew);
            accepted.set(order.place, anew, ref, order.steps);
        }
    }
    for (const auto& old : calls.waited)
        if (old.place) withdrawn(old.place, native_order::CancelReason::User);
    if (!calls.open) publish_orders(calls.previous);
}

// Which lots a request takes. By id the machine spends the very lots of the trade list. Oldest
// first it only counts, and the list closes those that the request names.

// The part of the position that these lots make, with its sign.
Steps OrderLink::Run::Requests::held(const Scope& scope) const {
    Steps steps = 0;
    for (const auto& lot : run.entry_lots)
        if (scope.names_opening(lot.opening)) steps = order_machine::wrapped_sum(steps, lot.steps);
    return run.host.position_side_ == PositionSide::SHORT ? -steps : steps;
}

bool OrderLink::Run::Requests::names(const Scope& scope, const Lot& lot) const {
    if (!run.settings.close_by_id) return true;
    const auto opening = run.openings.find(lot.number);
    return opening && scope.names_opening(opening->number);
}

void OrderLink::Run::Requests::each_held(const Scope& scope, std::size_t rows, const Use& use) const {
    if (scope.closed_by && scope.closed_by != machine.closing_side()) return;
    for (std::size_t i = 0; i < std::min(rows, run.entry_lots.size()); ++i)
        if (scope.names_opening(run.entry_lots[i].opening) && !use(i)) return;
}

execution::Status OrderLink::Run::Requests::allocation(
        NativeOrderLink::Delivery& row, const Scope& scope, const native_order::ExecutionPlan& plan,
        const ::pineforge::detail::OpenLots&, const order_action::SizeStep& step, double tolerance,
        double asked, std::optional<Steps> count) const {
    const auto& lots = machine.lots();
    ::pineforge::detail::OpenLots sizes;
    sizes.resize(lots.size());
    bool below = false; // one of them has units below zero, so they add up to more than the position
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        sizes[i].qty = link->units(std::abs(lots[i].steps));
        below |= lots[i].below;
    }
    const auto named = [&](const Lot& lot) { return names(scope, lot); };
    order_machine::Machine::Preferred of;
    const bool by_id = run.settings.close_by_id;
    if (scope.names_openings() && by_id) of = named;
    const Steps position = machine.held();
    const auto* target = std::get_if<execution::ReverseTo>(&plan);
    if (target && below) {
        const bool buys = target->signed_units > 0;
        // It turns a position of the other side and no other, as everywhere (NativeOrderLink::pick).
        if (!position || (position > 0) == buys) return execution::Status::InvalidCloseTarget;
        const auto own = link->book_size(target->signed_units).steps;
        if (!own) return execution::Status::UnrepresentableQuantity;
        const Steps change = order_machine::difference(buys ? *own : -*own, position);
        return NativeOrderLink::pick(row, machine, of, order_action::Transact{link->units(change)}, sizes, step,
                                     tolerance);
    }
    const auto* cut = std::get_if<order_action::Reduce>(&plan);
    const bool closes = cut || std::holds_alternative<execution::Flatten>(plan);
    if (closes && (below || (scope.names_openings() && !by_id))) {
        // At most what the position holds, and nothing where that is not on the side of these lots.
        const Steps own = scope.names_openings() ? held(scope) : position;
        const Steps most = !position || (own > 0) != (position > 0)
            ? 0 : std::min(std::abs(own), std::abs(position));
        if (!most) return execution::Status::NoEffect;
        const auto asks = count ? count : cut ? link->book_size(cut->units).steps : std::nullopt;
        if (!cut || !asks || *asks > most) {
            const auto status = NativeOrderLink::pick(row, machine, of, order_action::Reduce{link->units(most)},
                                                      sizes, step, tolerance);
            row.spent = !cut; // a close that names more units than are held has some left
            return status;
        }
    }
    return NativeOrderLink::pick(row, machine, of, plan, sizes, step, tolerance, asked, count);
}

void OrderLink::Run::Requests::name_lots(order_machine::Deal& quote, const Scope& scope) const {
    const auto& pool = run.machine.match_pool();
    if (run.settings.close_by_id) {
        const auto named = [&](const Lot& lot) { return names(scope, lot); };
        machine.allocation(quote, order_machine::along(quote.side, quote.steps), named);
        // The list has the same lots, and the driver knows them by its openings.
        const auto cuts = std::exchange(quote.taken, {});
        for (auto cut : cuts) {
            cut.index = run.list_index(cut.lot).value_or(run.entry_lots.size());
            if (cut.index < run.entry_lots.size()) cut.opening = run.entry_lots[cut.index].opening;
            quote.taken.push_back(cut, pool);
        }
        return;
    }
    // Only an order against them takes any. Lots below zero give it units back, so how much it opens
    // is known behind the last one.
    quote.taken.clear();
    const bool against = (quote.side == order_machine::Side::Buy) == (run.host.position_side_ == PositionSide::SHORT);
    auto due = quote.steps;
    for (std::size_t i = 0; against && i < run.entry_lots.size() && due; ++i) {
        const auto& lot = run.entry_lots[i];
        if (!scope.names_opening(lot.opening)) continue;
        const auto steps = std::min(due, lot.steps);
        quote.taken.push_back({lot.ticket, steps, i, order_machine::wrapped_difference(lot.steps, steps),
                               run.host.pyramid_entries_[i].price, lot.opening}, pool);
        due = order_machine::wrapped_difference(due, steps);
    }
    quote.opened = due;
}

// The order trades, and the fill is written.

void OrderLink::Run::Requests::trade(const order_machine::Machine::Take& take, const Scope& scope,
                                     order_machine::Deal& moved, order_machine::Machine::Amount amount,
                                     double price, std::optional<double> highest,
                                     const order_machine::Machine::Affected& affected) {
    const auto first = [&](const Lot& lot) { return names(scope, lot); };
    struct Booking {
        const Scope*& named;
        ~Booking() { named = nullptr; }
    } booking{naming_};
    if (scope.names_openings() && !run.settings.close_by_id) naming_ = &scope;
    told = nullptr; // in a notice of the script's fill, too: the row of a request has its own price
    // The calls whose orders have had no turn yet are made again behind it.
    run.take_calls_back();
    // What the script has called and what still waits sees it now.
    run.machine.trade_first([&] {
        return !traded_.emplace(take(amount, price, first, highest, affected)).refused;
    }, [&](const Order& close) { return run.for_all(close); }, /*here=*/nullptr,
       [&](const Order& entry) { return run.own_units(entry); });
    const auto& fill = *traded_;
    moved.side = fill.side;
    moved.refused = fill.refused;
    moved.steps = fill.steps;
    moved.opened = fill.opened;
    moved.left = fill.left;
    moved.price = fill.price;
    moved.raw_price = fill.raw_price;
    moved.price_order = fill.price_order;
    moved.place = fill.place;
    moved.taken.clear();
    for (const auto& cut : fill.taken) moved.taken.push_back(cut, run.machine.match_pool());
    if (fill.refused) traded_.reset();
}

std::optional<execution::Result> OrderLink::Run::Requests::write(const Words& words, int bar) {
    const auto& fill = *traded_;
    const auto part = words();
    run.machine.accepted_orders.filled(fill);
    const auto result = run.write_rows(fill, {part, part.id, Trade::ExitIntent::Unspecified, false,
                                              run.written_at(run.point_of(fill.terms)), bar});
    run.leave_booked(result.closed_trade_count);
    if (run.host.scheduler_.at_or_after_source_end()) run.host.record_applied_range_end();
    run.update_open_excursions();
    return result;
}

// The exits of the script that wait for any lot have made their orders on this one.
void OrderLink::Run::Requests::opened(std::size_t row) {
    const auto fill = std::move(*traded_);
    traded_.reset();
    auto& consumer = NativeExecutionConsumer::bound(run.host);
    consumer.publish_opening_legs(row, fill.arms.size(), [&](std::size_t i) {
        const auto& arm = fill.arms[i];
        return run.opening_leg(arm, arm.place);
    });
    run.opening_starts.deliver(fill.lot, [&](auto start) {
        consumer.publish_activation(run.host, std::move(start));
    });
}

// The orders of the script, for a host that lists or withdraws all that waits, or that sends an
// order behind one of them. Each price that works is a row, so an exit with two prices has two.
// What still waits for its opening has none.

bool OrderLink::Run::Requests::stands(Ticket number) const {
    bool found = false;
    run.standing_orders([&](const StandingOrder& order) {
        found = order.place && run.machine.incarnation(order.place) == number;
        return !found;
    }, -1);
    return found;
}

void OrderLink::Run::Requests::let_go(Ticket called) {
    if (in_turn) NativeExecutionConsumer::bound(run.host).end_waiting(run.host, called);
}

void OrderLink::Run::Requests::list(std::vector<NativeWorkingRequest>& out) const {
    const auto first = static_cast<std::ptrdiff_t>(out.size());
    const auto& identity = journal_of(run.host).identity();
    run.standing_orders([&](const StandingOrder& order) {
        if (order.place && order.family != PineOrderFamily::Margin)
            out.push_back(as_request(order, {identity, run.machine.incarnation(order.place)}, run.market.tick));
        return true;
    }, -1);
    std::stable_sort(out.begin() + first, out.end(), [](const auto& a, const auto& b) {
        return a.definition->handle.incarnation < b.definition->handle.incarnation;
    });
}

std::size_t OrderLink::Run::Requests::withdraw(const Wanted& wanted) {
    catch_up();
    const auto& identity = journal_of(run.host).identity();
    order_machine::storage::Index<> tickets(run.order_pool);
    order_machine::storage::Rows<Ticket> accepted(run.order_pool);
    std::size_t gone = 0;
    run.standing_orders([&](const StandingOrder& order) {
        if (order.family == PineOrderFamily::Margin) return true; // the account's own
        if (wanted && (!order.place || !wanted(as_request(
                order, {identity, run.machine.incarnation(order.place)}, run.market.tick)))) return true;
        ++gone;
        const auto exit = order.exit_number ? order.exit_number : order.cover_number;
        tickets.insert(exit ? exit : order.place);
        if (!exit) accepted.push_back(order.place);
        return true;
    }, -1);
    if (wanted && !gone) return 0; // it is an order of the host's own, or there is none
    run.end_calls(); // made again, they would bring back what goes here
    if (wanted) run.machine.remove(tickets);
    else run.machine.cancel_all(true);
    run.machine.accepted_orders.cancelled();
    for (const auto place : accepted) run.withdrawn(place, native_order::CancelReason::User);
    return gone;
}

} // namespace pineforge::source
