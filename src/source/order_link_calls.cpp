// SPDX-License-Identifier: Apache-2.0
#include "order_link_run.hpp"
#include "order_link_exit.hpp"
#include "pine_value_admission.hpp"
#include "pine_value_admit_doors.hpp"
#include "pine_value_admit_risk.hpp"
#include "../canonical_json.hpp"
#include "../native_execution_consumer.hpp"

#include <orders/closes.hpp>
#include <orders/entries.hpp>
#include <orders/plain.hpp>
#include <pineforge/detail/scratch_errors.hpp>
#include <pineforge/detail/scratch_slab.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_ta_length.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace pineforge::source {
namespace {

order_machine::Side order_side(bool is_long) {
    return is_long ? order_machine::Side::Buy : order_machine::Side::Sell;
}

pf_fill_qty_partition_t sizing_source(double qty, pine::orders::SizeKind kind,
                                      order_machine::Steps on_side = 0) {
    if (std::isfinite(qty)) return PF_FILL_QTY_PARTITION_EXPLICIT;
    // AT_FILL names the fixed default alone. Money conversion and an
    // opposite balance both contribute units specific to this call.
    return kind != pine::orders::SizeKind::Units || on_side < 0
        ? PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT : PF_FILL_QTY_PARTITION_AT_FILL;
}

// As in OrderCall, the instruction owns its name. Compute the price once
// for sizing and placement, even if the entry is refused.
struct OpeningCall {
    std::string id;
    order_machine::Side side;
    double qty;
    order_machine::Price price;
    order_machine::Group group;
};

template<pine::orders::Function function, class Desk, class Label>
order_machine::Outcome::Why submit_opening(Desk& machine, const pine::orders::Settings& settings,
                                          const pine::orders::Moment& moment, const OpeningCall& call,
                                          std::optional<order_machine::Ticket> known, Label label) {
    constexpr bool entry = function == pine::orders::Function::Entry;
    const auto size = pine::orders::order_size(settings, moment, call.side, call.price, call.qty,
                                              entry ? "strategy.entry" : "strategy.order", &machine.price_steps());
    const auto place = known ? *known : machine.waiting_place(call.id);
    // The position has all its openings, and no order of this ID is there to
    // correct or take away. Whatever its size and price, the call makes no order.
    if (entry && !place && size.steps && std::isfinite(moment.equity) && machine.full(call.side, settings.entries)) {
        constexpr auto why = order_machine::Outcome::Why::EntryLimit;
        pine::orders::Sender words;
        label(words, why, size.units);
        return why;
    }
    // Keep the sizing price. A barred entry has no units of its own and asks
    // no limit, but can still close the opposite position or withdraw an
    // older order.
    const bool allowed = !entry || (call.side == order_machine::Side::Buy ? settings.longs : settings.shorts);
    const auto result = machine.send_at(place, {call.id, call.id, order_machine::From::NextPoint, call.group, {}, true},
        {function}, call.side, allowed ? size : pine::orders::SizedOrder{{0, 0}, size.price}, call.price,
        entry ? std::optional{settings.entries} : std::nullopt,
        entry && allowed ? std::optional{pine::orders::position_limit(settings)} : std::nullopt, label);
    return result.front().why;
}

template<class Run, class Label>
auto label_order(Run& run, const OpeningCall& call, Label label) {
    return [&, label](pine::orders::Sender& event, order_machine::Outcome::Why why, double) {
        if (why == order_machine::Outcome::Why::UnrepresentableQuantity) return;
        run.require_live_id(call.id);
        label(event);
    };
}

void check_direction(order_machine::Outcome::Why why, const OpeningCall& call,
                     const char* function) {
    if (why != order_machine::Outcome::Why::DirectionChange) return;
    const bool buy = call.side == order_machine::Side::Buy;
    // Only two directions exist. The refusal means the standing side was
    // the opposite of the one requested, even for an already armed limit.
    const auto old_side = buy ? "short" : "long";
    const auto new_side = buy ? "long" : "short";
    throw coded<std::runtime_error>(
        RunFailureCode::pine_invalid_argument,
        {{"function", function}, {"argument", "RE10028"}, {"rule", "unsupported_combination"}},
        run_error_bar_prefix() + "The '" + function + "' call already generated an order with the '"
            + call.id + "' ID in the '" + old_side + "' direction, which cannot be changed to '"
            + new_side + "'. Cancel the existing '" + call.id + "' order and create a new order in "
              "the desired direction, or specify a different 'id' for the '" + new_side + "' order.");
}

double finite_amount(double value, double absent = pine::orders::none) {
    return std::isfinite(value) ? value : absent;
}

// Read the original terms: a declared distance can have no usable price.
// A trailing offset alone does not declare a start.
template<class Exit>
bool declares_leg(const Exit& call) {
    return !std::isnan(call.limit) || !std::isnan(call.stop)
        || !std::isnan(call.profit) || !std::isnan(call.loss)
        || !std::isnan(call.trail_price) || !std::isnan(call.trail_points);
}

// Where this one is cancelled the others of its group are cancelled too.
bool ends_its_group(const order_machine::Order* order) {
    return order && order->team && order->terms.group.kind == order_machine::Group::Cancel;
}

} // namespace

