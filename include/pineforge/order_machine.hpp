#pragma once

#include <pineforge/order_action.hpp>
#include <pineforge/price_grid.hpp>
#include <pineforge/quantity_intent.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge::order_machine {

using Steps = std::int64_t;   // whole quantity steps
using Ticket = std::uint64_t; // a queue place or the number of a lot or an exit
enum class Side { Buy, Sell };
enum class Passage : std::uint8_t { Jump, Continuous };

inline bool whole_price_count(double x) {
    return std::isfinite(x) && x >= 1 && x == std::round(x);
}

// The size after any position limit, before conversion to the book count.
struct StepCountOverflow : std::overflow_error {
    explicit StepCountOverflow(double amount)
        : std::overflow_error("quantity exceeds the whole step count"), units(amount) {}
    double units;
};

// Keep the units for reporting a count too large for the book.
struct OrderSize {
    double units;
    std::optional<Steps> steps;

    Steps clipped(std::optional<Steps> room = {}) const;
};

// Rule 18: cut the shortest decimal magnitude before rebuilding its units.
inline OrderSize whole_step_size(double units, double step) noexcept {
    if (!(units >= step) || !std::isfinite(units)) return {0, 0};
    // A count beyond the integer book still has a reportable size. If even
    // the double count overflows, a step cannot change the input magnitude.
    double overflow = std::numeric_limits<double>::infinity();
    using order_action::SizeDecimal;
    const auto steps = SizeDecimal(units).whole<Steps>(SizeDecimal(step), &overflow);
    const double count = steps ? static_cast<double>(*steps) : overflow;
    return {std::isfinite(count) ? order_action::step_units(count, step) : units, steps};
}

struct Price {
    enum Kind { Market, Stop, Limit, StopLimit, Trail } kind = Market;
    double level = 0;
    double limit = 0; // StopLimit: level arms the order, limit prices it

    bool reached_above(Side side) const {
        return (side == Side::Buy) == (kind == Stop || kind == StopLimit);
    }
    bool reached(Side side, double price) const;
};

// Keep the whole counts when the symbol supplies them.
struct PriceSteps {
    double unit = 0;
    double move = 0;
    double scale = 0;

    internal::PriceGrid grid(double tick) const noexcept {
        return {tick, unit, move, scale};
    }
};

struct RunGrid {
    double tick;
    double step;
    PriceSteps prices;
};

// A pair specifies the tick by division. With only a tick, keep its exact
// spelling as the price step. Only a missing quantity step uses the book's unit.
inline RunGrid fill_run_grid(double tick, double step, double scale = 0, double move = 0) noexcept {
    if (!(step > 0) || !std::isfinite(step)) step = order_action::quantity_unit;
    if (whole_price_count(scale) && whole_price_count(move))
        return {move / scale, step, {1.0 / scale, move, scale}};
    if (tick == 0.0) return {tick, step, {}};
    if (tick < 0 || !std::isfinite(tick)) tick = order_action::quantity_unit;
    // Taking the reciprocal twice can move the tick by one bit.
    return {tick, step, {tick, 1, 1.0 / tick}};
}

// Compare the distance past the last tick with the band in price steps.
// Subtracting the band before rounding can lose the last bit of a level
// just outside it. Without a separate price step, use the tick.
inline Price on_tick(Price price, Side side, double tick, PriceSteps steps) {
    if (price.kind == Price::Market) return price;
    const auto grid = steps.grid(tick);
    const bool above = price.reached_above(side);
    price.level = grid.directional(price.level, above);
    if (price.kind == Price::StopLimit) price.limit = grid.directional(price.limit, !above);
    return price;
}

inline Price on_tick(Price price, Side side, double tick, double unit = 0) {
    return on_tick(price, side, tick, PriceSteps{unit});
}

// Market orders keep their name but belong to no group.
struct Group {
    enum Kind { None, Cancel, Reduce } kind = None;
    std::string name;

