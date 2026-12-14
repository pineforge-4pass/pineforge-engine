#pragma once

#include <pineforge/quantity_intent.hpp>

#include <any>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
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

// Compare the distance past the last tick with the band in price steps.
// Subtracting the band before rounding can lose the last bit of a level
// just outside it. Without a separate price step, use the tick.
inline Price on_tick(Price price, Side side, double tick, double slack, double unit = 0) {
    if (price.kind == Price::Market || !(tick > 0) || !std::isfinite(tick)) return price;
    const double step = unit == 0 ? tick : unit;
    const double minmove = std::round(tick / step);
    const double band = slack / step;
    const auto round_level = [=](double level, bool above) {
        const double direction = above ? 1 : -1;
        const double y = direction * (level / step);
        const double k = std::floor(y / minmove);
        const double last = k * minmove;
        const double ticks = y - last <= band ? k : k + 1;
        return direction * ticks * tick;
    };
    const bool above = price.reached_above(side);
    price.level = round_level(price.level, above);
    if (price.kind == Price::StopLimit) price.limit = round_level(price.limit, !above);
    return price;
}

// A market call keeps its name for corrections but belongs to no group.
struct Group {
    enum Kind { None, Cancel, Reduce } kind = None;
    std::string name;

    bool operator==(const Group& other) const {
        return kind == other.kind && (kind == None || name == other.name);
    }
};

// ThisPoint lets an order trade at the point of its call.
enum class From { NextPoint, ThisPoint };

// Rule 3a: only the closing calculation has an immediate round.
// Resolve this at the call: a partial close can cover later openings.
inline From close_start(bool immediately, bool closing) {
    return immediately && closing ? From::ThisPoint : From::NextPoint;
}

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
    // A distance behind every finite print, on either side of the lot.
    static constexpr double passed = -std::numeric_limits<double>::infinity();

    Price::Kind kind = Price::Stop; // Market: a close on every lot of its scope
    double level = 0; // Trail: activation on the winning side
    bool from_opening = false; // level is a distance from the lot's opening price
    double offset = 0; // Trail: distance behind the best price; NaN leaves the stop unpriced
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
    Ticket number = 0; // shared by all lots; a queued close lends its place until it trades
};

struct TrailState {
    std::optional<double> price, distance; // both numbers as called
    double start = 0, offset = 0;
    std::optional<double> best;
    Ticket place = 0; // no place without a claim
    // This mark belongs to a place among like starts of the same call.
    enum class Halt { Pending, Visited };
    Halt halt = Halt::Pending;

    bool pending() const { return place && halt == Halt::Pending; }
};

// What a single price was made with, before the group took any units.
// The trail's terms count only through the stop they produce.
struct ExitRecord {
    double level;
    Steps units;
    std::size_t text, call_text;

    bool matches(double price, Steps granted, std::size_t comment,
                 const Call& call) const {
        return level == price && units == granted && text == comment && call_text == call.text;
    }
};

// A limit and a stop can have different reductions from the same group.
struct Working {
    Price::Kind kind;
    std::optional<double> level; // no stop price until the trail starts
    std::size_t leg;
    Ticket place = 0;
    Steps steps = 0;
    std::size_t ref = 0, text = 0; // the order that will fill
    std::optional<ExitRecord> record = {};
    double called_level = 0; // last resolved terms, even if the order was kept
    std::size_t called_text = 0;
    // A look can change the record without a new call at this place.
    std::optional<ExitRecord> last_call = {};
};

