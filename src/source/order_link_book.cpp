#include "order_link_run.hpp"
#include "../engine_internal.hpp"
#include "../engine_settlement_stage.hpp"
#include "../engine_value_invalid.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_matching.hpp"
#include "../report_replay.hpp"

#include <orders/closes.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_adapter.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::source {
namespace {

void require_applied(execution::Status status, const char* part, std::uint64_t incarnation) {
    using execution::Status;
    const char* name = "unknown status";
    switch (status) {
    case Status::Applied: return;
    case Status::NoEffect: name = "NoEffect"; break;
    case Status::InvalidPrice: name = "InvalidPrice"; break;
    case Status::InvalidQuantity: name = "InvalidQuantity"; break;
    case Status::InvalidBook: name = "InvalidBook"; break;
    case Status::UnrepresentableQuantity: name = "UnrepresentableQuantity"; break;
    case Status::InvalidAccounting: name = "InvalidAccounting"; break;
    case Status::InvalidLifecycle: name = "InvalidLifecycle"; break;
    case Status::InvalidCloseTarget: name = "InvalidCloseTarget"; break;
    }
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
        std::string("Could not ") + part + " fill " + std::to_string(incarnation) + ": " + name);
}

report::ReplayTrade original_trade(const Trade& row, std::uint64_t settlement,
                                   std::uint64_t parent, std::size_t slice,
                                   std::size_t slices, std::size_t child, double units) {
    report::ReplayTrade marker;
    marker.marked = true;
    marker.settlement = settlement;
    marker.parent = parent;
    marker.slice = slice;
    marker.slices = slices;
    marker.child = child;
    marker.transaction_qty = units;
    marker.whole_qty = row.qty;
    marker.whole_pnl = row.pnl;
    marker.whole_commission = row.commission;
    marker.whole_runup = row.max_runup;
    marker.whole_drawdown = row.max_drawdown;
    return marker;
}

native_order::DefinitionRef journal_definition(const native_order::WorkingRequestCore& core,
                                               const native_order::RequestHandle& handle) {
    for (auto i = core.history_end(); i > core.history_base(); --i) {
        const auto& row = core.history_at(i - 1);
        if (const auto* accepted = std::get_if<native_order::AcceptedEvent>(&row)) {
            if (accepted->handle() == handle) return accepted->definition;
        }
    }
    return {};
}

native_order::Trigger order_trigger(order_machine::Trigger price, const native_order::TriggerAnchor& anchor) {
    using order_machine::Price;
    switch (price.kind) {
    case Price::Market: return native_order::Market{};
    case Price::Limit: return native_order::Limit{price.level};
    case Price::StopLimit: return native_order::StopLimit{price.level, price.limit};
    case Price::Trail: return native_order::Trail{price.offset, std::holds_alternative<native_order::Absolute>(anchor)
        ? std::optional{price.level} : std::nullopt};
    case Price::Stop: return native_order::Stop{price.level};
    }
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {}, "unknown working price");
}

} // namespace

native_order::RequestDefinition OrderLink::Run::child_order(
        native_order::RequestHandle parent, bool parent_buy, order_machine::Ticket cover,
        const std::string& id, std::size_t index, const order_machine::Leg& leg,
        std::optional<double> level, order_machine::Ticket place) const {
    using namespace native_order;
    RequestDefinition definition;
    definition.handle = {parent.run, place};
    const auto waiting = pending_children.find({parent.incarnation, cover, index});
    if (waiting != pending_children.end())
        definition.birth = waiting->second.birth;
    auto& request = definition.request;
    request.intent = HostSized{HostSizedKind::Close, std::nullopt};
    request.label = id;
    request.comment = texts.at(leg.client_terms);
    request.owner = WaitForApplied{parent, NativeArmVisibility::PendingUntilArmed,
                                  NativeArmFirstMatch::AfterArmPrint, NativeArmScope::Book};
    request.call_ordinal = cover;
    request.group = Member{cover, -1 - static_cast<std::int64_t>(index), GroupEffect::Reduce};
    if (!level && !leg.from_opening) level = leg.level;
    if (!level) {
        const auto side = parent_buy ? order_machine::Side::Sell : order_machine::Side::Buy;
        const bool above = order_machine::Price{leg.kind}.reached_above(side);
        request.anchor = FromOwnerFill{above ? leg.level : -leg.level, false,
                                       NativeAnchorRounding::Directional};
    }
    request.trigger = order_trigger({{leg.kind, level.value_or(0)}, leg.offset}, request.anchor);
    request.fill_priority = fill_point_priority(request.trigger, !parent_buy);
    return definition;
}

