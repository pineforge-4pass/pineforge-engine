// SPDX-License-Identifier: Apache-2.0
#include "order_link_run.hpp"
#include "pine_value_admission.hpp"
#include "../compat/pine/callback_lifecycle_rules.hpp"
#include "../engine_value_invalid.hpp"

#include <orders/closes.hpp>
#include <orders/entries.hpp>
#include <orders/exits.hpp>
#include <orders/plain.hpp>
#include <pineforge/compat/pine/trail_ticks.hpp>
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

void check_direction(order_machine::Outcome::Why why, const pine::orders::OrderCall& call,
                     const char* function) {
    if (why != order_machine::Outcome::Why::DirectionChange) return;
    // Only two directions exist. The refusal means the standing side was
    // the opposite of the one requested, even for an already armed limit.
    const bool buy = call.side == order_machine::Side::Buy;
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

order_machine::Group order_group(const std::string& name, int kind) {
    using order_machine::Group;
    if (name.empty()) return {};
    if (kind == 1) return {Group::Cancel, name};
    if (kind == 2) return {Group::Reduce, name};
    return {};
}

// An unbounded loss allowance supplies no threshold.
// As for reduction sizes, use the field's absent value.
double finite_amount(double value, double absent = pine::orders::none) {
    return std::isfinite(value) ? value : absent;
}

void numeric_overflow(const char* field) {
    throw_strategy_value_invalid(field, StrategyValueReason::numeric_overflow);
}

struct RelativePrice {};

void numeric_overflow(RelativePrice) {
    engine_command_value_invalid_or_count("relative_price.level", EngineValueStage::relative_price,
                                          EngineValueReason::numeric_overflow);
}

// Check the conversion, but keep the original input for the order library.
// In particular, never send a rounded price back through the grid.
template<class Field, class Scale>
void admit_scaled(double value, Field field, Scale scale) {
    if (std::isfinite(value) && !std::isfinite(scale(value))) numeric_overflow(field);
}

struct Prices {
    order_machine::Side side{};
    double limit = pine::orders::none, stop = pine::orders::none;
};

void admit_strategy_order_levels(const pine::orders::Settings& settings, Prices entry,
                                 Prices order) {
    using order_machine::Price;
    const auto level = [&](order_machine::Side side, Price::Kind kind) {
        return [&, side, kind](double price) {
            return order_machine::on_tick({kind, price}, side, settings.tick, settings.slack).level;
        };
    };
    admit_scaled(entry.limit, value_field::entry_limit_price, level(entry.side, Price::Limit));
    admit_scaled(entry.stop, value_field::entry_stop_price, level(entry.side, Price::Stop));
    admit_scaled(order.limit, value_field::order_limit_price, level(order.side, Price::Limit));
    admit_scaled(order.stop, value_field::order_stop_price, level(order.side, Price::Stop));
}

double check_distances(const OrderLink::Exit& call, const pine::orders::Settings& settings) {
    const double tick = settings.tick;
    const auto distance = [tick](double ticks) { return ticks * tick; };
    admit_scaled(call.profit, RelativePrice{}, distance);
    admit_scaled(call.loss, RelativePrice{}, distance);
    // Rule 12a: the raw product decides whether a start was given.
    // Keep the original count for the order library when it was.
    double trail_points = pine::orders::none;
    if (std::isfinite(distance(call.trail_points))) {
        trail_points = call.trail_points;
        const bool scaled = detail::pine_callback_lifecycle_rule(
            detail::PineCallbackLifecycleRule::TrailPointsMintickTolerance);
        const double ticks = scaled ? compat::pine::trail_points_to_ticks(trail_points, tick)
                                    : compat::pine::trail_points_to_ticks(trail_points);
        if (!std::isfinite(ticks))
            throw_strategy_value_invalid(value_field::exit_trail_points,
                                         StrategyValueReason::numeric_overflow);
        admit_scaled(ticks, RelativePrice{}, distance);
    }
    if (std::isfinite(trail_points) || !std::isnan(call.trail_price))
        admit_scaled(pine::orders::trail_offset_ticks(call.trail_offset), RelativePrice{}, distance);
    return trail_points;
}

} // namespace

void OrderLink::Run::require_live_id(const std::string& id) const {
    const auto& slab = host.scratch_tables_for_run();
    if (!slab) return;
    const auto limit = slab->live_order_ids_limit();
    if (!limit) return;

    // An exit can work on several lots and have several legs on each.
    // Only count distinct keys when there could be enough to reach the limit.
    auto possible = machine.orders().size();
    for (const auto& lot : machine.lots()) possible += lot.exits.size();
    if (possible < limit) return;

    std::unordered_set<std::string_view> live;
    for (const auto& order : machine.orders()) {
        // A waiting margin call has no order id.
        if (!order.margin) live.insert(order.call.key);
    }
    for (const auto& lot : machine.lots()) {
        for (const auto& exit : lot.exits) {
            if (!exit.asleep && std::any_of(exit.work.begin(), exit.work.end(),
                    [](const auto& leg) { return leg.steps > 0; }))
                live.insert(exit.call.key);
        }
    }
    if (live.size() >= limit && !live.count(id))
        throw ::pineforge::coded<std::runtime_error>(
            RunFailureCode::scratch_capacity_exceeded,
            {{"resource", ::pineforge::detail::scratch_resource_name(
                              ::pineforge::detail::ScratchResource::cohort_orders_live)}},
            ::pineforge::detail::scratch_resident_cohort_limit_message(limit));
}