void OrderLink::Run::withdrawn(order_machine::Ticket place, native_order::CancelReason reason) {
    auto& consumer = NativeExecutionConsumer::bound(host);
    if (!consumer.running()) return;
    auto older = machine.accepted_orders.take(place, [this](const auto& row) {
        Notes::Local text;
        const auto note = notes.read(row.note, &text);
        return row.definition(note.id, note.comment);
    });
    if (!older) older = consumer.take_order_acceptance(host, place);
    if (older) consumer.publish_cancelled_order(host, std::move(older), reason);
}

void OrderLink::Run::warn_uncounted(const char* function, const std::string& id) const noexcept {
    try {
        auto& consumer = NativeExecutionConsumer::bound(host);
        if (!consumer.running()) return;
        std::string args = std::string("{\"function\":\"") + function + "\",\"id\":";
        internal::canonical_json::append_json_string(args, id);
        args += ",\"time_ms\":" + std::to_string(bar.time_ms) + '}';
        consumer.record_live_run_warning(-1, "order_size_not_counted", std::move(args));
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(host);
    }
}

void OrderLink::Run::take_away(const ::pineforge::detail::Borrowed<void()>& ends) {
    if (!machine.in_round()) return ends();
    machine.trade_first([&] {
        ends();
        return true;
    }, [](const order_machine::Order&) { return false; }); // nothing has traded, so no close has more to take
}

order_machine::Steps OrderLink::Run::own_units(const order_machine::Order& entry) const {
    // Its call has written them down. By now the script can have set another limit, and what was held can be gone.
    return order_machine::whole_step_size(machine.placement(entry).origin.granted_units, market.step).steps.value_or(0);
}

void OrderLink::Run::end_older(const std::string& id) {
    // A close takes no other one away. Both stand, and together they close no more than is held.
    const auto older = [&](const order_machine::Order& order) {
        return !order.close && !requested(order.terms) && order.terms.key == id;
    };
    order_machine::storage::Rows<order_machine::Ticket> collected(order_pool);
    machine.each_collected([&](const order_machine::Order& order) {
        if (older(order)) collected.push_back(order.place);
    });
    if (collected.empty()) return;
    take_away([&] {
        order_machine::Outcomes ended;
        machine.end_collected([&](const order_machine::Order& order, order_machine::Ticket exit) {
            return !exit && older(order);
        }, ended);
    });
    for (const auto ticket : collected) withdrawn(ticket, native_order::CancelReason::User);
}

void OrderLink::Run::calls_come() {
    order_machine::storage::Rows<order_machine::Ticket> full(order_pool);
    machine.play_calls([&](const order_machine::Order& order) {
        // The older orders can have opened all that the limit on entries allows.
        if (!order.close.enters() || !machine.full(order.side, settings.entries)) return true;
        full.push_back(order.place);
        return false;
    });
    for (const auto ticket : full) {
        order_machine::storage::Index<> one(order_pool);
        one.insert(ticket);
        take_away([&] { machine.remove(one); });
        withdrawn(ticket, native_order::CancelReason::User);
    }
}

template<class Command>
void OrderLink::Run::call_order(const std::string& id, Command send) {
    if (calls.again) return static_cast<void>(send(std::nullopt)); // make_calls_again() reports the orders
    const auto before = machine.waiting_place(id);
    const bool grouped = before && ends_its_group(machine.orders().size() == 1
        ? &machine.orders().front() : machine.order_at(before));
    const auto left = machine.departed();
    const auto revision = machine.order_revision();
    const bool refused = send(before);
    // An append preserves the earlier keys and tickets; a move or removal changes the revision.
    const auto after = before && revision == machine.order_revision() ? before : machine.waiting_place(id);
    if (after == before) {
        // Each call is an order of its own for what waits behind it, also with the same words. A call that is refused
        // is none, and the older order keeps those that wait for it.
        if (before && !refused && requests.in_turn) requests.let_go(machine.incarnation(before));
        return;
    }
    if (before) withdrawn(before, native_order::CancelReason::User);
    if (after && machine.in_round()) end_older(id);
    // A call can also withdraw cancel peers, including placements still
    // awaiting publication in this calculation. The machine has told who left.
    for (auto i = left; grouped && i < machine.departed(); ++i) {
        order_action::count_work(&order_action::TradeWork::asked);
        if (const auto place = machine.departed_order(i); place && place != before)
            withdrawn(place, native_order::CancelReason::Group);
    }

    // A fresh placement goes to the back. FIFO closes share the id
    // namespace but have no staged acceptance of their own.
    auto& consumer = NativeExecutionConsumer::bound(host);
    if (after && !machine.orders().back().close && consumer.running()) {
        const auto& order = machine.orders().back();
        const auto ref = machine.sender(order).ref;
        consumer.stage_order_acceptance(placement(order, ref), {ref, order.steps});
    }
}

std::uint64_t OrderLink::Run::live_id_limit() const {
    const auto& slab = host.scratch_tables_for_run();
    return slab ? slab->live_order_ids_limit() : 0;
}

void OrderLink::Run::require_live_id(const std::string& id) const {
    if (const auto limit = live_id_limit()) check_live_id(id, limit);
}

