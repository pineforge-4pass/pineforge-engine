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

// Compare allowances, keeping the declaration itself for replay.
// A disabled value cannot replace a bound.
inline double positive_limit(double value) noexcept {
    return value > 0 ? value : infinity;
}

template<class T, class Allowance = decltype(&positive_limit)>
inline void tighten(T& current, T value, Allowance allowance = positive_limit) noexcept {
    const auto next = allowance(value);
    const auto held = allowance(current);
    if (next < held || (next == held && !(current > 0))) current = value;
}

// Cash and percent constrain the account independently. A script can
// declare NaN or +infinity, but never -infinity (the empty slot).
struct LossLimit {
    static constexpr double absent = -infinity;
    std::array<double, 2> amounts{absent, absent};

    static bool bounded(double value) { return value > 0 && value < infinity; }
    bool active() const { return bounded(amounts[0]) || bounded(amounts[1]); }
    bool overflows(double basis) const {
        return bounded(amounts[1]) && std::isfinite(basis)
            && !std::isfinite(basis * amounts[1] / 100);
    }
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

    // A close left by the closing fills joins the next opening round.
    // Only a new session resets the count and defers the base.
    Reason opening(bool new_day) {
        if (new_day) {
            fills_ = 0;
            fills_reached_ = false;
            day_equity_.reset();
        }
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

    // One filled order, even if it closes several lots or reverses. The day's
    // count is noted first. Then the drawdown, but only if the order took
    // units: equity is the whole book at this fill's price, with every result
    // and fee booked up to it and none of a later fill.
    void count_fill(std::size_t cuts, double equity) {
        ++fills_;
        const auto loss = om::mark_drawdown(cuts, peak_, equity);
        if (loss && limits.drawdown.active()) {
            const double limit = limits.drawdown.threshold(peak_);
            if (*loss >= limit) {
                // If the count's order is still to come, that one closes for both.
                if (count_due()) drawdown_reached_ = true;
                else reach(Reason::Drawdown, drawdown_reached_, pending_);
            }
        }
    }

    bool watching_loss() const {
        return day_equity_ && !loss_reached_ && limits.loss_per_day.active();
    }

    bool loss_at(double equity) const {
        return watching_loss() && equity < *day_equity_ && *day_equity_ - equity >= loss_limit();
    }

    void look_loss(double equity) {
        if (loss_at(equity)) reach(Reason::LossPerDay, loss_reached_, pending_);
    }

    // Check the same changes of price as at the halts, from the account's
    // last one. Leave threshold errors to the look that would report them.
    bool quiet(const om::Account::Values& values, bool held, double last) const {
        if (!day_equity_ || pending_ != Reason::None || count_due()) return false;
        const bool loss = watching_loss();
        if (loss && limits.loss_per_day.overflows(*day_equity_)) return false;
        const bool draw = !drawdown_reached_ && limits.drawdown.active();
        if (!draw && !(held && loss)) return true;
        for (const auto& value : values) {
            if (draw && limits.drawdown.overflows(std::max(peak_, value.equity))) return false;
            if (held && last != value.price) {
                if (loss_at(value.equity)) return false;
                last = value.price;
            }
        }
        return true;
    }

    static Call close(Reason reason, std::size_t ref) {
        const auto key = keys_[static_cast<std::size_t>(reason) - 1];
        return {key, key, Function::Close, ref};
    }

    Reason passed(double equity, bool after_close, bool held, om::Due& margin, om::Machine& machine) {
        // A mark can overflow the threshold even with no trade. Only closing
        // fills change the peak used to decide whether to close a position.
        if (limits.drawdown.active() && !drawdown_reached_)
            limits.drawdown.threshold(std::max(peak_, equity));
        if (watching_loss()) loss_limit();

        // After closing fills only the fill cap can send at once. A close
        // sent now also satisfies any loss or drawdown waiting for the open.
        Reason due = after_close ? Reason::None : pending_;
        if (at_cap()) reach(Reason::FillsPerDay, fills_reached_, due);
        if (due != Reason::None) pending_ = Reason::None;
        // While the limit holds, even a lot opened later by a waiting
        // order cannot trigger a margin call that is one order, with a price
        // cap. A call that is an exit on each lot stays: it takes its units
        // and gets no order, like any other exit.
        if (stops_margin_call() && margin.highest) {
            margin = {};
            machine.withdraw_call();
        }
        return held ? due : Reason::None;
    }

    // Consecutive losing days stop the script's calls only.
    bool stops_margin_call() const { return daily_blocked() || drawdown_reached_; }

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

    // The count has reached its limit, and the next look sends its order.
    bool count_due() const { return at_cap() && !fills_reached_; }

    // Finish the whole round before closing. Simultaneous limits share a close.
    static void reach(Reason reason, bool& reached, Reason& slot) {
        if (reached) return;
        reached = true;
        if (slot == Reason::None) slot = reason;
    }

    double peak_;
    om::LossStreak streak_;
    std::optional<double> day_equity_;
    std::size_t fills_ = 0;
    bool fills_reached_ = false;
    bool loss_reached_ = false;
    bool drawdown_reached_ = false;
    Reason pending_ = Reason::None;
};

} // namespace pine::orders
