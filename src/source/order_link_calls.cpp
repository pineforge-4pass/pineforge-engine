// SPDX-License-Identifier: Apache-2.0
#include "order_link_run.hpp"
#include "order_link_exit.hpp"
#include "pine_value_admission.hpp"
#include "pine_value_admit_doors.hpp"
#include "pine_value_admit_risk.hpp"
#include "../engine_value_invalid.hpp"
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
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

double pine::orders::detail::checked_size_price(double price) {
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    price = pineforge::internal::fixture_execution_value("slippage.sizing", price);
#endif
    return pineforge::checked_slippage_fill_price(price);
}

double pine::orders::detail::checked_grossed_unit(double unit) {
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    unit = pineforge::internal::fixture_execution_value("fee.grossed_unit", unit);
#endif
    return pineforge::checked_execution_fee(unit);
}

double pine::orders::LossLimit::threshold(double basis) const {
    const auto [cash, percent] = amounts;
    const double relative = bounded(percent) ? basis * percent / 100 : infinity;
    if (bounded(percent) && std::isfinite(basis) && !std::isfinite(relative))
        pineforge::engine_command_value_invalid_or_count("risk.threshold",
            pineforge::EngineValueStage::risk, pineforge::EngineValueReason::numeric_overflow);
    return std::min(bounded(cash) ? cash : infinity, relative);
}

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

template<class Label>
order_machine::Outcome::Why submit_entry(pine::orders::Desk& machine,
                                        const pine::orders::Settings& settings,
                                        const pine::orders::Moment& moment,
                                        const pine::orders::OrderCall& call, double margin, Label label) {
    auto size = pine::orders::entry_size(machine, settings, moment, call, margin);
    // Keep the sizing price. A barred entry has no units of its own but
    // can still close the opposite position or withdraw an older order.
    const bool allowed = call.side == order_machine::Side::Buy ? settings.longs : settings.shorts;
    if (!allowed) size = {{0, 0}, size.price};
    return pine::orders::place_entry(machine, settings, call, size, label);
}

template<class Run, class Label>
auto label_order(Run& run, const pine::orders::OrderCall& call, const pine::orders::Moment& moment,
                 Label label) {
    return [&, label](pine::orders::Sender& event, order_machine::Outcome::Why why, double units) {
        if (why == order_machine::Outcome::Why::UnrepresentableQuantity) {
            // An uncountable order can still have a nonfinite margin cost.
            const auto& terms = run.terms;
            const order_action::SubmitFunds funds(moment.price, terms.point_value, moment.rate,
                                                  terms.long_margin, terms.short_margin, moment.equity);
            const double opening = call.side == order_machine::Side::Buy ? units : -units;
            const double held = order_machine::book_units(run.machine.held(), run.settings.step);
            if (!std::isfinite(funds.required(held, opening)))
                engine_command_value_invalid_or_count("margin.required", EngineValueStage::margin,
                                                      EngineValueReason::nonfinite);
            return;
        }
        run.require_live_id(call.id);
        label(event);
    };
}

void check_direction(order_machine::Outcome::Why why, const pine::orders::OrderCall& call,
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

// Check the conversion, but keep the original input for the order library.
// In particular, never send a rounded price back through the grid.
template<class Scale>
void admit_scaled(double value, const char* field, Scale scale) {
    if (std::isfinite(value) && !std::isfinite(scale(value)))
        throw_strategy_value_invalid(field, StrategyValueReason::numeric_overflow);
}

struct Prices {
    order_machine::Side side{};
    double limit = pine::orders::none, stop = pine::orders::none;
};

void admit_strategy_order_levels(double tick, const order_machine::PriceSteps& grid,
                                 Prices entry, Prices order) {
    using order_machine::Price;
    const auto level = [&](order_machine::Side side, Price::Kind kind) {
        return [&, side, kind](double price) {
            // A nonfinite conversion is rejected before counting a working level.
            const double ticks = price / tick;
            if (!std::isfinite(ticks)) return ticks;
            return order_machine::on_tick({kind, price}, side, tick, grid).level;
        };
    };
    admit_scaled(entry.limit, value_field::entry_limit_price, level(entry.side, Price::Limit));
    admit_scaled(entry.stop, value_field::entry_stop_price, level(entry.side, Price::Stop));
    admit_scaled(order.limit, value_field::order_limit_price, level(order.side, Price::Limit));
    admit_scaled(order.stop, value_field::order_stop_price, level(order.side, Price::Stop));
}

// Read the original terms: a declared distance can have no usable price.
// A trailing offset alone does not declare a start.
bool declares_leg(const OrderLink::Exit& call) {
    return !std::isnan(call.limit) || !std::isnan(call.stop)
        || !std::isnan(call.profit) || !std::isnan(call.loss)
        || !std::isnan(call.trail_price) || !std::isnan(call.trail_points);
}

} // namespace

