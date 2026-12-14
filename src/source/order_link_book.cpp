#include "order_link_run.hpp"
#include "../engine_internal.hpp"
#include "../engine_settlement_stage.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_matching.hpp"
#include "../report_replay.hpp"

#include <pineforge/order_action.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_policy_support.hpp>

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
        const auto effect = fill.call.group.kind == order_machine::Group::Cancel
            ? native_order::GroupEffect::Cancel : native_order::GroupEffect::Reduce;
        request.group = native_order::Member{fill.team, static_cast<std::int64_t>(fill.place), effect};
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
                                                           bool whole_child) {
    if (fill.refused) return {};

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
        part.comment = texts.at(fill.call.text);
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
            stage.current_costs.push_back(take_flat_fee(host.commission_value_, fee_left,
                                                       count, fill.steps, !due && !fill.opened));
        }
    };
    // A global exit settles each whole opening once. Under FIFO the
    // account's cuts decide which rows display that settlement.
    if (settings.close_by_id || whole_child) {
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
        double exit_fee = 0;
    };
    std::vector<Opening> originals(count);
    std::vector<std::size_t> order;
    order.reserve(count);
    for (const auto& child : children) {
        const auto it = held.find(child.owner);
        if (it == held.end()) return false;
        const auto& lot = it->second;
        if (lot.index >= count || entry_lots[lot.index] != child.owner
            || lots[lot.index].entry_incarnation != lot.opening
            || lot.steps != child.steps || child.taken.front().steps != child.steps
            || lots[lot.index].qty != step_units(lot.steps, market.step)
            || originals[lot.index].left)
            return false;
        originals[lot.index].left = lot.steps;
        originals[lot.index].turn = order.size();
        order.push_back(lot.index);
    }

    const bool reordered = !std::is_sorted(order.begin(), order.end());
    const bool recut = reordered && !settings.close_by_id;
    struct Slice { std::size_t lot, child; Steps steps; };
    std::vector<Slice> slices;
    slices.reserve(child_rows);

    // Check the account's cuts in whole steps. Convert to units only
    // for display so rounding cannot move a boundary between lots.
    std::size_t oldest = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto child = order[i];
        Steps wanted = children[i].steps;
        while (wanted > 0) {
            const auto lot = recut ? oldest : child;
            if (lot == count || slices.size() == child_rows) return false;
            const auto& cut = rows[slices.size()];
            auto& original = originals[lot];
            const Steps taken = std::min(original.left, wanted);
            if (cut.lot != entry_lots[lot] || taken <= 0 || taken != std::abs(cut.steps))
                return false;
            slices.push_back({lot, child, taken});
            original.excursion.favorable += cut.run_up;
            original.excursion.adverse += std::abs(cut.drawdown);
            wanted -= taken;
            original.left -= taken;
            if (recut && !original.left) ++oldest;
        }
    }
    if (slices.size() != child_rows || (recut && oldest != count)) return false;

    // A later slice can fail even when every whole close is finite.
    // Quote the entire FIFO split before replacing any settlement.
    std::vector<Trade> whole(recut ? count : 0);
    const execution::PhysicalExecutionContext context{bar.time_ms, bar.index, std::nullopt, rate};
    for (std::size_t i = 0; i < whole.size(); ++i) {
        auto& original = originals[i];
        const auto& lot = lots[i];
        const auto& child = children[original.turn];
        original.exit_fee = host.calc_commission_at(std::abs(child.price), lot.qty, rate);
        whole[i] = host.build_close_trade_with_costs(lot, lot.qty, child.price,
            child.side == order_machine::Side::Sell, host.open_entry_commission(lot),
            original.exit_fee, context, &original.excursion, false);
    }

    std::vector<Trade> amended;
    if (recut) {
        amended.reserve(slices.size());
        auto sums = host.closed_profit_sums();
        for (const auto lot : order) {
            const auto& transaction = whole[lot];
            const auto& child = children[originals[lot].turn];
            const double ticket = tv_money_round(originals[lot].exit_fee);
            double fee_left = ticket;
            while (amended.size() < slices.size() && slices[amended.size()].child == lot) {
                const auto& slice = slices[amended.size()];
                const auto& original = whole[slice.lot];
                auto& row = amended.emplace_back(original);
                row.qty = step_units(slice.steps, market.step);
                const double share = row.qty / original.qty;
                row.commission = 0;
                if (host.commission_value_ != 0) {
                    const auto entry = std::max(0.0, original.commission - originals[slice.lot].exit_fee);
                    const bool last = amended.size() == slices.size() || slices[amended.size()].child != lot;
                    const double exit = host.commission_type_ == CommissionType::CASH_PER_ORDER
                        ? take_flat_fee(ticket, fee_left, slice.steps, child.steps, last)
                        : ticket * row.qty / transaction.qty;
                    row.commission = tv_money_round(tv_money_round(entry * share) + tv_money_round(exit));
                }
                row.pnl = tv_money_round((original.pnl + original.commission) * share) - row.commission;
                const double cost = row.entry_price * row.qty * settings.point_value * rate;
                row.pnl_pct = cost > 0 ? row.pnl / cost * 100 : 0;
                row.max_runup *= share;
                row.max_drawdown *= share;
                sums.add(row.pnl);
                if (!internal::closed_row_all_finite(row) || !(row.qty > 0) || !sums.finite()) {
                    // The fills stand. Keep the unsplit closes in opening
                    // order and expose none of the failed amendment.
                    for (const auto& opening : originals)
                        settle(children[opening.turn], true);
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
        const auto bound = host.net_profit_roundoff_bound_;
        const auto wins = host.win_trades_count_, losses = host.loss_trades_count_;
        const auto even = host.eventrades_count_;
        auto event = settle(child, true);
        if (host.closed_trade_count() != start + 1)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "Global exit expected one row per opening");
        if (replay && i == 0) settlement = replay->trade(first).settlement;
        const auto& excursion = originals[lot].excursion;
        originals[lot].exit_fee = event.current_ticket;
        if (!recut) {
            host.trades_.modify(start, [&](Trade& row) {
                row.max_runup = excursion.favorable;
                row.max_drawdown = excursion.adverse;
            });
        } else {
            auto& transaction = whole[lot];
            transaction = host.trades_[start];
            transaction.max_runup = excursion.favorable;
            transaction.max_drawdown = excursion.adverse;

            // Replace this one close before its account observation. Fold
            // its slices forward from the exact sums before the close.
            host.set_closed_profit_sums(sums);
            host.net_profit_roundoff_bound_ = bound;
            host.win_trades_count_ = wins;
            host.loss_trades_count_ = losses;
            host.eventrades_count_ = even;
            host.trades_.resize(start);
            --closed;
            while (next < slices.size() && slices[next].child == lot) {
                const auto& original = whole[slices[next].lot];
                auto& row = amended[next++];
                row.exit_time = transaction.exit_time;
                row.exit_id = transaction.exit_id;
                row.exit_comment = transaction.exit_comment;
                row.exit_from_bracket = true;
                row.sampled_max_runup = original.sampled_max_runup;
                row.sampled_max_drawdown = original.sampled_max_drawdown;
                host.add_closed_profit(row.pnl);
                if (row.pnl > 0) ++host.win_trades_count_;
                else if (row.pnl < 0) ++host.loss_trades_count_;
                else ++host.eventrades_count_;
                host.trades_.push_back(std::move(row));
                ++closed;
            }
            if (replay) replay->resize_trades(first + next);
        }

        // Each child keeps its own execution and account observation.
        // A child can cut several rows. Only the last fill names the
        // whole group, with its original range even if the list grew.
        event.first_trade_index = start;
        event.closed_trade_count = 1;
        if (i + 1 == count) {
            event.first_trade_index = first;
            event.closed_trade_count = count;
            // The callback stamps the original range. The extra slices
            // share the same point as the first child already reported.
            if (event.definition && child_rows > count)
                host.adapter_.permute_exit_phase_rows(first + count, child_rows - count,
                    [first](std::size_t) { return first; });
            if (replay && reordered) {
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
                        marker.whole_exit_fee = originals[slice.lot].exit_fee;
                        marker.transaction_fee = tv_money_round(originals[slice.child].exit_fee);
                    }
                    replay->replace(first + j, marker);
                }
            }
        }
        publish(std::move(event));
    }
    for (std::size_t i = 0; i < child_rows; ++i) rows.pop_front();
    return true;
}

} // namespace pineforge::source