std::size_t OrderLink::Run::check_live_id(const std::string& id, std::uint64_t limit) const {
    // A key can be queued, held on several lots or working on several legs.
    // Skip the set only when even the upper bound fits another ID.
    const auto possible = machine.orders().size() + machine.cover().size() + machine.lots().size()
                        + machine.exit_count();
    if (possible < limit) return 0;

    std::unordered_set<std::string_view> live;
    bool present = false;
    const auto observe = [&](std::string_view name) {
        present |= name == id;
        if (live.size() < limit) live.insert(name);
    };
    const auto collect = [&](const auto& items, auto active) {
        for (const auto& item : items)
            if (active(item)) observe(item.terms.key.letters());
    };
    // Use the standing orders, including covers still waiting for a lot.
    // A waiting margin call has no order ID, and a request of the host has a number.
    collect(machine.orders(), [](const auto& order) { return !order.margin && !requested(order.terms); });
    collect(machine.cover(), [](const auto& cover) { return cover.waiting; });
    for (const auto& lot : machine.lots()) {
        if (!lot.id.number()) observe(lot.id.letters());
        collect(lot.exits, [](const auto& exit) {
            return !order_machine::is_account_call(exit.terms) && !exit.asleep && std::any_of(exit.work.begin(), exit.work.end(),
                [](const auto& leg) { return leg.steps != 0; });
        });
    }
    if (live.size() >= limit && !present)
        throw ::pineforge::coded<std::runtime_error>(
            RunFailureCode::scratch_capacity_exceeded,
            {{"resource", ::pineforge::detail::scratch_resource_name(
                              ::pineforge::detail::ScratchResource::cohort_orders_live)}},
            ::pineforge::detail::scratch_resident_cohort_limit_message(limit));
    return live.size();
}

std::size_t OrderLink::Run::note(Note::Kind kind, const std::string& id,
                                 const std::string& comment, pf_fill_qty_partition_t partition,
                                 RiskReason reason, double requested) {
    const auto same = [&](const Notes::Record& r) {
        return r.kind == kind && r.partition == partition && r.reason == reason
            && r.requested == requested && borrowed.get(r.id) == id
            && borrowed.get(r.comment) == comment;
    };
    auto& behind = note_behind[last_note % note_behind.size()];
    borrowed.release_pages();
    if (behind && same(notes.records[behind - 1])) return (last_note = behind) - 1;
    // Hashes select a chain, never decide equality. In particular, zero
    // and negative zero must still share one number.
    const auto key = note_key(id, comment, requested);
    for (auto at = note_numbers.find(key).value_or(0); at;) {
        borrowed.release_pages();
        const auto r = notes.records[at - 1];
        if (same(r)) return (last_note = behind = at) - 1;
        at = r.previous;
    }
    // A number that nothing names any more goes first, the lowest before
    // the others.
    const auto ref = free_note ? free_note - 1 : notes.size();
    if (free_note) {
        free_note = notes.records[ref].previous;
    } else {
        notes.records.push_back({});
    }
    put_note(ref, {kind, id, comment, partition, reason}, requested);
    ++notes_made;
    last_note = behind = ref + 1;
    return ref;
}

std::size_t OrderLink::Run::text(const std::string& comment) {
    return text_numbers.intern(borrowed, comment);
}

std::size_t OrderLink::Run::alert_number(const std::string& alert) {
    if (alert.empty()) return 0;
    // Many alert texts change on every bar, so none is kept. The next call
    // only has to see that its own is another one.
    BrokerStateHashSink hash;
    hash.bytes(alert.data(), alert.size());
    const auto check = std::max<std::uint32_t>(static_cast<std::uint32_t>(hash.h), 1);
    return std::uint64_t{check} << 32;
}

void OrderLink::entry(const std::string& id, bool is_long, double limit, double stop, double qty,
                      const std::string& comment, const std::string& group, int group_kind,
                      int qty_kind) {
    require_order_id(id, "strategy.entry", "RE10131");
    auto kept = !keeps_calls() ? Kept()
        : run_->keep(Run::Calls::Door::Entry, {&id, &comment, &group}, [&](Run::Calls::Call& call) {
              call.buys = is_long;
              call.numbers[0] = limit;
              call.numbers[1] = stop;
              call.numbers[2] = qty;
              call.group_kind = group_kind;
              call.qty_kind = qty_kind;
          });
    auto& run = run_->taking(id, comment, group);
    if (run.machine.in_round()) run.machine.count_here();
    const bool given = std::isfinite(qty);
    const auto kind = run.settings.size_kind;
    // Only a fixed default depends on the opposite book. Read it before
    // making room, and classify the original quantity before any override.
    const auto on_side = !given && kind == pine::orders::SizeKind::Units
        ? (is_long ? 1 : -1) * run.machine.projected() : 0;
    const auto source = sizing_source(qty, kind, on_side);
    std::optional<pine::orders::Settings> custom;
    if (given && size_kind(qty_kind) != pine::orders::SizeKind::Units) {
        // The account retains the schedule even when the default is cash.
        auto& local = custom.emplace(run.settings);
        local.declare_size(size_kind(qty_kind), qty, run.terms.fee_kind, run.terms.fee);
        qty = std::numeric_limits<double>::quiet_NaN();
    }
    const auto& settings = custom ? *custom : run.settings;
    const auto side = order_side(is_long);
    const OpeningCall call{id, side, qty, pine::orders::terms(limit, stop),
                           pine::orders::oca_group(group, group_kind, settings.lowers)};
    const Run::CallPoint point(run);
    kept.came_at(point.moment);
    const auto label = label_order(run, call, [&](pine::orders::Sender& event) {
        event.text = run.text(comment);
        event.ref = run.note(Run::Note::Entry, id, comment, source);
    });
    run.call_order(id, [&](std::optional<order_machine::Ticket> before) {
        const auto why = submit_opening<pine::orders::Entry>(run.machine, settings, point.moment, call, before, label);
        check_direction(why, call, "strategy.entry");
        if (why == order_machine::Outcome::Why::UnrepresentableQuantity) run.warn_uncounted("strategy.entry", id);
        return why != order_machine::Outcome::Why::None;
    });
}

