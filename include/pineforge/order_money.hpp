#pragma once

#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <functional>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace pineforge::order_machine {

// Accumulate booked prices in lot order. The caller supplies
// the quantity from its book, including when it counts in whole steps.
struct EntryValue {
    double weighted = 0.0;
    std::size_t lots = 0;
    double last = 0.0; // the price of the last one

    void add(double price, double units) {
        weighted += units * price;
        if (units == 0.0) return; // a lot that this fill has emptied
        ++lots;
        last = price;
    }

    // A single lot's average is its own price. A product and its quotient can end in
    // another last digit, and with ten digits the average is that quotient for every book.
    double average(double units,
                   order_action::Arithmetic how = order_action::Arithmetic::TenDigits) const {
        if (!(units > 0.0 || units < 0.0)) return 0.0;
        return how == order_action::Arithmetic::Plain && lots == 1 ? last : weighted / units;
    }
};

// Slopes as shares of position value, before the exposure. A share within 1e-12 of 1 counts as 1.
inline std::optional<double> solve_margin_level(double equity_at_zero, double exposure,
                                                double slope) {
    if (!exposure || !std::isfinite(slope) || std::abs(slope) < 1e-12) return std::nullopt;
    const double level = equity_at_zero / (exposure * slope);
    if (!std::isfinite(level)) return std::nullopt;
    return level;
}

