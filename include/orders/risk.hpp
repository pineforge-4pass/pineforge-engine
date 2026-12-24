// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <orders/call.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_rules.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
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

    std::optional<om::Limits::Loss> loss() const {
        if (!active()) return {};
        om::Limits::Loss loss;
        if (bounded(amounts[0])) loss.sum = amounts[0];
        if (bounded(amounts[1])) loss.percent = amounts[1];
        return loss;
    }
};

struct RiskLimits {
    LossLimit loss_per_day;
    LossLimit drawdown;
    int fills_per_day = 0;
    double losing_days = infinity;

    // By their bits, so a NaN is the same NaN again. Nobody writes the gap behind the count.
    bool same_as(const RiskLimits& other) const {
        const auto same = [](const auto& a, const auto& b) { return !std::memcmp(&a, &b, sizeof a); };
        return same(loss_per_day, other.loss_per_day) && same(drawdown, other.drawdown)
            && fills_per_day == other.fills_per_day && same(losing_days, other.losing_days);
    }

    // What the account's limits are told. A value that bounds nothing is left out.
    om::Limits::Terms terms() const {
        om::Limits::Terms terms;
        terms.drawdown = drawdown.loss();
        terms.day_loss = loss_per_day.loss();
        terms.loss_days = losing_days;
        if (fills_per_day > 0) terms.day_fills = static_cast<std::uint64_t>(fills_per_day);
        return terms;
    }
};

// The account's limits as a script has them. It declares them while it runs, and the
// close they send waits for its turn and has the name of one of them.
class Risk : public om::Limits {
public:
    explicit Risk(double capital, const pineforge::NativeOrderRules& rules = {})
        : Limits(pineforge::limit_rules(rules, {})), rules_(rules) {
        State begin;
        begin.losses = om::LossStreak(capital);
        begin.peak = capital;
        restore(begin);
    }

    const RiskLimits& limits() const { return declared_; }
    // A script states its rules on every bar. The ones that stand already change nothing.
    void declare(const RiskLimits& limits) {
        if (terms().loss_days && limits.same_as(declared_)) return;
        declared_ = limits;
        Limits::declare(pineforge::limit_rules(rules_, limits.terms()));
    }

    enum class Reason { None, FillsPerDay, LossPerDay, Drawdown, LosingDays };

    static Reason reason(Kind kind) {
        switch (kind) {
        case Kind::Drawdown: return Reason::Drawdown;
        case Kind::DayLoss: return Reason::LossPerDay;
        case Kind::LossDays: return Reason::LosingDays;
        case Kind::DayFills: return Reason::FillsPerDay;
        }
        return Reason::None;
    }

    // A day ends with this (Limits::day_end), and the next one begins: only a new session does that.
    // True once, when too many have been lost in a row, also at a limit that a call has lowered to
    // the count: that one refuses calls at once and is reached here (derived). The first day has none
    // before it, and one that nobody has looked at doesn't count. A close that waits stays in the
    // book and joins the opening round.
    bool next_day(double left) {
        const auto day = state().day.value_or(0) + 1;
        if (!day_equity()) {
            begin_day(day);
            return false;
        }
        start_day(day, left);
        return asks(Kind::LossDays, left).has_value();
    }

    bool watching_loss() const {
        return day_equity() && terms().day_loss && !stopped(Kind::DayLoss);
    }

    // Check the same changes of price as at the halts, from the account's last one.
    bool quiet(const om::Account::Values& values, bool held, double last) {
        if (!day_equity()) {
            // The first look of a day sets what its loss is measured from. On a
            // quiet bar that is the look at the opening.
            auto today = *this;
            today.at_price(values.front().equity, false);
            if (!today.day_equity() || !today.quiet(values, held, last)) return false;
            *this = today;
            return true;
        }
        const bool cap_due = full(Kind::DayFills) && !stopped(Kind::DayFills);
        if (!due().empty() || cap_due) return false;
        if (!held || !watching_loss()) return true;
        for (const auto& value : values) {
            if (last != value.price && reached(Kind::DayLoss, value.equity)) return false;
            last = value.price;
        }
        return true;
    }

    static Call close(Reason reason, std::size_t ref) {
        const auto key = keys_[static_cast<std::size_t>(reason) - 1];
        return {key, key, Function::Close, ref};
    }

    // The close of a limit is made at the next look, a closing one too, for all
    // that is held there. With nothing held none is made, also not for a lot
    // that opens later in the same round. Limits reached in one round share one
    // close, and the last one signs it (recorded on TradingView 2026-12-22).
    Reason passed(double equity, bool held) {
        Reason last = Reason::None;
        while (const auto found = next()) last = reason(found->kind);
        // A cap lowered by a call is reached without a fill.
        if (full(Kind::DayFills) && asks(Kind::DayFills, equity) && last == Reason::None)
            last = Reason::FillsPerDay;
        return held ? last : Reason::None;
    }

    bool refuses() const { return left_to_call(false) == 0; }
    std::optional<double> day_equity() const { return state().day_open; }
    double previous_close() const { return state().losses.previous_close(); }
    std::size_t losing_days() const { return state().losses.count(); }
    bool losing_days_reached() const { return stopped(Kind::LossDays); }
    std::size_t fills() const { return state().fills; }
    bool fills_reached() const { return stopped(Kind::DayFills); }
    Reason pending_balance() const { return due().empty() ? Reason::None : reason(due().back().kind); }

private:
    // In Reason order, excluding None. Script closes use different keys.
    static constexpr const char* keys_[] = {
        "strategy.risk.max_intraday_filled_orders",
        "strategy.risk.max_intraday_loss",
        "strategy.risk.max_drawdown",
        "strategy.risk.max_cons_loss_days",
    };

    pineforge::NativeOrderRules rules_; // of the run
    RiskLimits declared_;
};

} // namespace pine::orders
