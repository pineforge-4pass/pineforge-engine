#include <pineforge/source/pine_strategy_host.hpp>

#include "pine_intent_state.hpp"
#include "pine_value_admit_doors.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace pineforge::source {

namespace {

// The validator deliberately warms Pine state before the first reportable
// trade.  The legacy source command path ignored commands during that span,
// while still evaluating the script, and retained one script interval for a
// stop/limit placed on the preceding source bar.  Keeping this at the source
// command boundary preserves both the warmup semantics and the legacy
// PendingOrder-incarnation provenance exported with closed trades.
bool trading_window_active(std::int64_t current_ms, std::int64_t start_ms,
                           int script_tf_seconds) noexcept {
    if (start_ms == std::numeric_limits<std::int64_t>::min()) return true;
    const std::int64_t buffer_ms = script_tf_seconds > 0
        ? static_cast<std::int64_t>(script_tf_seconds) * 1000 : 0;
    return current_ms >= start_ms - buffer_ms;
}

} // namespace

void PineStrategyHost::strategy_entry(const std::string& id, bool is_long,
                                      double limit_price, double stop_price, double qty,
                                      const std::string& comment,
                                      const std::string& oca_name, int oca_type,
                                      int qty_type) {
    // A selected window's pre-roll call is kept for the replay, ahead of the
    // trading-window gate and the adapter (pine_intent_state.hpp); every door
    // opens this way, the unguarded ones included.
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentEntry{id, is_long, limit_price, stop_price, qty, comment,
                                       oca_name, oca_type, qty_type};
        })) {
        return;
    }
    if (!trading_window_active(current_bar_.timestamp, trade_start_time_, script_tf_seconds_))
        return;
    adapter_.set_configuration(config_);
    admit_strategy_entry(id, is_long, limit_price, stop_price, qty, comment, oca_name,
                         oca_type, qty_type);
    send_entry(id, is_long, limit_price, stop_price, qty, comment, oca_name, oca_type, qty_type);
}

void PineStrategyHost::send_entry(const std::string& id, bool is_long, double limit_price,
                                  double stop_price, double qty, const std::string& comment,
                                  const std::string& oca_name, int oca_type, int qty_type) {
    if constexpr (order_machine_decides) {
        // A missing amount uses the declaration. An explicit cash amount
        // or share of equity must never be taken for a number of units.
        if (std::isfinite(qty) && qty_type >= 0 && qty_type != static_cast<int>(QtyType::FIXED))
            throw std::runtime_error("The order machine can't decide this yet: strategy.entry qty_type");
        link_.entry(id, is_long, limit_price, stop_price, qty, comment, oca_name, oca_type);
    } else {
        adapter_.entry(id, is_long, limit_price, stop_price, qty, comment, oca_name,
                       oca_type, qty_type);
    }
}

void PineStrategyHost::strategy_close(const std::string& id, const std::string& comment,
                                      double qty, double qty_percent, bool immediately) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentClose{id, comment, qty, qty_percent, immediately};
        })) {
        return;
    }
    adapter_.set_configuration(config_);
    admit_strategy_close(id, comment, qty, qty_percent, immediately);
    orders().close(id, comment, qty, qty_percent, immediately, 0);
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
    if (!trading_window_active(current_bar_.timestamp, trade_start_time_, script_tf_seconds_))
        return;
    adapter_.set_configuration(config_);
    admit_strategy_close_token(id, comment, qty, qty_percent, immediately, callsite_token);
    orders().close(id, comment, qty, qty_percent, immediately, callsite_token);
}