    bool operator==(const Group& other) const {
        return kind == other.kind && (kind == None || name == other.name);
    }
};

// ThisPoint permits execution at the current point.
enum class From { NextPoint, ThisPoint };

// The order key and the id of any lot opened by the fill can differ.
struct Instruction {
    std::string key, lot_id;
    From from = From::NextPoint;
    Group group = {};
    std::optional<double> highest = {}; // maximum fill price on either side
};

// The account's own margin call is the one instruction without a key.
// Every script call reaches the machine with an id.
inline bool is_account_call(const Instruction& terms) { return terms.key.empty(); }

// Whose lots an order takes first. An empty id means all.
struct Scope {
    std::string id;
    bool includes(const std::string& lot_id) const { return id.empty() || id == lot_id; }
};

struct Leg {
    Price::Kind kind = Price::Stop; // Market: a close on every lot of its scope
    // A nonfinite distance has no level. The reservation stores it as NaN.
    // A price of the same kind takes precedence. An unpriced limit is
    // met at once; an unpriced stop or trail start is never met.
    double level = 0; // Trail: activation on the winning side
    bool from_opening = false; // level is a distance from the lot's opening price
    double offset = 0; // Trail: distance behind the best price; NaN leaves the stop unpriced
    Ticket client_terms = 0; // Equal numbers identify equal terms for the client.
};

struct Cover {
    Instruction terms;
    Scope scope;
    QuantityIntent wish;
    std::vector<Leg> legs; // keep distances for lots that have yet to open
    // Waiting survives a flat position so a pending opening gets its exit.
    // Covering ends there or the next holding would inherit an old exit.
    bool waiting = false;
    Ticket number = 0; // shared by all lots; a margin call's cover has the place of its order
};

struct Trigger : Price { double offset = 0; };

struct TrailState {
    std::optional<double> price, distance; // absolute and relative activation
    double start = 0, offset = 0;
    std::optional<double> best;
    Ticket place = 0; // no place without a claim
    // This mark belongs to a place among like starts of the same cover.
    enum class Halt { Pending, Visited };
    Halt halt = Halt::Pending;

    bool pending() const { return place && halt == Halt::Pending; }
    Trigger trigger() const { return {{Price::Trail, start}, offset}; }
};

// The executable size and level of an order before group reductions.
// A stop-limit also has a second price. Equality is exact on the grid.
struct Grant {
    std::optional<double> level;
    Steps units;
    Ticket client_terms = 0;
    double limit = 0;

    bool operator==(const Grant& other) const {
        return level == other.level && units == other.units
            && client_terms == other.client_terms && limit == other.limit;
    }
};

// A limit and a stop can have different reductions from the same group.
struct Working {
    Price::Kind kind;
    std::optional<double> level; // no stop price until the trail starts
    std::size_t leg;
    Ticket place = 0;
    Steps steps = 0;
    // A reduced price can stand beside the reservation that funded it.
    std::optional<Grant> reservation = {}, valuation = {};
    Ticket client_terms = 0;
    // A kept leg retains the passage of its working price.
    Passage first_leg = Passage::Jump;
};

struct Exit {
    // A lot may have two reservations of the same key under different scopes.
    Ticket number = 0;
    Instruction terms;
    Steps plan = 0; // younger exits get what the older plans leave
    Steps made = 0; // before the group acted
    std::vector<Leg> legs; // absolute prices and distances from the opening
    std::vector<Working> work; // limit then stop, or just a market order
    TrailState trail;
    // Asleep preserves the plan without spending a projected close twice.
    // Working keeps its claim even when the book later shows fewer units.
    bool asleep = false;
    Ticket team = 0; // only while a price stands with units
    Ticket cover = 0;
    Scope scope; // an exit can outlive the call that supplied it
};

struct Lot {
    Ticket number = 0;
    std::string id;
    Steps steps = 0; // signed balance
    Steps size = 0;  // original magnitude, the basis for a share
    double opened_at = 0; // the price a distance counts from
    std::vector<Exit> exits;
};