struct Exit {
    // Recorded: a lot that opens under a call for its id and one for all
    // lots gets two exits of one id, and both trade. So the id can't name one.
    Ticket number = 0;
    Call call;
    Steps plan = 0; // younger exits get what the older plans leave
    Steps made = 0; // before the group acted
    std::vector<Leg> legs; // prices and distances as called
    std::vector<Working> work; // limit then stop, or just a market order
    TrailState trail;
    // Asleep preserves the plan without spending a projected close twice.
    // Working keeps its claim even when the book later shows fewer units.
    bool asleep = false;
    Ticket team = 0; // only while a price stands with units
    Ticket cover = 0;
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
    Ticket place = 0; // zero until queued
    // StopLimit: the stop has been reached. Recorded: the limit works on
    // after the price has left the stop again, on later bars too, so the
    // price alone can't tell it.
    bool armed = false;
    bool margin = false;  // a waiting call keeps its terms; close takes the whole balance
    Ticket team = 0; // collected orders keep the group they joined
    Ticket owner = 0; // a queued exit keeps its lot until its turn
    // A host's receipt belongs to this placement. Copying State copies
    // its value; moving the order in the queue carries the receipt along.
    std::any placement{};

    template<class Receipt>
    const Receipt* receipt() const noexcept {
        return std::any_cast<Receipt>(&placement);
    }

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
    std::vector<std::string> seen; // first lot or first accepted exit naming it, whichever came first
    std::unordered_map<std::string, std::size_t> seen_at; // position of each id in seen
    Ticket tail = 0; // last ticket given
    double here = 0; // chart price, before conversion to ticks
    // A name can be free while a previous group still has working members.
    std::map<std::pair<Group::Kind, std::string>, Ticket> groups;
    Ticket margin_calls = 0; // calls made, including those that never trade
    // The same names can still be waiting for the lookup that splits their places.
    static constexpr std::size_t first_places = 16; // Rule 9 :93
    std::size_t name_places = first_places;
    Ticket tick = 0; // one visit, including all rounds at that point
};

struct Taken {
    Ticket lot;
    Steps steps;
};

struct Fill {
    Call call; // of an exit: with the text of the leg that filled
    Side side = Side::Buy;
    Steps steps = 0;
    double price = 0; // on the tick; market orders and stops with slippage, a limit without
    std::vector<Taken> taken;
    Steps opened = 0;
    Ticket lot = 0; // zero if nothing opened
    Ticket owner = 0; // the exit's own lot, even if it was spent before this fill
    std::size_t leg = 0; // which leg of the exit filled
    bool margin = false;
    bool refused = false; // the price was above highest: nothing traded
    Ticket place = 0; // the order or exit leg that filled
    Steps left = 0; // steps still working at this place
    Price price_order = {}; // working price before execution
    Ticket general_cover = 0; // V9: shared by children of the same all-lot instruction
    Ticket team = 0; // group at collection, even if its name has since been reused
};

struct Outcome {
    enum class What { Placed, Replaced, Corrected, Kept, Cancelled, Refused, Nothing };
    enum class Why { None, NoUnits, EntryLimit, Money, NothingToCover, Withdrawn, DirectionChange };
    What what = What::Nothing;
    std::string key;     // the id of the order (or exit) the outcome is about
    Ticket place = 0;    // the order's place after the call; 0 if none stands (exit: 0)
    Ticket before = 0;   // the place of the order this call replaced, corrected or kept; 0 if none
    Why why = Why::None; // set for Refused and Cancelled
    double here = 0;     // the chart price the call came at (State::here)
};

struct Market {
    double step = 0; // quantity step
    double tick = 0; // caller supplies minmove / pricescale
    double slippage = 0; // price against the order, for market orders and stops
    double through = 0;  // distance past a limit required at the open and on a move
    // A level this far past a tick still lies on it. TradingView's is
    // 0.01 / pricescale^2. This one covers no more than a last bit.
    double slack = 1e-9;
    double unit = 0; // the price step, 1 / pricescale; 0 = the tick is the price step
};

// count is the number of distinct ids seen. younger is how many came
// after this id, or count if the id has not been seen.
// The initial place times count plus the rank within that place.
// The machine splits these places as more names arrive. A tree supplies
// its own order within the place, without changing the ages sent to Rank.
using Rank = std::function<std::size_t(const std::string& id, std::size_t count,
                                       std::size_t younger)>;