// The units of so many steps, as an account's money takes them. With ten digits the count times
// the step is put on whole 0.00000001 units, and each result on the way is a double. From 2^51 of
// them on nothing is rounded: a quotient with a fraction stays as it is. In a very large position
// the last bits can differ from those of the size that the book reports.
inline double money_units(Steps count, const order_action::SizeStep& step, order_action::Arithmetic how) {
    if (how == order_action::Arithmetic::Plain) return book_units(count, step);
    constexpr double unit = order_action::quantity_unit;
    // A step of whole units says their number at once. Below 2^49 of them the quotient lies
    // less than a half beside it.
    const double whole = static_cast<double>(count) * step.smallest();
    if (std::abs(whole) < 0x1p49) return whole * unit;
    const double counts = static_cast<double>(count) * step / unit;
    return (std::abs(counts) < 0x1p51 ? order_action::money_detail::nearest_whole(counts) : counts) * unit;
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
    double call_multiple = 4.0; // How many times the shortfall a margin call sells.
    // It multiplies whole steps, covers the rest and sells at least one whole unit, or
    // everything if less than one step is missing and a step is larger than a unit. The
    // shortfall counts from the need as rounded money, and what is held by the units that
    // the money takes.
    // Without this word the multiple is cut to whole steps, and that can be none. The need
    // itself counts, and what is held by its own steps. The last bits of need and equity are no
    // shortage, and a call that ends that close below its next step sells that step too.
    // Either way a call sells at most what its look finds held.
    bool call_whole_unit = true;
    // The account looks for a call after each lot of a fill, before that lot's own result and
    // fee count. Otherwise it looks only when it is asked, behind the whole fill.
    bool looks_after_each_lot = true;
    // A call waits for its turn among the orders, with a highest price where the equity just
    // covers what it leaves. Otherwise it trades at the price of the look that finds it.
    bool call_waits = true;
    // A call also comes where no price ends the money.
    bool call_without_level = true;
    // A call also sells for what it costs itself: its fee, and what its own price loses
    // against that of the look. The cost makes a call larger, but it makes none. A better
    // price makes it smaller, but it leaves no whole step at the price of the look.
    bool call_covers_cost = false;

    // A margin as declared: a percent and 100, or a share and 1. The size of a
    // call divides by this number and not by the share rounded from it.
    // Without a declaration the share is the number.
    struct Declared { double number, unit; };
    std::optional<Declared> declared_long = {}, declared_short = {};

    // Where one side alone has a margin, an order may leave units open on the other one.
    // Without this word it is refused while the equity is above zero.
    bool free_side_opens = true;

    // Whether money is rounded: the need of a position, what a margin call restores, a fee
    // and its shares.
    order_action::Arithmetic arithmetic = order_action::Arithmetic::TenDigits;

    double money(double value) const { return order_action::rounded_by(value, arithmetic); }

    // Without rounding the equity adds to the balance what each open lot has won or lost,
    // less its fee, from the oldest on. In ten digits it adds the whole position at its
    // average price, and the losses hold what the open lots have paid at their entries.
    bool lot_by_lot() const { return arithmetic == order_action::Arithmetic::Plain; }

    // Is this side shut to every order that would leave units open on it?
    bool shut(Steps position, double equity) const {
        const double own = position > 0 ? long_margin : short_margin;
        const double other = position > 0 ? short_margin : long_margin;
        return !free_side_opens && own == 0 && other > 0 && equity > 0;
    }

    // A lot's largest gain and loss are worked out for so many units and taken as often as it
    // holds them (order_action::runup_after_fee). In ten digits its best and its worst return
    // are those of so many units, too.
    double extreme_units = 1;
    double extreme_count = order_action::scaled_quantity_count(1); // of these units, for their fee

    Terms& count_extremes_for(double units) {
        extreme_units = units;
        extreme_count = order_action::scaled_quantity_count(units);
        return *this;
    }

    // A size holds the smallest quantity of its symbol a whole number of times. The quotient of
    // the two sizes can miss that number by a last bit, the quotient of their counts can't.
    double extreme_times(double size) const {
        if (extreme_units == 1 || !extreme_count) return size / extreme_units;
        return order_action::scaled_quantity_count(size) / extreme_count;
    }

    // Both shares follow from the declared numbers.
    Terms& declare_margins(double longs, double shorts, double unit) {
        declared_long = Declared{longs, unit};
        declared_short = Declared{shorts, unit};
        long_margin = longs / unit;
        short_margin = shorts / unit;
        return *this;
    }

    // The share of its value that an opening has to cover itself.
    double initial(Side side) const { return side == Side::Buy ? long_margin : short_margin; }

    double maintenance(Steps position) const {
        return position > 0 ? maintenance_long.value_or(long_margin)
                            : maintenance_short.value_or(short_margin);
    }

    Declared declared(Steps position) const {
        return (position > 0 ? declared_long : declared_short).value_or(Declared{maintenance(position), 1});
    }

    double units(Steps count, const order_action::SizeStep& step) const {
        return money_units(count, step, arithmetic);
    }

    // The most that a look can call of so many held steps: with rounded money the whole steps in the
    // decimal digits of the units that the money takes. In a very large position that can leave the
    // last step behind, for the next look that finds money missing. Steps that are too fine for one
    // 0.00000001 unit go as they are.
    Steps most_called(Steps held, const order_action::SizeStep& step) const {
        if (!call_whole_unit || arithmetic == order_action::Arithmetic::Plain) return held;
        const Steps whole = order_action::whole_steps(units(held, step), step).value_or(0);
        return whole ? std::min(held, whole) : held;
    }

    // Apply the point value to the position at the tick price.
    double required(Steps position, const order_action::SizeStep& step, double price, double fx) const {
        return units(std::abs(position), step) * price * point_value * fx * maintenance(position);
    }
};

// A loss is measured between completed days, before the next opening gap. The
// first day to end is measured from the start, if the run gives it one.
class LossStreak {
public:
    LossStreak() = default;
    explicit LossStreak(double start) : previous_close_(start) {}

    bool allows(double limit) const { return count_ < limit; }

    void end_day(double equity) {
        count_ = previous_close_ && equity < *previous_close_ ? count_ + 1 : 0;
        previous_close_ = equity;
    }

    double previous_close() const { return previous_close_.value_or(0); }
    std::size_t count() const { return count_; }

private:
    std::optional<double> previous_close_;
    std::size_t count_ = 0;
};

