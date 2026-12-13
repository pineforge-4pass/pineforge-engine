#pragma once

#include <pineforge/quantity_intent.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::order_machine {

using Steps = std::int64_t;   // whole quantity steps
using Ticket = std::uint64_t; // a queue place or the number of a lot or an exit
enum class Side { Buy, Sell };

struct Price {
    enum Kind { Market, Stop, Limit, StopLimit, Trail } kind = Market;
    double level = 0;
    double limit = 0; // StopLimit: level arms the order, limit prices it

    bool reached_above(Side side) const {
        return (side == Side::Buy) == (kind == Stop || kind == StopLimit);
    }
    bool reached(Side side, double price) const;
};

inline Price on_tick(Price price, Side side, double tick) {
    if (price.kind == Price::Market || !(tick > 0) || !std::isfinite(tick)) return price;
    constexpr double near_tick = 1e-9; // Derived, not measured.
    const auto round_level = [tick](double level, bool above) {
        const double ticks = level / tick;
        return (above ? std::ceil(ticks - near_tick) : std::floor(ticks + near_tick)) * tick;
    };
    const bool above = price.reached_above(side);
    price.level = price.kind == Price::Trail ? std::floor(price.level / tick + 0.5) * tick
                                             : round_level(price.level, above);
    if (price.kind == Price::StopLimit) price.limit = round_level(price.limit, !above);
    return price;
}

// A group is the name and the kind. Its members are orders with a price
// and the priced legs of exits.
struct Group {
    enum Kind { None, Cancel, Reduce } kind = None;
    std::string name;

    bool operator==(const Group& other) const {
        return kind == other.kind && name == other.name;
    }
};

// ThisPoint lets an order trade at the point of its call.
enum class From { NextPoint, ThisPoint };

// Key owns the working place. lot_id names any lot opened by the fill.
// ref is the caller's handle for the call, carried through to the fill.
struct Call {
    std::string key, lot_id;
    // Recorded: an entry of 3 then a plain order of 4 under the same key
    // make an opposite entry of 2 trade 9, not 6 as a correction would.
    // We compare these numbers for equality without interpreting them.
    std::uint8_t function = 0;
    std::size_t ref = 0;
    From from = From::NextPoint;
    Group group = {};
    std::size_t text = 0; // caller's number for the order's text; exits use Leg::text
    std::optional<double> highest = {}; // maximum fill price on either side
};

// Whose lots an order takes first. An empty id means all.
struct Scope {
    std::string id;
    bool includes(const std::string& lot_id) const { return id.empty() || id == lot_id; }
};

struct Leg {
    Price::Kind kind = Price::Stop; // Market: a close on every lot of its scope
    double level = 0; // Trail: activation on the winning side
    bool from_opening = false; // level is a distance from the lot's opening price
    double offset = 0; // Trail: distance behind the best price
    std::size_t text = 0; // like Call::text, for this leg alone
};

struct Cover {
    Call call;
    Scope scope;
    QuantityIntent wish;
    std::vector<Leg> legs; // keep distances for lots that have yet to open
    // Waiting survives a flat position so a pending opening gets its exit.
    // Covering ends there or the next holding would inherit an old exit.
    bool waiting = false;
};

struct TrailState {
    double activation = 0; // as called, before pricing the leg on this lot
    bool from_opening = false;
    std::optional<double> best; // empty until the start is reached
};

// A leg at work on one lot.
struct Working {
    Ticket place = 0; // in the queue
    Steps made = 0;   // before the group acted
    Steps steps = 0;  // still working
};

struct Exit {
    // Recorded: a lot that opens under a call for its id and one for all
    // lots gets two exits of one id, and both trade. So the id can't name one.
    Ticket number = 0;
    Ticket order = 0; // the order it has now, another one after a sleep
    Call call;
    Steps plan = 0; // younger exits get what the older plans leave
    std::vector<Leg> legs; // prices on this lot's ticks
    std::vector<Working> work; // one order per leg, in the same order
    TrailState trail;
    // Asleep preserves the plan without spending a projected close twice.
    // Working keeps its claim even when the book later shows fewer units.
    bool asleep = false;
};

struct Lot {
    Ticket number = 0;
    std::string id;
    std::size_t ref = 0;
    Steps steps = 0; // signed balance
    Steps size = 0;  // original magnitude, the basis for a share
    double opened_at = 0; // the price a distance counts from
    std::vector<std::string> done; // exits finished with this lot, even after a cancel
    std::vector<Exit> exits;
};

struct BookLot {
    std::string id;
    Steps steps = 0;
    Ticket lot = 0; // zero for a projected opening
};

struct Order {
    Call call;
    Side side = Side::Buy;
    Steps steps = 0; // units still working
    Price price;
    // Recorded: a close takes its own id's lots first. Taking the oldest
    // first would miss 57 programs, even though the displayed trade list
    // shows the oldest lot closed first.
    std::optional<Scope> close;
    Ticket place = 0;
    bool current = false; // called in the running calculation
    // StopLimit: the stop has been reached. Recorded: the limit works on
    // after the price has left the stop again, on later bars too, so the
    // price alone can't tell it.
    bool armed = false;
    bool margin = false;  // a waiting call takes its side at its turn

    Price working_price() const {
        return armed ? Price{Price::Limit, price.limit} : price;
    }
};

// Restore with the same market and rank. A waiting margin call belongs
// to orders; the caller saves and restores the money side separately.
struct State {
    std::vector<Lot> lots;
    std::vector<Order> orders;
    std::vector<BookLot> book;
    std::vector<Cover> cover;
    std::vector<std::string> seen; // first lot of each id, including ids no longer held
    Ticket tail = 0; // last ticket given
    double here = 0; // last point, before slippage
};