void PineStrategyHost::strategy_close_all() {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [] {
            return detail::IntentCloseAll{};
        })) {
        return;
    }
    if (!trading_window_active(current_bar_.timestamp, trade_start_time_, script_tf_seconds_))
        return;
    adapter_.set_configuration(config_);
    admit_strategy_close_all();
    orders().close_all();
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
        const std::optional<std::string>& comment_loss, const std::optional<std::string>& comment_trailing) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentExit{id, from_entry, limit_price, stop_price, trail_points,
                                      trail_offset, trail_price, qty_percent, comment, qty,
                                      oca_name, profit_ticks, loss_ticks,
                                      comment_profit, comment_loss, comment_trailing};
        })) {
        return;
    }
    if (!trading_window_active(current_bar_.timestamp, trade_start_time_, script_tf_seconds_))
        return;
    adapter_.set_configuration(config_);
    admit_strategy_exit(id, from_entry, limit_price, stop_price, trail_points, trail_offset,
                        trail_price, qty_percent, comment, qty, oca_name, profit_ticks,
                        loss_ticks, comment_profit, comment_loss, comment_trailing);
    send_exit(id, from_entry, limit_price, stop_price, trail_points, trail_offset, trail_price,
              qty_percent, comment, qty, oca_name, profit_ticks, loss_ticks,
              comment_profit, comment_loss, comment_trailing);
}

void PineStrategyHost::send_exit(
        const std::string& id, const std::string& from_entry, double limit_price, double stop_price,
        double trail_points, double trail_offset, double trail_price, double qty_percent,
        const std::string& comment, double qty, const std::string& oca_name,
        double profit_ticks, double loss_ticks, const std::optional<std::string>& comment_profit,
        const std::optional<std::string>& comment_loss, const std::optional<std::string>& comment_trailing) {
    if constexpr (order_machine_decides) {
        link_.exit({id, from_entry, qty, qty_percent, limit_price, stop_price, trail_price,
                    profit_ticks, loss_ticks, trail_points, trail_offset, oca_name, comment,
                    comment_profit, comment_loss, comment_trailing});
    } else {
        adapter_.exit_with_leg_comments(id, from_entry, limit_price, stop_price, trail_points,
                                        trail_offset, trail_price, qty_percent, comment, qty, oca_name,
                                        profit_ticks, loss_ticks, comment_profit, comment_loss, comment_trailing);
    }
}

void PineStrategyHost::strategy_exit_cancel_bracket(const std::string& exit_id,
                                                    const std::string& from_entry,
                                                    const std::string& comment) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentExitCancelBracket{exit_id, from_entry, comment};
        })) {
        return;
    }
    if (!trading_window_active(current_bar_.timestamp, trade_start_time_, script_tf_seconds_))
        return;
    adapter_.set_configuration(config_);
    admit_strategy_exit_cancel_bracket(exit_id, from_entry, comment);
    withdraw_exit(exit_id, from_entry, comment);
}

void PineStrategyHost::withdraw_exit(const std::string& exit_id, const std::string& from_entry,
                                     const std::string& comment) {
    if constexpr (order_machine_decides) {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        link_.exit({exit_id, from_entry, none, none, none, none, none, none, none, none, none,
                    {}, comment, std::nullopt, std::nullopt, std::nullopt});
    } else {
        adapter_.exit_cancel_bracket(exit_id, from_entry, comment);
    }
}

void PineStrategyHost::strategy_cancel(const std::string& id) {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentCancel{id};
        })) {
        return;
    }
    adapter_.set_configuration(config_);
    admit_strategy_cancel(id);
    orders().cancel(id);
}

void PineStrategyHost::strategy_cancel_all() {
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [] {
            return detail::IntentCancelAll{};
        })) {
        return;
    }
    adapter_.set_configuration(config_);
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
    if (detail::capture_pre_roll_command(*this, current_bar_.timestamp, config_, [&] {
            return detail::IntentOrder{id, is_long, qty, limit_price, stop_price, oca_name,
                                       oca_type, comment};
        })) {
        return;
    }
    if (!trading_window_active(current_bar_.timestamp, trade_start_time_, script_tf_seconds_))
        return;
    adapter_.set_configuration(config_);
    admit_strategy_order(id, is_long, qty, limit_price, stop_price, oca_name, oca_type,
                         comment);
    send_order(id, is_long, qty, limit_price, stop_price, oca_name, oca_type, comment);
}

void PineStrategyHost::send_order(const std::string& id, bool is_long, double qty,
                                  double limit_price, double stop_price,
                                  const std::string& oca_name, int oca_type,
                                  const std::string& comment) {
    if constexpr (order_machine_decides)
        link_.order(id, is_long, limit_price, stop_price, qty, comment, oca_name, oca_type);
    else
        adapter_.order(id, is_long, qty, limit_price, stop_price, oca_name, oca_type, comment);
}

} // namespace pineforge::source