void OrderLink::order(const std::string& id, bool is_long, double limit, double stop, double qty,
                      const std::string& comment, const std::string& group, int group_kind) {
    require_order_id(id, "strategy.order", "RE10129");
    auto kept = !keeps_calls() ? Kept()
        : run_->keep(Run::Calls::Door::Order, {&id, &comment, &group}, [&](Run::Calls::Call& call) {
              call.buys = is_long;
              call.numbers[0] = limit;
              call.numbers[1] = stop;
              call.numbers[2] = qty;
              call.group_kind = group_kind;
          });
    auto& run = run_->taking(id, comment, group);
    if (run.machine.in_round()) run.machine.count_here();
    const auto side = order_side(is_long);
    const OpeningCall call{id, side, qty, pine::orders::terms(limit, stop),
                           pine::orders::oca_group(group, group_kind, run.settings.lowers)};
    const Run::CallPoint point(run);
    kept.came_at(point.moment);
    const auto label = label_order(run, call, [&](pine::orders::Sender& event) {
        event.text = run.text(comment);
        event.ref = run.note(Run::Note::Order, id, comment, sizing_source(qty, run.settings.size_kind),
                             Run::RiskReason::None, finite_amount(qty, 0.0));
    });
    run.call_order(id, [&](std::optional<order_machine::Ticket> before) {
        const auto why = submit_opening<pine::orders::Order>(run.machine, run.settings, point.moment, call, before, label);
        check_direction(why, call, "strategy.order");
        if (why == order_machine::Outcome::Why::UnrepresentableQuantity) run.warn_uncounted("strategy.order", id);
        return why != order_machine::Outcome::Why::None;
    });
}

void OrderLink::close(const std::string& entry_id, const std::string& comment, double qty,
                      double percent, bool immediately) {
    close(entry_id, comment, qty, percent, immediately, 0);
}

pine::orders::Call OrderLink::Run::admit_close(const pine::orders::CloseCall& call) const {
    auto event = pine::orders::close_event(call);
    // The internal check on the close key produces no visible output.
    require_live_id(event.key);
    return event;
}

bool OrderLink::Run::nothing_to_close(const std::string& entry_id) const {
    // Even a close that makes no order needs a free ID under a limit.
    return !machine.has_named(entry_id) && !live_id_limit();
}

void OrderLink::close(const std::string& entry_id, const std::string& comment, double qty,
                      double percent, bool immediately, std::uint64_t place) {
    auto& run = *run_;
    const bool nothing = run.nothing_to_close(entry_id);
    if (nothing && !entry_id.empty() && !run.can_come_to_stand()) return;
    const auto kept = !keeps_calls() ? Kept()
        : run.keep(Run::Calls::Door::Close, {&entry_id, &comment}, [&](Run::Calls::Call& own) {
              own.numbers[0] = qty;
              own.numbers[1] = percent;
              own.immediately = immediately;
              own.place = place;
          });
    if (nothing) return;
    const std::size_t number = place ? place - 1 : run.own_number(entry_id);
    const pine::orders::CloseCall call{
        entry_id, number, finite_amount(qty), finite_amount(percent), immediately};
    auto event = run.admit_close(call);
    // Where every lot is closed by itself, this long id stands on each of them.
    if (run.settings.close_by_id) run.taking(event.key);
    event.text = run.text(comment);
    event.ref = run.note(Run::Note::Close, entry_id, comment);
    if (run.machine.in_round()) run.machine.count_here(event.key);
    run.call_order(event.key, [&](auto) {
        run.send_close(call, event, place != 0);
        return false;
    });
}

void OrderLink::close_all(const std::string& comment, bool immediately) {
    auto& run = *run_;
    const auto kept = !keeps_calls() ? Kept()
        : run.keep(Run::Calls::Door::CloseAll, {&comment}, [&](Run::Calls::Call& own) { own.immediately = immediately; });
    if (run.nothing_to_close({})) return;
    pine::orders::CloseCall call{};
    call.immediately = immediately;
    auto event = pine::orders::close_all_event(call);
    run.require_live_id(event.key);
    if (run.settings.close_by_id) run.taking(event.key); // as in close
    event.text = run.text(comment);
    event.ref = run.note(Run::Note::CloseAll, "", comment);
    if (run.machine.in_round()) run.machine.count_here(event.key);
    run.call_order(event.key, [&](auto) {
        pine::orders::send_close(run.machine, run.settings, call, event);
        return false;
    });
}

