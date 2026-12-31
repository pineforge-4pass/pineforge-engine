#include <pineforge/source/pine_strategy_host.hpp>

#include "pine_intent_state.hpp"
#include "pine_value_admission.hpp"
#include "pine_value_admit_doors.hpp"

#include <cmath>
#include <limits>

namespace pineforge::source {

namespace {

// Treat an infinite opening price as missing.
double opening_price(double price) noexcept {
    return std::isinf(price) ? std::numeric_limits<double>::quiet_NaN() : price;
}

} // namespace

// Rule 25: calls before the trade start leave no orders at the first open.
bool PineStrategyHost::begin_order_command() {
    if (current_bar_.timestamp < trade_start_time_) return false;
    adapter_.follow_configuration(config_);
    return true;
}

void PineStrategyHost::strategy_entry(const std::string& id, bool is_long,
                                      double limit_price, double stop_price, double qty,
                                      const std::string& comment,
                                      const std::string& oca_name, int oca_type,
                                      int qty_type) {
    limit_price = opening_price(limit_price);
    stop_price = opening_price(stop_price);
    // Save pre-roll calls for replay before the trading-window gate and
    // before sending them to the link. Unguarded calls are saved too.
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentEntry{id, is_long, limit_price, stop_price, qty, comment,
                                       oca_name, oca_type, qty_type};
        })) {
        return;
    }
    if (!begin_order_command()) return;
    admit_strategy_entry(id, is_long, limit_price, stop_price, qty, comment, oca_name,
                         oca_type, qty_type);
    send_entry(id, is_long, limit_price, stop_price, qty, comment, oca_name, oca_type, qty_type);
}

void PineStrategyHost::send_entry(const std::string& id, bool is_long, double limit_price,
                                  double stop_price, double qty, const std::string& comment,
                                  const std::string& oca_name, int oca_type, int qty_type) {
    link_.entry(id, is_long, limit_price, stop_price, qty, comment, oca_name, oca_type, qty_type);
}

void PineStrategyHost::strategy_close(const std::string& id, const std::string& comment,
                                      double qty, double qty_percent, bool immediately) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentClose{id, comment, qty, qty_percent, immediately};
        })) {
        return;
    }
    if (!begin_order_command()) return;
    admit_strategy_close(id, comment, qty, qty_percent, immediately);
    orders().close(id, comment, qty, qty_percent, immediately);
}

void PineStrategyHost::strategy_close(const std::string& id, const std::string& comment,
                                      double qty, double qty_percent, bool immediately,
                                      std::uint64_t callsite_token) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentCloseToken{id, comment, qty, qty_percent, immediately,
                                            callsite_token};
        })) {
        return;
    }
    if (!begin_order_command()) return;
    admit_strategy_close_token(id, comment, qty, qty_percent, immediately, callsite_token);
    orders().close(id, comment, qty, qty_percent, immediately, callsite_token);
}

void PineStrategyHost::strategy_close_all(const std::string& comment, bool immediately) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentCloseAll{comment, immediately};
        })) {
        return;
    }
    if (!begin_order_command()) return;
    admit_strategy_close_all(comment);
    link_.close_all(comment, immediately);
}

void PineStrategyHost::strategy_exit(const std::string& id, const std::string& from_entry,
                                     double limit_price, double stop_price,
                                     double trail_points, double trail_offset,
                                     double trail_price, double qty_percent,
                                     const std::string& comment, double qty,
                                     const std::string& oca_name,
                                     double profit_ticks, double loss_ticks) {
    strategy_exit_with_leg_comments(id, from_entry, limit_price, stop_price, trail_points,
                                    trail_offset, trail_price, qty_percent, comment, qty, oca_name,
                                    profit_ticks, loss_ticks, std::nullopt, std::nullopt, std::nullopt);
}