void OrderLink::Run::publish_orders(order_machine::Ticket previous) {
    auto& consumer = NativeExecutionConsumer::bound(host);
    if (!consumer.running()) return;
    const auto& identity = consumer.request_core().identity();
    // Rebuild from the standing pairs so cancelled or replaced legs retire.
    decltype(pending_children) waiting;
    for (const auto& order : machine.orders()) {
        if (order.margin || order.close) continue;
        const bool buy = order.side == order_machine::Side::Buy;
        const native_order::RequestHandle parent{identity, order.place};
        if (order.place > previous) {
            const auto& note = notes.at(machine.sender(order).ref);
            native_order::RequestDefinition definition;
            definition.handle = parent;
            auto& request = definition.request;
            request.label = note.id;
            request.comment = note.comment;
            request.call_ordinal = order.place;
            request.intent = native_order::HostSized{native_order::HostSizedKind::Open,
                buy ? native_order::Side::Long : native_order::Side::Short};
            request.trigger = order_trigger({order.price}, request.anchor);
            request.fill_priority = native_order::fill_point_priority(request.trigger, buy);
            consumer.publish_accepted_order(host, std::move(definition));
        }
    }
    for (const auto& cover : machine.cover()) {
        // A new cover already has one ticket. Its first waiting leg can
        // use it; each additional accepted leg needs just one more.
        auto available = cover.number > previous ? cover.number : order_machine::Ticket{};
        for (const auto& order : machine.orders()) {
            if (order.margin || order.close || !cover.scope.includes(order.terms.lot_id)) continue;
            const bool buy = order.side == order_machine::Side::Buy;
            const native_order::RequestHandle parent{identity, order.place};
            for (std::size_t i = 0; i < cover.legs.size(); ++i) {
                const auto& leg = cover.legs[i];
                // A deferred level is accepted against the pending opening.
                // Other legs take their working place when the lot opens.
                if (!leg.from_opening || !std::isfinite(leg.level)) continue;
                const ChildKey key{order.place, cover.number, i};
                if (auto kept = pending_children.extract(key)) {
                    waiting.insert(std::move(kept));
                    continue;
                }
                const auto ticket = available ? std::exchange(available, 0) : machine.reserve_ticket();
                if (!ticket)
                    throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {}, "child order identity exhausted");
                auto child = child_order(parent, buy, cover.number, cover.terms.key, i, leg,
                                         std::nullopt, ticket);
                const auto birth = consumer.publish_accepted_order(host, std::move(child));
                waiting.emplace(key, PendingChild{ticket, birth});
            }
        }
    }
    pending_children.swap(waiting);
}

void OrderLink::Run::activated(const order_machine::Instruction& terms, order_machine::Ticket place,
        order_machine::Trigger trigger, double price, order_machine::Side side, order_machine::Steps steps,
        order_machine::Ticket owner) {
    using namespace native_order;
    // Project the same definition and cursor as a match, with all units still outstanding.
    order_machine::Fill order{terms, side, 0, price, {}, 0, 0, owner, 0, false, false, place, steps};
    order.trigger = trigger;
    const auto match = execution_event(order, {price, terms.key, {}}, Note::Order);
    if (!match.definition) return;
    auto event = trigger.kind == order_machine::Price::Trail
        ? ActivatedEvent{0, match.definition, ActivationKind::TrailArm, TrailWaitArm{}, TrailTrack{price}, price, match.cursor}
        : ActivatedEvent{0, match.definition, ActivationKind::StopLimit, StopLimitPending{}, StopLimitLive{}, price, match.cursor};
    // A child can start before the machine delivers its opening and enrollment.
    if (owner && !openings.count(owner)) opening_starts[owner].push_back(std::move(event));
    else NativeExecutionConsumer::bound(host).publish_activation(host, std::move(event));
}

