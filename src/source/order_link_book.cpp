#include "order_link_run.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_matching.hpp"

#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_adapter.hpp>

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

} // namespace

native_order::ExecutionAppliedEvent OrderLink::Run::execution_event(
        const order_machine::Fill& fill, const execution::Fill& part, Note::Kind kind) const {
    using order_machine::Price;
    native_order::ExecutionAppliedEvent event;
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
    const double before = (static_cast<double>(fill.steps) + fill.left) * market.step;
    const double left = fill.left * market.step;
    request.intent = native_order::Transact{buy ? before : -before};
    const auto& price = fill.price_order;
    switch (price.kind) {
    case Price::Market: break;
    case Price::Limit: request.trigger = native_order::Limit{price.level}; break;
    case Price::StopLimit: request.trigger = native_order::StopLimit{price.level, price.limit}; break;
    case Price::Trail: // Once armed, the working price is the stop.
    case Price::Stop: request.trigger = native_order::Stop{price.level}; break;
    }
    request.fill_priority = native_order::fill_point_priority(request.trigger, buy);
    const auto& group = fill.call.group;
    if (group.kind != order_machine::Group::None) {
        const int type = group.kind == order_machine::Group::Cancel ? 1 : 2;
        request.group = host.execution_group(group.name, type, kind == Note::Exit);
    }
    event.cycle_before = host.position_cycle_seq_;
    // A queued exit can outlive its owner. Bind only a reduction which
    // really takes that lot alone. FIFO names the book and its row range.
    if (settings.close_by_id && fill.owner && !fill.opened && fill.taken.size() == 1
        && fill.taken.front().lot == fill.owner) {
        const auto opening = held.at(fill.owner).opening;
        request.intent = native_order::Reduce{native_order::ExplicitUnits{before}};
        request.owner = native_order::BindOpening{{definition->handle.run, opening}, event.cycle_before};
        event.scope = execution::OpeningExposure{opening, event.cycle_before};
    } else if (settings.close_by_id && !fill.taken.empty()) {
        native_order::SelectedExposure selection;
        selection.cycle = event.cycle_before;
        selection.incarnations.reserve(fill.taken.size());
        for (const auto& taken : fill.taken)
            selection.incarnations.push_back(held.at(taken.lot).opening);
        event.scope = std::move(selection);
    }
    event.definition = std::move(definition);

    auto& point = event.cursor.point;
    point = current->decision.coordinate;
    point.interval_index = bar.index;
    point.open_ms = point.effective_time_ms = bar.time_ms;
    event.raw_price = machine.state().here;
    event.resolved_price = fill.price;
    // A live print keeps its source time and has no modeled waypoint.
    if (point.provenance != NativePriceProvenance::ObservedPrint) {
        point.source_price_time_ms = bar.time_ms;
        point.path_phase = phase;
        if (phase == NativePathPhase::Open) {
            point.provenance = NativePriceProvenance::ModeledOHLCOpen;
        } else if (closing && fill.call.from == order_machine::From::ThisPoint) {
            point.path_phase = NativePathPhase::None;
            point.provenance = NativePriceProvenance::CurrentExecution;
        } else if (closing && !fill.margin) {
            point.provenance = NativePriceProvenance::AfterCalculationClose;
        } else {
            point.provenance = phase == NativePathPhase::Close && !to_close && !closing
                ? NativePriceProvenance::ModeledOHLCClose : NativePriceProvenance::Confirmed;
            // All fills on a move precede passed(). Even if an opening has
            // moved the fee marker, so_far.close still starts this stretch.
            if (!at_point) {
                const auto t = native_matching::t_for_price(so_far.close, destination, event.raw_price);
                if (t && *t >= 0 && *t <= 1) event.cursor.t = *t;
            }
        }
    }
    event.filled_working = fill.steps * market.step;
    event.remaining_before = native_order::RemainingProjectionUnits{before};
    event.remaining_after = native_order::RemainingProjectionUnits{left};
    event.allowance_before = native_order::AllowanceUnits{point.ordinal, before, before};
    event.allowance_after = native_order::AllowanceUnits{point.ordinal, before, left};
    event.terminal = fill.left == 0;
    if (event.terminal)
        event.terminal_reason = native_order::AppliedTerminalReason::WorkingUnitsSatisfied;
    return event;
}