// Between these two prices nothing happens, in whatever order they come. In
// doubt it is narrower than it could be.
struct PriceBand {
    double below = -std::numeric_limits<double>::infinity();
    double above = std::numeric_limits<double>::infinity();

    bool holds(double price) const { return below < price && price < above; }
    void cut(const PriceBand& other) {
        below = std::max(below, other.below);
        above = std::min(above, other.above);
    }
};

class Account;

// The limits that a run sets beside its account: what may be open, and what may
// be lost before nothing more opens. One set keeps what was declared and what
// has been counted for it since the run began.
class Limits {
public:
    // One look asks for them in this order. The first that is reached names the stop.
    enum class Kind { Drawdown, DayLoss, LossDays, DayFills };

    // When a loss is asked. The equity that it is measured from is taken at the same moments.
    enum class Moment {
        Point, // at each look() of the run
        Close, // behind each order that has closed units
        Price, // at every price at which the account looks, and between two lots of an order
    };

    // What may be lost: a sum of money, a percent of the equity it is measured from,
    // or both, and then the one that is reached first counts.
    struct Loss {
        std::optional<double> sum = {}, percent = {};
        // The sum counts only when it is measured from an equity above this one.
        double sum_above = -std::numeric_limits<double>::infinity();

        // The sum it comes to, once so little is left of the equity it is measured from.
        // A percent is reached unless less than its share is gone: at once from an equity
        // at or below zero, and also when what is left is no number.
        std::optional<double> reached(double from, double left) const;
        // How much more can go before that. Good enough to look for a price, not to decide.
        double room(double from, double left) const;

    private:
        // Percent / 100 comes first. Its rounding decides a loss of exactly the share.
        double share(double from) const { return from * (*percent / 100); }
    };

    struct Terms {
        std::optional<Loss> drawdown = {}; // from the highest equity seen
        std::optional<Loss> day_loss = {}; // from the first equity of the day
        std::optional<double> loss_days = {}; // days in a row that ended with less
        std::optional<std::uint64_t> day_fills = {};
        bool close = false; // what is reached also closes what is held, at once
        bool buys = true, sells = true; // the sides that may open
        std::optional<double> units = {}; // the most held at once
        std::optional<std::size_t> lots = {};
        // How many units a limit that is reached leaves to a call, the account's margin call too.
        // Without a number every call goes on, and its fill is asked for what it opens. With one the
        // orders that wait still trade. So the other limits are asked on, and a count of lost days
        // that binds the calls stands still.
        std::optional<Steps> left_to_calls = {};
        // When the two losses are asked. The other two are counts, and each look() asks them, but for
        // the day's fills where a stop binds the calls: the fill itself notes those.
        Moment drawdown_at = Moment::Point, day_loss_at = Moment::Point;
        // A day ends with what the account is worth at its last price. Otherwise it ends with what its
        // closed trades have left.
        bool days_end_with_open_lots = false;
    };

    struct State {
        std::optional<std::int64_t> day;
        std::uint64_t fills = 0; // on this day
        LossStreak losses;
        std::optional<double> peak, day_open;
        // The day on which each limit stopped the run, by its kind.
        std::array<std::optional<std::int64_t>, 4> stops = {};

        const std::optional<std::int64_t>& stop(Kind kind) const {
            return stops[static_cast<std::size_t>(kind)];
        }
    };

    explicit Limits(const Terms& terms) : terms_(terms) {}
    const Terms& terms() const { return terms_; }
    // Other limits from here on. What has been counted stays.
    void declare(const Terms& terms) { terms_ = terms; }