order_machine::ExitLevel OrderLink::Run::exit_level() const {
    return counted_exit_level;
}

void OrderLink::Run::withdrawn(order_machine::Ticket place, native_order::CancelReason reason) {
    auto& consumer = NativeExecutionConsumer::bound(host);
    if (!consumer.running()) return;
    auto older = machine.accepted_orders.take(place);
    if (!older) older = consumer.take_order_acceptance(host, place);
    if (older) consumer.publish_cancelled_order(host, std::move(older), reason);
}

template<class Command>
void OrderLink::Run::call_order(const std::string& id, Command send) {
    const auto before = machine.waiting_place(id);
    // A call can also withdraw cancel peers, including placements still
    // awaiting publication in this calculation.
    struct Peer { order_machine::storage::Text id; order_machine::Ticket place; };
    order_machine::storage::Rows<Peer> peers(order_pool);
    if (before) {
        const auto& orders = machine.orders();
        const auto target = std::find_if(orders.begin(), orders.end(),
            [before](const auto& order) { return order.place == before; });
        if (target != orders.end() && target->team && target->terms.group.kind == order_machine::Group::Cancel) {
            for (const auto& order : orders)
                if (order.place != before && order.team && order.terms.group == target->terms.group)
                    peers.push_back({order_pool->save(order.terms.key), order.place});
        }
    }
    send();
    const auto after = machine.waiting_place(id);
    if (after == before) return;
    if (before) withdrawn(before, native_order::CancelReason::User);
    for (const auto& [key, place] : peers)
        if (!machine.waiting_place(order_pool->load(key)))
            withdrawn(place, native_order::CancelReason::Group);

    // A fresh placement goes to the back. FIFO closes share the id
    // namespace but have no staged acceptance of their own.
    auto& consumer = NativeExecutionConsumer::bound(host);
    if (after && !machine.orders().back().close && consumer.running())
        consumer.stage_order_acceptance(placement(machine.orders().back()));
}

void OrderLink::Run::require_live_id(const std::string& id) const {
    const auto& slab = host.scratch_tables_for_run();
    if (!slab) return;
    const auto limit = slab->live_order_ids_limit();
    if (!limit) return;
    check_live_id(id, limit);
}