// A call and its claim can survive while no new order can be made.
using CanMakeOrder = std::function<bool()>;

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
    std::optional<double> highest = 0; // absent for market exits on individual lots
    bool sent = false; // a new call, even if its size is the same
    std::optional<Call> close = {}; // take the balance in place of any margin call
};

// The caller owns the account. Each look gets the steps still waiting
// and returns what should wait in their place.
class Money {
public:
    virtual ~Money() = default;
    virtual Allowed asked(const Asked& call) = 0;
    virtual Due booked(const Booked& lot, Steps waiting) = 0;
    virtual Due look(double price, Steps waiting) = 0;
    virtual void traded(const Fill&) {}
    // Mark the position carried to a halt, before its first round trades.
    // Orders from the account still take their turn at look().
    virtual void arrive(double) {}
};

// Lots: one balance cannot tell how much of a particular id is left.
// Working orders: a price may be reached several calculations later.
// Book: a second close must see what the first one already spent.
// Cover: a call before an opening can close the new lot at the same price.
// Exits on each lot: one call can still work on one lot and sleep on another.
class Machine {
public:
    Machine(Market market, Rank rank, Money* money = nullptr,
            CanMakeOrder can_make_order = [] { return true; });

    void start();
    std::vector<Outcome> entry(Call call, Side side, double units, std::size_t cap, Price price = {});
    std::vector<Outcome> order(Call call, Side side, double units, Price price = {});
    std::vector<Outcome> close(Call call, Scope scope, QuantityIntent wish);
    // Rule 7: one order for the book, or one market exit per open lot.
    std::vector<Outcome> close(Call call, Scope scope, QuantityIntent wish, bool close_by_id);
    // V9: callers can check the scope before converting any exit arguments.
    bool has_exit_target(const Scope& scope) const;
    // Two legs of one kind give one thing twice, as a price and as a
    // distance: the one reached first counts. Without legs the exit
    // still claims units in its place but replaces all its orders with none.
    std::vector<Outcome> exit(Call call, Scope scope, QuantityIntent wish, std::vector<Leg> legs);
    std::vector<Outcome> refuse(const std::string& key);
    std::vector<Outcome> cancel(const std::string& id);
    std::vector<Outcome> cancel_all();
    double mark(double price) const; // the nearest tick
    std::optional<double> next(double from, double to) const; // exclude from, include to
    std::vector<Fill> jump(double price);  // first price after a gap
    std::vector<Fill> point(double price, bool on_the_way = false);
    std::vector<Fill> extreme(double price); // a bar's high or low
    std::vector<Fill> this_point();

    // A point look can put exits to sleep. Take a waiting call either
    // by itself here or with the market orders at the next jump.
    void look(double price);
    void account_close(Call call); // like a margin call, for all units held at its turn
    std::vector<Fill> margin_call(double price);

    const State& state() const { return state_; }
    void restore(State state);
    const std::vector<Lot>& lots() const { return state_.lots; }
    const std::vector<Order>& orders() const { return state_.orders; }
    // Only a standing order can acquire a receipt. The place is borrowed
    // from the current view and is not an identity across changes.
    template<class Receipt>
    Receipt* mutable_receipt(Ticket place) {
        for (auto& order : state_.orders) {
            if (order.place != place) continue;
            if (!order.placement.has_value()) return &order.placement.emplace<Receipt>();
            return std::any_cast<Receipt>(&order.placement);
        }
        return nullptr;
    }
    const std::vector<BookLot>& book() const { return state_.book; }
    const std::vector<Cover>& cover() const { return state_.cover; }
    Steps held() const;
    Steps projected() const;

private:
    friend class Run;
    enum class Visit { Point, OnTheWay, Extreme, Calculation };
    struct Turn;
    struct Round;
    struct Withdrawals;

