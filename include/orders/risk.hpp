// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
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
    int losing_days = 0;
};

class Risk {
public:
    explicit Risk(double capital) : peak_(capital), previous_close_(capital) {}

    RiskLimits limits;

    enum class Reason { None, FillsPerDay, LossPerDay, Drawdown, LosingDays };

    // The new day counts the opening fills. Its loss base does not
    // exist until that round, including any close carried in, has traded.
    Reason day() {
        fills_ = 0;
        fills_reached_ = false;
        day_equity_.reset();
        return std::exchange(pending_.balance, Reason::None);
    }

    // Version 5 rule 22: the first account look follows
    // the round. A nonfinite reading is still a completed opening mark.
    void mark_day(double equity) {
        if (day_equity_) return;
        day_equity_ = equity;
        // A spent allowance renews when the new day supplies a finite
        // amount in account currency.
        loss_reached_ &= !std::isfinite(loss_limit());
    }

    // The gap belongs to the new day. Compare the two completed days
    // before changing either the mark or the conversion rate.
    bool end_day(double equity) {
        losing_days_ = equity < previous_close_ ? losing_days_ + 1 : 0;
        previous_close_ = equity;
        if (streak_reached_ || limits.losing_days <= 0 ||
            losing_days_ < static_cast<std::size_t>(limits.losing_days))
            return false;
        streak_reached_ = true;
        return true;
    }

    // One filled order, even if it closes several lots or reverses.
    void count_fill(std::size_t cuts) {
        cuts_since_look_ += cuts;
        ++fills_;
        if (at_cap()) reach({Reason::None, Reason::FillsPerDay}, fills_reached_);
    }

    // Recorded on TradingView: mark the whole book, including all fees,
    // at the first account look after one or more fills took units.
    void drawdown(double equity) {
        if (!cuts_since_look_) return;
        cuts_since_look_ = 0;
        peak_ = std::max(peak_, equity);
        if (limits.drawdown.active()) {
            const double limit = limits.drawdown.threshold(peak_);
            if (peak_ - equity >= limit) reach({Reason::Drawdown}, drawdown_reached_);
        }
    }

    bool watching_loss() const { return day_equity_ && !loss_reached_ && limits.loss_per_day.active(); }

    void look_loss(double equity) {
        if (watching_loss() && *day_equity_ - equity >= loss_limit())
            reach({Reason::LossPerDay}, loss_reached_);
    }

    // Keep the decision across intervening fills, even if prices recover.
    // Only at the account's pause do we know what is left to close.
    Reason at_pause(bool held) {
        // A calculation may have set a cap after the fills it counts.
        if (at_cap()) reach({Reason::None, Reason::FillsPerDay}, fills_reached_);
        const auto due = std::exchange(pending_.fills, Reason::None);
        return held ? due : Reason::None;
    }

    static om::Call close(Reason reason, std::size_t ref) {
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
        if (pending_.balance == Reason::None) return Reason::None;
        margin = {};
        if (after_close) return Reason::None;
        const auto due = std::exchange(pending_.balance, Reason::None);
        return held ? due : Reason::None;
    }

    bool refuses() const {
        return fills_reached_ || (day_equity_ && loss_reached_) || drawdown_reached_ || streak_reached_ || at_cap();
    }

    std::optional<double> day_equity() const { return day_equity_; }
    double previous_close() const { return previous_close_; }
    std::size_t losing_days() const { return losing_days_; }
    std::size_t fills() const { return fills_; }
    bool fills_reached() const { return fills_reached_; }
    bool streak_reached() const { return streak_reached_; }
    Reason pending_balance() const { return pending_.balance; }

private:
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

    struct Pending {
        Reason balance = Reason::None;
        Reason fills = Reason::None;

        bool empty() const { return balance == Reason::None && fills == Reason::None; }
    };

    // Finish the whole round before closing. Simultaneous limits share a close.
    void reach(Pending close, bool& reached) {
        if (reached) return;
        reached = true;
        if (pending_.empty()) pending_ = close;
    }

    double peak_;
    double previous_close_;
    std::size_t cuts_since_look_ = 0;
    std::optional<double> day_equity_;
    std::size_t fills_ = 0;
    std::size_t losing_days_ = 0;
    bool fills_reached_ = false;
    bool loss_reached_ = false;
    bool drawdown_reached_ = false;
    bool streak_reached_ = false;
    Pending pending_;
};

} // namespace pine::orders
