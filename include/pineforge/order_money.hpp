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

    // Where the current lots meet their margin requirement, before open
    // fees and rounding. No price for a flat book or parallel slopes.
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
        double fee = 0;  // what is left of the fee paid at its opening
        // Its best and worst result per unit at a price seen since then,
        // before any fee. Without such a price there is no worst one.
        double best = 0, worst = std::numeric_limits<double>::infinity();
        // The same observations before conversion. A different price can
        // give the largest result in money when the rate changes.
        double best_move = 0, worst_move = std::numeric_limits<double>::infinity();

        // Both a close and a mark use the money observed along the path.
        // Charge only this slice's opening fee. Losses carry a minus sign.
        double run_up(double units, double paid) const {
            return order_action::runup_after_fee(best * units, paid);
        }
        double drawdown(double units, double paid) const {
            return -order_action::drawdown_after_fee(-worst * units, paid);
        }
    };

    // Lots: the machine's own know neither their price nor their fee left.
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