native_order::ExecutionAppliedEvent OrderLink::Run::execution_event(
        const order_machine::Fill& fill, const execution::Fill& part, Note::Kind kind) const {
    native_order::ExecutionAppliedEvent event;
    event.filled_working = order_action::step_units(fill.steps, market.step);
    const auto& consumer = NativeExecutionConsumer::bound(host);
    if (!consumer.running()) return event; // A standalone book has no run journal.
    const auto* current = consumer.current_point();
    if (!current)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {}, "order fill outside the current bar");

    // A correction keeps its place. Reusing a name and comment for a new
    // order does not reuse that place.
    auto definition = std::make_shared<native_order::RequestDefinition>();
    definition->handle = {consumer.request_core().identity(), fill.place};
    if (fill.margin) definition->origin = native_order::RequestOrigin::KernelLiquidation;
    if (kind == Note::Limit) definition->origin = native_order::RequestOrigin::KernelRisk;
    auto& request = definition->request;
    request.label = part.id;
    request.comment = part.comment;
    request.call_ordinal = fill.place;
    const bool buy = fill.side == order_machine::Side::Buy;
    const double before = order_action::step_units(static_cast<double>(fill.steps) + fill.left, market.step);
    const double left = order_action::step_units(fill.left, market.step);
    request.intent = native_order::Transact{buy ? before : -before};
    request.trigger = order_trigger(fill.trigger, request.anchor);
    request.fill_priority = native_order::fill_point_priority(request.trigger, buy);
    if (fill.team) {
        const auto effect = fill.terms.group.kind == order_machine::Group::Cancel
            ? native_order::GroupEffect::Cancel : native_order::GroupEffect::Reduce;
        request.group = native_order::Member{fill.team, static_cast<std::int64_t>(fill.place), effect};
    }
    event.cycle_before = host.position_cycle_seq_;
    // Identify the lots closed by this fill.
    if (!fill.taken.empty()) {
        native_order::SelectedExposure selection;
        selection.cycle = event.cycle_before;
        selection.incarnations.reserve(fill.taken.size());
        for (const auto& taken : fill.taken)
            selection.incarnations.push_back(openings.at(taken.lot));
        event.scope = std::move(selection);
    }
    event.definition = std::move(definition);

    auto& point = event.cursor.point;
    point = current->decision.coordinate;
    point.interval_index = bar.index;
    point.open_ms = bar.time_ms;
    event.raw_price = machine.state().here;
    event.resolved_price = fill.price;
    if (host.scheduler_.input_is_observed_ticks()) {
        point.effective_time_ms = std::max(point.effective_time_ms,
                                           current->decision.decision_floor_ms);
        // The closing round keeps the calculation's clock and the last print's price.
        if (closing && point.provenance == NativePriceProvenance::Calculation
            && (order_machine::is_account_call(fill.terms)
                || fill.terms.from == order_machine::From::NextPoint)) {
            point.provenance = NativePriceProvenance::AfterCalculationClose;
            point.path_phase = NativePathPhase::Close;
        }
    } else {
        point.effective_time_ms = bar.time_ms;
        point.source_price_time_ms = source_time_ms;
        point.path_phase = phase;
        // A margin call there comes from the account, not from a script's close.
        if (closing && !order_machine::is_account_call(fill.terms)
            && fill.terms.from == order_machine::From::ThisPoint) {
            point.path_phase = NativePathPhase::None;
            point.provenance = NativePriceProvenance::CurrentExecution;
        } else if (closing) {
            point.provenance = NativePriceProvenance::AfterCalculationClose;
            // The execution follows the calculation. The chart open
            // labels the trade, even when the quote arrived later.
            point.effective_time_ms = current->decision.coordinate.effective_time_ms;
        } else if (phase == NativePathPhase::Open) {
            point.provenance = NativePriceProvenance::ModeledOHLCOpen;
        } else {
            point.provenance = phase == NativePathPhase::Close
                ? NativePriceProvenance::ModeledOHLCClose : NativePriceProvenance::Confirmed;
            // Fills on a move precede passed(). so_far.close still starts this stretch.
            if (!at_point) {
                const auto t = native_matching::t_for_price(so_far.close, destination, event.raw_price);
                if (t && *t >= 0 && *t <= 1) event.cursor.t = *t;
            }
        }
    }
    event.remaining_before = native_order::RemainingProjectionUnits{before};
    event.remaining_after = native_order::RemainingProjectionUnits{left};
    event.allowance_before = native_order::AllowanceUnits{point.ordinal, before, before};
    event.allowance_after = native_order::AllowanceUnits{point.ordinal, before, left};
    event.terminal = fill.left == 0;
    if (event.terminal)
        event.terminal_reason = native_order::AppliedTerminalReason::WorkingUnitsSatisfied;
    return event;
}

