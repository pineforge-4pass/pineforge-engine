// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <pineforge/order_money.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <optional>
#include <utility>

namespace pine::orders {

// Index by the declaration's percent bit: cash and percent each have
// their own last amount. Only positive amounts constrain the account.
struct LossLimit {
    std::array<double, 2> amounts{none, none};

    bool active() const { return amounts[0] > 0 || amounts[1] > 0; }
    double threshold(double basis) const;
};

struct RiskLimits {
    LossLimit loss_per_day;
    LossLimit drawdown;
    int fills_per_day = 0;
    double losing_days = infinity;
};

class Risk {
public:
    explicit Risk(double capital) : peak_(capital), streak_(capital) {}

    RiskLimits limits;

    enum class Reason { None, FillsPerDay, LossPerDay, Drawdown, LosingDays };

    // A daily close left by the closing fills joins the next opening
    // round. Only a new session resets the count and defers the base.
    Reason opening(bool new_day) {
        if (new_day) {
            fills_ = 0;
            fills_reached_ = false;
            day_equity_.reset();
        } else if (!daily_blocked()) return Reason::None;
        return std::exchange(pending_, Reason::None);
    }

    // The first account look after the opening round lifts yesterday's
    // loss block, even when the new equity is nonfinite.
    void mark_day(double equity) {
        if (day_equity_) return;
        day_equity_ = equity;
        loss_reached_ = false;
        loss_limit(); // Check for overflow when converting a percent to cash.
    }

    bool end_day(double equity) {
        return streak_.end_day(equity, limits.losing_days);
    }

    // One filled order, even if it closes several lots or reverses.
    void count_fill(std::size_t cuts, double price) {
        cuts_since_look_ += cuts;
        ++fills_;
        fill_price_ = price;
    }

    // Recorded on TradingView: mark the whole book, including all fees,
    // at the first account look after one or more fills took units.
    void drawdown(double equity) {
        if (!cuts_since_look_) return;
        cuts_since_look_ = 0;
        peak_ = std::max(peak_, equity);
        if (limits.drawdown.active()) {
            const double limit = limits.drawdown.threshold(peak_);
            if (peak_ - equity >= limit) reach(Reason::Drawdown, drawdown_reached_);
        }
    }

    bool watching_loss() const {
        return day_equity_ && !loss_reached_ && limits.loss_per_day.active();
    }

    void look_loss(double equity) {
        if (watching_loss() && equity < *day_equity_ && *day_equity_ - equity >= loss_limit())
            reach(Reason::LossPerDay, loss_reached_);
    }

    std::optional<double> fill_price() const { return fill_price_; }

    static Call close(Reason reason, std::size_t ref) {
        const auto key = keys_[static_cast<std::size_t>(reason) - 1];
        return {key, key, Function::Close, ref};
    }

    Reason passed(double equity, bool after_close, bool held, om::Due& margin) {
        // A mark can overflow the threshold even with no trade. Only closing
        // fills change the peak used to decide whether to close a position.
        if (limits.drawdown.active() && !drawdown_reached_)
            limits.drawdown.threshold(std::max(peak_, equity));
        if (watching_loss()) loss_limit();

        // A balance close takes priority over margin at this look.
        // A close left by the closing fills waits for the next opening.
        if (pending_ != Reason::None) {
            margin = {};
            if (after_close) return Reason::None;
        }
        // The count already blocks new orders at the fill. At this look
        // the cap can hand its close straight to the waiting margin place.
        if (at_cap()) reach(Reason::FillsPerDay, fills_reached_);
        const auto due = std::exchange(pending_, Reason::None);
        return held ? due : Reason::None;
    }

    om::Steps call_steps() const {
        if (daily_blocked() || drawdown_reached_ ||
            !streak_.allows(limits.losing_days) || at_cap()) return 0;
        return std::numeric_limits<om::Steps>::max();
    }

    bool refuses() const { return call_steps() == 0; }
    std::optional<double> day_equity() const { return day_equity_; }
    double previous_close() const { return streak_.previous_close(); }
    std::size_t losing_days() const { return streak_.count(); }
    std::size_t fills() const { return fills_; }
    bool fills_reached() const { return fills_reached_; }
    Reason pending_balance() const { return pending_; }

private:
    bool daily_blocked() const { return fills_reached_ || (day_equity_ && loss_reached_); }

    double loss_limit() const {
        return limits.loss_per_day.threshold(*day_equity_);
    }

    // In Reason order, excluding None. Script closes use different keys.
    static constexpr const char* keys_[] = {
        "strategy.risk.max_intraday_filled_orders",
        "strategy.risk.max_intraday_loss",
        "strategy.risk.max_drawdown",
        "strategy.risk.max_cons_loss_days",
    };

    bool at_cap() const {
        return limits.fills_per_day > 0 &&
               fills_ >= static_cast<std::size_t>(limits.fills_per_day);
    }

    // Finish the whole round before closing. Simultaneous limits share a close.
    void reach(Reason reason, bool& reached) {
        if (reached) return;
        reached = true;
        if (pending_ == Reason::None) pending_ = reason;
    }

    double peak_;
    om::LossStreak streak_;
    std::size_t cuts_since_look_ = 0;
    std::optional<double> day_equity_;
    std::optional<double> fill_price_;
    std::size_t fills_ = 0;
    bool fills_reached_ = false;
    bool loss_reached_ = false;
    bool drawdown_reached_ = false;
    Reason pending_ = Reason::None;
};

} // namespace pine::orders
