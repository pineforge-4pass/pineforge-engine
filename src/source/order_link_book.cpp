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
    const auto waiting = pending_children.find({parent.incarnation, cover, index});
    definition.handle = {parent.run, waiting ? waiting->ticket : place};
    if (waiting) definition.birth = waiting->birth;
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

native_order::RequestDefinition OrderLink::Run::placement(const order_machine::Order& order) const {
    const bool buy = order.side == order_machine::Side::Buy;
    Notes::Local text;
    const auto note = notes.read(machine.sender(order).ref, &text);
    native_order::RequestDefinition definition;
    definition.handle = {NativeExecutionConsumer::bound(host).request_core().identity(), order.place};
    auto& request = definition.request;
    request.label = note.id;
    request.comment = note.comment;
    request.call_ordinal = order.place;
    const double units = order_machine::book_units(order.steps, market.step);
    request.intent = native_order::Transact{buy ? units : -units};
    request.trigger = order_trigger({order.price}, request.anchor);
    request.fill_priority = native_order::fill_point_priority(request.trigger, buy);
    return definition;
}

void OrderLink::Run::publish_orders(order_machine::Ticket previous) {
    auto& consumer = NativeExecutionConsumer::bound(host);
    if (!consumer.running()) return;
    const auto& identity = consumer.request_core().identity();
    const auto& orders = machine.orders();
    // Calls append new turns, even if a cancellation invalidated the
    // resting prefix. Requeues during matching precede `previous`.
    const auto rested = orders.begin() + machine.resting_orders();
    auto first = rested;
    if (first == orders.begin()) {
        first = orders.end();
        while (first != orders.begin() && (first - 1)->place > previous) --first;
    }
    auto& accepted = machine.accepted_orders;
    accepted.retire(machine, previous, orders.end() - first);

    const auto old_parents = accepted.parents();
    for (auto it = first; it != orders.end(); ++it) {
        const auto& order = *it;
        if (order.margin || order.close) continue;
        auto receipt = consumer.take_order_acceptance(host, order.place);
        if (!receipt) {
            auto kept = std::make_shared<native_order::RequestDefinition>(placement(order));
            kept->birth = consumer.publish_accepted_order(host, *kept);
            receipt = std::move(kept);
        }
        accepted.set(order.place, receipt);
    }
    // A cover amendment always takes a fresh number. A surviving cover
    // already has every eligible leg of every surviving parent, even if
    // the parent's working place changed between calculations.
    const auto deferred = [](const order_machine::Leg& leg) {
        return leg.kind != order_machine::Price::Market && std::isfinite(leg.level);
    };
    std::size_t covers = 0, old_covers = 0;
    Pending added(order_pool);
    for (const auto& cover : machine.cover()) {
        if (std::none_of(cover.legs.begin(), cover.legs.end(), deferred)) continue;
        ++covers;
        const bool fresh = cover.number > previous;
        if (!fresh) ++old_covers;
        // A distance already uses the cover's ticket for its first turn.
        // Publishing a fixed price must not take that turn away.
        const bool has_distance = std::any_of(cover.legs.begin(), cover.legs.end(),
            [&](const auto& leg) { return leg.from_opening && deferred(leg); });
        auto available = fresh ? cover.number : order_machine::Ticket{};
        for (auto it = fresh ? orders.begin() : first; it != orders.end(); ++it) {
            const auto& order = *it;
            if (order.margin || order.close || !cover.scope.includes(order.terms.lot_id)) continue;
            const bool buy = order.side == order_machine::Side::Buy;
            const native_order::RequestHandle parent{identity, machine.incarnation(order.place)};
            for (std::size_t i = 0; i < cover.legs.size(); ++i) {
                const auto& leg = cover.legs[i];
                if (!deferred(leg)) continue;
                const ChildKey key{parent.incarnation, cover.number, i};
                const auto ticket = available && (leg.from_opening || !has_distance)
                    ? std::exchange(available, 0) : machine.reserve_ticket();
                if (!ticket)
                    throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {}, "child order identity exhausted");
                auto child = child_order(parent, buy, cover.number, cover.terms.key, i, leg,
                                         std::nullopt, ticket);
                const auto birth = consumer.publish_accepted_order(host, std::move(child));
                // The journal names both kinds now. Only a distance has
                // a preassigned place in the machine's matching queue.
                added.items.push_back({key, {ticket, birth, leg.from_opening ? ticket : 0}});
            }
        }
    }
    // Only a withdrawal can shrink the old set. Compact it in key order
    // before merging the newly published pairs into the same storage.
    auto& items = pending_children.items;
    if (!old_parents || !old_covers) {
        items.clear();
    } else if (!items.empty() && accepted.lost_pairs(old_parents, old_covers)) {
        order_machine::storage::Index<> live(order_pool);
        for (const auto& cover : machine.cover())
            if (cover.number <= previous && std::any_of(cover.legs.begin(), cover.legs.end(), deferred))
                live.insert(cover.number);
        std::size_t kept = 0;
        for (std::size_t i = 0; i < items.size(); ++i) {
            const auto row = items[i];
            if (!accepted.contains(row.key.parent) || !live.count(row.key.cover)) continue;
            if (i != kept) items.set(kept, row);
            ++kept;
        }
        items.resize(kept);
    }
    accepted.published(machine.state().tail, covers);
    if (added.empty()) return;
    // Publish in cover/queue/leg order above, then merge in digest order.
    // push_back doubles capacity; resize by one would copy every prefix.
    added.items.stable_sort([](const auto& a, const auto& b) { return a.key < b.key; });
    if (items.empty() && items.capacity() < added.size()) {
        pending_children = std::move(added);
        return;
    }
    auto old = items.size(), fresh = added.size();
    for (const auto& row : added.items) items.push_back(row);
    if (!old || items[old - 1].key < items[old].key) return;
    while (fresh) {
        const auto row = added.items[fresh - 1];
        while (old && row.key < items[old - 1].key) {
            items.set(old + fresh - 1, items[old - 1]);
            --old;
        }
        items.set(old + fresh - 1, row);
        --fresh;
    }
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
    if (owner && !openings.find(owner)) opening_starts.add(owner, std::move(event));
    else NativeExecutionConsumer::bound(host).publish_activation(host, std::move(event));
}