    // The limit that keeps every opening out now.
    std::optional<Kind> stopped() const {
        for (const auto kind : {Kind::Drawdown, Kind::LossDays, Kind::DayLoss, Kind::DayFills})
            if (stopped(kind)) return kind;
        return {};
    }
    // A limit of a day holds while that day lasts, the others for the rest of the run.
    bool stopped(Kind kind) const {
        const auto& since = state_.stop(kind);
        return since && (!of_day(kind) || since == state_.day);
    }
    // Whether the limit that holds now does so for the rest of the run.
    bool stopped_for_good() const {
        const auto kind = stopped();
        return kind && !of_day(*kind);
    }
    // The units that a call may still have. A count that stands at its limit binds the calls of the
    // run at once, the account's margin call only when a look has found that limit reached.
    Steps left_to_call(bool of_account) const {
        const bool bound = terms_.left_to_calls
            && (stopped() || (!of_account && (full(Kind::LossDays) || full(Kind::DayFills))));
        return bound ? *terms_.left_to_calls : std::numeric_limits<Steps>::max();
    }
    // Do the calls bound by a limit leave an exit no units? A fill that brings this one is in the count
    // of the day already, and that count doesn't bind what the fill itself has opened.
    bool binds_exit(bool of_fill) const {
        if (terms_.left_to_calls != Steps{0}) return false;
        const bool last = of_fill && state_.fills == terms_.day_fills;
        return stopped() || full(Kind::LossDays) || (full(Kind::DayFills) && !last);
    }
    // No limit can be in the way of an opening now, whatever its side and its size.
    bool open() const {
        return terms_.buys && terms_.sells && !terms_.units && !terms_.lots
            && std::apply([](const auto&... since) { return !(since || ...); }, state_.stops);
    }

    // The first limit in the way of an opening, beside what stays held on its side.
    // A stop that leaves its calls a number of units binds them and not their fills.
    Deal::Refusal refuses(Side side, Steps opening, Steps held, std::size_t lots,
                          const order_action::SizeStep& unit) const;
    // The same for a change of this book.
    Deal::Refusal refuses(const Machine& book, Steps change) const;

    // The moments of a run. Each limit is asked where its terms say. What is reached stops the
    // day or the run there, and the next look tells it.
    //
    // A day begins without fills and without a stop of its own. The day before it was
    // lost if it ended with less than the one before, see day_end(). No other day begins
    // before `until`.
    void start_day(std::int64_t day, double left, std::int64_t until = unknown);
    // What a day ends with if this is its last price.
    double day_end(const Account& account, double last) const;
    // An order has closed units, and this is the equity behind it.
    void closed(double equity);
    // An order has traded with all its lots.
    void filled(double equity);
    // Between two lots of an order, at its price.
    void between_lots(double equity);
    // The account looks at a price. `moved`: it had another one before, and it holds something.
    void at_price(double equity, bool moved);
    // Has the account to come here with each price? Without limits a run counts no day.
    bool asks_prices() const { return terms_.day_loss_at == Moment::Price && state_.day; }

    struct Reached {
        Kind kind;
        double limit, observed;
        std::int64_t day; // 0 before the first one
    };
    // What has been reached and not told yet, in its order.
    const std::vector<Reached>& due() const { return due_; }
    // Tells the first of them.
    std::optional<Reached> next();
    // The same, and behind the last of them the first limit that this equity reaches. A look that
    // tells nothing only asks for that one, and what is due waits for the next.
    std::optional<Reached> look(double equity, bool tells = true);
    // A look at any equity between these two has nothing to count and nothing to stop.
    bool idle(double least, double most) const;
    bool closes() const { return terms_.close; }

    // Between these prices no look finds anything, and each leaves behind at most a new
    // highest equity. The band goes out from `here`. It is empty while a look there would
    // have something to count or to stop. It ends with a change of the lots, the rate, the
    // day or these limits, and with a look outside it.
    PriceBand band(const Account& account, double here) const;
    // The highest equity of the looks that were spared inside.
    void passed(double equity) {
        if (at_points(Kind::Drawdown) && std::isfinite(equity)) raise_peak(equity);
    }
    // Can one of them bring a new one that finds at most this?
    bool raises(double most) const {
        return at_points(Kind::Drawdown) && !(state_.peak && most <= *state_.peak);
    }
    // Is this one asked at each look()?
    bool at_points(Kind kind) const {
        return kind == Kind::Drawdown ? terms_.drawdown_at == Moment::Point
            : kind == Kind::DayLoss ? terms_.day_loss_at == Moment::Point
            : kind == Kind::LossDays || !terms_.left_to_calls;
    }
    // The first moment that can have another day.
    std::int64_t until() const { return until_; }

