#include "order_link_run.hpp"

#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_adapter.hpp>

#include <optional>
#include <stdexcept>
#include <string>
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

void OrderLink::Run::settle(const order_machine::Fill& fill) {
    if (fill.refused) return;

    const execution::PhysicalExecutionContext context{bar.time_ms, bar.index, std::nullopt, rate};
    const Note margin{Note::MarginCall, {}, {}};
    const auto& note = fill.margin ? margin : notes.at(fill.call.ref);
    execution::Fill part{fill.price, note.id, note.comment, ++last_opening};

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
        held.emplace(fill.lot, Held{part.incarnation, fill.opened});
    }
    ++host.broker_fill_event_seq_;
}

} // namespace pineforge::source