struct Taken {
    Ticket lot;
    Steps steps;
};

struct Fill {
    Call call;
    Side side = Side::Buy;
    Steps steps = 0;
    double price = 0; // market orders and stops with slippage, a limit without
    std::vector<Taken> taken;
    Steps opened = 0;
    Ticket lot = 0; // zero if nothing opened
    Ticket owner = 0; // the exit's own lot, even if it was spent before this fill
    std::size_t leg = 0; // which leg of the exit filled
    bool margin = false;
    bool refused = false; // the price was above highest: nothing traded
};

struct Market {
    double step = 0; // quantity step
    double tick = 0; // price tick
    double slippage = 0; // price against the order, for market orders and stops
    double through = 0;  // distance a move must go past a limit
};

using Rank = std::function<std::size_t(const std::string& id,
                                       const std::vector<std::string>& seen)>;

// booked comes once for what a fill closes: steps is the total with
// the sign of the lots, lot is the first taken. It comes once for what
// the fill opens, with taken empty.
struct Booked {
    Ticket lot;
    Steps steps;
    double price;
    bool opened;
    std::size_t ref; // the call that filled
    Steps whole = 0; // units of the whole fill, over all its lots
    std::vector<Taken> taken; // lots cut, in the machine's order
};

struct Asked {
    bool entry = false;
    Side side = Side::Buy;
    Steps own = 0;
    Steps units = 0; // includes what an entry would close in the book
    Price price;     // on the tick
    Steps held = 0;  // signed sum of the open lots
    double here = 0; // the price the script stands at
};

struct Allowed {
    Steps units = 0;
    bool refused = false;
    double highest = std::numeric_limits<double>::infinity();
};

struct Due {
    Steps steps = 0; // zero clears the waiting call
    double highest = 0;
    bool sent = false; // a new call, even if its size is the same
};

// The caller owns the account. Each look gets the steps still waiting
// and returns what should wait in their place.
class Money {
public:
    virtual ~Money() = default;
    virtual Allowed asked(const Asked& call) = 0;
    virtual Due booked(const Booked& lot, Steps waiting) = 0;
    virtual Due look(double price, Steps waiting) = 0;
};

// Lots: one balance cannot tell how much of a particular id is left.
// Working orders: a price may be reached several calculations later.
// Book: a second close must see what the first one already spent.
// Cover: a call before an opening can close the new lot at the same price.
// Exits on each lot: one call can still work on one lot and sleep on another.
class Machine {
public:
    Machine(Market market, Rank rank, Money* money = nullptr)
        : market_(market), rank_(std::move(rank)), money_(money) {}

    void start();
    void entry(Call call, Side side, double units, std::size_t cap, Price price = {});
    void order(Call call, Side side, double units, Price price = {});
    void close(Call call, Scope scope, QuantityIntent wish);
    void exit(Call call, Scope scope, QuantityIntent wish, std::vector<Leg> legs);
    void refuse(const std::string& key);
    void cancel(const std::string& id);
    void cancel_all();
    std::optional<double> next(double from, double to) const; // exclude from, include to
    std::vector<Fill> jump(double price);  // first price after a gap
    std::vector<Fill> point(double price, bool on_the_way = false);
    std::vector<Fill> this_point();

    // A point look can put exits to sleep. Take a waiting call either
    // by itself here or with the market orders at the next jump.
    void look(double price);
    std::vector<Fill> margin_call(double price);

    const State& state() const { return state_; }
    void restore(State state) { state_ = std::move(state); }
    const std::vector<Lot>& lots() const { return state_.lots; }
    const std::vector<Order>& orders() const { return state_.orders; }
    const std::vector<BookLot>& book() const { return state_.book; }
    const std::vector<Cover>& cover() const { return state_.cover; }
    Steps held() const;
    Steps projected() const;

private:
    struct Turn {
        Order order;
        Ticket owner, exit;
        Ticket asked = 0; // the exit's order when it was collected
        std::size_t leg = 0;
    };

    struct Round {
        std::vector<Turn> turn, later;
        double price;
    };

    struct GroupEffect {
        bool removed = false;
        std::vector<Ticket> zeroed;
    };

    Market market_;
    Rank rank_;
    Money* money_;
    State state_;

    Steps cut(double units) const;
    Steps amount(const QuantityIntent& wish, Steps basis) const;
    void reset_book();
    std::vector<Order>::iterator waiting();
    void update(std::vector<Order>::iterator old, Due due);
    void booked(const Booked& lot);
    std::optional<Order> take_call();
    void play(const Order& order, Steps change, Ticket owner = 0);
    std::vector<Order>::iterator previous(const std::string& key);
    std::vector<Order>::iterator replace(Order& next);
    bool ask(Order& next, bool entry, Steps own, std::vector<Order>::iterator old);
    void place(Order order, std::vector<Order>::iterator old);
    GroupEffect act(const Group& group, const Turn* filled = nullptr, Round* round = nullptr);
    std::vector<Lot*> ranked(const Scope& scope);
    Exit make_exit(const Lot& lot, const Cover& call);
    void set_work(Lot& lot, Exit& exit, Steps wanted, const Cover* called);
    void review(Lot& lot, const Cover* called = nullptr, const std::vector<Ticket>& zeroed = {});
    void open(const Fill& fill);
    Fill fill(const Turn& due, std::optional<double> through, Round& round);
    std::vector<Fill> trade(From from, std::optional<double> through, bool on_the_way,
                            std::optional<Order> call = {});
    std::vector<Fill> rounds(Round round, From from, std::optional<double> through,
                             Ticket after);
};

} // namespace pineforge::order_machine
