#include "order_link_run.hpp"
#include "../engine_settlement_stage.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_matching.hpp"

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
        part.id = note.id.empty() ? "__pine_close_all" : "__close__" + note.id;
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

    // A flat fee belongs to the whole fill, including any new opening.
    // Split it by steps, leaving the last row the rest of the money.
    const bool flat_fee = host.commission_type_ == CommissionType::CASH_PER_ORDER;
    double fee_left = flat_fee ? host.commission_value_ : 0.0;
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
            const double share = remaining / kept.qty;
            kept.max_runup *= share;
            kept.max_drawdown *= share;
            kept.sampled_max_runup *= share;
            kept.sampled_max_drawdown *= share;
            kept.entry_commission_account = host.open_entry_commission(kept)
                - host.allocated_entry_commission(kept, quantity);
            kept.qty = remaining;
        }
        if (flat_fee) {
            const double share = due || fill.opened
                ? host.commission_value_ * (static_cast<double>(count) / fill.steps) : fee_left;
            const double cost = std::clamp(share, std::min(0.0, fee_left), std::max(0.0, fee_left));
            stage.current_costs.push_back(cost);
            fee_left -= cost;
        }
    };
    if (settings.close_by_id) {
        for (const auto& taken : fill.taken)
            take(held.at(taken.lot).index, taken.steps);
    } else {
        for (std::size_t i = 0; i < left.size() && due; ++i)
            take(i, std::min(left[i], due));
    }
    if (due) require_applied(Status::InvalidBook, action, part.incarnation);

    // Give the host the rows and the surviving lots together. Its ordinary
    // quantity walk would split the same order a second time in units.
    Steps total = fill.opened;
    double weighted = 0.0;
    std::size_t survivors = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (!left[i]) continue;
        total += left[i];
        auto& kept = stage.survivors[i];
        weighted += kept.price * kept.qty;
        if (survivors != i) stage.survivors[survivors] = std::move(kept);
        ++survivors;
    }
    stage.survivors.resize(survivors);
    stage.after_qty = step_units(total, market.step);
    if (fill.opened) weighted += part.price * stage.opening;
    if (stage.survivors.empty()) stage.after_price = fill.opened ? part.price : 0.0;
    else if (!fill.opened && stage.survivors.size() == 1)
        stage.after_price = stage.survivors.front().price;
    else stage.after_price = weighted / stage.after_qty;

    if (flat_fee) {
        stage.current_costs.push_back(fee_left);
        stage.ticket = host.commission_value_;
    } else {
        stage.current_costs = host.quote_execution_commissions(
            stage.closing_quantities, stage.opening, part, rate);
        for (double cost : stage.current_costs) stage.ticket += cost;
    }
    if (!std::isfinite(stage.ticket))
        require_applied(Status::InvalidAccounting, action, part.incarnation);
    stage.phase = PineStrategyHost::NativeSettlementStage::Phase::Ready;
    stage.status = Status::Applied;
    const auto result = host.settle_source_staged_execution(stage, part, {}, context);
    require_applied(result.status, action, part.incarnation);
    event.closed_units = result.closed_units;
    event.current_ticket = result.current_ticket;
    closed += result.closed_trade_count;
    if (note.kind == Note::Exit) {
        for (std::size_t j = 0; j < result.closed_trade_count; ++j) {
            host.trades_.modify(result.first_trade_index + j, [](Trade& row) {
                row.exit_from_bracket = true;
            });
        }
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

} // namespace pineforge::source