void admit_exit_leg_comments(const std::optional<std::string>& profit,
                             const std::optional<std::string>& loss,
                             const std::optional<std::string>& trailing) {
    // The host checks every supplied string, even on a leg that never fills.
    for (const auto* leg : {&profit, &loss, &trailing})
        if (leg->has_value()) admit_comment(leg->value(), value_field::exit_comment);
}

void admit_exit_alert_texts(const ExitAlertTexts& alerts) {
    for (const auto* text : {&alerts.message, &alerts.profit, &alerts.loss, &alerts.trailing})
        admit_comment(*text, value_field::exit_comment);
}

bool OrderLink::has_exit_target(const std::string& from_entry) const {
    if (!run_) return false;
    const auto& machine = run_->machine;
    assert(machine.state().at_market.empty());
    // Only a lot, a waiting order or a round that collected one can carry an exit.
    if (machine.lots().empty() && machine.orders().empty() && !machine.in_round()) return false;
    if (!machine.lots().empty() && (from_entry.empty() || machine.lots().front().id.letters() == from_entry)) {
        order_action::count_work(&order_action::TradeWork::asked);
        return true;
    }
    return machine.has_exit_target({from_entry});
}

bool OrderLink::keeps_calls() const { return run_->keeps_calls(); }

OrderLink::Kept::Kept(Run& run, const ExitWords* words, const ExitAlertTexts* alerts, Door door) noexcept
    : run_(&run), words_(words), alerts_(alerts), steps_(run.calls.before.steps.size()),
      thrown_(words ? 0 : std::uncaught_exceptions()), door_(door) {
    run.machine.changes_ = &run.calls.before;
}

void OrderLink::Kept::write(const pine::orders::Moment& moment) noexcept {
    auto& calls = run_->calls;
    calls.made[calls.used - 1].moment = moment;
}

void OrderLink::Kept::end() noexcept {
    auto& calls = run_->calls;
    run_->machine.changes_ = nullptr;
    const bool thrown = words_ ? !exit_done_ : std::uncaught_exceptions() > thrown_;
    const bool has_step = calls.before.steps.size() != steps_;
    if (words_) {
        if (has_step && !thrown) return; // they stand in the machine
        using To = Run::Calls::Door;
        try {
            run_->keep_exit(door_ == Door::Host ? To::HostExit : door_ == Door::Bracket ? To::Bracket : To::Exit,
                            *words_, alerts_);
        } catch (...) { // no room for them
            calls.lost = true;
            return;
        }
    }
    auto& call = calls.made[calls.used - 1];
    call.thrown = thrown;
    call.has_step = has_step;
    call.steps = steps_;
}

OrderLink::Kept OrderLink::keep_exit(const ExitWords& call, const ExitAlertTexts* alerts, Kept::Door door,
                                     bool target) {
    auto& run = *run_;
    if (!target && !call.from_entry.empty() && !run.can_come_to_stand()) return Kept();
    if (!run.calls.begun) run.begin_calls();
    return Kept(run, &call, alerts, door);
}

void OrderLink::Run::keep_exit(Calls::Door door, const ExitWords& call, const ExitAlertTexts* alerts) {
    const auto leg = [](const std::optional<std::string>& comment) { return comment ? &*comment : nullptr; };
    const auto alert = [&](std::string ExitAlertTexts::*own) { return alerts ? &(alerts->*own) : nullptr; };
    auto& own = keep_call(door, {&call.id, &call.from_entry, &call.group, &call.comment, leg(call.comment_profit),
                                 leg(call.comment_loss), leg(call.comment_trailing), alert(&ExitAlertTexts::message),
                                 alert(&ExitAlertTexts::profit), alert(&ExitAlertTexts::loss),
                                 alert(&ExitAlertTexts::trailing)});
    own.numbers = {call.qty, call.percent, call.limit, call.stop, call.trail_price, call.profit,
                   call.loss, call.trail_points, call.trail_offset};
    ++calls.used;
}