struct BookLot {
    std::string id;
    Steps steps = 0;
    Ticket lot = 0; // zero for a projected opening
};

struct Order {
    // Only a close has a scope. Distinguish the two unscoped orders
    // in the same slot so their kind travels with the working order.
    struct Plain {};
    struct Entry {};
    struct Target : std::variant<Plain, Entry, Scope> {
        using variant::variant;
        using variant::operator=;

        bool has_value() const { return std::holds_alternative<Scope>(*this); }
        explicit operator bool() const { return has_value(); }
        const Scope* operator->() const { return std::get_if<Scope>(this); }
    };

    Instruction terms;
    Side side = Side::Buy;
    Steps steps = 0; // units still working
    Price price;
    // A close spends matching lots first, then the oldest remaining lots.
    Target close;
    Ticket place = 0; // zero until queued
    // StopLimit: the stop has been reached. Recorded: the limit works on
    // after the price has left the stop again, on later bars too, so the
    // price alone can't tell it.
    bool armed = false;
    bool margin = false;  // a waiting call keeps its terms; close takes the whole balance
    Ticket team = 0; // collected orders keep the group they joined
    // The first calculation consumes the jump, even if nothing filled.
    Passage first_leg = Passage::Jump;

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
    std::vector<std::string> seen; // first lot or first accepted exit naming the id, whichever comes first
    std::unordered_map<std::string, std::size_t> seen_at; // position of each id in seen
    Ticket tail = 0; // last ticket given
    double here = 0; // chart price, before conversion to ticks
    // A name can be free while a previous group still has working members.
    std::map<std::pair<Group::Kind, std::string>, Ticket> groups;
    Ticket margin_calls = 0; // calls made, including those that never trade
    static constexpr std::size_t first_places = 16; // initial places for new names
    static constexpr std::size_t load_divisor = 4;  // leave one quarter free
    std::size_t name_places = first_places;
    // The table's places once this many ids have theirs. Each time a fill
    // looks up an entry id, it first doubles the table if the ids already
    // placed number more than three quarters of the places: n placed ids
    // at P places double when n > 3P/4, that is when P < places_for(n + 1).
    // A fill looks up its entry id when it opens a lot and when it closes
    // a lot whole. An accepted exit or close naming an id looks it up
    // at the call using the same comparison. A call that takes several lots
    // takes them in the table's order as it stands when the call is issued;
    // the growth its own whole closes cause changes only later look-ups.
    static constexpr std::size_t places_for(std::size_t ids) {
        std::size_t places = first_places;
        while (ids > places - places / load_divisor + 1) places *= 2;
        return places;
    }
    Ticket tick = 0; // one visit, including all rounds at that point
};

struct Taken {
    Ticket lot;
    Steps steps;
};

struct Fill {
    Instruction terms;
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
    Steps left = 0; // unmatched steps, including the full size on refusal
    Price price_order = {}; // working price before execution
    Ticket general_cover = 0; // shared by children of the same all-lot instruction
    Ticket team = 0; // group at collection, even if its name has since been reused
    // A round may spend the new lot before the host sees its opening.
    // Carry the prices installed at birth on the delivery, not in State.
    struct Arm {
        Ticket cover;
        std::size_t index;
        Leg leg;
        double level;
        std::string id;
        Ticket place;
    };
    std::vector<Arm> arms = {};
    Trigger trigger = {}; // submitted terms, independent of the working price
};

struct Outcome {
    enum class What { Placed, Replaced, Corrected, Kept, Cancelled, Refused, Nothing };
    enum class Why { None, NoUnits, EntryLimit, Money, NothingToCover, Withdrawn, DirectionChange };
    What what = What::Nothing;
    std::string key;     // the id of the order (or exit) the outcome is about
    Ticket place = 0;    // the standing order's place, zero for a reservation
    Ticket before = 0;   // the previous place, zero for a new order
    Why why = Why::None; // set for Refused and Cancelled
    double here = 0;     // the chart price at submission (State::here)
};

