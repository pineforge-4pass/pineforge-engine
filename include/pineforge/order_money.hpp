#pragma once

#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <functional>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace pineforge::order_machine {

// Rule 17: accumulate booked prices in lot order. The caller supplies
// the quantity from its book, including when it counts in whole steps.
struct EntryValue {
    double weighted = 0.0;

    void add(double price, double units) { weighted += units * price; }

    double average(double units) const {
        return units > 0.0 ? weighted / units : 0.0;
    }
};

inline double position_profit(double average, double price, double signed_units,
                              double point_value, double fx) {
    return (price - average) * signed_units * point_value * fx;
}

// At the level the requirement equals equity, before either is rounded.
inline std::optional<double> margin_level(double equity_at_zero, double signed_units,
                                          double point, double fraction) {
    const double slope = point * fraction - std::copysign(point, signed_units);
    if (!signed_units || !std::isfinite(slope) || slope == 0.0) return std::nullopt;
    const double level = equity_at_zero / (std::abs(signed_units) * slope);
    if (!std::isfinite(level)) return std::nullopt;
    return level;
}

// What an account starts with, what it charges and which share of a
// position's value it has to cover itself.
struct Terms {
    enum Fee { Percent, PerOrder, PerUnit };

    double capital = 0;
    double point_value = 1; // money for one point and one unit
    double long_margin = 1, short_margin = 1; // a share of the value; zero is never tested
    Fee fee_kind = Percent;
    double fee = 0; // Percent: 0.1 is a tenth of a percent of the value
    bool oldest_first = true; // book a close on the oldest lots, otherwise on those it took

    // Rule 21a. Apply the point value to the position at the tick price.
    double required(Steps position, double step, double price, double fx) const {
        const double fraction = position > 0 ? long_margin : short_margin;
        return order_action::step_units(std::abs(position), step) * price * point_value * fx * fraction;
    }
};

// A loss is measured between completed days, before the next opening gap.
// Once the count reaches the limit, the stop is final for this run.
class LossStreak {
public:
    explicit LossStreak(double capital) : previous_close_(capital) {}

    bool allows(double limit) const { return count_ < limit; }

    bool end_day(double equity, double limit) {
        if (!allows(limit)) return false;
        count_ = equity < previous_close_ ? count_ + 1 : 0;
        previous_close_ = equity;
        return !allows(limit);
    }

    double previous_close() const { return previous_close_; }
    std::size_t count() const { return count_; }

private:
    double previous_close_;
    std::size_t count_ = 0;
};

// The account behind the machine. It says what a call may cost, books
// every lot itself, and asks for a margin call when a look finds too
// little money. The caller supplies the currency rate and the room for calls.
class Account final : public Money {
public:
    Account(const Market& market, const Terms& terms) : market_(market), terms_(terms) {}

    // The account's currency for one unit of the symbol's, from here on.
    void rate(double value) { rate_ = value; }

    // Everything booked so far, with the open lots at this price.
    double equity(double price) const;

    // Use the same equity as the margin look, including open fees.
    // A flat book or parallel slopes give no price.
    std::optional<double> liquidation_price() const;

    Allowed asked(const Asked& call) override {
        return asked(call, std::numeric_limits<Steps>::max());
    }
    Allowed asked(const Asked& call, Steps available);
    Due booked(const Booked& lot, Steps waiting) override;
    // At each cut or opening, observe the equity used by the account
    // before this lot's result and commission are posted.
    using ObserveEquity = std::function<void(double)>;
    Due booked(const Booked& lot, Steps waiting, const ObserveEquity& observe);
    Due look(double price, Steps waiting) override;

    struct Closed {
        Ticket lot;
        Steps steps; // signed as on the open lot
        double entry, exit;
        double entry_fee, exit_fee, profit;
        double run_up, drawdown;
        // Signed price moves per unit through this slice's closing fill.
        double best_move, worst_move;
    };

    // The caller takes the closed trades after each fill. They aren't part of the state.
    std::vector<Closed> closed() { return std::exchange(closed_, {}); }

    struct Lot {
        Ticket number = 0;
        Steps steps = 0; // signed
        double price = 0;
        double fee = 0;  // paid for the whole opening
        // Its best and worst result per unit at a price seen since then,
        // before any fee. Without such a price there is no worst one.
        double best = 0, worst = std::numeric_limits<double>::infinity();
        // The same observations before conversion. A different price can
        // give the largest result in money when the rate changes.
        double best_move = 0, worst_move = std::numeric_limits<double>::infinity();
        Steps opening_steps = steps;

        double opening_units(double step) const {
            return order_action::step_units(std::abs(opening_steps), step);
        }

        double entry_fee(double units, double step) const {
            return order_action::commission_share(fee, units, opening_units(step));
        }

        double unit_fee(double step) const {
            return order_action::entry_fee_per_unit(fee, opening_units(step));
        }

        // Both a close and a mark use the money observed along the path.
        // Losses carry a minus sign.
        double run_up(double units, double per_unit) const {
            return order_action::runup_after_fee(best, per_unit, units);
        }
        double drawdown(double units, double per_unit) const {
            return -order_action::drawdown_after_fee(-worst, per_unit, units);
        }
    };

    // The account keeps the opening price and charge with each lot.
    // Two sums: one sum of all results ends in other last bits.
    struct State {
        std::vector<Lot> lots;
        double gain = 0, loss = 0;
        double last = std::numeric_limits<double>::quiet_NaN();
    };
    const State& state() const { return state_; }
    void restore(State state) { state_ = std::move(state); }

private:
    double closed_equity() const { return terms_.capital + (state_.gain - state_.loss); }
    void count(double price);

    Market market_;
    Terms terms_;
    double rate_ = 1;
    State state_;
    std::vector<Closed> closed_;
};

} // namespace pineforge::order_machine