// One of them comes through its door once more (make_calls_again).
void OrderLink::Run::make(const Calls::Call& call) {
    using Door = Calls::Door;
    auto& link = host.link_;
    const auto& n = call.numbers;
    const auto has = [&](std::size_t i) { return call.texts[i].size != Calls::Call::Text::none; };
    const auto text = [&](std::size_t i) {
        return has(i) ? std::string(calls.letters.data() + call.texts[i].at, call.texts[i].size) : std::string();
    };
    switch (call.door) {
    case Door::Entry:
        return link.entry(text(0), call.buys, n[0], n[1], n[2], text(1), text(2), call.group_kind, call.qty_kind);
    case Door::Order: return link.order(text(0), call.buys, n[0], n[1], n[2], text(1), text(2), call.group_kind);
    case Door::Close: return link.close(text(0), text(1), n[0], n[1], call.immediately, call.place);
    case Door::CloseAll: return link.close_all(text(0), call.immediately);
    case Door::Cancel: return link.cancel(text(0));
    case Door::CancelAll: return link.cancel_all();
    case Door::SameExit: {
        const auto& own = calls.same[call.place];
        const auto last = machine.state().tail;
        const auto made = machine.exit(own.call, own.scope, own.wish, own.legs);
        // Its own size has been checked the first time. What it makes of a lot has not.
        return pine::orders::check_made(machine, made.front(), own.scope, 0, last, "strategy.exit");
    }
    case Door::Exit:
    case Door::HostExit:
    case Door::Bracket: break;
    }
    const auto leg = [&](std::size_t i) { return has(i) ? std::optional(text(i)) : std::nullopt; };
    const Exit own{text(0), text(1), n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7], n[8], text(2), text(3), leg(4), leg(5),
                   leg(6)};
    // As at the door of the host: what a call without a target says is checked where it has one.
    if (!link.has_exit_target(own.from_entry)) return;
    const auto alerts = has(7) ? std::optional(ExitAlertTexts{text(7), text(8), text(9), text(10)}) : std::nullopt;
    const auto* const made = alerts ? &*alerts : nullptr;
    if (call.door == Door::Bracket)
        admit_strategy_exit_cancel_bracket(own.id, own.from_entry, own.comment, own.percent, own.qty);
    if (call.door == Door::HostExit)
        admit_strategy_exit(own.id, own.from_entry, own.limit, own.stop, own.trail_points, own.trail_offset,
                            own.trail_price, own.percent, own.comment, own.qty, own.group, own.profit, own.loss,
                            own.comment_profit, own.comment_loss, own.comment_trailing, made);
    link.exit_on_target({own.id, own.from_entry, own.qty, own.percent, own.limit, own.stop, own.trail_price,
                         own.profit, own.loss, own.trail_points, own.trail_offset, own.group, own.comment,
                         own.comment_profit, own.comment_loss, own.comment_trailing}, made);
}

void OrderLink::exit(const Exit& call) {
    const ExitWords words{call.id, call.from_entry, call.qty, call.percent, call.limit, call.stop, call.trail_price,
                          call.profit, call.loss, call.trail_points, call.trail_offset, call.group, call.comment,
                          call.comment_profit, call.comment_loss, call.comment_trailing};
    const bool target = has_exit_target(call.from_entry);
    auto kept = !keeps_calls() ? Kept() : keep_exit(words, nullptr, Kept::Door::Link, target);
    if (target) exit_on_target(words);
    kept.exit_done();
}

void OrderLink::exit_on_target(const ExitWords& call, const ExitAlertTexts* alerts) {
    auto& run = run_->taking(call.id, call.from_entry, call.group);
    // TradingView looks at the id first, then at the share.
    require_order_id(call.id, "strategy.exit", "RE10130");
    pine::orders::check_share(call.percent, call.qty, run.settings.step, "strategy.exit");
    run.require_live_id(call.id);
    // A reservation alone has no order note. Zero is reserved at run start.
    const auto ref = declares_leg(call) ? run.note(Run::Note::Exit, call.id, call.comment) : 0;
    // Choose a label separately for each exit leg. The exit's own texts are
    // read once for all legs, its comment when the first leg needs it: texts
    // are numbered in the order of their first use.
    const auto exit_alert = alerts ? Run::alert_number(alerts->message) : 0;
    std::optional<std::size_t> exit_comment;
    const auto leg_text = [&](const std::optional<std::string>& leg, std::string ExitAlertTexts::*own) {
        std::size_t comment;
        if (leg && !leg->empty()) {
            // A nonempty leg comment takes priority.
            comment = run.text(*leg);
        } else {
            // Use the exit comment if nonempty, otherwise the exit ID.
            if (!exit_comment) {
                // The note already matched both id and comment. Its default text stays
                // the same until the next sweep, even when a leg's alert changes.
                if (ref && ref == run.default_leg.first) exit_comment = run.default_leg.second;
                else {
                    exit_comment = run.text(!call.comment.empty() ? call.comment : call.id);
                    if (ref) run.default_leg = {ref, *exit_comment};
                }
            }
            comment = *exit_comment;
        }
        // The leg's own alert text, otherwise that of the exit.
        return comment | (alerts && !(alerts->*own).empty() ? Run::alert_number(alerts->*own) : exit_alert);
    };
    // Keep first-use numbering even when one of the legs is absent.
    const auto limit = leg_text(call.comment_profit, &ExitAlertTexts::profit);
    const auto stop = leg_text(call.comment_loss, &ExitAlertTexts::loss);
    const auto trail = leg_text(call.comment_trailing, &ExitAlertTexts::trailing);
    auto legs = exit_legs(call, run.settings.tick, limit, stop, trail);
    // As in orders::exit, the cover owns its names. Between the script and
    // that cover we can read them in place, without two intermediate copies.
    struct Words {
        const std::string& key;
        std::size_t ref;
        order_machine::Group group;
        pine::orders::Sender sender() const { return {pine::orders::Exit, ref}; }
        order_machine::Instruction terms() const {
            return {key, key, order_machine::From::NextPoint, group, {}, true};
        }
    };
    const Words words{call.id, ref, call.group.empty() ? order_machine::Group{}
                                                       : order_machine::Group{run.settings.lowers, call.group}};
    const order_machine::Scope scope{call.from_entry};
    const double qty = std::abs(finite_amount(call.qty));
    const auto size = pine::orders::cut_size(qty, run.settings.step);
    const auto last = run.machine.state().tail;
    const auto wish = pine::orders::wish(qty, finite_amount(call.percent), size, run.settings.step);
    const auto made = run.machine.exit_from(words, scope, wish, std::move(legs));
    pine::orders::check_made(run.machine, made.front(), scope, pine::orders::bounded_units(size, run.settings.step),
                             last, "strategy.exit");
    if (run.machine.in_round()) run.machine.end_moved_exits();
}

