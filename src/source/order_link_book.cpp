#include "order_link_run.hpp"
#include "../engine_internal.hpp"
#include "../engine_settlement_stage.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_matching.hpp"
#include "../report_replay.hpp"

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

double take_flat_fee(double ticket, double& left, order_machine::Steps steps,
                     order_machine::Steps total, bool last) {
    const double share = last ? left : ticket * (static_cast<double>(steps) / total);
    const double cost = std::clamp(share, std::min(0.0, left), std::max(0.0, left));
    left -= cost;
    return cost;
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
    if (fill.team) {
        const auto effect = fill.terms.group.kind == order_machine::Group::Cancel
            ? native_order::GroupEffect::Cancel : native_order::GroupEffect::Reduce;
        request.group = native_order::Member{fill.team, static_cast<std::int64_t>(fill.place), effect};
    }
    event.cycle_before = host.position_cycle_seq_;
    // Rule 15. What a fill closes.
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
    // No TradingView recording decides live ticks; the order machine's rule
    // for them applies here: a print carries its own time, a bar-modelled
    // point carries the bar's label, and a fill never predates the
    // calculation that placed it.
    if (host.scheduler_.input_is_observed_ticks()) {
        point.effective_time_ms = std::max(point.effective_time_ms,
                                           current->decision.decision_floor_ms);
    } else {
        point.effective_time_ms = bar.time_ms;
        point.source_price_time_ms = source_time_ms;
    }
    event.raw_price = machine.state().here;
    event.resolved_price = fill.price;
    // A live print keeps its source time and has no modeled waypoint.
    if (point.provenance != NativePriceProvenance::ObservedPrint) {
        point.path_phase = phase;
        if (closing && fill.terms.from == order_machine::From::ThisPoint) {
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

native_order::ExecutionAppliedEvent OrderLink::Run::settle(const order_machine::Fill& fill,
                                                           pine::orders::Sender sender,
                                                           bool whole_child) {
    if (fill.refused) return {};

    const Note margin{Note::MarginCall, {}, {}};
    const auto& note = fill.margin ? margin : notes.at(sender.ref);
    execution::Fill part{fill.price, note.id, note.comment};
    using Intent = Trade::ExitIntent;
    auto intent = Intent::Unspecified;

    // A fill uses the same name for the rows it closes and the lot it opens.
    switch (note.kind) {
    case Note::Entry:
    case Note::Order:
        intent = Intent::Transact;
        break;
    case Note::Close:
        intent = note.id.empty() ? Intent::ClosePosition : Intent::CloseEntry;
        part.id = note.id.empty() ? "__pine_close_all" : "__close__" + note.id;
        break;
    case Note::CloseAll:
        intent = Intent::ClosePosition;
        part.id = "__close__";
        break;
    case Note::Exit:
        part.comment = texts.at(sender.text);
        break;
    case Note::MarginCall:
        part.id = kMarginCallLabel;
        part.comment = "Margin call";
        part.close_cause = execution::CloseCause::Liquidation;
        break;
    case Note::Limit:
        part.id.clear();
        // Derived from the general path (no special case); no TradingView reading; internal: no visible output
        if (note.reason == RiskReason::FillsPerDay)
            part.close_cause = execution::CloseCause::FillCap;
        else if (note.reason == RiskReason::LossPerDay || note.reason == RiskReason::Drawdown)
            part.close_cause = execution::CloseCause::RiskLimit;
        break;
    }

    auto event = execution_event(fill, part, note.kind);
    part.incarnation = event.definition ? event.handle().incarnation : last_opening + 1;
    // Only a fill on a print has a trade time of its own. A closing
    // calculation still books the trade under the chart bar's label.
    const auto& point = event.cursor.point;
    const auto time = point.provenance == NativePriceProvenance::ObservedPrint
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
            kept.scale_excursions(remaining / kept.qty);
            kept.qty = remaining;
        }
        if (flat_fee) {
            stage.current_costs.push_back(take_flat_fee(host.commission_value_, fee_left,
                                                       count, fill.steps, !due && !fill.opened));
        }
    };
    // Rule 15. What a fill closes. Rule 17. Equity.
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
    // Weight even a single surviving lot. A fresh opening starts at the fill price.
    if (stage.survivors.empty()) stage.after_price = fill.opened ? part.price : 0.0;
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
    if (intent != Intent::Unspecified || note.kind == Note::Exit) {
        for (std::size_t j = 0; j < result.closed_trade_count; ++j) {
            host.trades_.modify(result.first_trade_index + j, [&](Trade& row) {
                row.exit_from_bracket = note.kind == Note::Exit;
                row.exit_intent = intent;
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

    // Rule 15. What a fill closes.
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
        const auto exit_fee = host.calc_commission_at(std::abs(child.price), lot.qty, rate);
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
            const auto& child = children[originals[lot].turn];
            const double ticket = transaction.exit_commission;
            double fee_left = ticket;
            while (amended.size() < slices.size() && slices[amended.size()].child == lot) {
                auto& slice = slices[amended.size()];
                const auto& original = whole[slice.lot];
                Trade& row = amended.emplace_back(original);
                row.qty = step_units(slice.steps, market.step);
                const double share = row.qty / original.qty;
                const bool last = amended.size() == slices.size() || slices[amended.size()].child != lot;
                // Spend the fee on the units still held. Rebuild the quantity
                // from steps so the last slice takes the entire remainder.
                auto& open = remaining[slice.lot];
                row.entry_commission = host.allocated_entry_commission(open, row.qty);
                open.entry_commission_account = internal::remaining_entry_commission(
                    host.open_entry_commission(open), row);
                open.qty = step_units(slice.left, market.step);
                row.exit_commission = host.commission_type_ == CommissionType::CASH_PER_ORDER
                    ? take_flat_fee(ticket, fee_left, slice.steps, child.steps, last)
                    : ticket * row.qty / transaction.qty;
                row.commission = row.entry_commission + row.exit_commission;
                row.pnl = (original.pnl + original.commission) * share - row.commission;
                const double cost = row.entry_price * row.qty * settings.point_value * rate;
                row.pnl_pct = internal::return_percent(row.pnl, cost, 0.0);
                row.max_runup *= share;
                row.max_drawdown *= share;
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
            });
        } else {
            Trade& transaction = whole[lot];
            transaction = host.trades_[start];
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
            while (next < slices.size() && slices[next].child == lot) {
                auto& row = amended[next];
                row.exit_time = transaction.exit_time;
                row.exit_id = transaction.exit_id;
                row.exit_comment = transaction.exit_comment;
                row.exit_from_bracket = true;
                row.exit_intent = transaction.exit_intent;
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
                marker.fees = recut && host.commission_value_ != 0;
                if (marker.fees) {
                    marker.whole_exit_fee = whole[slice.lot].exit_commission;
                    marker.transaction_fee = whole[slice.child].exit_commission;
                }
                replay->replace(first + j, marker);
            }
        }
        publish(std::move(event));
    }
    for (std::size_t i = 0; i < child_rows; ++i) rows.pop_front();
    return true;
}

} // namespace pineforge::source
