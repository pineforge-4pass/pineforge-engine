#include "order_link_run.hpp"
#include "pine_host_reads.hpp"
#include "../engine_internal.hpp"
#include "../engine_settlement_stage.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_matching.hpp"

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
    row.pnl_pct = order_action::trade_return_percent(cut.entry, cut.exit, units, row.is_long, cut.entry_fee,
                                                     cut.exit_fee, point_value, rate, 0.0);
    row.max_runup = cut.run_up;
    row.max_drawdown = -cut.drawdown;
    row.sampled_max_runup_pct = units < 0 ? 0.0 - cut.run_up_percent : cut.run_up_percent;
    row.sampled_max_drawdown_pct = units < 0 ? 0.0 - cut.drawdown_percent : cut.drawdown_percent;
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

std::shared_ptr<native_order::RequestDefinition> OrderLink::Run::placement(
        const order_machine::Order& order, std::size_t ref) const {
    const bool buy = order.side == order_machine::Side::Buy;
    Notes::Local text;
    const auto note = notes.read(ref, &text);
    auto definition = std::allocate_shared<native_order::RequestDefinition>(
        ::pineforge::detail::Live<native_order::RequestDefinition>{});
    definition->handle = {NativeExecutionConsumer::bound(host).request_core().identity(), order.place};
    auto& request = definition->request;
    request.label = note.id;
    request.comment = note.comment;
    request.call_ordinal = order.place;
    const double units = order_machine::book_units(order.steps, market.step);
    request.intent = native_order::Transact{buy ? units : -units};
    request.trigger = order_trigger({order.price}, request.anchor);
    return definition;
}