void OrderLink::cancel(const std::string& id) {
    auto& run = *run_;
    if (run.calls.again) return pine::orders::cancel(run.machine, id);
    const auto kept = !keeps_calls() ? Kept() : run.keep(Run::Calls::Door::Cancel, {&id}, [](Run::Calls::Call&) {});
    const auto place = run.machine.waiting_place(id);
    // The others of its cancel group go with it, in their queue order.
    order_machine::storage::Rows<order_machine::Ticket> peers(run.order_pool);
    if (const auto* target = place ? run.machine.order_at(place) : nullptr; ends_its_group(target))
        for (const auto& order : run.machine.orders())
            if (order.place != place && order.team && order.terms.group == target->terms.group)
                peers.push_back(order.place);
    // One that a round has collected has left the queue, and goes alone.
    order_machine::storage::Rows<order_machine::Ticket> collected(run.order_pool);
    run.machine.each_collected([&](const order_machine::Order& order) {
        if (!Run::requested(order.terms) && order.terms.key == id) collected.push_back(order.place);
    });
    run.take_away([&] { pine::orders::cancel(run.machine, id); });
    run.machine.accepted_orders.cancelled();
    if (place) run.withdrawn(place, native_order::CancelReason::User);
    for (const auto peer : peers) run.withdrawn(peer, native_order::CancelReason::Group);
    for (const auto ticket : collected) run.withdrawn(ticket, native_order::CancelReason::User);
}

void OrderLink::cancel_all() {
    auto& run = *run_;
    if (run.calls.again) return pine::orders::cancel_all(run.machine);
    const auto kept = !keeps_calls() ? Kept() : run.keep(Run::Calls::Door::CancelAll, {}, [](Run::Calls::Call&) {});
    // The accepted orders waiting before the cancel, in their queue order, and behind them those that a
    // round has collected.
    order_machine::storage::Rows<order_machine::Ticket> waited(run.order_pool);
    const auto waits = [&](const order_machine::Order& order) {
        if (!order.margin && !order.close && !Run::requested(order.terms)) waited.push_back(order.place);
    };
    for (const auto& order : run.machine.orders()) waits(order);
    run.machine.each_collected(waits);
    pine::orders::cancel_all(run.machine);
    run.machine.accepted_orders.cancelled();
    for (const auto place : waited) run.withdrawn(place, native_order::CancelReason::User);
}

void OrderLink::allow(bool longs, bool shorts) {
    auto& settings = run_->settings;
    run_->declares([&] {
        settings.longs = settings.longs && longs;
        settings.shorts = settings.shorts && shorts;
    });
}

void OrderLink::most_units(double units) {
    run_->declares([&] {
        pine::orders::tighten(run_->settings.most_units, pine::orders::positive_limit(units));
    });
}

void OrderLink::most_loss_per_day(double loss, bool percent) {
    admit_pine_risk_max_intraday_loss(loss, percent);
    auto limits = run_->risk.limits();
    pine::orders::tighten(limits.loss_per_day.amounts[percent], loss);
    run_->declares([&] { run_->risk.declare(limits); });
}

void OrderLink::most_drawdown(double loss, bool percent) {
    auto limits = run_->risk.limits();
    pine::orders::tighten(limits.drawdown.amounts[percent], loss);
    run_->declares([&] { run_->risk.declare(limits); });
}

void OrderLink::most_fills_per_day(int fills) {
    auto limits = run_->risk.limits();
    pine::orders::tighten(limits.fills_per_day, fills);
    run_->declares([&] { run_->risk.declare(limits); });
}

int OrderLink::losing_day_count(double days) {
    // Keep the integer missing value distinct from every out-of-range count.
    const double count = std::clamp(days, double(std::numeric_limits<int>::min()) + 1,
                                    double(std::numeric_limits<int>::max()));
    return static_cast<int>(finite_amount(count, na<int>()));
}

void OrderLink::most_losing_days(int days) {
    // Even zero losses cannot be below an undefined count. Its allowance
    // is zero, while an undeclared count allows any streak.
    const double limit = days == 0 ? pine::orders::infinity : ta_number(days);
    auto limits = run_->risk.limits();
    pine::orders::tighten(limits.losing_days, limit, [](double n) { return std::fmax(0.0, n); });
    run_->declares([&] { run_->risk.declare(limits); });
}