native_order::ExecutionAppliedEvent OrderLink::Run::execution_event(
        const order_machine::Fill& fill, const execution::Fill& part, Note::Kind kind) const {
    native_order::ExecutionAppliedEvent event;
    event.filled_working = order_machine::book_units(fill.steps, market.step);
    const auto& consumer = NativeExecutionConsumer::bound(host);
    const auto* journal = consumer.settlement_journal();
    if (!journal) return event;
    const auto* current = consumer.current_point();
    if (!current && consumer.running())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {}, "order fill outside the current bar");

    // A later turn keeps the accepted request. A replacement starts another.
    auto definition = std::make_shared<native_order::RequestDefinition>();
    const auto incarnation = machine.incarnation(fill.place);
    definition->handle = {journal->identity(), incarnation};
    if (fill.margin) definition->origin = native_order::RequestOrigin::KernelLiquidation;
    if (kind == Note::Limit) definition->origin = native_order::RequestOrigin::KernelRisk;
    auto& request = definition->request;
    request.label = part.id;
    request.comment = part.comment;
    request.call_ordinal = incarnation;
    const bool buy = fill.side == order_machine::Side::Buy;
    const double before = order_machine::book_units(static_cast<double>(fill.steps) + fill.left, market.step);
    const double left = order_machine::book_units(fill.left, market.step);
    request.intent = native_order::Transact{buy ? before : -before};
    request.trigger = order_trigger(fill.trigger, request.anchor);
    request.fill_priority = native_order::fill_point_priority(request.trigger, buy);
    if (fill.team) {
        const auto effect = fill.terms.group.kind == order_machine::Group::Cancel
            ? native_order::GroupEffect::Cancel : native_order::GroupEffect::Reduce;
        request.group = native_order::Member{fill.team, static_cast<std::int64_t>(incarnation), effect};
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

    // A completed batch can still receive the opening print of the next bar.
    NativeDecisionContext stamp{};
    stamp.coordinate.input_interval_index = bar.index;
    stamp.coordinate.effective_time_ms = bar.time_ms;
    const auto& decision = current ? current->decision : stamp;
    auto& point = event.cursor.point;
    point = decision.coordinate;
    point.interval_index = bar.index;
    point.open_ms = bar.time_ms;
    event.raw_price = current && point.provenance == NativePriceProvenance::ObservedPrint
        ? current->price : machine.state().here;
    event.resolved_price = fill.price;
    if (host.scheduler_.input_is_observed_ticks()) {
        point.effective_time_ms = std::max(point.effective_time_ms,
                                           decision.decision_floor_ms);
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
            point.effective_time_ms = decision.coordinate.effective_time_ms;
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

// The account's cut selects an opening, even when FIFO and the order's
// scope differ. The desk indexes its sender by lot ticket, not incarnation.
OrderLink::Run::Note OrderLink::Run::opening_note(std::size_t index, Notes::Local& text) const {
    const auto ticket = entry_lots[index];
    return notes.read(machine.lot_sender(ticket).ref, &text);
}

// A trade normally keeps the order id. Apply the same naming rule at either end.
template<class SetName>
Trade::ExitIntent OrderLink::Run::Note::label_trade(SetName set_name) const {
    using Intent = Trade::ExitIntent;
    switch (kind) {
    case Entry:
    case Order:
        return Intent::Transact;
    case Close:
    case CloseAll:
        set_name(pine::orders::close_name(std::string(id)));
        return id.empty() ? Intent::ClosePosition : Intent::CloseEntry;
    default:
        return Intent::Unspecified;
    }
}

// The trade list names the opening the same way at a mark and at a fill.
// The lot itself keeps the order id for later calls.
void OrderLink::label_opening(std::size_t index, std::string& entry_id) const {
    if (index >= run_->entry_lots.size()) return; // A seeded row has no opening ticket.
    Run::Notes::Local text;
    run_->opening_note(index, text).label_trade([&](std::string name) { entry_id = std::move(name); });
}

native_order::ExecutionAppliedEvent OrderLink::Run::settle(const order_machine::Fill& fill,
                                                           pine::orders::Sender sender,
                                                           bool whole_child) {
    // Script orders have a key. The account puts its name on the lot instead.
    const Note margin{Note::MarginCall, {}, order_machine::margin_call_comment};
    Notes::Local text;
    const auto note = fill.margin ? margin : notes.read(sender.ref, &text);
    const auto& order_id = fill.margin ? fill.terms.lot_id : fill.terms.key;
    execution::Fill part{fill.price, order_id, std::string(note.comment)};
    using Intent = Trade::ExitIntent;

    // The request and any new lot keep the order id. Only trade rows use labels.
    PineStrategyHost::NativeSettlementStage stage;
    stage.exit_id = note.id;
    std::string exit_id;
    const auto intent = note.label_trade([&](std::string name) {
        exit_id = std::move(name);
        stage.exit_id = exit_id;
    });
    switch (note.kind) {
    case Note::Exit:
        part.comment = texts.at(sender.text);
        break;
    case Note::MarginCall:
        stage.exit_id = pine::orders::close_all_id;
        part.close_cause = execution::CloseCause::Liquidation;
        break;
    case Note::Limit:
        stage.exit_id = note.comment; // Every risk close shows its reason as the exit id; daily loss and drawdown use the same reason text as the Pine route.
        part.id.clear();
        part.close_cause = note.reason == RiskReason::FillsPerDay
            ? execution::CloseCause::FillCap : execution::CloseCause::RiskLimit;
        break;
    default:
        break;
    }

    auto event = execution_event(fill, part, note.kind);
    if (event.definition) machine.accepted_orders.filled(fill);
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

    using order_machine::book_units;
    using order_machine::Steps;
    using execution::Status;
    const char* action = fill.taken.empty() ? "open" : "close";
    if (!std::isfinite(part.price)) require_applied(Status::InvalidPrice, action, part.incarnation);
    if (entry_lots.size() != host.pyramid_entries_.size())
        require_applied(Status::InvalidBook, action, part.incarnation);

    // A round can already have traded past this fill. Spend this fill alone,
    // in the order in which its rows belong in the trade list.
    stage.fx = rate;
    stage.was_long = host.position_side_ == PositionSide::LONG;
    stage.incoming = fill.side == order_machine::Side::Buy ? PositionSide::LONG : PositionSide::SHORT;
    if (fill.steps <= 0 || fill.opened < 0 || fill.opened > fill.steps)
        require_applied(Status::InvalidQuantity, action, part.incarnation);
    stage.opening = book_units(fill.opened, market.step);
    const Steps closing_steps = fill.steps - fill.opened;
    stage.closed = book_units(closing_steps, market.step);
    stage.closes = closing_steps != 0;
    const auto cuts = std::max({entry_lots.size(), rows.size(), fill.taken.size()});
    stage.prepare(host, entry_lots.size(), closing_steps ? cuts : 0);
    for (std::size_t i = 0; i < entry_lots.size(); ++i)
        stage.survivors.push_back(pineforge::detail::StagedLot::capture(i, host.pyramid_entries_[i]));
    auto& left = remaining_steps;
    left.clear();
    for (auto ticket : entry_lots) left.push_back(held.at(ticket).steps);

    // The ticket and its shares use the sizes booked on this fill.
    const double whole = event.filled_working;
    stage.ticket = order_action::commission_basis(host.execution_ticket(part, whole, rate), whole);
    Steps due = closing_steps;
    const auto take = [&](std::size_t i, Steps count) {
        if (count <= 0 || count > left[i] || count > due)
            require_applied(Status::InvalidQuantity, action, part.incarnation);
        if (held.at(entry_lots[i]).opening != host.pyramid_entries_[i].entry_incarnation)
            require_applied(Status::InvalidBook, action, part.incarnation);
        left.set(i, left[i] - count);
        due -= count;
        stage.closing_indices.push_back(i);
        const double quantity = book_units(count, market.step);
        stage.closing_quantities.push_back(quantity);
        if (left[i]) {
            auto& kept = stage.survivors[i];
            const double remaining = book_units(left[i], market.step);
            kept.reduce(remaining);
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
    stage.after_qty = book_units(total, market.step);
    // Check the charges in booking order, with any opening share last.
    double fees = 0.0;
    for (double units : stage.closing_quantities) {
        const double cost = order_action::commission_share(stage.ticket, units);
        if (!std::isfinite(cost)) {
            engine_command_value_invalid_or_count("fee.commission", EngineValueStage::fee,
                                                  EngineValueReason::nonfinite);
            require_applied(Status::InvalidAccounting, action, part.incarnation);
        }
        fees = checked_execution_fee(fees + cost);
        if (!std::isfinite(fees))
            require_applied(Status::InvalidAccounting, action, part.incarnation);
    }
    if (fill.opened) {
        double opening_fee = order_action::commission_share(stage.ticket, stage.opening);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        opening_fee = internal::fixture_execution_value("fee.opening", opening_fee);
#endif
        checked_execution_fee(opening_fee);
        fees = checked_execution_fee(fees + opening_fee);
        if (!std::isfinite(fees))
            require_applied(Status::InvalidAccounting, action, part.incarnation);
        entries.add(host.accounting_price(part.price), stage.opening);
    }
    stage.after_price = entries.average(stage.after_qty);

    checked_execution_fee(stage.ticket.amount);
    if (!std::isfinite(stage.ticket.amount))
        require_applied(Status::InvalidAccounting, action, part.incarnation);
    stage.phase = PineStrategyHost::NativeSettlementStage::Phase::Ready;
    stage.status = Status::Applied;
    stage.exit_from_bracket = note.kind == Note::Exit;
    stage.exit_intent = intent;
    const auto result = host.settle_source_staged_execution(stage, part, {}, context);
    require_applied(result.status, action, part.incarnation);
    // Label only the closed part, before compacting the trade-list tickets.
    for (std::size_t i = 0; i < result.closed_trade_count; ++i) {
        const auto index = stage.closing_indices[i];
        Notes::Local opening;
        opening_note(index, opening).label_trade([&](std::string name) {
            host.trades_.modify(result.first_trade_index + i,
                [&](Trade& row) { row.entry_id = std::move(name); });
        });
    }
    if (fill_bar_opens.emplace(bar.index, bar.time_ms)) {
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
            auto lot = held.at(ticket);
            lot.steps = left[i];
            lot.index = next;
            held.set(ticket, lot);
            entry_lots.set(next++, ticket);
        }
        entry_lots.resize(next);
    }
    if (fill.opened) {
        event.opened_units = result.opened_units;
        event.opened_lot_incarnation = result.opened_lot_incarnation;
        held.insert(fill.lot, Held{part.incarnation, fill.opened, entry_lots.size()});
        entry_lots.push_back(fill.lot);
    }
    last_opening = part.incarnation;
    event.cycle_after = host.position_cycle_seq_;
    host.count_broker_fill();
    return event;
}

bool OrderLink::Run::book_children() {
    using order_machine::book_units;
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
        double outstanding = 0;
    };
    order_machine::storage::Rows<Opening> originals(settlement_pool);
    originals.resize(count);
    order_machine::storage::Rows<std::size_t> order(settlement_pool);
    order.reserve(count);
    for (const auto& child : children) {
        const auto& taken = child.taken.front();
        const auto it = held.find(taken.lot);
        if (!it) return false;
        const auto& lot = it->second;
        if (lot.index >= count || entry_lots[lot.index] != taken.lot
            || lots[lot.index].entry_incarnation != lot.opening
            || lot.steps != child.steps || taken.steps != child.steps
            || lots[lot.index].qty != book_units(lot.steps, market.step)
            || originals[lot.index].left)
            return false;
        originals.set(lot.index, {lot.steps, order.size(), 0, {},
                                 host.open_entry_commission(lots[lot.index])});
        order.push_back(lot.index);
    }

    const bool reordered = !std::is_sorted(order.begin(), order.end());
    struct Slice {
        std::size_t lot, child;
        Steps steps;
        double outstanding;
        double booked_profit = 0.0;
    };
    order_machine::storage::Rows<Slice> slices(settlement_pool);
    slices.reserve(child_rows);

    // Identify the lots closed by this fill.
    for (std::size_t i = 0; i < count; ++i) {
        const auto child = order[i];
        Steps wanted = children[i].steps;
        while (wanted > 0) {
            if (slices.size() == child_rows) return false;
            const auto& cut = rows[slices.size()];
            const auto lot = held.at(cut.lot).index;
            auto original = originals[lot];
            const Steps taken = std::abs(cut.steps);
            if (taken <= 0 || taken != std::min(original.left, wanted))
                return false;
            original.left -= taken;
            slices.push_back({lot, child, taken,
                lots[lot].entry_fee(book_units(original.left, market.step))});
            original.excursion.favorable += cut.run_up;
            original.excursion.adverse += std::abs(cut.drawdown);
            originals.set(lot, original);
            wanted -= taken;
        }
    }
    if (slices.size() != child_rows) return false;
    const bool recut = std::any_of(slices.begin(), slices.end(),
        [](const Slice& slice) { return slice.lot != slice.child; });

    // Quote the entire FIFO group from the opening book. A slice can
    // precede its own child, and settlement changes that book in place.
    // Use the ledger's fixed transfer workspace only. The group's optional
    // bytes, including all its index rows, belong to settlement_pool.
    TradeLedger whole(std::size_t{0});
    whole.set_scratch_directory(host.report_scratch_directory());
    const execution::PhysicalExecutionContext context{bar.time_ms, bar.index, std::nullopt, rate};
    for (std::size_t i = 0; recut && i < count; ++i) {
        const auto& original = originals[i];
        const auto& lot = lots[i];
        const auto& child = children[original.turn];
        const auto exit_fee = host.execution_commission_at(child.price, lot.qty, rate);
        auto row = host.build_close_trade_with_costs(lot, lot.qty, child.price,
            child.side == order_machine::Side::Sell, host.open_entry_commission(lot),
            exit_fee, context, &original.excursion, false);
        Notes::Local opening;
        opening_note(i, opening).label_trade([&](std::string name) { row.entry_id = std::move(name); });
        whole.push_back(std::move(row));
    }

    // A later slice can fail even when every whole close is finite.
    // Validate the entire FIFO split before replacing any settlement.
    TradeLedger amended(std::size_t{0});
    amended.set_scratch_directory(host.report_scratch_directory());
    if (recut) {
        std::int64_t wins = host.win_trades_count_, losses = host.loss_trades_count_;
        std::int64_t evens = host.eventrades_count_;
        auto prefix = host.trade_list_fold();
        auto sums = host.closed_profit_sums();
        for (const auto lot : order) {
            const auto transaction = whole.numeric_at(lot);
            const auto ticket = order_action::commission_basis(transaction.exit_commission, transaction.qty);
            while (amended.size() < slices.size() && slices[amended.size()].child == lot) {
                auto slice = slices[amended.size()];
                Trade row = whole[slice.lot];
                row.qty = book_units(slice.steps, market.step);
                const auto& open = lots[slice.lot];
                row.entry_commission = open.entry_fee(row.qty);
                auto original = originals[slice.lot];
                // Transfer the change in this lot's fee before replacing the
                // slice's remaining fee with the whole book's for the list.
                const double paid = original.outstanding - slice.outstanding;
                original.outstanding = std::exchange(slice.outstanding, 0.0);
                originals.set(slice.lot, original);
                row.exit_commission = order_action::commission_share(ticket, row.qty);
                row.commission = row.entry_commission + row.exit_commission;
                const double gross = host.lot_profit(row.entry_price, row.exit_price, row.qty, row.is_long, rate);
                row.pnl = order_action::after_fees(gross, row.entry_commission, row.exit_commission);
                row.pnl_pct = internal::closed_trade_return_percent(row, settings.point_value, rate);
                const auto cut = rows[amended.size()];
                row.max_runup = cut.run_up;
                row.max_drawdown = std::abs(cut.drawdown);
                record_cut_samples(row, cut);
                slice.booked_profit = order_action::after_fees(gross, paid, row.exit_commission);
                sums.add(slice.booked_profit);
                // Same left-to-right sum as open_entry_fees, without a
                // duplicate book of all the entry labels and comments.
                for (const auto& opening : originals) slice.outstanding += opening.outstanding;
                slices.set(amended.size(), slice);
                internal::set_close_total(row, prefix, slice.outstanding);
                if (!internal::closed_row_all_finite(row) || !(row.qty > 0) || !sums.finite()
                    || !std::isfinite(row.cumulative_pnl)) {
                    // The fills stand. Keep the unsplit closes in opening
                    // order and expose none of the failed amendment.
                    for (const auto& opening : originals) {
                        const auto child = children[opening.turn];
                        settle(child, child.label, true);
                    }
                    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                                  "non-finite amended trade row");
                }
                if (row.pnl > 0) ++wins;
                else if (row.pnl < 0) ++losses;
                else ++evens;
                amended.push_back(std::move(row));
            }
            auto opening = originals[lot];
            opening.slice_end = amended.size();
            originals.set(lot, opening);
        }
        if (std::max({wins, losses, evens}) > std::numeric_limits<int>::max())
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                             "closed trade counter exhausted");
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
        auto event = settle(child, child.label, true);
        if (host.closed_trade_count() != start + 1)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "Global exit expected one row per opening");
        if (replay && i == 0) settlement = replay->trade(first).settlement;
        const auto& excursion = originals[lot].excursion;
        if (!recut) {
            host.trades_.modify(start, [&](Trade& row) {
                row.max_runup = excursion.favorable;
                row.max_drawdown = excursion.adverse;
                record_cut_samples(row, rows[i]);
            });
        } else {
            const double ticket = whole.numeric_at(lot).exit_commission;
            auto transaction = host.trades_[start];
            // Replay needs the order's charge before it was shared.
            transaction.exit_commission = ticket;
            transaction.max_runup = excursion.favorable;
            transaction.max_drawdown = excursion.adverse;
            whole.replace_deferred(lot, transaction);

            // Replace this one close before its account observation. Fold
            // its slices forward from the exact sums before the close.
            host.set_closed_profit_sums(sums);
            host.win_trades_count_ = wins;
            host.loss_trades_count_ = losses;
            host.eventrades_count_ = even;
            host.trades_.resize(start);
            --closed;
            while (next < end) {
                auto row = amended[next];
                // The committed whole close supplies the same five exit
                // fields as the settlement stage's contiguous slice view.
                row.exit_time = transaction.exit_time;
                row.exit_id = transaction.exit_id;
                row.exit_comment = transaction.exit_comment;
                row.exit_from_bracket = transaction.exit_from_bracket;
                row.exit_intent = transaction.exit_intent;
                host.add_closed_profit(slices[next].booked_profit);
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
                const auto original = recut ? whole.numeric_at(slice.lot) : host.trades_.numeric_at(first + j);
                double units, child_fee = 0;
                if (recut) {
                    const auto transaction = whole.numeric_at(slice.child);
                    units = transaction.qty;
                    child_fee = transaction.exit_commission;
                } else {
                    units = book_units(slice.steps, market.step);
                }
                auto marker = original_trade(original, settlement + slice.lot, parent, j,
                                             slices.size(), slice.child, units);
                marker.fifo = recut;
                // A disabled fee has no operands. An enabled fee can round to zero.
                if (recut && terms.fee != 0.0)
                    marker.exit_fees = report::ReplayTrade::ExitFees{
                        original.exit_commission, child_fee};
                replay->replace(first + j, marker);
            }
        }
        publish(std::move(event), child);
    }
    for (std::size_t i = 0; i < child_rows; ++i) rows.pop_front();
    return true;
}

} // namespace pineforge::source
