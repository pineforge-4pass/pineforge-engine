#pragma once

#include <pineforge/quantity_intent.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::order_machine {

using Steps = std::int64_t;
using Ticket = std::uint64_t;
enum class Side { Buy, Sell };
enum class From { NextPoint, ThisPoint };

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
    price.level = round_level(price.level, above);
    if (price.kind == Price::StopLimit) price.limit = round_level(price.limit, !above);
    return price;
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
    std::optional<double> highest = {}; // maximum fill price on either side
};

struct Scope {
    std::string id;
    bool includes(const std::string& lot_id) const { return id.empty() || id == lot_id; }
};

struct Leg {
    Price::Kind kind = Price::Stop; // Market: a close on every lot of its scope
    double level = 0; // Trail: activation on the winning side
    bool from_opening = false;
    double offset = 0; // Trail: distance behind the best price
};

struct Cover {
    Call call;
    Scope scope;
    QuantityIntent wish;
    std::vector<Leg> legs; // keep distances for lots that have yet to open
    // Waiting survives a flat position so a pending opening gets its exit.
    // Covering ends there or the next holding would inherit an old exit.
    bool waiting;
};

struct TrailState {
    double activation = 0; // as called, before pricing the leg on this lot
    bool armed = false;
    double best = 0;
};

struct Exit {
    Ticket number;
    Call call;
    Steps plan, steps;
    std::vector<Leg> legs; // prices on this lot's ticks
    std::vector<Ticket> places; // one queue place per leg, in the same order
    TrailState trail;
    // Asleep preserves the plan without spending a projected close twice.
    // Working keeps its claim even when the book later shows fewer units.
    bool asleep;
};

struct Lot {
    Ticket number;
    std::string id;
    std::size_t ref;
    Steps steps; // signed balance
    Steps size;  // original magnitude, the basis for a share
    double opened_at;
    std::vector<std::string> done;
    std::vector<Exit> exits;
};

struct BookLot {
    std::string id;
    Steps steps;
    Ticket lot; // zero for a projected opening
};

struct Order {
    Call call;
    Side side;
    Steps steps;
    Price price;
    // Recorded: a close takes its own id's lots first. Taking the oldest
    // first would miss 57 programs, even though the displayed trade list
    // shows the oldest lot closed first.
    std::optional<Scope> close;
    Ticket place;
    bool current;
    bool armed = false;

    Price working_price() const {
        return armed ? Price{Price::Limit, price.limit} : price;
    }
};

// Give a saved state to a machine with the same market and rank.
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
    Side side;
    Steps steps;
    double price;
    std::vector<Taken> taken;
    Steps opened;
    Ticket lot; // zero if nothing opened
    Ticket owner; // the exit's own lot, even if it was spent before this fill
    bool refused = false;
};

struct Market {
    double step = 0;
    double tick = 0;
    double slippage = 0; // price against the order, for market orders and stops
    double through = 0;  // distance a move must go past a limit
};

using Rank = std::function<std::size_t(const std::string& id,
                                       const std::vector<std::string>& seen)>;

// Lots: one balance cannot tell how much of a particular id is left.
// Working orders: a price may be reached several calculations later.
// Book: a second close must see what the first one already spent.
// Cover: a call before an opening can close the new lot at the same price.
// Exits on each lot: one call can still work on one lot and sleep on another.
class Machine {
public:
    Machine(Market market, Rank rank) : market_(market), rank_(std::move(rank)) {}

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
    std::vector<Fill> point(double price); // reached on the way
    std::vector<Fill> this_point();

    const State& state() const { return state_; }
    void restore(State state) { state_ = std::move(state); }
    const std::vector<Lot>& lots() const { return state_.lots; }
    const std::vector<Order>& orders() const { return state_.orders; }
    const std::vector<BookLot>& book() const { return state_.book; }
    const std::vector<Cover>& cover() const { return state_.cover; }
    Steps held() const;
    Steps projected() const;

private:
    struct Due {
        Order order;
        Ticket owner, exit;
    };

    Market market_;
    Rank rank_;
    State state_;

    Steps cut(double units) const;
    Steps amount(const QuantityIntent& wish, Steps basis) const;
    void reset_book();
    void play(const Order& order, Steps change, Ticket owner = 0);
    std::vector<Order>::iterator previous(const std::string& key);
    void place(Order order, std::vector<Order>::iterator old);
    std::vector<Lot*> ranked(const Scope& scope);
    Exit make_exit(const Lot& lot, const Cover& call);
    void review(Lot& lot, const Cover* called = nullptr);
    void open(const Fill& fill);
    Fill fill(const Due& due, std::optional<double> through);
    std::vector<Fill> trade(From from, std::optional<double> through);
};

} // namespace pineforge::order_machine