    // Derived from State::seen and name_places. Links are indexes into
    // seen, so copying a machine never leaves links to the old one.
    struct Names {
        static constexpr auto none = std::string::npos;
        struct Node {
            std::uint32_t hash;
            std::size_t order; // first appearance until a tree reorders the place
            std::size_t next = none;
            std::size_t parent = none;
            std::size_t child[2] = {none, none};
            bool red = false;
        };
        struct Place {
            std::size_t first = none;
            std::size_t size = 0;
            std::size_t root = none; // no root means a list
        };
        std::vector<Node> nodes;
        std::vector<Place> places = std::vector<Place>(State::first_places);

        void turn(Place& place, std::size_t pivot, bool left);
        void balance(Place& place, std::size_t id);
        std::size_t hang(Place& place, std::size_t id, const State& state);
        void lift(Place& place);
        void tree(Place& place, const State& state);
        void grow(State& state);
        void lookup(State& state);
        void add(State& state);
    };

    Market market_;
    Rank rank_;
    Money* money_;
    CanMakeOrder can_make_order_;
    State state_;
    Names names_;

    Steps reducible() const { return can_make_order_() ? projected() : 0; }
    void remember(const std::string& id);
    Price trigger(Price price, Side side, double through) const;
    Steps cut(double units) const;
    Steps amount(const QuantityIntent& wish, Steps basis) const;
    void reset_book();
    Steps waiting() const;
    void update(Due due, Steps direction, Steps available = std::numeric_limits<Steps>::max());
    void number(Order& order, std::string& call_name);
    void booked(const Booked& lot);
    void take_call(std::vector<Turn>& turns);
    void keep_cover(Cover next, std::vector<Cover>::iterator old);
    bool queued(const Cover& cover) const;
    void end_cover(Ticket place);
    void play(const Order& order, Steps change, Ticket owner = 0, const Round* round = nullptr);
    void sleep_exits(Lot& lot, const Round* round = nullptr);
    Ticket join(const Group& group, Ticket place);
    void leave(const Group& group, Ticket team, const Round* round = nullptr);
    std::vector<Order>::iterator previous(const std::string& key);
    std::vector<Outcome> place(Order next, std::optional<std::size_t> cap = {});
    bool act(const Group& group, const Turn* filled, Round* round,
             Withdrawals* withdrawals = nullptr);
    std::vector<Lot*> ranked(const Scope& scope);
    Outcome::What attach(Lot& lot, const Cover& call, Round& round, bool birth);
    Outcome::What review(Lot& lot, Round& round, double at, Exit* called = nullptr,
                         const Cover* terms = nullptr, bool birth = false);
    Outcome::What make(Lot& lot, Exit& exit, Round& round, double at, Steps wanted, Steps units,
                       bool repeated, const Cover* terms);
    void release_start(Ticket cover, const TrailState& old, Ticket kept = 0);
    bool advance(Lot& lot, Exit& exit, Round& round, double print, bool again);
    bool trails(Round& round, std::optional<double> start = {});
    void begin_tick(double price);
    std::vector<Fill> move_to(double price, Visit visit);
    bool start_at(double tick) const;
    std::optional<double> stands(double tick);
    void made_here(Round& round, std::vector<Fill>& fills);
    void drain(Round& round, std::vector<Fill>& fills);
    void second(Round& round, std::vector<Fill>& fills);
    bool steps(Round& round, std::vector<Fill>& fills);
    std::vector<Fill> halt(double price, Visit visit, double previous, std::optional<double> shift);
    std::vector<Fill> reply();
    std::vector<Fill> between(double price);
    void closing_look();
    std::vector<Fill> on_close();
    std::vector<Fill> immediate();
    void open(const Fill& fill, Round& round);
    Fill fill(const Turn& due, Round& round);
    void collect(const Lot& lot, const Exit& exit, Round& round, bool limits, double through = 0);
    void mark_arrival(const Round& round);
    std::vector<Fill> trade(Round round, double through);
    std::vector<Fill> rounds(Round& round, double through = 0);
};

} // namespace pineforge::order_machine