    const State& state() const { return state_; }
    void restore(const State& state) {
        state_ = state;
        until_ = unknown;
    }

protected:
    void begin_day(std::int64_t day);
    // Whether the lost days or the day's fills have come to their limit.
    bool full(Kind count) const {
        return count == Kind::DayFills ? terms_.day_fills && state_.fills >= *terms_.day_fills
            : terms_.loss_days && !state_.losses.allows(*terms_.loss_days);
    }
    // Whether one limit is reached at this equity. The two that count don't read it.
    std::optional<Reached> reached(Kind kind, double equity) const;
    // The same, and what is reached stops the day or the run. Each limit does that once.
    std::optional<Reached> asks(Kind kind, double equity);

private:
    // Without an answer of the calendar every opening asks for its day.
    static constexpr std::int64_t unknown = std::numeric_limits<std::int64_t>::min();

    static bool of_day(Kind kind) { return kind == Kind::DayLoss || kind == Kind::DayFills; }
    // Behind a stop for the rest of the run a look has nothing left to reach, and
    // behind the stop of a day no other limit of that day. Where a stop only binds the
    // calls (Terms::left_to_calls), each limit is asked until it is reached itself.
    bool looks_for(Kind kind, const std::optional<Kind>& stop) const {
        if (of_day(kind) && !state_.day) return false;
        if (terms_.left_to_calls) return !stopped(kind);
        return !stop || (!of_day(kind) && of_day(*stop));
    }
    void open_day(double equity);
    void raise_peak(double equity);
    void mark(double equity);
    // Asks one limit between two looks.
    void note(Kind kind, double equity);
    // The band of the losses that are asked as the price moves. The others are null.
    PriceBand between(const Account& account, double here, const Loss* drawdown, const Loss* day_loss) const;

    Terms terms_;
    State state_;
    std::int64_t until_ = unknown;
    std::vector<Reached> due_;
};

// What an order may spend: a sum of money, or a share of the equity.
struct Budget {
    double amount;
    bool of_equity; // the amount is that share
    double fee_percent; // of what is bought, and paid out of the same money
    // Of the units; zero leaves them uncut. Its arithmetic is that of the share, too.
    order_action::SizeStep step;

