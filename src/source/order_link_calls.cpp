// SPDX-License-Identifier: Apache-2.0
#include "order_link_run.hpp"
#include "order_link_exit.hpp"
#include "pine_value_admission.hpp"
#include "pine_value_admit_doors.hpp"
#include "pine_value_admit_risk.hpp"
#include "../engine_value_invalid.hpp"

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
    const double relative = percent > 0 ? basis * percent / 100 : infinity;
    if (percent > 0 && std::isfinite(basis) && std::isfinite(percent) && !std::isfinite(relative))
        pineforge::engine_command_value_invalid_or_count("risk.threshold",
            pineforge::EngineValueStage::risk, pineforge::EngineValueReason::numeric_overflow);
    return std::min(cash > 0 ? cash : infinity, relative);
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

template<class Submit>
void submit_order(Submit submit, pine::orders::Desk& machine,
                  const pine::orders::Settings& settings, const pine::orders::Moment& moment,
                  const order_machine::Terms& terms, const pine::orders::OrderCall& call,
                  const char* function) {
    const bool buy = call.side == order_machine::Side::Buy;
    const double margin = buy ? terms.long_margin : terms.short_margin;
    order_machine::Outcome::Why why;
    try {
        why = submit(machine, settings, moment, call, margin);
    } catch (const order_machine::StepCountOverflow& overflow) {
        const order_action::SubmitFunds funds(moment.price, terms.point_value, moment.rate,
                                              terms.long_margin, terms.short_margin, moment.equity);
        const double opening = buy ? overflow.units : -overflow.units;
        const double held = order_action::step_units(machine.held(), settings.step);
        if (!std::isfinite(funds.required(held, opening)))
            engine_command_value_invalid_or_count("margin.required", EngineValueStage::margin,
                                                  EngineValueReason::nonfinite);
        throw_engine_command_value_invalid("sizing.quantity", EngineValueStage::sizing,
                                           EngineValueReason::numeric_overflow);
    }
    if (why != order_machine::Outcome::Why::DirectionChange) return;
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

// An unbounded loss allowance supplies no threshold.
// As for reduction sizes, use the field's absent value.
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

void OrderLink::Run::require_live_id(const std::string& id) const {
    const auto& slab = host.scratch_tables_for_run();
    if (!slab) return;
    const auto limit = slab->live_order_ids_limit();
    if (!limit) return;

    // A key can be queued, held on several lots or working on several legs.
    // Skip the set only when even the upper bound fits another ID.
    auto possible = machine.orders().size() + machine.cover().size() + machine.lots().size();
    for (const auto& lot : machine.lots()) possible += lot.exits.size();
    if (possible < limit) return;

    std::unordered_set<std::string_view> live;
    const auto collect = [&](const auto& items, auto active) {
        for (const auto& item : items)
            if (active(item)) live.insert(item.terms.key);
    };
    // Use the standing orders, including covers still waiting for a lot.
    // A waiting margin call has no order ID.
    collect(machine.orders(), [](const auto& order) { return !order.margin; });
    collect(machine.cover(), [](const auto& cover) { return cover.waiting; });
    for (const auto& lot : machine.lots()) {
        live.insert(lot.id);
        collect(lot.exits, [](const auto& exit) {
            return !order_machine::is_account_call(exit.terms) && !exit.asleep && std::any_of(exit.work.begin(), exit.work.end(),
                [](const auto& leg) { return leg.steps > 0; });
        });
    }
    if (live.size() >= limit && !live.count(id))
        throw ::pineforge::coded<std::runtime_error>(
            RunFailureCode::scratch_capacity_exceeded,
            {{"resource", ::pineforge::detail::scratch_resource_name(
                              ::pineforge::detail::ScratchResource::cohort_orders_live)}},
            ::pineforge::detail::scratch_resident_cohort_limit_message(limit));
}

std::size_t OrderLink::Run::note(Note::Kind kind, const std::string& id,
                                 const std::string& comment, pf_fill_qty_partition_t partition,
                                 RiskReason reason, double requested) {
    const auto [it, added] = note_numbers.try_emplace({kind, id, comment, partition, reason, requested},
                                                       notes.size());
    if (added) {
        notes.push_back({kind, id, comment, partition, reason});
        if (kind == Note::Order && partition == PF_FILL_QTY_PARTITION_EXPLICIT)
            notes.back().request = QuantityIntent::units(requested);
    }
    return it->second;
}

std::size_t OrderLink::Run::text(const std::string& value) {
    if (value.empty()) return 0;
    const auto [it, added] = text_numbers.try_emplace(value, texts.size());
    if (added) texts.push_back(value);
    return it->second;
}

void OrderLink::entry(const std::string& id, bool is_long, double limit, double stop, double qty,
                      const std::string& comment, const std::string& group, int group_kind,
                      int qty_kind) {
    require_order_id(id, "strategy.entry", "RE10131");
    auto& run = *run_;
    run.require_live_id(id);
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
    const pine::orders::OrderCall call{
        id, side, qty, limit, stop, pine::orders::oca_group(group, group_kind),
        run.text(comment), run.note(Run::Note::Entry, id, comment, source)};
    submit_order(pine::orders::entry, run.machine, settings, run.moment(), run.terms, call,
                 "strategy.entry");
}

void OrderLink::order(const std::string& id, bool is_long, double limit, double stop, double qty,
                      const std::string& comment, const std::string& group, int group_kind) {
    require_order_id(id, "strategy.order", "RE10129");
    auto& run = *run_;
    run.require_live_id(id);
    const auto side = order_side(is_long);
    admit_strategy_order_levels(run.settings.tick, run.machine.price_steps(), {}, {side, limit, stop});
    const pine::orders::OrderCall call{
        id, side, qty, limit, stop, pine::orders::oca_group(group, group_kind),
        run.text(comment), run.note(Run::Note::Order, id, comment,
                                    sizing_source(qty, run.settings.size_kind),
                                    Run::RiskReason::None, finite_amount(qty, 0.0))};
    submit_order(pine::orders::order, run.machine, run.settings, run.moment(), run.terms, call,
                 "strategy.order");
}

void OrderLink::close(const std::string& entry_id, const std::string& comment, double qty,
                      double percent, bool immediately) {
    auto& run = *run_;
    const pine::orders::CloseCall call{
        entry_id, 0, finite_amount(qty), finite_amount(percent), immediately};
    auto event = pine::orders::close_event(call, run.closing);
    // Calls without a site work independently, even on the same bar.
    event.key += "#" + std::to_string(run.machine.state().tail);
    run.require_live_id(event.key);
    event.text = run.text(comment);
    event.ref = run.note(Run::Note::Close, entry_id, comment);
    pine::orders::send_close(run.machine, run.settings, call, std::move(event));
}

pine::orders::Call OrderLink::Run::admit_close(const pine::orders::CloseCall& call) const {
    auto event = pine::orders::close_event(call, closing);
    // Derived from the general path (no special case); no TradingView reading; internal: no visible output
    require_live_id(event.key);
    return event;
}

void OrderLink::close(const std::string& entry_id, const std::string& comment, double qty,
                      double percent, bool immediately, std::uint64_t place) {
    if (!place) return close(entry_id, comment, qty, percent, immediately);
    auto& run = *run_;
    const std::size_t number = place - 1;
    const pine::orders::CloseCall call{
        entry_id, number, finite_amount(qty), finite_amount(percent), immediately};
    auto event = run.admit_close(call);
    event.text = run.text(comment);
    event.ref = run.note(Run::Note::Close, entry_id, comment);
    pine::orders::send_close(run.machine, run.settings, call, std::move(event));
}

void OrderLink::close_all(const std::string& comment) {
    auto& run = *run_;
    const pine::orders::CloseCall call{};
    auto event = pine::orders::close_all_event(call, run.closing);
    run.require_live_id(event.key);
    event.text = run.text(comment);
    event.ref = run.note(Run::Note::CloseAll, "", comment);
    pine::orders::send_close(run.machine, run.settings, call, std::move(event));
}

void admit_exit_leg_comments(const std::optional<std::string>& profit,
                             const std::optional<std::string>& loss,
                             const std::optional<std::string>& trailing) {
    // The host checks every supplied string, even on a leg that never fills.
    for (const auto* leg : {&profit, &loss, &trailing})
        if (leg->has_value()) admit_comment(leg->value(), value_field::exit_comment);
}

void OrderLink::exit(const Exit& call) {
    auto& run = *run_;
    if (!run.machine.has_exit_target({call.from_entry})) return;
    require_order_id(call.id, "strategy.exit", "RE10130");
    run.require_live_id(call.id);
    // A reservation alone has no order note. Zero is reserved at run start.
    const auto ref = declares_leg(call) ? run.note(Run::Note::Exit, call.id, call.comment) : 0;
    // Recorded on TradingView (exit label reading).
    const auto leg_text = [&](const std::optional<std::string>& leg) {
        // Recorded on TradingView (empty exit leg comment reading).
        return run.text(leg && !leg->empty() ? *leg
                        // Recorded on TradingView (empty exit comment reading).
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
    pine::orders::cancel(run.machine, id);
}

void OrderLink::cancel_all() {
    auto& run = *run_;
    pine::orders::cancel_all(run.machine);
}

void OrderLink::allow(bool longs, bool shorts) {
    auto& run = *run_;
    run.settings.longs = longs;
    run.settings.shorts = shorts;
}

void OrderLink::most_units(double units) {
    auto& run = *run_;
    run.settings.most_units = units > 0 ? units : pine::orders::infinity;
}

void OrderLink::most_loss_per_day(double loss, bool percent) {
    admit_pine_risk_max_intraday_loss(loss, percent);
    run_->risk.limits.loss_per_day.amounts[percent] = finite_amount(loss);
}

void OrderLink::most_drawdown(double loss, bool percent) {
    run_->risk.limits.drawdown.amounts[percent] = finite_amount(loss);
}

void OrderLink::most_fills_per_day(int fills) {
    pine::orders::RiskLimits& limits = run_->risk.limits;
    limits.fills_per_day = fills;
}

int OrderLink::losing_day_count(double days) {
    // Keep the integer missing value distinct from every out-of-range count.
    const double count = std::clamp(days, double(std::numeric_limits<int>::min()) + 1,
                                    double(std::numeric_limits<int>::max()));
    return static_cast<int>(finite_amount(count, na<int>()));
}

void OrderLink::most_losing_days(int days) {
    // Only an undeclared count has the configuration's default of zero.
    pine::orders::RiskLimits& limits = run_->risk.limits;
    limits.losing_days = days == 0 ? pine::orders::infinity : ta_number(days);
}

} // namespace pineforge::source