struct Market {
    double step = 0; // quantity step
    double tick = 0; // caller supplies minmove / pricescale
    double slippage = 0; // price against the order, for market orders and stops
    double through = 0;  // distance past a limit required at the open and on a move
    double unit = 0; // the price step, 1 / pricescale; 0 = the tick is the price step
};

// A trail counts only whole ticks of offset. It drops the fraction, so less than one tick gives no distance.
inline double trail_stop(double best, double offset, Side side, double tick,
                         PriceSteps steps = {}) noexcept {
    const auto grid = steps.grid(tick);
    const double distance = grid.whole_distance(offset);
    const bool above = side == Side::Buy;
    return grid.exit_level(above ? best + distance : best - distance, above);
}

// count is the number of distinct ids filled. younger is how many came
// after this id, or count if the id has not filled.
// The place among State::places_for(count) times count, plus the rank
// within that place. A fill looks up its entry id when it opens a lot and
// when it closes a lot whole, and either look-up can double the table.
// The machine takes the high bits of the place from its own table, which
// a whole close can leave wider than State::places_for(count). A tree
// supplies its own order within the place, without changing the ages
// sent to Rank.
using Rank = std::function<std::size_t(const std::string& id, std::size_t count,
                                       std::size_t younger)>;

// A reservation can survive when no steps are available to trade.
using CallSteps = std::function<Steps()>;

// booked comes once for what a fill closes: steps is the total with
// the sign of the lots, lot is the first taken. It comes once for what
// the fill opens, with taken empty.
struct Booked {
    Ticket lot;
    Steps steps;
    double price;
    bool opened;
    Ticket place; // same ticket for both postings of a reversal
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
    // As for Allowed, an order with no stated price cap is unbounded.
    // An absent value requests market exits on individual lots.
    std::optional<double> highest = std::numeric_limits<double>::infinity();
    bool sent = false; // a new call, even if its size is the same
    std::optional<Instruction> close = {}; // take the balance in place of any margin call
};

// A host can project each exit candidate onto its price grid once the
// lot is known. Only present levels reach it, including unbounded ones.
using ExitLevel = double (*)(double tick, PriceSteps grid, Price, Side);

// The caller owns the account. Each look gets the steps still waiting
// and returns what should wait in their place.
class Money {
public:
    virtual ~Money() = default;
    virtual Allowed asked(const Asked& call) = 0;
    virtual Due booked(const Booked& lot, Steps waiting) = 0;
    virtual Due look(double price, Steps waiting) = 0;
    virtual std::string margin_call_id(Ticket number) const { return std::to_string(number); }
    virtual void traded(const Fill&) {}
    virtual void activated(const Instruction&, Ticket, Trigger, double, Side, Steps, Ticket) {}
    // A leg accepted before its opening keeps its ticket when priced.
    virtual Ticket pending_ticket(Ticket, Ticket, std::size_t) const { return 0; }
    // Mark the position carried to a halt, before its first round trades.
    // Orders from the account still take their turn at look().
    virtual void arrive(double) {}
    // Without a projection, require finite absolute prices, compare raw
    // levels and round the winner.
    virtual ExitLevel exit_level() const { return nullptr; }
};

// Lots: one balance cannot tell how much of a particular id is left.
// Working orders: a price may be reached several calculations later.
// Book: a second close must see what the first one already spent.
// Cover: a reservation for a future lot can trade at its opening price.
// Exits on each lot: a reservation can work on one lot and sleep on another.
class Machine {
public:
    Machine(Market market, Rank rank, Money* money = nullptr,
            CallSteps call_steps = [] { return std::numeric_limits<Steps>::max(); },
            std::optional<PriceSteps> declared = {});
    virtual ~Machine() = default;