native_order::ExecutionAppliedEvent OrderLink::Run::settle(const order_machine::Fill& fill,
                                                           pine::orders::Sender sender,
                                                           bool whole_child,
                                                           Trade* close_slices,
                                                           std::size_t close_slice_count) {
    const Note margin{Note::MarginCall, kMarginCallLabel, "Margin call"};
    const auto& note = fill.margin ? margin : notes.at(sender.ref);
    execution::Fill part{fill.price, note.id, note.comment};
    using Intent = Trade::ExitIntent;
    auto intent = Intent::Unspecified;
    execution::Fill close_request{};
    auto request = std::cref(part);

    switch (note.kind) {
    case Note::Entry:
    case Note::Order:
        intent = Intent::Transact;
        break;
    case Note::Close:
    case Note::CloseAll:
        intent = note.id.empty() ? Intent::ClosePosition : Intent::CloseEntry;
        // Keep the request label in the ledger. Both actions and any
        // opening remainder show the name of the close.
        close_request.price = fill.price;
        close_request.id = note.kind == Note::CloseAll ? "__close__"
                         : note.id.empty() ? "__pine_close_all" : "__close__" + note.id;
        close_request.comment = note.comment;
        request = std::cref(close_request);
        part.id = pine::orders::close_name(note.id);
        break;
    case Note::Exit:
        part.comment = texts.at(sender.text);
        break;
    case Note::MarginCall:
        // Use the same public name for the close and any opening remainder.
        part.close_cause = execution::CloseCause::Liquidation;
        break;
    case Note::Limit:
        part.id.clear();
        part.close_cause = note.reason == RiskReason::FillsPerDay
            ? execution::CloseCause::FillCap : execution::CloseCause::RiskLimit;
        break;
    }

    auto event = execution_event(fill, request.get(), note.kind);
    if (fill.refused) {
        if (event.definition) {
            const auto& core = NativeExecutionConsumer::bound(host).request_core();
            if (auto accepted = journal_definition(core, event.handle()))
                event.definition = std::move(accepted);
        }
        return event;
    }
    part.incarnation = event.definition ? event.handle().incarnation : last_opening + 1;
    // A live fill uses the settling calculation or print's effective time.
    const auto& point = event.cursor.point;
    const auto time = host.scheduler_.input_is_observed_ticks()
        ? point.effective_time_ms : bar.time_ms;
    const execution::PhysicalExecutionContext context{time, bar.index, std::nullopt, rate};

    using order_action::step_units;
    using order_machine::Steps;
    using execution::Status;
    const char* action = fill.taken.empty() ? "open" : "close";
    if (!std::isfinite(part.price)) require_applied(Status::InvalidPrice, action, part.incarnation);
    if (entry_lots.size() != host.pyramid_entries_.size())
        require_applied(Status::InvalidBook, action, part.incarnation);

    // A round can already have traded past this fill. Spend this fill alone,
    // in the order in which its rows belong in the trade list.
    PineStrategyHost::NativeSettlementStage stage;
    stage.fx = rate;
    stage.was_long = host.position_side_ == PositionSide::LONG;
    stage.incoming = fill.side == order_machine::Side::Buy ? PositionSide::LONG : PositionSide::SHORT;
    if (fill.steps <= 0 || fill.opened < 0 || fill.opened > fill.steps)
        require_applied(Status::InvalidQuantity, action, part.incarnation);
    stage.opening = step_units(fill.opened, market.step);
    const Steps closing_steps = fill.steps - fill.opened;
    stage.closed = step_units(closing_steps, market.step);
    stage.closes = closing_steps != 0;
    stage.survivors = host.pyramid_entries_;
    std::vector<Steps> left;
    left.reserve(entry_lots.size());
    for (auto ticket : entry_lots) left.push_back(held.at(ticket).steps);

    // The ticket and its shares use the sizes booked on this fill.
    const double whole = event.filled_working;
    stage.ticket = order_action::commission_basis(host.execution_ticket(part, whole, rate), whole);
    Steps due = closing_steps;
    const auto take = [&](std::size_t i, Steps count) {
        if (count <= 0 || count > left.at(i) || count > due)
            require_applied(Status::InvalidQuantity, action, part.incarnation);
        left[i] -= count;
        due -= count;
        stage.closing_indices.push_back(i);
        const double quantity = step_units(count, market.step);
        stage.closing_quantities.push_back(quantity);
        if (left[i]) {
            auto& kept = stage.survivors[i];
            const double remaining = step_units(left[i], market.step);
            kept.scale_excursions(remaining / kept.qty);
            kept.qty = remaining;
        }
    };
    // Account for closed lots before marking the remaining position.
    if (whole_child) {
        for (const auto& taken : fill.taken)
            take(held.at(taken.lot).index, taken.steps);
    } else if (rows.empty() && !event.definition) {
        if (settings.close_by_id) {
            for (const auto& taken : fill.taken)
                take(held.at(taken.lot).index, taken.steps);
        } else {
            for (std::size_t i = 0; i < left.size() && due; ++i)
                take(i, std::min(left[i], due));
        }
    } else {
        for (std::size_t i = 0; i < rows.size() && due; ++i)
            take(held.at(rows[i].lot).index, std::abs(rows[i].steps));
    }
    if (due) require_applied(Status::InvalidBook, action, part.incarnation);

    // Give the host the rows and the surviving lots together. Its ordinary
    // quantity walk would split the same order a second time in units.
    Steps total = fill.opened;
    order_machine::EntryValue entries;
    std::size_t survivors = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (!left[i]) continue;
        total += left[i];
        auto& kept = stage.survivors[i];
        entries.add(host.accounting_price(kept.price), kept.qty);
        if (survivors != i) stage.survivors[survivors] = std::move(kept);
        ++survivors;
    }
    stage.survivors.resize(survivors);
    stage.after_qty = step_units(total, market.step);
    if (fill.opened) {
        double opening_fee = order_action::commission_share(stage.ticket, stage.opening);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        opening_fee = internal::fixture_execution_value("fee.opening", opening_fee);
#endif
        checked_execution_fee(opening_fee);
        entries.add(host.accounting_price(part.price), stage.opening);
    }
    stage.after_price = entries.average(stage.after_qty);

    if (!std::isfinite(stage.ticket.amount))
        require_applied(Status::InvalidAccounting, action, part.incarnation);
    stage.phase = PineStrategyHost::NativeSettlementStage::Phase::Ready;
    stage.status = Status::Applied;
    stage.exit_id = close_request.id.empty() ? note.id : close_request.id;
    stage.exit_from_bracket = note.kind == Note::Exit;
    stage.exit_intent = intent;
    stage.close_slices = close_slices;
    stage.close_slice_count = close_slice_count;
    const auto result = host.settle_source_staged_execution(stage, part, {}, context);
    require_applied(result.status, action, part.incarnation);
    if (fill_bar_opens.try_emplace(bar.index, bar.time_ms).second) {
        fill_bar_digest.i(bar.index);
        fill_bar_digest.i(bar.time_ms);
    }
    event.closed_units = result.closed_units;
    event.current_ticket = result.current_ticket;
    closed += result.closed_trade_count;
    if (intent != Intent::Unspecified && result.closed_trade_count) {
        exit_intent_digest.u(result.first_trade_index);
        exit_intent_digest.u(result.closed_trade_count);
        exit_intent_digest.u(static_cast<std::uint8_t>(intent));
    }
    if (closing_steps) {
        std::size_t next = 0;
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto ticket = entry_lots[i];
            if (!left[i]) {
                held.erase(ticket);
                continue;
            }
            auto& lot = held.at(ticket);
            lot.steps = left[i];
            lot.index = next;
            entry_lots[next++] = ticket;
        }
        entry_lots.resize(next);
    }
    if (fill.opened) {
        event.opened_units = result.opened_units;
        event.opened_lot_incarnation = result.opened_lot_incarnation;
        held.emplace(fill.lot, Held{part.incarnation, fill.opened, entry_lots.size()});
        entry_lots.push_back(fill.lot);
    }
    last_opening = part.incarnation;
    event.cycle_after = host.position_cycle_seq_;
    host.count_broker_fill();
    return event;
}

