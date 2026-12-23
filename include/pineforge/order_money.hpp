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

// Accumulate booked prices in lot order. The caller supplies
// the quantity from its book, including when it counts in whole steps.
struct EntryValue {
    double weighted = 0.0;

    void add(double price, double units) { weighted += units * price; }

    double average(double units) const {
        return units > 0.0 || units < 0.0 ? weighted / units : 0.0;
    }
};

inline double position_profit(double average, double price, double signed_units,
                              double point_value, double fx) {
    // Adding zero clears the minus sign when a short earns zero.
    return (price - average) * signed_units * point_value * fx + 0.0;
}

// Compare the slopes as shares of position value, before scaling by exposure.
inline std::optional<double> solve_margin_level(double equity_at_zero, double exposure,
                                                double slope) {
    if (!exposure || !std::isfinite(slope) || std::abs(slope) < 1e-12) return std::nullopt;
    const double level = equity_at_zero / (exposure * slope);
    if (!std::isfinite(level)) return std::nullopt;
    return level;
}

inline std::optional<double> margin_level(double equity_at_zero, double signed_units,
                                          double point, double fraction) {
    const double slope = fraction - std::copysign(1.0, signed_units);
    return solve_margin_level(equity_at_zero, std::abs(signed_units) * point, slope);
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

    // An omitted share follows admission. Explicit zero waives maintenance.
    std::optional<double> maintenance_long = {}, maintenance_short = {};
    double call_multiple = 4.0; // Multiply after cutting the shortfall to whole steps.

    // A margin as declared: a percent and 100, or a share and 1. The size of a
    // call divides by this number and not by the share rounded from it.
    // Without a declaration the share is the number.
    struct Declared { double number, unit; };
    std::optional<Declared> declared_long = {}, declared_short = {};

    // Where one side alone has a margin, an order may leave units open on the other one.
    // Without this word it is refused while the equity is above zero.
    bool free_side_opens = true;

    Terms& open_free_side(bool opens) {
        free_side_opens = opens;
        return *this;
    }

    // Is this side shut to every order that would leave units open on it?
    bool shut(Steps position, double equity) const {
        const double own = position > 0 ? long_margin : short_margin;
        const double other = position > 0 ? short_margin : long_margin;
        return !free_side_opens && own == 0 && other > 0 && equity > 0;
    }

    // Both shares follow from the declared numbers.
    Terms& declare_margins(double longs, double shorts, double unit) {
        declared_long = Declared{longs, unit};
        declared_short = Declared{shorts, unit};
        long_margin = longs / unit;
        short_margin = shorts / unit;
        return *this;
    }

    double maintenance(Steps position) const {
        return position > 0 ? maintenance_long.value_or(long_margin)
                            : maintenance_short.value_or(short_margin);
    }

    Declared declared(Steps position) const {
        return (position > 0 ? declared_long : declared_short).value_or(Declared{maintenance(position), 1});
    }

    // Apply the point value to the position at the tick price.
    double required(Steps position, const order_action::SizeStep& step, double price, double fx) const {
        return book_units(std::abs(position), step) * price * point_value * fx * maintenance(position);
    }
};

// Only a fill that took units marks the peak and drawdown.
inline std::optional<double> mark_drawdown(std::size_t cuts, double& peak, double equity) {
    if (!cuts) return {};
    peak = std::max(peak, equity);
    return peak - equity;
}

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

// The account behind the machine. It says what a call may cost, books every
// lot itself, and asks for a margin call when a look finds too little money. The
// caller supplies the currency rate, the room for calls and results that spend no lot.
class Account final : public Money {
public:
    Account(const Market& market, const Terms& terms, storage::Shared output = storage::make_pool())
        : market_(market), terms_(terms), settled_(std::move(output)) {}

    void set_slippage(double price) noexcept {
        forget_equity();
        market_.slippage = price;
    }

    // The account's currency for one unit of the symbol's, from here on.
    void rate(double value) {
        forget_equity();
        rate_ = value;
    }

    // Everything booked so far, with the open lots at this price.
    double equity(double price) const;
    struct Balance {
        double settled, outstanding, open;
    };
    Balance balance(double price) const;
    struct Value {
        double price;
        Balance balance;
        double equity;
    };
    using Values = std::array<Value, 4>;
    // All four marks must be affordable before the first can be kept.
    bool values(const Machine::Prints& marks, Values& result) const;
    void keep(const Value& value);
    void keep_margin(const Value& value);

    // Use the same equity as the margin look, including open fees.
    // A flat book or parallel slopes give no price.
    std::optional<double> liquidation_price() const;
    // The level per unit, rounded down for a long and up for a short; uncut without a tick.
    std::optional<double> liquidation_tick() const;

    Allowed asked(const Asked& call) override {
        return asked(call, std::numeric_limits<Steps>::max());
    }
    Allowed asked(const Asked& call, Steps available);
    // Quantity may be supplied later, but the cost of the position already
    // held on this side comes out of the funds at the call.
    double available_at_call(Side side, Steps held, double price, double funds) const;
    double price_ceiling(double funds, double fx, Side side, Steps net) const;
    Due booked(const Booked& lot, Steps waiting) override;
    // Observe each lot before its result and commission post.
    using ObserveEquity = std::function<void(double)>;
    Due booked(const Booked& lot, Steps waiting, const ObserveEquity& observe);
    using ObserveLot = std::function<void(Balance)>;
    Due booked(const Booked& lot, Steps waiting, const ObserveEquity& observe,
               const ObserveLot& after_lot);
    Due look(double price, Steps waiting) override;
    void observe_lot(Ticket owner, double price) override;
    // Read the balance and equity at the same mark used for margin.
    struct LookResult {
        Due due;
        Balance balance;
        double equity;
    };
    LookResult look_with_balance(double price, Steps waiting);