std::size_t OrderLink::Run::note(Note::Kind kind, const std::string& id,
                                 const std::string& comment) {
    const auto [it, added] = note_numbers.try_emplace({kind, id, comment}, notes.size());
    if (added) notes.push_back({kind, id, comment});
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
    auto& run = *run_;
    if (run.risk.refuses()) {
        // A refused entry ends the waiting order of its name. A refused plain order leaves it.
        pine::orders::refuse_entry(run.machine, id);
        return;
    }
    run.require_live_id(id);
    auto settings = run.settings;
    if (std::isfinite(qty) && size_kind(qty_kind) != pine::orders::SizeKind::Units) {
        // For this one call its own cash or share is the declared size.
        settings.size_kind = size_kind(qty_kind);
        settings.size = qty;
        qty = std::numeric_limits<double>::quiet_NaN();
    }
    const auto side = order_side(is_long);
    admit_strategy_order_levels(settings, {side, limit, stop}, {});
    const pine::orders::OrderCall call{
        id, side, qty, limit, stop, order_group(group, group_kind),
        run.text(comment), run.note(Run::Note::Entry, id, comment)};
    check_direction(pine::orders::entry(run.machine, settings, run.moment(), call),
                    call, "strategy.entry");
}

void OrderLink::order(const std::string& id, bool is_long, double limit, double stop, double qty,
                      const std::string& comment, const std::string& group, int group_kind) {
    auto& run = *run_;
    if (run.risk.refuses()) return;
    run.require_live_id(id);
    const auto side = order_side(is_long);
    admit_strategy_order_levels(run.settings, {}, {side, limit, stop});
    // Only a CANCEL call defaults an infinite order size, even without a group name.
    // Other infinities have no executable units and end the previous order.
    if (std::isinf(qty) && group_kind != 1) {
        run.machine.refuse(id);
        return;
    }
    const pine::orders::OrderCall call{
        id, side, qty, limit, stop, order_group(group, group_kind),
        run.text(comment), run.note(Run::Note::Order, id, comment)};
    check_direction(pine::orders::order(run.machine, run.settings, run.moment(), call),
                    call, "strategy.order");
}

void OrderLink::close(const std::string& entry_id, const std::string& comment, double qty,
                      double percent, bool immediately, std::uint64_t place) {
    auto& run = *run_;
    auto& numbers = run.close_numbers;
    auto key = std::make_pair(place, place == 0 ? entry_id : "");
    const auto known = numbers.find(key);
    const auto number = known == numbers.end() ? numbers.size() : known->second;
    run.require_live_id(pine::orders::close_id(number));
    if (known == numbers.end()) numbers.emplace(std::move(key), number);
    const pine::orders::CloseCall call{
        entry_id, number, finite_amount(qty), finite_amount(percent), immediately,
        run.text(comment), run.note(Run::Note::Close, entry_id, comment)};
    // Generated close_all is an unsized close with an empty id. A sized
    // close still needs the numbered rule to honor its units or percentage.
    if (entry_id.empty() && std::isnan(call.qty) && std::isnan(call.percent))
        pine::orders::close_all(run.machine, run.settings, run.moment(), call);
    else
        pine::orders::close(run.machine, run.settings, run.moment(), call);
}

void OrderLink::close_all(const std::string& comment) {
    auto& run = *run_;
    run.require_live_id(pine::orders::close_all_id);
    pine::orders::CloseCall call{};
    call.text = run.text(comment);
    call.ref = run.note(Run::Note::CloseAll, "", comment);
    pine::orders::close_all(run.machine, run.settings, run.moment(), call);
}

void OrderLink::exit(const Exit& call) {
    auto& run = *run_;
    // Rule 9: an exit needs an open lot or a waiting order.
    if (run.machine.lots().empty() && run.machine.orders().empty()) return;
    run.require_live_id(call.id);
    const double trail_points = check_distances(call, run.settings);
    const auto leg_text = [&](const std::optional<std::string>& leg) {
        return run.text(leg && !leg->empty() ? *leg
                        : !call.comment.empty() ? call.comment
                        : call.id);
    };
    const pine::orders::ExitCall exit_call{
        call.id, call.from_entry, finite_amount(call.qty), finite_amount(call.percent),
        call.limit, call.stop, call.trail_price,
        call.profit, call.loss, trail_points, call.trail_offset, call.group,
        leg_text(call.comment_profit), leg_text(call.comment_loss), leg_text(call.comment_trailing),
        run.note(Run::Note::Exit, call.id, call.comment)};
    pine::orders::exit(run.machine, run.settings, exit_call);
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
    run_->risk.limits.loss_per_day.amounts[percent] = finite_amount(loss);
}

void OrderLink::most_drawdown(double loss, bool percent) {
    run_->risk.limits.drawdown.amounts[percent] = finite_amount(loss);
}

void OrderLink::most_fills_per_day(int fills) {
    auto& run = *run_;
    run.risk.limits.fills_per_day = fills;
}

int OrderLink::losing_day_count(double days) {
    // Keep the integer missing value distinct from every out-of-range count.
    const double count = std::clamp(days, double(std::numeric_limits<int>::min()) + 1,
                                    double(std::numeric_limits<int>::max()));
    return static_cast<int>(finite_amount(count, na<int>()));
}

void OrderLink::most_losing_days(int days) {
    // Only an undeclared count has the configuration's default of zero.
    run_->risk.limits.losing_days = days == 0 ? pine::orders::infinity : ta_number(days);
}

} // namespace pineforge::source