    virtual void start();
    // Admission prices and sizes the order without touching the queue.
    // The returned order is valid until the next change to the book.
    struct Quote {
        Order order;
        Outcome::Why why = Outcome::Why::None;
    };
    // A client may address the slot already occupied by a different
    // member. Only the owner can correct an existing market projection.
    struct Address {
        Ticket place, owner;
        Address(Ticket ticket = 0) : place(ticket), owner(ticket) {}
        Address(Ticket slot, Ticket member) : place(slot), owner(member) {}

        bool owns(const Order& old, const Order& next) const {
            return owner == old.place && old.close.index() == next.close.index();
        }
    };
    Quote quote(Instruction terms, Side side, Steps steps, Price price,
                std::optional<std::size_t> cap = {}, Address target = {});
    Quote closing(Instruction terms, Scope scope, QuantityIntent wish);
    std::vector<Outcome> place(Quote next, Ticket replace = 0);
    std::vector<Outcome> replace(Ticket ticket, Quote next);
    std::vector<Outcome> amend(Address target, Quote next);
    std::vector<Outcome> refuse(Ticket ticket, const std::string& key);
    std::vector<Outcome> cancel(const std::set<Ticket>& tickets);
    std::vector<Outcome> cancel_all();
    bool has_exit_target(const Scope& scope) const;
    // Each target maps an opening to its reservation. A filled ticket
    // remains addressed but cannot be spent twice on the same opening.
    using Targets = std::map<Ticket, Ticket>;
    Outcome protect(Cover next, const Targets& targets);
    Outcome amend(Ticket ticket, Cover next, const Targets& targets);
    Outcome close_lots(Ticket ticket, Cover next, const Targets& targets);
    double mark(double price) const; // the nearest tick
    std::optional<double> next(double from, double to) const; // exclude from, include to
    std::vector<Fill> jump(double price);  // first price after a gap
    std::vector<Fill> point(double price, bool on_the_way = false);
    std::vector<Fill> extreme(double price); // a bar's high or low
    std::vector<Fill> this_point();

    // A point look can put exits to sleep. Take a waiting call either
    // by itself here or with the market orders at the next jump.
    void look(double price);
    void account_close(Instruction terms); // take the balance at its turn
    std::vector<Fill> margin_call(double price);

    const State& state() const { return state_; }
    // Reserve an identity for a pending leg before it has a working price.
    // Use the same sequence as queue places, without adding a book order.
    Ticket reserve_ticket() {
        if (state_.tail == std::numeric_limits<Ticket>::max()) return 0;
        return ++state_.tail;
    }
    const PriceSteps& price_steps() const { return grid_; }
    void restore(State state);
    const std::vector<Lot>& lots() const { return state_.lots; }
    const std::vector<Order>& orders() const { return state_.orders; }
    const std::vector<BookLot>& book() const { return state_.book; }
    const std::vector<Cover>& cover() const { return state_.cover; }
    Steps held() const;
    Steps projected() const;
    Steps call_steps() const { return call_steps_(); }

protected:
    OrderSize cut(double units) const;
    Quote quote(Instruction terms, Side side, OrderSize size, Price price,
                std::optional<std::size_t> cap, Address target, std::optional<Steps> room);
    // The address identifies the slot and its owner. A continuing place
    // leaves the other members of its group standing.
    std::vector<Outcome> submit(Quote next, Address target, Ticket continuing);
    // Notifications carry tickets only. The broker resolves all prices,
    // quantities and queue positions before announcing a working leg.
    virtual void attached(Ticket, Ticket) {}
    virtual void priced(Ticket, const Working&) {}
    virtual void reserved(Ticket, Ticket) {}
    virtual void requeued(Ticket, Ticket) {}
    virtual void collected(const Exit&, const Working&) {}
    virtual std::set<Ticket> reduced(const Lot&, const Order&) { return {}; }
    virtual Ticket general_twin(const Order&) const { return 0; }
    virtual void executed(const Fill&) {}
    virtual void closing_order(Ticket) {}
    virtual void withdrawn(const Cover&, std::vector<Outcome>&);
    virtual void withdrawn(const Exit&, std::vector<Outcome>&);
    bool queued(const Cover& cover) const { return queued(cover.number); }
    bool queued(Ticket cover) const;

private:
    friend class Run;
    enum class Visit { Point, OnTheWay, Extreme, Calculation, Opening, CloseJump, AfterClose };
    struct PriceLeg {
        double from, to;
        Passage passage;
    };
    void rest_limits();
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
    PriceSteps grid_;
    Rank rank_;
    Money* money_;
    CallSteps call_steps_;
    State state_;
    Names names_;