    // The units it buys at this price of one unit. None when it does not reach one step.
    // `asked` receives them as they were before the cut to whole steps.
    std::optional<double> units(double unit_price, double equity, double* asked = nullptr) const;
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
        if (value == rate_) quote_ = {};
        else forget_equity();
        rate_ = value;
    }

    // With a tick the account sees every print on it, without one as it is.
    bool marks_on_tick() const noexcept { return market_.tick > 0; }
    double sees(double price) const noexcept;
    const Terms& terms() const noexcept { return terms_; }
    bool lot_by_lot() const noexcept { return terms_.lot_by_lot(); }
    order_action::Arithmetic arithmetic() const noexcept { return terms_.arithmetic; }
    // Everything booked so far, with the open lots at this price.
    double equity(double price) const;
    // The same at a rate that need not be the one in force.
    double equity_at(double price, double fx) const;
    // An equity with one more lot in it: what the lot has won or lost at this mark, less its
    // fee. Added lot by lot, every equity of an account takes its lots in here.
    static double with_lot(double equity, double entry, double mark, double units, double fee,
                           double point_value, double fx) {
        return equity + (position_profit(entry, mark, units, point_value, fx) - fee);
    }
    // The equity lies between these two. Only the first question behind a cut reads the
    // lots. Where the whole position is added at once, both are the equity.
    struct Range {
        double least, most;
    };
    Range equity_range(double price) const;
    struct Balance {
        double settled, outstanding, open;
    };
    Balance balance(double price) const;
    struct Value {
        double price;
        Balance balance;
        double equity; // the least it can be, see equity_range()
    };
    using Values = std::array<Value, 4>;
    // All four marks must be affordable before the first can be kept.
    bool values(const Machine::Prints& marks, Values& result) const;
    // Is there enough money at every price between these two as well?
    bool spares(const Value& low, const Value& high) const;
    void keep(const Value& value);
    void keep_margin(const Value& value);

    // Use the same equity as the margin look, including open fees.
    // A flat book or parallel slopes give no price.
    std::optional<double> liquidation_price() const;
    // The level per unit, rounded down for a long and up for a short; uncut without a tick.
    std::optional<double> liquidation_tick() const;
    // The prices, as a look is given them, at which it finds a finite equity and no
    // shortage. None if it finds one here. At both ends two whole units of money are
    // still to spare. It holds for the book, the rate and the margins as they stand: a
    // posting or a new rate asks anew.
    PriceBand call_band(double here) const;

    const Account* payer() const override { return this; }
    Allowed asked(const Asked& call) const;
    // Quantity may be supplied later, but the cost of the position already
    // held on this side comes out of the funds at the call.
    double available_at_call(Side side, Steps held, double price, double funds) const;
    double price_ceiling(double funds, double fx, Side side, Steps net) const;
    // The units that a budget buys at this price, with the equity there.
    std::optional<double> units_for(const Budget& budget, double price, double* asked = nullptr) const {
        return budget.units(price * terms_.point_value * rate_, equity(price), asked);
    }
    // Is there money for an order of these units? Only an opening is asked: the whole
    // position it leaves, at its price and the rate, has to fit the equity there, less
    // the fee of the order. The need is rounded as at a look for margin. A side without
    // a margin needs nothing, nor does an opening at a price of zero or below.
    bool affords(Side side, double price, Steps units) const;
    // The same question for units that this money bought. Their count can cost a last bit
    // more than the money: 3.3 buys 3 at 1.1, and 3 times 1.1 is 3.3000000000000003. The
    // division itself says whether it reaches. A rounded need has no such bit.
    bool buys(Side side, double price, Steps units) const;
    // The same with the money given and the whole position that it has to carry.
    bool buys(double money, Side side, double price, Steps position) const;
    // Would an order of these units leave some open on a side that is shut (Terms::shut)?
    bool shut(Side side, double price, Steps units) const;
    // These units were refused at this price. If it was for the money, what did they need, and
    // what was free for them? `highest`: up to which price the money of their call reaches.
    std::optional<Unpaid> unpaid(Deal::Refusal why, Side side, double price, Steps units,
                                 const std::optional<double>& highest = {}) const;
    // The fee of a fill of these units at this rate. Every trade it closes and the lot it
    // opens bear their share of it. The answer stands until the next question.
    const order_action::CommissionBasis& fee_for(double price, Steps units, double fx) const {
        const auto& last = fee_answer_;
        if (price != last.price || units != last.units || fx != last.rate) work_out_fee(price, units, fx);
        return last.fee;
    }
    Due booked(const Booked& lot, Steps waiting) override;
    // Observe each lot before its result and commission post.
    using ObserveEquity = std::function<void(double)>;
    Due booked(const Booked& lot, Steps waiting, const ObserveEquity& observe);
    // The balance behind a lot, and whether that lot has opened without a fee.
    struct AfterLot : Balance {
        bool no_fee;
    };
    using ObserveLot = std::function<void(const AfterLot&)>;
    Due booked(const Booked& lot, Steps waiting, const ObserveEquity& observe,
               const ObserveLot& after_lot);
    Due look(double price, Steps waiting) override;
    void pass(double price) override;
    // A price that this lot alone has seen.
    void observe_lot(Ticket owner, double price);
    // The position sees a price. Every price that moves a lot's best and worst result here
    // does this by itself. A caller that keeps those two for its own trades does it there.
    void see(double price) noexcept;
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
        // The trade's own: its share of both fees, and what it has won after them.
        double entry_fee, exit_fee, profit;
        double run_up, drawdown;
        // Each slice takes the lot's percentages through its own fill.
        double run_up_percent, drawdown_percent;
        Side side = Side::Buy; // of the lot, which the steps alone can't tell
        // The account's: what its balance gets, which is the trade's own profit, and the
        // opening fees it still counts behind this cut.
        double booked = 0, open_fees = 0;

        Steps units() const { return along(side, steps); }
    };

    // What is left to say of a cut to a program that has the lot in a book of its own and
    // follows its best and worst result there. Each number is the one in Closed.
    struct Posted {
        double entry; // the price the lot opened at
        double entry_fee, exit_fee, profit;
        double booked, open_fees;
    };

    // Closed cuts: drain at each settle. Deliver to the caller's sink or
    // spool for closed() when the caller collects a whole round at once.
    using ObserveCut = std::function<void(const Closed&)>;
    // Where the oldest lot goes first, this list ends other lots than the machine. With `named` it ends
    // these instead of its oldest. They are the cuts of the whole order, so only the first posting of a
    // fill takes them. What they leave over opens a lot, as anywhere.
    Due booked(const Booked& lot, Steps waiting, const ObserveEquity& observe,
               const ObserveLot& after_lot, const ObserveCut& settle, const Cuts* named = nullptr);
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
        // before any fee. Without such a price there is neither. A best one of
        // zero is a run-up, too, where units below zero turn the fee of an order.
        double best = -std::numeric_limits<double>::infinity();
        double worst = std::numeric_limits<double>::infinity();
        // The largest return and loss need not occur at the cash extremes.
        double run_up_percent = 0, drawdown_percent = 0;
        bool below = false; // as on the machine's lot
        // The lowest and the highest price of its looks at the present rate.
        // Neither exists before the first one.
        double lowest = std::numeric_limits<double>::infinity();
        double highest = -std::numeric_limits<double>::infinity();
        // The size of its units and their share of the opening charge. The
        // account works both out when the units change. The charge stays zero
        // where the losses hold it.
        double size = 0, charge = 0;

        Side side() const { return lot_side(steps, below); }
        Steps units() const { return along(side(), steps); }

        double entry_fee(double units) const {
            return order_action::commission_share(fee, units);
        }

        // Both a close and a mark use the money observed along the path.
        // Losses carry a minus sign. Units below zero turn both signs (recorded).
        // `paid` is the opening fee of `each` units, Terms::extreme_units, and `times` says how
        // often the size holds them, Terms::extreme_times().
        double run_up(double times, double each, double paid) const {
            return order_action::runup_after_fee(best, paid, times, fee.how, each);
        }
        double drawdown(double times, double each, double paid) const {
            return -order_action::drawdown_after_fee(-worst, paid, times, fee.how, each);
        }
    };

    // The account keeps the opening price and charge with each lot.
    // Two sums: one sum of all results ends in other last bits. A plain account
    // wants that one sum, trade by trade, and keeps it in the first.
    struct State {
        ::pineforge::detail::RowList<Lot, ::pineforge::detail::Live<Lot>> lots;
        double gain = 0, loss = 0;
        double last = std::numeric_limits<double>::quiet_NaN();
        // The best price since the position was opened: the highest of a long, the
        // lowest of a short, its opening fill included. None while nothing is held.
        double best_price = std::numeric_limits<double>::quiet_NaN();
        // What the open lots have paid at their entries, where the losses hold it. An
        // opening adds its fee and each trade takes its share out. The shares are rounded,
        // so the lots need not add up to it, and a rest can stay when nothing is held.
        // A restore without it starts from the lots.
        std::optional<double> fees = {};
    };
    const State& state() const { return state_; }
    Steps held() const { return basis_.position; }
    double signed_units() const { return basis_.signed_units; }
    double average_price() const { return basis().average; }
    // What the open lots have paid at their entries: the sum of their charges, or the running
    // sum where the losses hold it (State::fees).
    double open_fees() const;
    // The average price with one more opening, signed as the position. The account says the
    // same behind that fill.
    double average_with(double price, Steps opening) const {
        auto entries = basis().entries;
        entries.add(price, terms_.units(opening, market_.step));
        return entries.average(terms_.units(held() + opening, market_.step), terms_.arithmetic);
    }
    double required(double price) const {
        return terms_.required(held(), market_.step, price, rate_);
    }
    // Can no price bring a shortage? So it is without a lot, and where neither side has a margin
    // to keep.
    bool counts_only() const;
    void restore(State state);

    // For a reader that keeps the lots' best and worst results: every lot in
    // front of this place still has the units and results of the last reading.
    std::size_t unread() const noexcept { return unread_; }
    void read_to(std::size_t place) noexcept { unread_ = place; }

    // A direct trade and a settled cut use the same sums. Even at
    // the same price the next order must see the new balance.
    void book_result(double net) noexcept {
        forget_equity();
        if (net > 0 || terms_.arithmetic == order_action::Arithmetic::Plain) state_.gain += net;
        else state_.loss -= net;
    }