void OrderLink::Run::put_note(std::size_t ref, const Note& words, double requested) {
    const bool units = words.kind == Note::Order && words.partition == PF_FILL_QTY_PARTITION_EXPLICIT;
    BrokerStateHashSink digest;
    digest.i(words.kind); digest.s(words.id); digest.s(words.comment); digest.i(words.partition);
    if (units) digest.d(requested);
    const auto key = note_key(words.id, words.comment, requested);
    const auto wish = units ? QuantityIntent::units(requested) : QuantityIntent::all();
    notes.records.set(ref, {words.kind, borrowed.save(words.id), borrowed.save(words.comment),
        words.kind == Note::Order ? borrowed.save(wish) : order_machine::storage::Text{},
        words.partition, words.reason, requested, note_numbers.find(key).value_or(0), digest.h});
    note_numbers.set(key, ref + 1);
}

std::size_t OrderLink::Run::own_number(const std::string& entry) const {
    if (settings.close_by_id) return 0; // with "ANY" each lot has an order of its own, whatever the number
    constexpr std::string_view front = pine::orders::close_id_front;
    std::optional<std::size_t> own;
    std::size_t next = 0; // behind the highest number in use
    bool first = false;   // is 0 in use?
    const auto look = [&](const order_machine::Order& order) {
        const auto id = order.terms.key.letters();
        if (!order.close || id.substr(0, front.size()) != front) return;
        std::size_t number = 0;
        for (const char digit : id.substr(front.size())) number = 10 * number + static_cast<std::size_t>(digit - '0');
        if (!own && order.close->id == entry) own = number;
        first = first || !number;
        next = std::max(next, number + 1);
    };
    const auto& orders = machine.orders();
    for (auto slot = machine.priced_orders(); slot < orders.size(); ++slot) look(orders[slot]);
    machine.each_collected(look); // in the notice of a fill, those that still have their turn
    return own.value_or(first ? next : 0);
}

order_machine::Steps OrderLink::Run::closing_now(const std::string& key, const std::string& entry) {
    if (!settings.close_by_id) {
        const auto place = machine.waiting_place(key);
        const auto* const order = place ? machine.order_at(place) : nullptr;
        return order && order->close ? order->steps : 0;
    }
    order_machine::Steps units = 0;
    machine.each_named(entry, [&](std::size_t, const order_machine::Lot& lot) {
        for (const auto& exit : lot.exits)
            if (!exit.asleep && exit.terms.key == key && exit.scope.id == entry && machine.sent_now(exit.cover))
                for (const auto& price : exit.work) units = order_machine::wrapped_sum(units, price.steps);
    });
    return units;
}

bool OrderLink::Run::all_served(const std::string& key, const std::string& entry) const {
    bool held = false, served = true;
    machine.each_named(entry, [&](std::size_t, const order_machine::Lot& lot) {
        held = true;
        served = lot.takers && machine.state().spent_keys.count({lot.number, key});
        return served;
    });
    return held && served;
}

void OrderLink::Run::send_close(const pine::orders::CloseCall& call, const pine::orders::Call& event, bool numbered) {
    const auto send = [&] { return pine::orders::send_close(machine, settings, call, event); };
    const auto& entry = call.entry_id;
    const bool any = settings.close_by_id;
    if (!numbered && any && all_served(event.key, entry)) {
        send();
        return warn_closes("entry_served_by_earlier_close",
            "With close_entries_rule_any, a close takes units from an entry only once, and all calls of strategy_close"
            " without a number of their own are one close. An earlier one has closed a part of this entry, so this one"
            " closes nothing of it. Give each step a number of its own as the last argument, callsite_token: 1, 2, 3,"
            " and from 1 again for the next entry.", entry);
    }
    // In the notice of a fill a close gets its units at its turn, so nobody can tell yet what is left.
    if (numbered || machine.in_round() || !closing_now(event.key, entry)) {
        send();
        return;
    }
    const auto what = send();
    using What = order_machine::Outcome::What;
    if (!any && (what == What::Nothing || what == What::Refused)) return; // the older one stands
    order_machine::Steps held = 0;
    machine.each_named(entry, [&](std::size_t, const order_machine::Lot& lot) {
        held = order_machine::wrapped_sum(held, lot.units());
    });
    if (closing_now(event.key, entry) == held) return; // the last one ends all that is held of the entry
    warn_closes("closes_count_as_one", any
        ? "With close_entries_rule_any, a second strategy_close of one entry in one calculation takes the place of the"
          " first, so less is closed than the two ask for, or nothing. Send one close for all that is wanted; numbers"
          " don't help here."
        : "A strategy_close without a number of its own takes the place of an earlier one of the same entry that still"
          " waits, so less is closed than the two ask for. Send one close for all that is wanted.", entry);
}

void OrderLink::Run::warn_closes(const char* code, const char* hint, const std::string& entry) const noexcept {
    try {
        auto& consumer = NativeExecutionConsumer::bound(host);
        if (!consumer.running()) return;
        std::string args = "{\"entry\":";
        internal::canonical_json::append_json_string(args, entry);
        args += ",\"hint\":";
        internal::canonical_json::append_json_string(args, hint);
        args += ",\"time_ms\":" + std::to_string(bar.time_ms) + '}';
        consumer.record_live_run_warning(-1, code, std::move(args));
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(host);
    }
}

} // namespace pineforge::source