    // A risk limit stops the script's calls, not the account's own call
    // (main gates only the script's entries after a limit).
    Steps reducible(const Instruction& terms) const {
        if (is_account_call(terms)) return projected();
        const Steps available = call_steps();
        return std::clamp(projected(), -available, available);
    }
    void remember(const std::string& id);
    Price trigger(Price price, Side side) const;
    Steps amount(const QuantityIntent& wish, Steps basis) const;
    void reset_book();
    Steps waiting() const;
    void update(Due due, Steps direction);
    void issue_waiting_call();
    void booked(const Booked& lot);
    void take_call(Round& round);
    void keep_cover(Cover next, std::vector<Cover>::iterator old);
    void end_cover(Ticket place);
    void play(const Order& order, Steps change, Ticket owner = 0, const Round* round = nullptr);
    void sleep_exits(Lot& lot, const Round* round = nullptr);
    Ticket join(const Group& group, Ticket place);
    void leave(const Group& group, Ticket team, const Round* round = nullptr);
    std::vector<Order>::iterator previous(Ticket ticket);
    void displace(std::vector<Order>::iterator old, Ticket continuing,
                  std::vector<Outcome>& result);
    static bool member(Address target, const Order& old, const Order& next);
    Outcome reserve_cover(Cover next, Ticket ticket, const Targets& targets);
    bool act(const Group& group, const Turn* filled, Round* round,
             Withdrawals* withdrawals = nullptr);
    std::vector<Lot*> ranked(const Scope& scope);
    Outcome::What attach(Lot& lot, const Cover& cover, Round& round, bool birth, Ticket replace = 0);
    Outcome::What review(Lot& lot, Round& round, double at, Exit* target = nullptr,
                         const Cover* terms = nullptr, bool birth = false);
    Outcome::What make(Lot& lot, Exit& exit, Round& round, double at, Steps wanted, Steps units,
                       Ticket target, const Cover* terms);
    void release_start(Ticket cover, const TrailState& old, Ticket kept = 0);
    bool advance(Lot& lot, Exit& exit, Round& round, double print);
    bool trails(Round& round, std::optional<double> start = {});
    void begin_tick(double price);
    std::vector<Fill> move_to(double price, Visit visit);
    bool start_at(double tick) const;
    std::optional<double> stands(double tick);
    void made_here(Round& round, std::vector<Fill>& fills);
    void drain(Round& round, std::vector<Fill>& fills);
    void second(Round& round, std::vector<Fill>& fills);
    bool steps(Round& round, std::vector<Fill>& fills);
    std::vector<Fill> halt(double price, Visit visit, const PriceLeg& leg);
    std::vector<Fill> reply();
    std::vector<Fill> between(double price, const PriceLeg* leg = nullptr);
    void closing_look();
    std::vector<Fill> on_close();
    std::vector<Fill> immediate();
    void open(const Fill& fill, Round& round);
    Fill fill(const Turn& due, Round& round);
    void collect(const Lot& lot, const Exit& exit, Round& round, bool limits);
    void mark_arrival(const Round& round);
    std::vector<Fill> trade(Round round);
    std::vector<Fill> rounds(Round& round);
};

} // namespace pineforge::order_machine
