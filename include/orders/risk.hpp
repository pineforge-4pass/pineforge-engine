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

    struct LossBreach {
        double price;
        om::Ticket tick;
        std::size_t booking;
    };

    // The new day counts the opening fills. Its loss base does not
    // exist until that round, including any close carried in, has traded.
    Reason day() {
        fills_ = 0;
        fills_reached_ = false;
        day_equity_.reset();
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
    void count_fill(std::size_t cuts, Reason reason = Reason::None) {
        cuts_since_look_ += cuts;
        ++fills_;
        // The loss close stops the day when it trades.
        if (reason == Reason::LossPerDay) {
            loss_reached_ = true;
            breach_.reset();
            if (pending_ == Reason::LossPerDay) pending_ = Reason::None;
        }
        if (breach_ && fills_ > breach_->booking)
            release_loss();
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

    bool loss_active() const {
        return day_equity_ && !loss_reached_ && limits.loss_per_day.active();
    }

    bool watching_loss() const {
        return loss_active() && !breach_ && pending_ != Reason::LossPerDay;
    }

    // An earlier breach can delay a close, but cannot hide a fill
    // that reaches the limit and leaves nothing to close.
    void look_loss(double equity, bool held = true) {
        if (!loss_at_limit(equity)) return;
        release_loss();
        if (!held) loss_reached_ = true;
    }

    // Record the loss including this fill's fee. At the same price the
    // next fill releases it after trading, before its own fee counts.
    void post_loss(double equity, double price, om::Ticket tick) {
        if (!loss_at_limit(equity)) return;
        breach_ = LossBreach{price, tick, fills_};
    }

    // A different price releases the breach even without a fill.
    // A repeated price waits for a fill, even at the next open.
    void arrive(om::Ticket tick, double price) {
        if (breach_ && tick > breach_->tick && price != breach_->price)
            release_loss();
    }

    const std::optional<LossBreach>& breach() const { return breach_; }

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
        // A day boundary hands the outstanding close to the opening round.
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
        if (fills_reached_ || (day_equity_ && loss_reached_) || drawdown_reached_ ||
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
    bool loss_at_limit(double equity) const {
        // A fill can only breach the limit on a positive loss. The account
        // look still validates the threshold after the fill is delivered.
        return loss_active() && equity < *day_equity_ && *day_equity_ - equity >= loss_limit();
    }

    void release_loss() {
        breach_.reset();
        if (pending_ == Reason::None) pending_ = Reason::LossPerDay;
    }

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
    std::optional<LossBreach> breach_;
    std::size_t fills_ = 0;
    bool fills_reached_ = false;
    bool loss_reached_ = false;
    bool drawdown_reached_ = false;
    Reason pending_ = Reason::None;
};

} // namespace pine::orders