private:
    friend struct AccountTurn;
    template<class Row, class Settle, class Spend>
    Due book_lots(const Booked&, Steps, const order_action::SizeStep& grid,
                  const ObserveEquity&, const ObserveLot&, Settle&, Spend spend);
    template<class Book>
    void look_after_lot(Book&, Due&, double price, double paid, const order_action::SizeStep& grid,
                        const ObserveEquity&);
    // What a price adds the open lots to.
    double closed_equity() const {
        return terms_.capital + (state_.gain - (state_.loss + state_.fees.value_or(0)));
    }
    void count_percent(Lot& lot, double price, double value) const;
    void count(Lot& lot, double price);
    void count(double price);
    // The price of a look that asks nothing of the lots.
    void take(double price) noexcept {
        quote_ = {};
        state_.last = price;
    }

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
    // The last answer of call_band(). A new price leaves it as it is, unlike the quote.
    mutable std::optional<PriceBand> called_;
    void forget_equity() noexcept {
        quote_ = {};
        called_.reset();
    }
    // The last answer of fee_for(), with its question. The terms are the account's own and never
    // change. Another step (AccountTurn::count_in) takes the answer away. A driver asks for a
    // fill before the account books it, the question of the money comes in between, and the next
    // order is often as large.
    struct FeeAnswer {
        double price = std::numeric_limits<double>::quiet_NaN(); // equals no price
        double rate = 0;
        Steps units = 0;
        order_action::CommissionBasis fee;
    };
    mutable FeeAnswer fee_answer_;
    void work_out_fee(double price, Steps units, double fx) const;
    double sum_at(double mark, double fx) const;
    // How far the equity can lie from the one that the average price gives.
    double doubt(double mark) const;

    // Derived from the lots and the book grid, outside saved State.
    // The current mark price and exchange rate apply only at a look.
    // The position and its units always stand. The last digit of the other
    // sums depends on the first lot, so a cut leaves them open, and whoever
    // reads them next adds the lots up again.
    struct BookBasis {
        Steps position = 0;
        double signed_units = 0;
        EntryValue entries;
        double fees = 0, average = 0;
        double paid = 0, charged = 0; // the entries and the fees again, each without its sign

        void add(const Lot& lot);
    };
    mutable BookBasis basis_;
    mutable bool added_up_ = true;
    const BookBasis& basis() const;
    void hold(Steps position);
    void measure(Lot& lot) const;
    storage::Rows<Closed> settled_;
    // Between the two postings of one fill: what this list has left to open.
    std::optional<Steps> left_;
    // Between them as well, without rounding: what the cuts have left of the fee for the opening.
    double fee_left_ = 0;
};

} // namespace pineforge::order_machine