bool OrderLink::Run::book_children() {
    using order_action::step_units;
    using order_machine::Steps;
    const auto count = children.size();
    const auto& lots = host.pyramid_entries_;
    if (count < 2 || count != held.size() || count != entry_lots.size() || count != lots.size())
        return false;

    // A prior FIFO close can leave the machine and the account holding
    // different lots. Match all the children before spending any of them.
    struct Opening {
        Steps left = 0;
        std::size_t turn = 0;
        std::size_t slice_end = 0;
        ClosedLotExcursion excursion;
    };
    std::vector<Opening> originals(count);
    std::vector<std::size_t> order;
    order.reserve(count);
    for (const auto& child : children) {
        const auto& taken = child.taken.front();
        const auto it = held.find(taken.lot);
        if (it == held.end()) return false;
        const auto& lot = it->second;
        if (lot.index >= count || entry_lots[lot.index] != taken.lot
            || lots[lot.index].entry_incarnation != lot.opening
            || lot.steps != child.steps || taken.steps != child.steps
            || lots[lot.index].qty != step_units(lot.steps, market.step)
            || originals[lot.index].left)
            return false;
        originals[lot.index].left = lot.steps;
        originals[lot.index].turn = order.size();
        order.push_back(lot.index);
    }

    const bool reordered = !std::is_sorted(order.begin(), order.end());
    struct Slice {
        std::size_t lot, child;
        Steps steps, left;
        double outstanding = 0.0;
    };
    std::vector<Slice> slices;
    slices.reserve(child_rows);

    // Identify the lots closed by this fill.
    for (std::size_t i = 0; i < count; ++i) {
        const auto child = order[i];
        Steps wanted = children[i].steps;
        while (wanted > 0) {
            if (slices.size() == child_rows) return false;
            const auto& cut = rows[slices.size()];
            const auto lot = held.at(cut.lot).index;
            auto& original = originals[lot];
            const Steps taken = std::abs(cut.steps);
            if (taken <= 0 || taken != std::min(original.left, wanted))
                return false;
            original.left -= taken;
            slices.push_back({lot, child, taken, original.left});
            original.excursion.favorable += cut.run_up;
            original.excursion.adverse += std::abs(cut.drawdown);
            wanted -= taken;
        }
    }
    if (slices.size() != child_rows) return false;
    const bool recut = std::any_of(slices.begin(), slices.end(),
        [](const Slice& slice) { return slice.lot != slice.child; });

    // Quote the entire FIFO group from the opening book. A slice can
    // precede its own child, and settlement changes that book in place.
    std::vector<Trade> whole(recut ? count : 0);
    const execution::PhysicalExecutionContext context{bar.time_ms, bar.index, std::nullopt, rate};
    for (std::size_t i = 0; i < whole.size(); ++i) {
        const auto& original = originals[i];
        const auto& lot = lots[i];
        const auto& child = children[original.turn];
        const auto exit_fee = host.execution_commission_at(child.price, lot.qty, rate);
        whole[i] = host.build_close_trade_with_costs(lot, lot.qty, child.price,
            child.side == order_machine::Side::Sell, host.open_entry_commission(lot),
            exit_fee, context, &original.excursion, false);
    }

    // A later slice can fail even when every whole close is finite.
    // Validate the entire FIFO split before replacing any settlement.
    std::vector<Trade> amended;
    if (recut) {
        amended.reserve(slices.size());
        auto remaining = lots;
        auto prefix = host.trade_list_fold();
        auto sums = host.closed_profit_sums();
        for (const auto lot : order) {
            const auto& transaction = whole[lot];
            const auto ticket = order_action::commission_basis(transaction.exit_commission, transaction.qty);
            while (amended.size() < slices.size() && slices[amended.size()].child == lot) {
                auto& slice = slices[amended.size()];
                const auto& original = whole[slice.lot];
                Trade& row = amended.emplace_back(original);
                row.qty = step_units(slice.steps, market.step);
                auto& open = remaining[slice.lot];
                row.entry_commission = open.entry_fee(row.qty);
                open.qty = step_units(slice.left, market.step);
                row.exit_commission = order_action::commission_share(ticket, row.qty);
                row.commission = row.entry_commission + row.exit_commission;
                const double gross = host.lot_profit(row.entry_price, row.exit_price, row.qty, row.is_long, rate);
                row.pnl = order_action::after_fees(gross, row.entry_commission, row.exit_commission);
                const double cost = row.entry_price * row.qty * settings.point_value * rate;
                row.pnl_pct = internal::return_percent(row.pnl, cost, 0.0);
                const auto& cut = rows[amended.size() - 1];
                row.max_runup = cut.run_up;
                row.max_drawdown = std::abs(cut.drawdown);
                sums.add(row.pnl);
                slice.outstanding = host.open_entry_fees(remaining);
                internal::set_close_total(row, prefix, slice.outstanding);
                if (!internal::closed_row_all_finite(row) || !(row.qty > 0) || !sums.finite()
                    || !std::isfinite(row.cumulative_pnl)) {
                    // The fills stand. Keep the unsplit closes in opening
                    // order and expose none of the failed amendment.
                    for (const auto& opening : originals)
                        settle(children[opening.turn], children[opening.turn].label, true);
                    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                                  "non-finite amended trade row");
                }
            }
            originals[lot].slice_end = amended.size();
        }
        host.validate_close_trade_counters(amended.data(), amended.size());
    }

    const auto first = host.closed_trade_count();
    auto* replay = host.report_replay_state();
    std::uint64_t settlement = 0;
    std::size_t next = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& child = children[i];
        const auto lot = order[i];
        const auto start = host.closed_trade_count();
        const auto sums = host.closed_profit_sums();
        const auto wins = host.win_trades_count_, losses = host.loss_trades_count_;
        const auto even = host.eventrades_count_;
        const auto end = originals[lot].slice_end;
        auto event = settle(child, child.label, true, amended.data() + next, end - next);
        if (host.closed_trade_count() != start + 1)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "Global exit expected one row per opening");
        if (replay && i == 0) settlement = replay->trade(first).settlement;
        const auto& excursion = originals[lot].excursion;
        if (!recut) {
            host.trades_.modify(start, [&](Trade& row) {
                row.max_runup = excursion.favorable;
                row.max_drawdown = excursion.adverse;
            });
        } else {
            Trade& transaction = whole[lot];
            const double ticket = transaction.exit_commission;
            transaction = host.trades_[start];
            // Replay needs the order's charge before it was shared.
            transaction.exit_commission = ticket;
            transaction.max_runup = excursion.favorable;
            transaction.max_drawdown = excursion.adverse;

            // Replace this one close before its account observation. Fold
            // its slices forward from the exact sums before the close.
            host.set_closed_profit_sums(sums);
            host.win_trades_count_ = wins;
            host.loss_trades_count_ = losses;
            host.eventrades_count_ = even;
            host.trades_.resize(start);
            --closed;
            while (next < end) {
                const auto& row = amended[next];
                host.add_closed_profit(row.pnl);
                if (row.pnl > 0) ++host.win_trades_count_;
                else if (row.pnl < 0) ++host.loss_trades_count_;
                else ++host.eventrades_count_;
                host.trades_.push_back(row, slices[next].outstanding);
                ++next;
                ++closed;
            }
            if (replay) replay->resize_trades(first + next);
        }

        // Each fill owns exactly the rows it appended. Its callback records
        // their phase, including every slice produced by a split.
        event.first_trade_index = start;
        event.closed_trade_count = host.closed_trade_count() - start;
        if (i + 1 == count && replay && reordered) {
            // The previous child advanced the journal. No driver point
            // separates these fills. The broker count is a different clock.
            const auto& consumer = NativeExecutionConsumer::bound(host);
            const auto parent = event.definition ? consumer.request_core().last_ordinal() + 1
                                                 : host.broker_fill_event_seq_;
            for (std::size_t j = 0; j < slices.size(); ++j) {
                const auto& slice = slices[j];
                const auto units = recut ? whole[slice.child].qty : step_units(slice.steps, market.step);
                auto marker = original_trade(
                    recut ? whole[slice.lot] : host.trades_.numeric_at(first + j),
                    settlement + slice.lot, parent, j, slices.size(), slice.child, units);
                marker.fifo = recut;
                // Derived from the general path (no special case); no TradingView reading; internal: no visible output
                if (recut) {
                    marker.whole_exit_fee = whole[slice.lot].exit_commission;
                    marker.transaction_fee = whole[slice.child].exit_commission;
                }
                replay->replace(first + j, marker);
            }
        }
        publish(std::move(event), child);
    }
    for (std::size_t i = 0; i < child_rows; ++i) rows.pop_front();
    return true;
}

} // namespace pineforge::source
