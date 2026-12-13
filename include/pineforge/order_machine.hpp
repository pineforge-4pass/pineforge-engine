#pragma once

#include <pineforge/quantity_intent.hpp>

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

struct Price {
    enum Kind { Market, Stop, Limit } kind = Market;
    double level = 0;

    bool reached(Side side, double price) const;
};

// Key owns the working place. lot_id names any lot opened by the fill.
// ref is the caller's handle for the call, carried through to the fill.
struct Call {
    std::string key, lot_id;
    // Recorded: an entry of 3 then a plain order of 4 under the same key
    // make an opposite entry of 2 trade 9, not 6 as a correction would.
    // We compare these numbers for equality without interpreting them.
    std::uint8_t function;
    std::size_t ref;
};

struct Scope {
    std::string id;
    bool includes(const std::string& lot_id) const { return id.empty() || id == lot_id; }
};

struct Levels {
    std::optional<double> stop, limit;
};

struct Cover {
    Call call;
    Scope scope;
    QuantityIntent wish;
    Levels levels;
    // Waiting survives a flat position so a pending opening gets its exit.
    // Covering ends there or the next holding would inherit an old exit.
    bool waiting;
};

struct Exit {
    Ticket number;
    Call call;
    Steps plan, steps;
    Levels levels;
    Ticket stop_place, limit_place;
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
};

using Rank = std::function<std::size_t(const std::string&)>;

// Lots: one balance cannot tell how much of a particular id is left.
// Working orders: a price may be reached several calculations later.
// Book: a second close must see what the first one already spent.
// Cover: a call before an opening can close the new lot at the same price.
// Exits on each lot: one call can still work on one lot and sleep on another.
class Machine {
public:
    Machine(double step, Rank rank) : step_(step), rank_(std::move(rank)) {}

    void start();
    void entry(Call call, Side side, double units, std::size_t cap, Price price = {});
    void order(Call call, Side side, double units, Price price = {});
    void close(Call call, Scope scope, QuantityIntent wish);
    void exit(Call call, Scope scope, QuantityIntent wish, Levels levels);
    void refuse(const std::string& key);
    void cancel(const std::string& id);
    void cancel_all();
    std::vector<Fill> point(double price);

    const std::vector<Lot>& lots() const { return lots_; }
    const std::vector<Order>& orders() const { return queue_.orders; }
    const std::vector<BookLot>& book() const { return book_; }
    const std::vector<Cover>& cover() const { return cover_; }

private:
    struct Queue {
        std::vector<Order> orders;
        Ticket tail = 0;
    };

    struct Due {
        Order order;
        Ticket owner, exit;
    };

    double step_;
    Rank rank_;
    std::vector<Lot> lots_;
    Queue queue_;
    std::vector<BookLot> book_;
    std::vector<Cover> cover_;

    Steps cut(double units) const;
    Steps amount(const QuantityIntent& wish, Steps basis) const;
    Steps position() const;
    void reset_book();
    void play(const Order& order, Steps change);
    std::vector<Order>::iterator previous(const std::string& key);
    void place(Order order, std::vector<Order>::iterator old);
    std::vector<Lot*> ranked(const Scope& scope);
    void attach(Lot& lot, const Cover& call);
    void review(Lot& lot, Steps position, const Cover* called = nullptr);
    void open(const Fill& fill);
    Fill fill(const Due& due, double price);
};

} // namespace pineforge::order_machine