void PineStrategyHost::strategy_exit_with_leg_comments(
        const std::string& id, const std::string& from_entry, double limit_price, double stop_price,
        double trail_points, double trail_offset, double trail_price, double qty_percent,
        const std::string& comment, double qty, const std::string& oca_name,
        double profit_ticks, double loss_ticks, const std::optional<std::string>& comment_profit,
        const std::optional<std::string>& comment_loss, const std::optional<std::string>& comment_trailing,
        ExitAlertMaker alerts) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentExit{id, from_entry, limit_price, stop_price, trail_points,
                                      trail_offset, trail_price, qty_percent, comment, qty,
                                      oca_name, profit_ticks, loss_ticks,
                                      comment_profit, comment_loss, comment_trailing};
        })) {
        return;
    }
    if (!begin_order_command()) return;
    const OrderLink::ExitWords words{id, from_entry, qty, qty_percent, limit_price, stop_price, trail_price,
                                     profit_ticks, loss_ticks, trail_points, trail_offset, oca_name, comment,
                                     comment_profit, comment_loss, comment_trailing};
    const bool target = link_.has_exit_target(from_entry), keeps = link_.keeps_calls();
    // Only a group can leave an order with fewer units than the call asked for.
    // Make the texts once, while the script's values still belong to this call.
    std::optional<ExitAlertTexts> texts;
    if ((target || keeps) && !oca_name.empty() && alerts) texts.emplace(alerts());
    const auto* made = texts ? &*texts : nullptr;
    auto kept = !keeps ? OrderLink::Kept() : link_.keep_exit(words, made, OrderLink::Kept::Door::Host, target);
    // Without a target nothing is sent. A name that no entry can have is refused all the same.
    if (!target) {
        admit_text(from_entry, value_field::exit_from_entry);
    } else {
        admit_strategy_exit(id, from_entry, limit_price, stop_price, trail_points, trail_offset,
                            trail_price, qty_percent, comment, qty, oca_name, profit_ticks,
                            loss_ticks, comment_profit, comment_loss, comment_trailing, made);
        link_.exit_on_target(words, made);
    }
    kept.exit_done();
}

void PineStrategyHost::strategy_exit_cancel_bracket(const std::string& exit_id,
                                                    const std::string& from_entry,
                                                    const std::string& comment,
                                                    double qty_percent, double qty) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentExitCancelBracket{exit_id, from_entry, comment, qty_percent, qty};
        })) {
        return;
    }
    if (!begin_order_command()) return;
    // A bracket withdrawal is an exit with no live prices (rule 9).
    constexpr double none = std::numeric_limits<double>::quiet_NaN();
    const std::string no_group;
    const std::optional<std::string> no_comment;
    const OrderLink::ExitWords words{exit_id, from_entry, qty, qty_percent, none, none, none, none, none, none, none,
                                     no_group, comment, no_comment, no_comment, no_comment};
    const bool target = link_.has_exit_target(from_entry);
    auto kept = !link_.keeps_calls() ? OrderLink::Kept()
        : link_.keep_exit(words, nullptr, OrderLink::Kept::Door::Bracket, target);
    if (!target) {
        admit_text(from_entry, value_field::exit_cancel_bracket_from_entry);
    } else {
        admit_strategy_exit_cancel_bracket(exit_id, from_entry, comment, qty_percent, qty);
        link_.exit_on_target(words, nullptr);
    }
    kept.exit_done();
}

void PineStrategyHost::strategy_cancel(const std::string& id) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentCancel{id};
        })) {
        return;
    }
    if (!begin_order_command()) return;
    admit_strategy_cancel(id);
    orders().cancel(id);
}

void PineStrategyHost::strategy_cancel_all() {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [] {
            return detail::IntentCancelAll{};
        })) {
        return;
    }
    if (!begin_order_command()) return;
    admit_strategy_cancel_all();
    orders().cancel_all();
}

void PineStrategyHost::strategy_order(const std::string& id, bool is_long, double qty,
                                      double limit_price, double stop_price,
                                      const std::string& oca_name, int oca_type) {
    strategy_order(id, is_long, qty, limit_price, stop_price, oca_name, oca_type, {});
}

void PineStrategyHost::strategy_order(const std::string& id, bool is_long, double qty,
                                      double limit_price, double stop_price,
                                      const std::string& oca_name, int oca_type,
                                      const std::string& comment) {
    limit_price = opening_price(limit_price);
    stop_price = opening_price(stop_price);
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentOrder{id, is_long, qty, limit_price, stop_price, oca_name,
                                       oca_type, comment};
        })) {
        return;
    }
    if (!begin_order_command()) return;
    admit_strategy_order(id, is_long, qty, limit_price, stop_price, oca_name, oca_type,
                         comment);
    send_order(id, is_long, qty, limit_price, stop_price, oca_name, oca_type, comment);
}

void PineStrategyHost::send_order(const std::string& id, bool is_long, double qty,
                                  double limit_price, double stop_price,
                                  const std::string& oca_name, int oca_type,
                                  const std::string& comment) {
    link_.order(id, is_long, limit_price, stop_price, qty, comment, oca_name, oca_type);
}

} // namespace pineforge::source
