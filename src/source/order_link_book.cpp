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

namespace pineforge::order_machine {
order_action::CommissionBasis order_ticket(const Terms&, double, double, double);
double booked_average(EntryValue, double, std::size_t,
    const std::function<std::pair<double, double>(std::size_t)>&, double, double);
}

namespace pineforge::source {
namespace {

Trade reported_cut(const order_machine::Account::Closed& cut, double units, double point_value, double rate) {
    Trade row{};
    row.entry_price = cut.entry;
    row.exit_price = cut.exit;
    row.is_long = cut.side == order_machine::Side::Buy;
    row.qty = units;
    row.entry_commission = cut.entry_fee;
    row.exit_commission = cut.exit_fee;
    row.commission = cut.entry_fee + cut.exit_fee;
    row.pnl = cut.profit;
    row.pnl_pct = internal::closed_trade_return_percent(row, point_value, rate);
    row.max_runup = cut.run_up;
    row.max_drawdown = std::abs(cut.drawdown);
    row.sampled_max_runup = cut.run_up_percent;
    row.sampled_max_drawdown = cut.drawdown_percent;
    return row;
}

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

memlink_a::Accepted::Record OrderLink::Run::child_order(
        native_order::RequestHandle parent, bool parent_buy, order_machine::Ticket cover,
        std::size_t index, const order_machine::Leg& leg,
        std::optional<double> level, order_machine::Ticket place) const {
    using namespace native_order;
    memlink_a::Accepted::Record row;
    const auto waiting = pending_children.find({parent.incarnation, cover, index});
    row.place = place;
    row.run = parent.run;
    row.incarnation = waiting ? waiting->ticket : place;
    if (waiting) row.birth = waiting->birth;
    row.parent = parent.incarnation;
    row.call = row.cover = cover;
    row.index = index;
    row.text = leg.client_terms;
    if (!level && !leg.from_opening) level = leg.level;
    if (!level) {
        const auto side = parent_buy ? order_machine::Side::Sell : order_machine::Side::Buy;
        const bool above = order_machine::Price{leg.kind}.reached_above(side);
        row.anchor = FromOwnerFill{above ? leg.level : -leg.level, false,
                                   NativeAnchorRounding::Directional};
    }
    row.trigger = order_trigger({{leg.kind, level.value_or(0)}, leg.offset}, row.anchor);
    return row;
}

native_order::RequestDefinition OrderLink::Run::placement(const order_machine::Order& order,
                                                          std::size_t ref) const {
    const bool buy = order.side == order_machine::Side::Buy;
    Notes::Local text;
    const auto note = notes.read(ref, &text);
    native_order::RequestDefinition definition;
    definition.handle = {NativeExecutionConsumer::bound(host).request_core().identity(), order.place};
    auto& request = definition.request;
    request.label = note.id;
    request.comment = note.comment;
    request.call_ordinal = order.place;
    const double units = order_machine::book_units(order.steps, market.step);
    request.intent = native_order::Transact{buy ? units : -units};
    request.trigger = order_trigger({order.price}, request.anchor);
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
    if (accepted.retire(machine, previous, orders.end() - first, legs_looked_up == machine.book_revision()))
        legs_looked_up = machine.book_revision();

    const auto old_parents = accepted.parents();
    for (auto it = first; it != orders.end(); ++it) {
        const auto& order = *it;
        if (order.margin || order.close) continue;
        NativeExecutionConsumer::OrderSource source{};
        auto receipt = consumer.take_order_acceptance(host, order.place, &source);
        if (!receipt) {
            source = {machine.sender(order).ref, order.steps};
            auto kept = std::make_shared<native_order::RequestDefinition>(placement(order, source.label));
            consumer.publish_accepted_order(host, kept);
            receipt = std::move(kept);
        }
        accepted.set(order.place, receipt, source.label, source.steps);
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
        // The journal gives the cover's ticket to its first distance, or to
        // its first fixed price if it has none. It names a child, not a turn.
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
                const auto child = child_order(parent, buy, cover.number, i, leg, std::nullopt, ticket);
                const auto birth = consumer.publish_accepted_order(host,
                    child.definition(cover.terms.key, texts.at(child.text)));
                // The journal names both kinds now. Measured on TradingView
                // with owned scripts (2026-12-22): an exit takes its place
                // in the queue when its lot opens.
                added.items.push_back({key, {ticket, birth, 0}});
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
    const double before = fill.left
        ? order_machine::book_units(static_cast<double>(fill.steps) + fill.left, market.step)
        : event.filled_working;
    const double left = order_machine::book_units(fill.left, market.step);
    request.intent = native_order::Transact{buy ? before : -before};
    request.trigger = order_trigger(fill.trigger, request.anchor);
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
            selection.incarnations.push_back(openings.at(taken.lot).number);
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

void OrderLink::Run::spent(order_machine::Ticket ticket, Book by) {
    auto opening = openings.find(ticket);
    if (!opening) return;
    if (by == Book::List) opening->place = 0;
    else opening->standing = false;
    if (opening->place || opening->standing) {
        openings.update(ticket, *opening);
    } else {
        openings.erase(ticket);
        machine.release_lot(ticket); // The list no longer needs its sender.
    }
}

std::optional<std::size_t> OrderLink::Run::list_index(order_machine::Ticket ticket) const {
    const auto opening = openings.find(ticket);
    if (!opening || !opening->place) return {};
    const auto row = std::lower_bound(entry_lots.begin(), entry_lots.end(), opening->place,
        [](const ListedLot& lot, std::uint64_t place) { return lot.place < place; });
    return row - entry_lots.begin();
}

// The account's cut selects the opening, even when FIFO and the order's
// scope differ. Read its sender while the original lot tickets are in place.
void OrderLink::Run::label_opening(std::size_t index, std::string& entry_id) const {
    const auto ticket = entry_lots[index].ticket;
    Notes::Local text;
    const auto opening = notes.read(machine.lot_sender(ticket).ref, &text);
    opening.label_trade([&](std::string name) { entry_id = std::move(name); });
}

void OrderLink::label_opening(std::size_t index, std::string& entry_id) const {
    if (index >= run_->entry_lots.size()) return; // A seeded row has no opening ticket.
    run_->label_opening(index, entry_id);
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
        part.id = fill.opened ? std::string(note.comment) : std::string{}; // A new lot takes the reason.
        part.close_cause = note.reason == RiskReason::FillsPerDay
            ? execution::CloseCause::FillCap : execution::CloseCause::RiskLimit;
        break;
    default:
        break;
    }

    auto event = execution_event(fill, part, note.kind);
    const auto placed = fill.refused ? machine.accepted_orders.placed_units(fill.place) : std::nullopt;
    if (event.definition) machine.accepted_orders.filled(fill);
    if (fill.refused) {
        if (event.definition) {
            const auto& core = NativeExecutionConsumer::bound(host).request_core();
            if (auto accepted = journal_definition(core, event.handle())) {
                event.definition = std::move(accepted);
            } else if (placed) {
                // The journal can have let go of the acceptance. A fill of its group can
                // have reduced this turn, but the order was placed with these units.
                auto definition = std::make_shared<native_order::RequestDefinition>(*event.definition);
                definition->request.intent = native_order::Transact{*placed};
                event.definition = std::move(definition);
            }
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
    if (entry_lots.size() != host.pyramid_entries_.size())
        require_applied(Status::InvalidBook, action, part.incarnation);

    // A round can already have traded past this fill. Spend this fill alone,
    // in the order in which its rows belong in the trade list.
    stage.fx = rate;
    stage.was_long = host.position_side_ == PositionSide::LONG;
    stage.incoming = fill.side == order_machine::Side::Buy ? PositionSide::LONG : PositionSide::SHORT;
    if (!fill.steps) require_applied(Status::InvalidQuantity, action, part.incarnation);
    const double whole = event.filled_working;
    // A close by id ends the machine's lots. FIFO spends the order on this
    // list's own lots, oldest first: beside a lot below zero the list can end
    // and open other lots than the machine.
    const bool by_id = whole_child || settings.close_by_id;
    stage.closes = by_id ? !fill.taken.empty()
                         : !entry_lots.empty() && host.position_side_ != stage.incoming;
    if (stage.closes) {
        // How many lots the fill ends, the last one perhaps in part.
        std::size_t cuts = fill.taken.size();
        if (!by_id) {
            cuts = 0;
            for (Steps rest = fill.steps; rest && cuts < entry_lots.size(); ++cuts)
                rest = order_machine::difference(rest, std::min(entry_lots[cuts].steps, rest));
        }
        stage.prepare(host, entry_lots.size(), cuts);
        count_work(&order_action::TradeWork::listed, entry_lots.size());
        for (std::size_t i = 0; i < entry_lots.size(); ++i)
            stage.survivors.push_back(pineforge::detail::StagedLot::capture(i, host.pyramid_entries_[i]));
    } else {
        // A fill that only opens leaves every lot in place, with the fees paid on them.
        stage.prepare(host, 0, 0);
        stage.prefix.count = entry_lots.size();
        stage.prefix.fees = host.open_entry_fee_total_;
    }

    // The ticket and its shares use the sizes booked on this fill.
    stage.ticket = order_action::commission_basis(host.execution_ticket(part, whole, rate), whole);
    Steps due = fill.steps;
    const bool priced = !whole_child && (event.definition || !rows.empty());
    const auto take = [&](std::size_t i, Steps count) {
        auto& lot = entry_lots[i];
        if (!count || count > lot.steps || count > due)
            require_applied(Status::InvalidQuantity, action, part.incarnation);
        if (lot.opening != host.pyramid_entries_[i].entry_incarnation)
            require_applied(Status::InvalidBook, action, part.incarnation);
        if (priced) {
            // The account spent the same order on the same lots.
            const auto next = stage.closing_indices.size();
            const auto cut = next < rows.size() ? rows[next] : Cuts::Row{};
            if (cut.lot != lot.ticket || cut.units() != count)
                require_applied(Status::InvalidBook, action, part.incarnation);
        }
        lot.steps = order_machine::difference(lot.steps, count);
        due = order_machine::difference(due, count);
        stage.closing_indices.push_back(i);
        stage.closing_quantities.push_back(count == fill.steps ? whole : book_units(count, market.step));
        if (lot.steps) {
            stage.survivors[i].reduce(book_units(lot.steps, market.step));
            account.read_to(0); // The entry's results follow its units.
        }
    };
    // Account for closed lots before marking the remaining position.
    if (by_id) {
        for (const auto& taken : fill.taken) {
            const auto index = list_index(taken.lot);
            if (!index) require_applied(Status::InvalidBook, action, part.incarnation);
            take(*index, taken.steps);
        }
        if (due != fill.opened) require_applied(Status::InvalidBook, action, part.incarnation);
    } else if (stage.closes) {
        for (std::size_t i = 0; i < entry_lots.size() && due; ++i)
            take(i, std::min(entry_lots[i].steps, due));
    }
    const Steps opened = due;
    stage.opening = opened == fill.steps ? whole : book_units(opened, market.step);
    stage.closed = opened ? book_units(order_machine::difference(fill.steps, opened), market.step) : whole;

    // The account has already priced these cuts. Lend their numbers to
    // the settlement stage until it has emitted this fill's trade rows.
    Trade single{};
    std::vector<Trade> multiple;
    if (!whole_child && !rows.empty() && stage.closes) {
        stage.close_slice_count = stage.closing_indices.size();
        if (stage.close_slice_count > 1) multiple.resize(stage.close_slice_count);
        stage.close_slices = multiple.empty() ? &single : multiple.data();
        for (std::size_t i = 0; i < stage.close_slice_count; ++i)
            stage.close_slices[i] = reported_cut(rows[i], stage.closing_quantities[i], settings.point_value, rate);
    }

    // Give the host the rows and the surviving lots together. Its ordinary
    // quantity walk would split the same order a second time in units.
    // Only a cut makes the sums of the list anew: they have to stay
    // additions in the order of the list.
    ListSum sum;
    if (stage.closes) {
        std::size_t survivors = 0;
        for (std::size_t i = 0; i < entry_lots.size(); ++i) {
            if (!entry_lots[i].steps) continue;
            const auto& kept = stage.survivors[i];
            sum.add(entry_lots[i].steps, kept.price, kept.qty);
            if (survivors != i) stage.survivors[survivors] = kept;
            ++survivors;
        }
        stage.survivors.resize(survivors);
    } else if (list_sum) {
        sum = *list_sum;
    } else {
        count_work(&order_action::TradeWork::listed, entry_lots.size());
        for (std::size_t i = 0; i < entry_lots.size(); ++i)
            sum.add(entry_lots[i].steps, host.pyramid_entries_[i].price, host.pyramid_entries_[i].qty);
    }
    const Steps total = opened + sum.steps;
    stage.after_qty = total == opened ? stage.opening : book_units(total, market.step);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    if (opened)
        stage.ticket.amount = internal::fixture_execution_value("fee.opening", stage.ticket.amount);
#endif
    stage.after_price = order_machine::booked_average(sum.value, stage.after_qty, 0, {}, part.price, stage.opening);

    stage.phase = PineStrategyHost::NativeSettlementStage::Phase::Ready;
    stage.status = Status::Applied;
    stage.exit_from_bracket = note.kind == Note::Exit;
    stage.exit_intent = intent;
    // Settlement presents rows to the stream before returning to the desk.
    stage.label_entry = [this](std::size_t index, std::string& id) { label_opening(index, id); };
    const auto result = host.settle_source_staged_execution(stage, part, {}, context);
    require_applied(result.status, action, part.incarnation);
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
    if (stage.closes)
        entry_lots.erase(std::remove_if(entry_lots.begin(), entry_lots.end(), [&](const ListedLot& lot) {
            if (!lot.steps) spent(lot.ticket, Book::List);
            return !lot.steps;
        }), entry_lots.end());
    for (const auto& taken : fill.taken)
        if (!taken.remaining) spent(taken.lot, Book::Machine);
    std::uint64_t place = 0;
    if (opened) {
        event.opened_units = result.opened_units;
        event.opened_lot_incarnation = result.opened_lot_incarnation;
        place = entry_lots.empty() ? 1 : entry_lots.back().place + 1;
        entry_lots.push_back({fill.place, part.incarnation, opened, place});
        sum.add(opened, part.price, stage.opening);
    }
    list_sum = sum;
    last_opening = part.incarnation;
    // The machine and the list need not both open a lot. Either names it by the order.
    if (place || fill.opened) openings.set(fill.place, {last_opening, place, fill.opened != 0});
    event.cycle_after = host.position_cycle_seq_;
    host.count_broker_fill();
    return event;
}

bool OrderLink::Run::book_children() {
    using order_machine::book_units;
    using order_machine::Steps;
    const auto count = children.size();
    const auto& lots = host.pyramid_entries_;
    if (count < 2 || count != entry_lots.size() || count != lots.size())
        return false;

    // A prior FIFO close can leave the machine and the account holding
    // different lots. Match all the children before spending any of them.
    struct Opening {
        Steps left = 0;
        std::size_t turn = 0;
        ClosedLotExcursion excursion;
    };
    order_machine::storage::Rows<Opening> originals(settlement_pool);
    originals.resize(count);
    order_machine::storage::Rows<std::size_t> order(settlement_pool);
    order.reserve(count);
    for (const auto& child : children) {
        const auto& taken = child.taken.front();
        const auto index = list_index(taken.lot);
        if (!index) return false;
        const auto& lot = entry_lots[*index];
        if (lots[*index].entry_incarnation != lot.opening
            || lot.steps != child.steps || taken.steps != child.steps
            || lots[*index].qty != book_units(lot.steps, market.step)
            || originals[*index].left)
            return false;
        originals.set(*index, {lot.steps, order.size(), {}});
        order.push_back(*index);
    }

    const bool reordered = !std::is_sorted(order.begin(), order.end());
    struct Slice {
        std::size_t lot, child;
        Steps steps;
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
            const auto lot = list_index(cut.lot).value();
            auto original = originals[lot];
            const Steps taken = std::abs(cut.steps);
            if (taken <= 0 || taken != std::min(original.left, wanted))
                return false;
            original.left -= taken;
            slices.push_back({lot, child, taken});
            original.excursion.favorable += cut.run_up;
            original.excursion.adverse += std::abs(cut.drawdown);
            originals.set(lot, original);
            wanted -= taken;
        }
    }
    if (slices.size() != child_rows) return false;
    const bool fifo = std::any_of(slices.begin(), slices.end(),
        [](const Slice& slice) { return slice.lot != slice.child; });

    // Only replay needs the original transactions. The account's cuts
    // already say which lot each child closed.
    auto* replay = host.report_replay_state();
    TradeLedger whole(std::size_t{0});
    whole.set_scratch_directory(host.report_scratch_directory());
    const execution::PhysicalExecutionContext context{bar.time_ms, bar.index, std::nullopt, rate};
    for (std::size_t i = 0; replay && fifo && i < count; ++i) {
        const auto& original = originals[i];
        const auto& lot = lots[i];
        const auto& child = children[original.turn];
        const auto exit_fee = order_machine::order_ticket(terms, rate, child.price, lot.qty).amount;
        auto row = host.build_close_trade_with_costs(lot, lot.qty, child.price,
            child.side == order_machine::Side::Sell, host.open_entry_commission(lot),
            exit_fee, context, &original.excursion, false);
        label_opening(i, row.entry_id);
        whole.push_back(std::move(row));
    }

    // Reserve counter space for the whole group before publishing the first child.
    if (fifo) {
        std::int64_t wins = host.win_trades_count_, losses = host.loss_trades_count_;
        std::int64_t evens = host.eventrades_count_;
        for (std::size_t i = 0; i < slices.size(); ++i) {
            const auto cut = rows[i];
            const auto slice = slices[i];
            const auto row = reported_cut(cut, book_units(slice.steps, market.step), settings.point_value, rate);
            if (!(row.qty > 0)) {
                for (const auto& opening : originals) {
                    const auto child = children[opening.turn];
                    settle(child, child.label, true);
                }
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                              "invalid amended trade quantity");
            }
            if (row.pnl > 0) ++wins;
            else if (row.pnl < 0) ++losses;
            else ++evens;
        }
        if (std::max({wins, losses, evens}) > std::numeric_limits<int>::max())
            throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                             "closed trade counter exhausted");
    }

    const auto first = host.closed_trade_count();
    for (std::size_t i = 0; i < count; ++i) {
        const auto& child = children[i];
        const auto start = host.closed_trade_count();
        auto event = settle(child, child.label);
        for (auto j = start; j < host.closed_trade_count(); ++j) rows.pop_front();

        // Each fill owns exactly the rows it appended. Its callback records
        // their phase, including every slice produced by a split.
        event.first_trade_index = start;
        event.closed_trade_count = host.closed_trade_count() - start;
        if (i + 1 == count && replay && reordered) {
            const auto settlement = replay->recut_tail(first, count);
            // The previous child advanced the journal. No driver point
            // separates these fills. The broker count is a different clock.
            const auto& consumer = NativeExecutionConsumer::bound(host);
            const auto parent = event.definition ? consumer.request_core().last_ordinal() + 1
                                                 : host.broker_fill_event_seq_;
            for (std::size_t j = 0; j < slices.size(); ++j) {
                const auto& slice = slices[j];
                const auto original = fifo ? whole.numeric_at(slice.lot) : host.trades_.numeric_at(first + j);
                double units, child_fee = 0;
                if (fifo) {
                    const auto transaction = whole.numeric_at(slice.child);
                    units = transaction.qty;
                    child_fee = transaction.exit_commission;
                } else {
                    units = book_units(slice.steps, market.step);
                }
                auto marker = original_trade(original, settlement + slice.lot, parent, j,
                                             slices.size(), slice.child, units);
                marker.fifo = fifo;
                // A disabled fee has no operands. An enabled fee can round to zero.
                if (fifo && terms.fee != 0.0)
                    marker.exit_fees = report::ReplayTrade::ExitFees{
                        original.exit_commission, child_fee};
                replay->replace(first + j, marker);
            }
        }
        publish(std::move(event), child);
    }
    return true;
}

} // namespace pineforge::source