native_order::ExecutionAppliedEvent OrderLink::Run::settle(const order_machine::Fill& fill) {
    if (fill.refused) return {};

    const execution::PhysicalExecutionContext context{bar.time_ms, bar.index, std::nullopt, rate};
    const Note margin{Note::MarginCall, {}, {}};
    const auto& note = fill.margin ? margin : notes.at(fill.call.ref);
    execution::Fill part{fill.price, note.id, note.comment};

    // A fill uses the same name for the rows it closes and the lot it opens.
    switch (note.kind) {
    case Note::Entry:
    case Note::Order:
        break;
    case Note::Close:
        part.id = "__close__" + note.id;
        break;
    case Note::CloseAll:
        part.id = "__close__";
        break;
    case Note::Exit:
        if (fill.call.text) part.comment = texts.at(fill.call.text);
        break;
    case Note::MarginCall:
        part.id = kMarginCallLabel;
        part.comment = "Margin call";
        part.close_cause = execution::CloseCause::Liquidation;
        break;
    case Note::Limit:
        part.id.clear();
        if (part.comment.rfind(kFillCapCommentPrefix, 0) == 0)
            part.close_cause = execution::CloseCause::FillCap;
        else if (part.comment.rfind(kIntradayLossComment, 0) == 0
                 || part.comment.rfind(kMaxDrawdownComment, 0) == 0)
            part.close_cause = execution::CloseCause::RiskLimit;
        break;
    }

    auto event = execution_event(fill, part, note.kind);
    part.incarnation = event.definition ? event.handle().incarnation : last_opening + 1;

    // Only a close by id ties the trade list to the machine's lots.
    // Otherwise the engine spends the whole reduction from the oldest trade.
    std::vector<double> reductions;
    if (settings.close_by_id) {
        reductions.reserve(fill.taken.size());
        for (const auto& taken : fill.taken) {
            const auto& lot = held.at(taken.lot);
            double units = taken.steps * market.step;
            if (taken.steps == lot.steps) {
                // Take the actual balance left by earlier subtractions.
                for (const auto& entry : host.pyramid_entries_) {
                    if (entry.entry_incarnation == lot.opening) {
                        units = entry.qty;
                        break;
                    }
                }
            }
            reductions.push_back(units);
        }
    } else if (!fill.taken.empty()) {
        order_machine::Steps steps = 0;
        for (const auto& taken : fill.taken) steps += taken.steps;
        order_machine::Steps held_steps = 0;
        for (const auto& lot : held) held_steps += lot.second.steps;
        double units = steps * market.step;
        if (steps == held_steps) {
            // Use the host's sum so earlier partial closes leave no remainder.
            units = 0;
            for (const auto& entry : host.pyramid_entries_) units += entry.qty;
        }
        reductions.push_back(units);
    }

    // Split a flat ticket across calls. Settlement splits each share over
    // its rows and quotes percent and per-unit charges on the rows themselves.
    const double opened = fill.opened * market.step;
    std::vector<double> fees;
    if (host.commission_type_ == CommissionType::CASH_PER_ORDER)
        fees = host.quote_execution_commissions(reductions, opened, part, rate);

    for (std::size_t i = 0; i < reductions.size(); ++i) {
        const order_action::Reduce reduce{reductions[i]};
        if (!fees.empty()) part.commission_account = fees[i];
        const auto result = settings.close_by_id
            ? host.settle_native_execution_selected_at(reduce, part, context,
                execution::SelectedOpeningSet{host.position_cycle_seq_,
                                              {held.at(fill.taken[i].lot).opening}})
            : host.settle_native_execution_at(reduce, part, context);
        require_applied(result.status, "close", part.incarnation);
        event.closed_units += result.closed_units;
        event.current_ticket += result.current_ticket;
        closed += result.closed_trade_count;
        if (note.kind == Note::Exit) {
            for (std::size_t j = 0; j < result.closed_trade_count; ++j) {
                host.trades_.modify(result.first_trade_index + j, [](Trade& row) {
                    row.exit_from_bracket = true;
                });
            }
        }
    }
    for (const auto& taken : fill.taken) {
        auto& lot = held.at(taken.lot);
        lot.steps -= taken.steps;
        if (!lot.steps) held.erase(taken.lot);
    }
    if (fill.opened) {
        if (!fees.empty()) part.commission_account = fees.back();
        const auto result = host.settle_native_execution_at(
            order_action::Transact{fill.side == order_machine::Side::Buy ? opened : -opened},
            part, context);
        require_applied(result.status, "open", part.incarnation);
        event.opened_units = result.opened_units;
        event.opened_lot_incarnation = result.opened_lot_incarnation;
        event.current_ticket += result.current_ticket;
        held.emplace(fill.lot, Held{part.incarnation, fill.opened});
    }
    last_opening = part.incarnation;
    event.cycle_after = host.position_cycle_seq_;
    host.count_broker_fill();
    return event;
}

} // namespace pineforge::source