void OrderLink::Run::publish_orders(order_machine::Ticket previous) {
    // Only a row for the journal asks the run. An exit that is sent anew behind
    // its opening has none, and the quiet bars of its script go on together.
    if (detail::run_kind(host) != NativeLifecycleKind::Running) return;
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
    if (accepted.retire(machine, previous, orders.end() - first, legs_looked_up == machine.legs_left()))
        legs_looked_up = machine.legs_left();
    // An order that has been called again behind one of the host is the same one in the journal, and so is an exit that
    // waits for it.
    const bool made_again = std::exchange(calls.made_again, false);

    const auto old_parents = accepted.parents();
    for (auto it = first; it != orders.end(); ++it) {
        const auto& order = *it;
        // A request of the host is in the journal already.
        if (order.margin || order.close || requested(order.terms)) continue;
        if (made_again && accepted.count(order.place)) continue;
        auto& consumer = detail::run_consumer(host);
        NativeExecutionConsumer::OrderSource source{};
        auto receipt = consumer.take_order_acceptance(host, order.place, &source);
        if (!receipt) {
            source = {machine.sender(order).ref, order.steps};
            auto kept = placement(order, source.label);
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
    std::optional<Pending> added;
    for (const auto& cover : machine.cover()) {
        if (std::none_of(cover.legs.begin(), cover.legs.end(), deferred)) continue;
        ++covers;
        const bool fresh = cover.number > previous;
        if (!fresh) ++old_covers;
        // The first price that waits has the exit's own number, each other one a new number.
        auto available = fresh ? cover.number : order_machine::Ticket{};
        const auto publish = [&](std::size_t, const order_machine::Order& order) {
            // The exits on the lot of a request are written as it opens.
            if (order.margin || order.close || requested(order.terms)) return;
            auto& consumer = detail::run_consumer(host);
            const bool buy = order.side == order_machine::Side::Buy;
            const native_order::RequestHandle parent{consumer.request_core().identity(),
                                                     machine.incarnation(order.place)};
            for (std::size_t i = 0; i < cover.legs.size(); ++i) {
                const auto& leg = cover.legs[i];
                if (!deferred(leg)) continue;
                const ChildKey key{parent.incarnation, cover.number, i};
                if (made_again && pending_children.find(key)) continue;
                const auto ticket = available ? std::exchange(available, 0) : machine.reserve_ticket();
                if (!ticket)
                    throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {}, "child order identity exhausted");
                const auto child = child_order(parent, buy, cover.number, i, leg, std::nullopt, ticket);
                const auto birth = consumer.publish_accepted_order(host,
                    child.definition(cover.terms.key.letters(), texts.at(child.text)));
                // The journal names both kinds now. Measured on TradingView
                // with owned scripts (2026-12-22): an exit takes its place
                // in the queue when its lot opens.
                if (!added) added.emplace(order_pool);
                added->items.push_back({key, {ticket, birth}});
            }
        };
        if (fresh) machine.each_order(cover.scope.id, publish);
        else for (auto it = first; it != orders.end(); ++it)
            if (cover.scope.includes(it->terms.lot_id)) publish(0, *it);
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
    if (!added) return;
    // Publish in cover/queue/leg order above, then merge in digest order.
    // push_back doubles capacity; resize by one would copy every prefix.
    added->items.stable_sort([](const auto& a, const auto& b) { return a.key < b.key; });
    if (items.empty() && items.capacity() < added->size()) {
        pending_children = std::move(*added);
        return;
    }
    auto old = items.size(), fresh = added->size();
    for (const auto& row : added->items) items.push_back(row);
    if (!old || items[old - 1].key < items[old].key) return;
    while (fresh) {
        const auto row = added->items[fresh - 1];
        while (old && row.key < items[old - 1].key) {
            items.set(old + fresh - 1, items[old - 1]);
            --old;
        }
        items.set(old + fresh - 1, row);
        --fresh;
    }
}

// The machine holds its own order in the queue meanwhile, so no other may come in.
void OrderLink::Run::call_issued(order_machine::Ticket number) {
    NativeExecutionConsumer::bound(host).tell_inside_step([&] { host.margin_call_issued(number); });
}

void OrderLink::Run::activated(const order_machine::Instruction& terms, order_machine::Ticket place,
        order_machine::Trigger trigger, double price, order_machine::Side side, order_machine::Steps steps,
        order_machine::Ticket owner) {
    if (requested(terms)) return requests.hears->activated(terms, place, trigger, price, side, steps, owner);
    using namespace native_order;
    // A start that counts to zero ticks lets the lot see zero, even when the price at the call is
    // better (recorded). Any other trail starts at a price of the way: the account looks there
    // itself, and a lot that has ended before that look hasn't seen it (recorded).
    if (owner && trigger.level == 0) account.observe_lot(owner, 0);
    // Project the same definition and cursor as a match, with all units still outstanding.
    order_machine::Fill order{terms, side, 0, price, {}, 0, 0, owner, 0, false,
                              order_machine::Deal::None, place, steps};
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

NativeCoordinate OrderLink::Run::point_of(const order_machine::Instruction& terms) const {
    // A completed batch can still receive the opening print of the next bar.
    NativeDecisionContext stamp{};
    stamp.coordinate.input_interval_index = bar.index;
    stamp.coordinate.effective_time_ms = bar.time_ms;
    const auto* current = NativeExecutionConsumer::bound(host).current_point();
    const auto& decision = current ? current->decision : stamp;
    auto point = decision.coordinate;
    point.interval_index = bar.index;
    point.open_ms = bar.time_ms;
    // A script's own close trades there by itself. A margin call comes from the account, and a
    // request of the host has its turn in the round.
    const bool at_once = terms.from == order_machine::From::ThisPoint
        && !order_machine::is_account_call(terms) && !requested(terms);
    if (host.scheduler_.input_is_observed_ticks()) {
        point.effective_time_ms = std::max(point.effective_time_ms,
                                           decision.decision_floor_ms);
        // The closing round keeps the calculation's clock and the last print's price.
        if (closing && point.provenance == NativePriceProvenance::Calculation && !at_once) {
            point.provenance = NativePriceProvenance::AfterCalculationClose;
            point.path_phase = NativePathPhase::Close;
        }
        return point;
    }
    point.effective_time_ms = bar.time_ms;
    point.source_price_time_ms = source_time_ms;
    point.path_phase = phase;
    if (closing && at_once) {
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
    }
    return point;
}

// A live fill has the time of a trade: the one at which it happens or, behind a calculation, the
// last one before it. The calculation itself stands at the nominal end of its bar.
std::int64_t OrderLink::Run::written_at(const NativeCoordinate& point) const {
    return host.scheduler_.input_is_observed_ticks() ? point.source_price_time_ms : bar.time_ms;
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

    auto& point = event.cursor.point;
    point = point_of(fill.terms);
    event.raw_price = current && current->decision.coordinate.provenance == NativePriceProvenance::ObservedPrint
        ? current->price : machine.state().here;
    event.resolved_price = fill.price;
    // Fills on a move precede passed(). so_far.close still starts this stretch.
    if (on_the_way()) {
        const auto t = native_matching::t_for_price(so_far.close, destination, event.raw_price);
        if (t && *t >= 0 && *t <= 1) event.cursor.t = *t;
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

// Without a comment an action shows the name that its lot has in the list of open trades. It gets that as the lot is
// listed: when the host hears of the fill, others can have traded since, and the lot can be gone.
void OrderLink::Run::name_action() {
    const auto& lot = host.pyramid_entries_.raw().back();
    if (!lot.entry_comment.empty()) return;
    auto name = lot.entry_id;
    label_opening(entry_lots.size() - 1, name);
    auto& actions = host.stream_order_actions_;
    if (name != lot.entry_id) actions.comment(actions.size() - 1, name);
}

native_order::ExecutionAppliedEvent OrderLink::Run::settle(const order_machine::Fill& fill,
                                                           pine::orders::Sender sender) {
    const Note margin{Note::MarginCall, {}, order_machine::margin_call_comment};
    Notes::Local text;
    const auto note = fill.margin ? margin : notes.read(sender.ref, &text);
    // Every order has an id of its own, an account's close too. The request, a new lot and
    // the trade rows show it. Only a script's close and a margin call name their rows otherwise.
    execution::Fill part{fill.price, fill.terms.lot_id, std::string(note.comment)};

    std::string_view exit_id = part.id;
    std::string named;
    const auto intent = note.label_trade([&](std::string name) {
        named = std::move(name);
        exit_id = named;
    });
    switch (note.kind) {
    case Note::Exit:
        part.comment = texts.at(sender.text);
        break;
    case Note::MarginCall:
        exit_id = pine::orders::close_all_id;
        part.close_cause = execution::CloseCause::Liquidation;
        break;
    case Note::Limit:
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
    const auto result = write_rows(fill, {part, exit_id, intent, note.kind == Note::Exit,
                                          written_at(event.cursor.point), bar.index});
    event.closed_units = result.closed_units;
    event.current_ticket = result.current_ticket;
    if (result.opened_lot_incarnation) {
        event.opened_units = result.opened_units;
        event.opened_lot_incarnation = result.opened_lot_incarnation;
    }
    event.cycle_after = host.position_cycle_seq_;
    return event;
}

execution::Result OrderLink::Run::write_rows(const order_machine::Fill& fill, const Words& words) {
    const auto& part = words.part;
    const execution::PhysicalExecutionContext context{words.time, words.bar, std::nullopt, rate};

    using order_machine::book_units;
    using order_machine::Steps;
    using execution::Status;
    const char* action = fill.taken.empty() ? "open" : "close";
    if (entry_lots.size() != host.pyramid_entries_.size())
        require_applied(Status::InvalidBook, action, part.incarnation);

    // A round can already have traded past this fill. The account has spent every fill of it on
    // its lots, and this list loses what the cuts of this one took. They stand in front: on
    // lots of the other side, until the units of the fill are used up. The rest opens a lot.
    PineStrategyHost::NativeSettlementStage stage;
    stage.exit_id = words.exit_id;
    stage.fx = rate;
    stage.was_long = host.position_side_ == PositionSide::LONG;
    stage.incoming = fill.side == order_machine::Side::Buy ? PositionSide::LONG : PositionSide::SHORT;
    if (!fill.steps) require_applied(Status::InvalidQuantity, action, part.incarnation);
    const double whole = book_units(fill.steps, market.step);
    Steps opened = fill.steps;
    std::size_t cuts = 0;
    for (; opened && cuts < rows.size(); ++cuts) {
        const auto cut = rows[cuts];
        if (cut.side == fill.side) break;
        opened = order_machine::wrapped_difference(opened, cut.units());
    }
    stage.closes = cuts > 0;
    stage.prepare(host, cuts);

    // The fee that the account has booked for this fill. A lot that it opens bears its share.
    stage.ticket = account.fee_for(fill.price, fill.steps, rate);
    // Lend the numbers of the cuts to the settlement stage until it has
    // emitted this fill's trade rows.
    using Slice = PineStrategyHost::NativeSettlementStage::Slice;
    Slice single{};
    std::vector<Slice, ::pineforge::detail::Live<Slice>> multiple(cuts > 1 ? cuts : 0);
    stage.close_slices = multiple.empty() ? &single : multiple.data();
    stage.close_slice_count = cuts;
    // Give the host the rows and what is left of their lots together. Its ordinary
    // quantity walk would split the same order a second time in units.
    std::size_t at = 0; // A cut mostly takes the lot behind the last one.
    for (std::size_t i = 0; i < cuts; ++i, ++at) {
        const auto cut = rows[i];
        if (at == entry_lots.size() || entry_lots[at].ticket != cut.lot)
            at = list_index(cut.lot).value_or(entry_lots.size());
        if (at == entry_lots.size() || entry_lots[at].opening != host.pyramid_entries_[at].entry_incarnation)
            require_applied(Status::InvalidBook, action, part.incarnation);
        auto& lot = entry_lots[at];
        const Steps count = cut.units();
        if (count > lot.steps) require_applied(Status::InvalidQuantity, action, part.incarnation);
        lot.steps = order_machine::wrapped_difference(lot.steps, count);
        stage.closing_indices.push_back(at);
        stage.closing_quantities.push_back(count == fill.steps ? whole : book_units(count, market.step));
        auto left = pineforge::detail::StagedLot::capture(at, host.pyramid_entries_[at]);
        left.reduce(book_units(lot.steps, market.step));
        stage.cut_lots.push_back(left);
        if (lot.steps) {
            ++stage.rests;
            account.read_to(0); // The entry's results follow its units.
        }
        stage.close_slices[i] = {reported_cut(cut, stage.closing_quantities[i], settings.point_value, rate),
                                 {cut.booked, cut.open_fees}};
    }
    stage.order_cuts();
    stage.untouched = entry_lots.size() - cuts;
    stage.opening = opened == fill.steps ? whole : book_units(opened, market.step);
    stage.closed = opened ? book_units(order_machine::wrapped_difference(fill.steps, opened), market.step) : whole;

    // The script reads the position as the account has it behind this fill: in the units
    // that its money takes, at its average price. The lots keep their sizes. A fill that
    // opens leaves lots of its own side only, any other one of the other side. Adding zero
    // clears a minus sign.
    const auto position = positions.front();
    const auto side = opened ? fill.side : order_machine::other_side(fill.side);
    stage.after_qty = order_machine::along(side, position.units) + 0.0;
    stage.after_price = position.average + 0.0;
    stage.after_fees = position.fees;

    stage.phase = PineStrategyHost::NativeSettlementStage::Phase::Ready;
    stage.status = Status::Applied;
    stage.exit_from_bracket = words.from_exit;
    stage.exit_intent = words.intent;
    // Settlement presents rows to the stream before returning to the desk.
    stage.label_entry = [this](std::size_t index, std::string& id) { label_opening(index, id); };
    const auto cycle = host.position_cycle_seq_;
    const auto result = stage.commit_staged(host, part, context);
    require_applied(result.status, action, part.incarnation);
    if (fill_bar_opens.emplace(words.bar, bar.time_ms)) {
        fill_bar_digest.i(words.bar);
        fill_bar_digest.i(bar.time_ms);
    }
    closed += result.closed_trade_count;
    if (words.intent != Trade::ExitIntent::Unspecified && result.closed_trade_count) {
        exit_intent_digest.u(result.first_trade_index);
        exit_intent_digest.u(result.closed_trade_count);
        exit_intent_digest.u(static_cast<std::uint8_t>(words.intent));
    }
    std::vector<order_machine::Ticket> gone; // for the requests that name them
    if (stage.closes) {
        // Only lots that this fill has cut can be gone.
        const auto from = entry_lots.begin() + static_cast<std::ptrdiff_t>(stage.cut_lots[0].index);
        const auto to = entry_lots.begin() + static_cast<std::ptrdiff_t>(stage.cut_lots[cuts - 1].index + 1);
        entry_lots.erase(std::remove_if(from, to, [&](const ListedLot& lot) {
            if (lot.steps) return false;
            spent(lot.ticket, Book::List);
            if (requests.in_turn) gone.push_back(lot.opening);
            return true;
        }), to);
    }
    for (const auto& taken : fill.taken)
        if (!taken.remaining) spent(taken.lot, Book::Machine);
    std::uint64_t place = 0;
    if (opened) {
        place = entry_lots.empty() ? 1 : entry_lots.back().place + 1;
        entry_lots.push_back({fill.place, part.incarnation, opened, place});
    }
    last_opening = part.incarnation;
    // The machine and the list need not both open a lot. Either names it by the order.
    if (place || fill.opened) openings.set(fill.place, {last_opening, place, fill.opened != 0});
    if (place && !fill.opened) machine.note_opener(fill);
    if (place && host.stream_observe_actions_) name_action();
    if (!gone.empty()) requests.link->lost_openings(gone, part.incarnation);
    // The report's buying and holding starts at the entry of the first trade in its list: the first to
    // open, unless a lot that opened later is the first to close.
    if (cycle != 1 && host.position_cycle_seq_ == 1) {
        host.record_first_fill(host.pyramid_entries_.back().price, rate);
    } else if (result.closed_trade_count && result.first_trade_index == 0 && stage.closing_indices[0] != 0) {
        const Trade first = host.trades_.numeric_at(0);
        const auto opened_at = fill_bar_opens.find(first.entry_bar_index).value_or(first.entry_time);
        host.record_first_fill(first.entry_price, host.account_currency_fx_at(opened_at));
    }
    host.count_broker_fill();
    return result;
}

} // namespace pineforge::source
