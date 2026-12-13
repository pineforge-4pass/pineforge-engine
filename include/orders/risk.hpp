// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/closes.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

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
    explicit Risk(double capital) : peak_(capital) {}

    RiskLimits limits;

    bool day(om::Machine& machine, const Settings& settings, double equity, std::size_t ref) {
        fills_ = 0;
        fills_reached_ = loss_reached_ = false;

        // Compare opening equities, including the profit on lots still held.
        // The first day has no preceding day's result to judge.
        const double previous = day_equity_;
        day_equity_ = equity;
        if (std::isnan(previous)) return false;
        losing_days_ = equity < previous ? losing_days_ + 1 : 0;
        if (streak_reached_ || limits.losing_days <= 0 ||
            losing_days_ < static_cast<std::size_t>(limits.losing_days))
            return false;
        streak_reached_ = true;

        // TradingView fixes the units after the last closing fills. Queue a
        // plain market order behind the script's orders (rules 4 and 13 of
        // order machine 4.4). The Close tag only identifies the risk fill.
        const auto held = machine.held();
        if (!held) return false;
        last_ = Reason::LosingDays;
        const auto key = keys_[static_cast<std::size_t>(last_) - 1];
        machine.order({key, key, Function::Close, ref},
                      held > 0 ? om::Side::Sell : om::Side::Buy, std::abs(held) * settings.step);
        return true;
    }

    void filled(const om::Fill& fill) {
        if (fill.refused) return;
        if (!risk_close(fill.call)) {
            ++fills_;
            if (at_cap()) reach(Reason::FillsPerDay, fills_reached_);
        }
    }

    // Recorded on TradingView: mark the whole book, including all fees,
    // at the first account look after one or more fills took units.
    void drawdown(std::size_t closed, double equity) {
        if (closed == closed_at_look_) return;
        closed_at_look_ = closed;
        peak_ = std::max(peak_, equity);
        if (limits.drawdown.active()) {
            const double limit = limits.drawdown.threshold(peak_);
            if (peak_ - equity >= limit) reach(Reason::Drawdown, drawdown_reached_);
        }
        // The last cut can leave no position for the next marked loss check.
        if (limits.loss_per_day.active() && !loss_reached_)
            limits.loss_per_day.threshold(day_equity_);
    }

    enum class Look { Point, ClosingPrint, AfterClose };

    bool passed(om::Machine& machine, const Settings& settings, double equity, std::size_t ref,
                Look look) {
        // A calculation may have set the cap after the fills it counts.
        if (at_cap()) reach(Reason::FillsPerDay, fills_reached_);
        // A mark can overflow the threshold even with no trade. Only closing
        // fills change the peak used to decide whether to close a position.
        if (limits.drawdown.active() && !drawdown_reached_)
            limits.drawdown.threshold(std::max(peak_, equity));
        const bool held = machine.held() != 0;
        if (limits.loss_per_day.active() && !loss_reached_) {
            const double limit = limits.loss_per_day.threshold(day_equity_);
            if (held && day_equity_ - equity >= limit - 1e-9 * limit)
                reach(Reason::LossPerDay, loss_reached_);
        }

        // Orders on the close have spent the last round. Keep the reason,
        // not a size: the next open's first round can change the holding.
        if (pending_ == Reason::Drawdown && look == Look::AfterClose) return false;

        // A flat round spends the close too: a later opening must survive.
        const Reason due = pending_;
        pending_ = Reason::None;
        if (due == Reason::None || !held) return false;

        last_ = due;
        const auto key = keys_[static_cast<std::size_t>(due) - 1];
        if (due == Reason::Drawdown) {
            machine.account_close({key, key, Function::Close, ref});
            return true;
        }

        const bool closing = look == Look::ClosingPrint;
        machine.start();
        CloseCall call{};
        call.ref = ref;
        call.immediately = closing;
        detail::send_close(machine, settings, {machine.state().here, equity, 1, closing},
                           call, key, {}, pineforge::QuantityIntent::all());
        return true;
    }

    bool refuses() const {
        return fills_reached_ || loss_reached_ || drawdown_reached_ || streak_reached_ || at_cap();
    }

    enum class Reason { None, FillsPerDay, LossPerDay, Drawdown, LosingDays };

    Reason reason() const { return last_; }

private:
    // In Reason order, excluding None. Script closes use different keys.
    static constexpr const char* keys_[] = {
        "strategy.risk.max_intraday_filled_orders",
        "strategy.risk.max_intraday_loss",
        "strategy.risk.max_drawdown",
        "strategy.risk.max_cons_loss_days",
    };

    static bool risk_close(const om::Call& call) {
        if (call.function != Function::Close) return false;
        for (const char* key : keys_)
            if (call.key == key) return true;
        return false;
    }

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
    std::size_t closed_at_look_ = 0;
    double day_equity_ = none;
    std::size_t fills_ = 0;
    std::size_t losing_days_ = 0;
    bool fills_reached_ = false;
    bool loss_reached_ = false;
    bool drawdown_reached_ = false;
    bool streak_reached_ = false;
    Reason pending_ = Reason::None;
    Reason last_ = Reason::None;
};

} // namespace pine::orders