    struct Closed {
        Ticket lot;
        Steps steps; // signed as on the open lot
        double entry, exit;
        double entry_fee, exit_fee, profit;
        double run_up, drawdown;
        // Each slice takes the lot's percentages through its own fill.
        double run_up_percent, drawdown_percent;
        Side side = Side::Buy; // of the lot, which the steps alone can't tell

        Steps units() const { return along(side, steps); }
    };

    // Closed cuts: drain at each settle. Deliver to the caller's sink or
    // spool for closed() when the caller collects a whole round at once.
    using ObserveCut = std::function<void(const Closed&)>;
    Due booked(const Booked& lot, Steps waiting, const ObserveEquity& observe,
               const ObserveLot& after_lot, const ObserveCut& settle);
    // Book the supplied lot identities directly, without a separate FIFO trade list.
    Due book_cuts(const Booked& lot, Steps waiting, const ObserveEquity& observe,
                  const ObserveLot& after_lot, const ObserveCut& settle);
    std::vector<Closed> closed();

    struct Lot {
        Ticket number = 0;
        Steps steps = 0; // signed
        double price = 0;
        order_action::CommissionBasis fee; // opening charge and original lot count
        // Its best and worst result per unit at a price seen since then,
        // before any fee. Without such a price there is no worst one.
        double best = 0, worst = std::numeric_limits<double>::infinity();
        // The largest return and loss need not occur at the cash extremes.
        double run_up_percent = 0, drawdown_percent = 0;
        bool below = false; // as on the machine's lot
        // The lowest and the highest price of its looks at the present rate.
        // Neither exists before the first one.
        double lowest = std::numeric_limits<double>::infinity();
        double highest = -std::numeric_limits<double>::infinity();

        Side side() const { return lot_side(steps, below); }
        Steps units() const { return along(side(), steps); }

        double entry_fee(double units) const {
            return order_action::commission_share(fee, units);
        }

        // Both a close and a mark use the money observed along the path.
        // Losses carry a minus sign. Units below zero gain where a unit loses.
        double run_up(double units, double per_unit) const {
            return order_action::runup_after_fee(units < 0 ? worst : best, per_unit, units);
        }
        double drawdown(double units, double per_unit) const {
            return -order_action::drawdown_after_fee(units < 0 ? -best : -worst, per_unit, units);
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
    Steps held() const { return basis_.position; }
    double signed_units() const { return basis_.signed_units; }
    double average_price() const { return basis_.average; }
    double required(double price) const {
        return terms_.required(held(), market_.step, price, rate_);
    }
    void restore(State state) {
        state_ = std::move(state);
        counted_rate_ = std::numeric_limits<double>::quiet_NaN();
        unread_ = 0;
        rebuild_basis();
    }

    // For a reader that keeps the lots' best and worst results: every lot in
    // front of this place still has the units and results of the last reading.
    std::size_t unread() const noexcept { return unread_; }
    void read_to(std::size_t place) noexcept { unread_ = place; }

    // A direct trade and a settled cut use the same two sums. Even at
    // the same price the next order must see the new balance.
    void book_result(double net) noexcept {
        forget_equity();
        if (net > 0) state_.gain += net;
        else state_.loss -= net;
    }

private:
    friend struct AccountTurn;
    template<class Spend>
    Due book_lots(const Booked&, Steps, const order_action::SizeStep& grid, const ObserveEquity&,
                  const ObserveLot&, const ObserveCut&, Spend spend);
    double closed_equity() const { return terms_.capital + (state_.gain - state_.loss); }
    bool counts_only() const;
    void count_percent(Lot& lot, double value) const;
    void count(Lot& lot, double price);
    void count(double price);

    Market market_;
    Terms terms_;
    double rate_ = 1;
    State state_;
    // The rate at which the lots saw their lowest and highest price. A look at
    // another rate, or the first one behind a restore, starts both anew.
    double counted_rate_ = std::numeric_limits<double>::quiet_NaN();
    std::size_t unread_ = 0; // derived from the lots, outside saved State
    // A price belongs to one revision of the book. Discard it on a write,
    // including a fee or profit posted after a lot observer has run.
    struct Mark {
        double price = std::numeric_limits<double>::quiet_NaN();
        double equity = 0;
    };
    mutable Mark quote_;
    void forget_equity() noexcept { quote_ = {}; }

    // Derived from the lots and the book grid, outside saved State.
    // The current mark price and exchange rate apply only at a look.
    struct BookBasis {
        Steps position = 0;
        EntryValue entries;
        double fees = 0;
        double signed_units = 0, average = 0;

        void add(const Lot& lot, double size);
        void finish(const order_action::SizeStep& step);
    } basis_;
    void rebuild_basis();
    storage::Rows<Closed> settled_;
    // Between the two postings of one fill: what this list has left to open.
    std::optional<Steps> left_;
};

} // namespace pineforge::order_machine