std::size_t OrderLink::Run::check_live_id(const std::string& id, std::uint64_t limit) const {
    // A key can be queued, held on several lots or working on several legs.
    // Skip the set only when even the upper bound fits another ID.
    auto possible = machine.orders().size() + machine.cover().size() + machine.lots().size();
    for (const auto& lot : machine.lots()) possible += lot.exits.size();
    if (possible < limit) return 0;

    std::unordered_set<std::string_view> live;
    bool present = false;
    const auto observe = [&](std::string_view name) {
        present |= name == id;
        if (live.size() < limit) live.insert(name);
    };
    const auto collect = [&](const auto& items, auto active) {
        for (const auto& item : items)
            if (active(item)) observe(item.terms.key);
    };
    // Use the standing orders, including covers still waiting for a lot.
    // A waiting margin call has no order ID.
    collect(machine.orders(), [](const auto& order) { return !order.margin; });
    collect(machine.cover(), [](const auto& cover) { return cover.waiting; });
    for (const auto& lot : machine.lots()) {
        observe(lot.id);
        collect(lot.exits, [](const auto& exit) {
            return !order_machine::is_account_call(exit.terms) && !exit.asleep && std::any_of(exit.work.begin(), exit.work.end(),
                [](const auto& leg) { return leg.steps > 0; });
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
    // Hashes select a chain, never decide equality. In particular, zero
    // and negative zero must still share one number.
    const order_machine::storage::Key key{
        std::hash<std::string>{}(id) ^ std::hash<double>{}(requested),
        std::hash<std::string>{}(comment)};
    const auto head = note_numbers.find(key).value_or(0);
    for (auto at = head; at;) {
        borrowed.release_pages();
        const auto r = notes.records[at - 1];
        if (r.kind == kind && r.partition == partition && r.reason == reason
            && r.requested == requested && borrowed.get(r.id) == id
            && borrowed.get(r.comment) == comment) return at - 1;
        at = r.previous;
    }
    const auto ref = notes.size();
    const auto wish = partition == PF_FILL_QTY_PARTITION_EXPLICIT
        ? QuantityIntent::units(requested) : QuantityIntent::all();
    notes.records.push_back({kind, borrowed.save(id), borrowed.save(comment),
        kind == Note::Order ? borrowed.save(wish) : order_machine::storage::Text{},
        partition, reason, requested, head});
    note_numbers.set(key, ref + 1);
    return ref;
}

std::size_t OrderLink::Run::text(const std::string& value) {
    if (value.empty()) return 0;
    if (auto ref = text_numbers.find(value)) return *ref;
    const auto ref = texts.size();
    texts.push_back(value);
    text_numbers.insert(value, ref);
    return ref;
}

void OrderLink::entry(const std::string& id, bool is_long, double limit, double stop, double qty,
                      const std::string& comment, const std::string& group, int group_kind,
                      int qty_kind) {
    require_order_id(id, "strategy.entry", "RE10131");
    auto& run = *run_;
    auto settings = run.settings;
    // Use the same signed book as Machine::quote, before this entry plays.
    const auto source = sizing_source(qty, settings.size_kind,
                                      (is_long ? 1 : -1) * run.machine.projected());
    if (std::isfinite(qty) && size_kind(qty_kind) != pine::orders::SizeKind::Units) {
        // The account retains the schedule even when the default is cash.
        settings.declare_size(size_kind(qty_kind), qty, run.terms.fee_kind,
                              run.terms.fee);
        qty = std::numeric_limits<double>::quiet_NaN();
    }
    const auto side = order_side(is_long);
    admit_strategy_order_levels(settings.tick, run.machine.price_steps(), {side, limit, stop}, {});
    const pine::orders::OrderCall call{id, side, qty, limit, stop, pine::orders::oca_group(group, group_kind)};
    const auto moment = run.moment();
    const auto label = label_order(run, call, moment, [&](pine::orders::Sender& event) {
        event.text = run.text(comment);
        event.ref = run.note(Run::Note::Entry, id, comment, source);
    });
    const auto margin = is_long ? run.terms.long_margin : run.terms.short_margin;
    run.call_order(id, [&] {
        check_direction(submit_entry(run.machine, settings, moment, call, margin, label),
                        call, "strategy.entry");
    });
}

void OrderLink::order(const std::string& id, bool is_long, double limit, double stop, double qty,
                      const std::string& comment, const std::string& group, int group_kind) {
    require_order_id(id, "strategy.order", "RE10129");
    auto& run = *run_;
    const auto side = order_side(is_long);
    admit_strategy_order_levels(run.settings.tick, run.machine.price_steps(), {}, {side, limit, stop});
    const pine::orders::OrderCall call{id, side, qty, limit, stop, pine::orders::oca_group(group, group_kind)};
    const auto moment = run.moment();
    const auto label = label_order(run, call, moment, [&](pine::orders::Sender& event) {
        event.text = run.text(comment);
        event.ref = run.note(Run::Note::Order, id, comment, sizing_source(qty, run.settings.size_kind),
                             Run::RiskReason::None, finite_amount(qty, 0.0));
    });
    const auto margin = is_long ? run.terms.long_margin : run.terms.short_margin;
    run.call_order(id, [&] {
        check_direction(pine::orders::order(run.machine, run.settings, moment, call, margin, label),
                        call, "strategy.order");
    });
}

void OrderLink::close(const std::string& entry_id, const std::string& comment, double qty,
                      double percent, bool immediately) {
    close(entry_id, comment, qty, percent, immediately, 0);
}

pine::orders::Call OrderLink::Run::admit_close(const pine::orders::CloseCall& call) const {
    auto event = pine::orders::close_event(call, closing);
    // The internal check on the close key produces no visible output.
    require_live_id(event.key);
    return event;
}

void OrderLink::close(const std::string& entry_id, const std::string& comment, double qty,
                      double percent, bool immediately, std::uint64_t place) {
    auto& run = *run_;
    const std::size_t number = place ? place - 1 : 0;
    const pine::orders::CloseCall call{
        entry_id, number, finite_amount(qty), finite_amount(percent), immediately};
    // The generator writes strategy.close_all as a close with no place and no target.
    // That close keeps the position order's id (docs/order-machine.md :91).
    auto event = !place && entry_id.empty()
        ? pine::orders::close_all_event(call, run.closing)
        : pine::orders::close_event(call, run.closing);
    // The internal check on the close key produces no visible output.
    run.require_live_id(event.key);
    event.text = run.text(comment);
    event.ref = run.note(Run::Note::Close, entry_id, comment);
    run.call_order(event.key, [&] { pine::orders::send_close(run.machine, run.settings, call, event); });
}

void OrderLink::close_all(const std::string& comment, bool immediately) {
    auto& run = *run_;
    pine::orders::CloseCall call{};
    call.immediately = immediately;
    auto event = pine::orders::close_all_event(call, run.closing);
    run.require_live_id(event.key);
    event.text = run.text(comment);
    event.ref = run.note(Run::Note::CloseAll, "", comment);
    run.call_order(event.key, [&] { pine::orders::send_close(run.machine, run.settings, call, event); });
}

void admit_exit_leg_comments(const std::optional<std::string>& profit,
                             const std::optional<std::string>& loss,
                             const std::optional<std::string>& trailing) {
    // The host checks every supplied string, even on a leg that never fills.
    for (const auto* leg : {&profit, &loss, &trailing})
        if (leg->has_value()) admit_comment(leg->value(), value_field::exit_comment);
}

bool OrderLink::has_exit_target(const std::string& from_entry) const {
    return run_ && run_->machine.has_exit_target({from_entry});
}

void OrderLink::exit(const Exit& call) {
    if (has_exit_target(call.from_entry)) exit_on_target(call);
}

void OrderLink::exit_on_target(const Exit& call) {
    auto& run = *run_;
    require_order_id(call.id, "strategy.exit", "RE10130");
    run.require_live_id(call.id);
    // A reservation alone has no order note. Zero is reserved at run start.
    const auto ref = declares_leg(call) ? run.note(Run::Note::Exit, call.id, call.comment) : 0;
    // Choose a label separately for each exit leg.
    const auto leg_text = [&](const std::optional<std::string>& leg) {
        // A nonempty leg comment takes priority.
        return run.text(leg && !leg->empty() ? *leg
                        // Use the exit comment if nonempty, otherwise the exit ID.
                        : !call.comment.empty() ? call.comment
                        : call.id);
    };
    const pine::orders::ExitCall exit_call{
        call.id, call.from_entry, finite_amount(call.qty), finite_amount(call.percent),
        call.limit, call.stop, call.trail_price,
        call.profit, call.loss, call.trail_points, call.trail_offset, call.group,
        leg_text(call.comment_profit), leg_text(call.comment_loss), leg_text(call.comment_trailing),
        ref};
    submit_exit(run.machine, run.settings, exit_call);
}

void OrderLink::cancel(const std::string& id) {
    auto& run = *run_;
    run.call_order(id, [&] {
        pine::orders::cancel(run.machine, id);
        run.machine.accepted_orders.cancelled();
    });
}

void OrderLink::cancel_all() {
    auto& run = *run_;
    // The accepted orders waiting before the cancel, in their queue order.
    order_machine::storage::Rows<order_machine::Ticket> waited(run.order_pool);
    for (const auto& order : run.machine.orders())
        if (!order.margin && !order.close)
            waited.push_back(order.place);
    pine::orders::cancel_all(run.machine);
    run.machine.accepted_orders.cancelled();
    for (const auto place : waited) run.withdrawn(place, native_order::CancelReason::User);
}

void OrderLink::allow(bool longs, bool shorts) {
    auto& run = *run_;
    run.settings.longs = longs;
    run.settings.shorts = shorts;
}

void OrderLink::most_units(double units) {
    pine::orders::tighten(run_->settings.most_units, pine::orders::positive_limit(units));
}

void OrderLink::most_loss_per_day(double loss, bool percent) {
    admit_pine_risk_max_intraday_loss(loss, percent);
    pine::orders::tighten(run_->risk.limits.loss_per_day.amounts[percent], loss);
}

void OrderLink::most_drawdown(double loss, bool percent) {
    pine::orders::tighten(run_->risk.limits.drawdown.amounts[percent], loss);
}

void OrderLink::most_fills_per_day(int fills) {
    pine::orders::tighten(run_->risk.limits.fills_per_day, fills);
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
    pine::orders::tighten(run_->risk.limits.losing_days, limit,
                          [](double n) { return std::fmax(0.0, n); });
}

} // namespace pineforge::source
