#include <pineforge/order_machine.hpp>
#include <pineforge/order_action.hpp>

#include "engine_value_invalid.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

namespace pineforge::order_machine {
namespace {

using What = Outcome::What;
using Why = Outcome::Why;

// A wrong value from the caller would look like a wrong rule.
template<class Value>
void check(bool valid, const char* name, const char* requirement, Value value) {
    if (valid) return;
    std::ostringstream text;
    text.precision(std::numeric_limits<double>::max_digits10);
    text << "order machine: " << name << " must be " << requirement << ", got " << value;
    throw std::invalid_argument(text.str());
}

void check_finite(const char* name, double value) {
    check(std::isfinite(value), name, "finite", value);
}

void check_amount(const char* name, double value) {
    check(std::isfinite(value) && value >= 0, name, "finite and at least 0", value);
}

void check_highest(const Instruction& terms) {
    if (terms.highest)
        check(!std::isnan(*terms.highest), "Instruction::highest", "a number other than NaN", *terms.highest);
}

void check_order(const Instruction& terms, Steps steps, Price price) {
    check_highest(terms);
    check(steps >= 0, "steps", "at least 0", steps);
    check(price.kind != Price::Trail, "Price::kind", "Market, Stop, Limit or StopLimit", price.kind);
    if (price.kind != Price::Market) check_finite("Price::level", price.level);
    if (price.kind == Price::StopLimit) check_finite("Price::limit", price.limit);
}

void check_reduction(const Instruction& terms, const QuantityIntent& wish) {
    check_highest(terms);
    if (wish.kind() == QuantityIntent::Kind::Units)
        check_amount("QuantityIntent::units()", wish.units());
}

Steps sign(Side side) { return side == Side::Buy ? 1 : -1; }

template<class Items, class Predicate>
bool erase_if(Items& items, Predicate remove) {
    const auto end = std::remove_if(items.begin(), items.end(), remove);
    if (end == items.end()) return false;
    items.erase(end, items.end());
    return true;
}

template<class Lots>
Steps balance(const Lots& lots) {
    Steps total = 0;
    for (const auto& lot : lots) total += lot.steps;
    return total;
}

// Both a play and a fill spend a signed change. Give the selected
// holdings first claim, then spend the rest from oldest to youngest.
template<class Lots, class First, class Record>
Steps spend(Lots& lots, Steps change, First first, Record record) {
    const auto take = [&](bool preferred) {
        for (auto& lot : lots) {
            if (!change) break;
            if (!lot.steps || (change > 0) == (lot.steps > 0) || first(lot) != preferred)
                continue;
            const Steps used = std::min(std::abs(change), std::abs(lot.steps));
            const Steps move = change > 0 ? used : -used;
            lot.steps += move;
            change -= move;
            record(lot, used);
        }
    };
    take(true);
    take(false);
    return change;
}

Side exit_side(const Lot& lot) {
    return lot.steps > 0 ? Side::Sell : Side::Buy;
}

constexpr std::size_t tree_size = 8;     // grow a long list into a tree
constexpr std::size_t tree_places = 64;  // smaller tables grow first
constexpr std::size_t list_size = 6;     // a short split returns to a list

std::uint32_t name_hash(const std::string& id) {
    std::uint32_t hash = 0;
    for (unsigned char c : id) hash = 31U * hash + c;
    return hash ^ (hash >> 16); // mix the high bits into the low bits
}

// Only a close takes its place before existing exit plans.
bool is_close(const std::vector<Leg>& legs) {
    return legs.size() == 1 && legs.front().kind == Price::Market;
}

// Select the same leg for the book and at resolution.
// A limit without a price is met at once, unless another term prices it.
std::optional<std::size_t> market_leg(const std::vector<Leg>& legs) {
    if (is_close(legs)) return 0;
    std::optional<std::size_t> limit;
    for (std::size_t i = 0; i < legs.size(); ++i) {
        if (legs[i].kind != Price::Limit) continue;
        if (!std::isnan(legs[i].level)) return {};
        if (!limit) limit = i;
    }
    return limit;
}

bool at_market(const std::vector<Leg>& legs) {
    return market_leg(legs).has_value();
}

bool working(const Working& work) {
    return work.level && work.steps > 0;
}

Steps reserve(Steps& left, Steps plan) {
    const Steps wanted = std::min(left, plan);
    left -= wanted; // older plans reserve even what the book cannot give
    return wanted;
}

// A better print earns a review even when it saves the same tick.
std::optional<double> next_best(const Lot& lot, const TrailState& trail, double print,
                                double price, double tick) {
    if (!trail.place) return {};
    const auto side = exit_side(lot);
    if (!trail.best) {
        const Price start{Price::Trail, trail.start};
        if (!start.reached(side, price, tick)) return {};
        return side == Side::Buy ? std::min(trail.start, print) : std::max(trail.start, print);
    } else if (sign(side) * (print - *trail.best) >= 0) return {};
    return print;
}

// Only a strictly nearer level replaces the one already supplied.
std::vector<Working> resolve(const Lot& lot, const std::vector<Leg>& legs, const Market& market,
                             double chart, PriceSteps grid, ExitLevel project, TrailState& trail,
                             Steps wanted, Ticket& tail, std::optional<double> now) {
    const double tick = market.tick;
    const auto side = exit_side(lot);
    TrailState next;
    if (const auto due = market_leg(legs)) {
        trail = next;
        return {{Price::Market, 0, *due}};
    }
    const auto prices = grid.grid(tick);
    const auto level = [&](Price::Kind kind) {
        const int d = Price{kind}.reached_above(side) ? 1 : -1;
        Working p{kind, {}, 0};
        for (std::size_t i = 0; i < legs.size(); ++i) {
            const auto& leg = legs[i];
            if (leg.kind != kind || std::isnan(leg.level)) continue;
            if (kind == Price::Trail) {
                (leg.from_opening ? next.distance : next.price) = leg.level;
                next.offset = leg.offset;
            }
            const double value = leg.from_opening ? lot.opened_at + d * leg.level : leg.level;
            // Check each distance before a nearer absolute price can hide an overflow.
            if (leg.from_opening && std::isfinite(leg.level) && std::isfinite(lot.opened_at)
                && !std::isfinite(value))
                engine_command_value_invalid_or_count("relative_price.level",
                    EngineValueStage::relative_price, EngineValueReason::numeric_overflow);
            // Compare working levels: a wrapped product can reverse their order.
            double candidate;
            if (project) {
                candidate = project(tick, grid, {kind, value}, side);
            } else {
                candidate = kind == Price::Trail ? prices.directional(value, d > 0)
                                                 : prices.exit_level(value, d > 0);
                if (leg.from_opening && !std::isfinite(candidate))
                    engine_command_value_invalid_or_count("relative_price.level",
                        EngineValueStage::relative_price, EngineValueReason::numeric_overflow);
            }
            if (!p.level || d * (candidate - *p.level) < 0)
                p = {kind, candidate, i};
        }
        return p;
    };
    std::vector<Working> work;
    work.reserve(2);
    if (auto limit = level(Price::Limit); limit.level)
        work.push_back(limit);
    auto stop = level(Price::Stop);
    const auto start = level(Price::Trail);
    if (start.level) {
        next.start = *start.level;
        if (wanted && trail.place && next.price == trail.price && next.distance == trail.distance) {
            next.place = trail.place;
            next.best = trail.best;
            next.halt = trail.halt;
        } else if (wanted) next.place = ++tail;
        if (now) {
            const double seen = next.best ? chart : *now;
            if (const auto best = next_best(lot, next, seen, *now, tick)) next.best = *best;
        }
        if (next.best && !std::isnan(next.offset)) {
            const double p = trail_stop(*next.best, next.offset, side, tick, grid);
            if (!stop.level || sign(side) * (p - *stop.level) <= 0)
                stop = {Price::Stop, p, start.leg};
        } else if (!stop.level) stop.leg = start.leg;
    }
    if (stop.level || start.level) work.push_back(stop);
    trail = next;
    return work;
}

// A call gets its number when it joins the round.
bool awaiting_number(const Order& order) {
    return !order.close && order.terms.lot_id.empty();
}

auto priority(const Order& order) {
    const Price price = order.working_price();
    const bool limit = price.kind == Price::Limit;
    const bool buy = order.side == Side::Buy;
    const double harder = buy == limit ? price.level : -price.level;
    return std::make_tuple(limit, !buy, price.kind == Price::Stop, harder, order.place);
}

} // namespace

// Child zero is left, child one is right. A left turn raises the right
// child. Rotations only change search links, never the visit chain.
void Machine::Names::turn(Place& place, std::size_t pivot, bool left) {
    const auto up = nodes[pivot].child[left];
    const auto inner = nodes[up].child[!left];
    const auto parent = nodes[pivot].parent;
    nodes[pivot].child[left] = inner;
    if (inner != none) nodes[inner].parent = pivot;
    nodes[up].parent = parent;
    if (parent == none) place.root = up;
    else nodes[parent].child[nodes[parent].child[1] == pivot] = up;
    nodes[up].child[!left] = pivot;
    nodes[pivot].parent = up;
}

void Machine::Names::balance(Place& place, std::size_t id) {
    nodes[id].red = true;
    while (nodes[id].parent != none && nodes[nodes[id].parent].red) {
        auto parent = nodes[id].parent;
        const auto grand = nodes[parent].parent;
        const bool left = nodes[grand].child[0] == parent;
        const auto other = nodes[grand].child[left];
        if (other != none && nodes[other].red) {
            nodes[parent].red = nodes[other].red = false;
            nodes[grand].red = true;
            id = grand;
            continue;
        }
        if (nodes[parent].child[left] == id) {
            turn(place, parent, left);
            std::swap(id, parent);
        }
        nodes[parent].red = false;
        nodes[grand].red = true;
        turn(place, grand, !left);
    }
    nodes[place.root].red = false;
}

// Compare the folded bits as signed, breaking a tie by the id itself.
// Return the parent from before balancing: that is where the new id visits.
std::size_t Machine::Names::hang(Place& place, std::size_t id, const State& state) {
    const auto key = [&](std::size_t i) {
        constexpr auto sign_bit = std::numeric_limits<std::int32_t>::max() + 1U;
        return std::pair<std::uint32_t, const std::string&>{nodes[i].hash ^ sign_bit, state.seen[i]};
    };
    auto parent = place.root;
    const auto value = key(id);
    for (;;) {
        auto& child = nodes[parent].child[key(parent) < value];
        if (child == none) {
            child = id;
            nodes[id].parent = parent;
            balance(place, id);
            return parent;
        }
        parent = child;
    }
}

void Machine::Names::lift(Place& place) {
    auto* link = &place.first;
    while (*link != place.root) link = &nodes[*link].next;
    *link = nodes[place.root].next;
    nodes[place.root].next = place.first;
    place.first = place.root;

    // Number from newest down. If a split returns a half to a list, these
    // positions keep their relative order and later ids still precede them.
    auto position = nodes.size();
    for (auto i = place.first; i != none; i = nodes[i].next)
        nodes[i].order = --position;
}

void Machine::Names::tree(Place& place, const State& state) {
    place.root = place.first;
    for (auto i = place.first; i != none; i = nodes[i].next) {
        auto& node = nodes[i];
        node.parent = node.child[0] = node.child[1] = none;
        node.red = false;
        if (i != place.root) hang(place, i, state);
    }
    lift(place);
}

void Machine::Names::grow(State& state) {
    const auto bit = places.size();
    places.resize(2 * bit);
    state.name_places = places.size();
    for (std::size_t i = 0; i < bit; ++i) {
        const auto old = places[i];
        if (!old.size) continue;
        auto& low = places[i];
        auto& high = places[i + bit];
        low = {};
        auto* lower = &low.first;
        auto* upper = &high.first;
        for (auto j = old.first; j != none; j = nodes[j].next) {
            const bool up = (nodes[j].hash & bit) != 0;
            auto& tail = up ? upper : lower;
            *tail = j;
            tail = &nodes[j].next;
            ++(up ? high : low).size;
        }
        *lower = *upper = none;
        if (old.root == none) continue;
        // A tree that moved as a whole keeps its shape. Only a real
        // split rebuilds the large halves, in the order just copied.
        for (auto* half : {&low, &high}) {
            if (half->size <= list_size) continue;
            if (half->size == old.size) half->root = old.root;
            else tree(*half, state);
        }
    }
}

// The ids already placed decide whether the table doubles before the next.
void Machine::Names::lookup(State& state) {
    if (places.size() < State::places_for(nodes.size() + 1)) grow(state);
}

void Machine::Names::add(State& state) {
    const auto id = nodes.size();
    const auto hash = name_hash(state.seen[id]);
    const auto slot = hash & (places.size() - 1);
    const bool full = places[slot].size + 1 >= tree_size;
    // Allocate before linking the new id, including room for an immediate split.
    if (full && places.size() < tree_places) places.reserve(2 * places.size());
    nodes.push_back({hash, id});
    auto& place = places[slot];
    ++place.size;
    if (place.root != none) {
        const auto parent = hang(place, id, state);
        nodes[id].next = std::exchange(nodes[parent].next, id);
        lift(place);
        return;
    }
    nodes[id].next = std::exchange(place.first, id);
    if (!full) return;
    if (places.size() < tree_places) grow(state);
    else tree(place, state);
}

void Machine::remember(const std::string& id) {
    names_.lookup(state_); // even an existing id can trigger a pending split
    const auto [at, added] = state_.seen_at.try_emplace(id, state_.seen.size());
    if (!added) return;
    try {
        state_.seen.push_back(id);
        names_.add(state_);
    } catch (...) {
        if (state_.seen.size() > at->second) state_.seen.pop_back();
        state_.seen_at.erase(at);
        throw;
    }
}

struct Machine::Turn {
    Order order;
    Ticket owner, exit;
    std::size_t leg = 0;
    Trigger trigger{order.price};
};

struct Machine::Round {
    double price; // the tick for orders
    double chart; // the print for trails
    From from = From::NextPoint;
    Visit visit = Visit::Point;
    Ticket after = 0;
    std::vector<Turn> turn = {}, later = {};
    std::map<Ticket, bool> collected = {}; // still the order that was collected?
    std::set<Ticket> made = {}; // remade in this pass of the trails
    std::set<std::pair<Ticket, Price::Kind>> reduced = {}; // by this fill
    const PriceLeg* leg = nullptr;
    std::set<Ticket> met = {}; // working prices crossed before the round

    bool inside() const { return leg && price != leg->to; }

    void between(Machine& machine, std::vector<Fill>& fills) {
        machine.begin_tick(price);
        machine.drain(*this, fills);
        machine.made_here(*this, fills);
    }

    bool at_print() const {
        return visit == Visit::Opening || visit == Visit::CloseJump || visit == Visit::AfterClose;
    }

    // A price that starts during a walk cannot take its opening jump.
    Passage passage() const { return leg && !at_print() ? Passage::Continuous : Passage::Jump; }

    double booking(const Order& order, Price due) const {
        if (due.kind != Price::Limit || at_print()) return price;
        if (leg && leg->passage == Passage::Jump && order.first_leg == Passage::Jump) return leg->to;
        // A limit pays its own level if the leg crossed it or the price
        // stands exactly at its required depth, regardless of other orders.
        const bool crossed = met.count(order.place) != 0 || price == due.level;
        return crossed ? order.working_price().level : price;
    }

    bool eligible(const Instruction& terms) const {
        return from == From::NextPoint || terms.from == From::ThisPoint;
    }
};

Ticket Machine::join(const Group& group, Ticket place) {
    if (group.kind == Group::None) return 0;
    // The first member's ticket identifies the group even after that order moves.
    return state_.groups.try_emplace({group.kind, group.name}, place).first->second;
}

void Machine::leave(const Group& group, Ticket team, const Round* round) {
    if (!team) return;
    for (const auto& order : orders())
        if (order.team == team) return;
    for (const auto& lot : lots())
        for (const auto& x : lot.exits)
            if (x.team == team) return;
    // Collected plain orders live in the queue until their turn. An exit
    // counts only on its lot, never a second time for its collected price.
    if (round) {
        for (const auto* list : {&round->turn, &round->later})
            for (const auto& due : *list)
                if (!due.exit && due.order.steps && due.order.team == team) return;
    }
    // A late fill frees the name even if a newer group has claimed it.
    state_.groups.erase({group.kind, group.name});
}

void Machine::sleep_exits(Lot& lot, const Round* round) {
    for (auto& x : lot.exits) {
        x.asleep = true;
        for (auto& price : x.work) price.reservation.reset();
        leave(x.terms.group, std::exchange(x.team, 0), round);
    }
}

bool Price::reached(Side side, double price, double tick) const {
    if (kind == Market) return true;
    return internal::PriceGrid::reached(order_action::tick_index(price, tick),
        order_action::tick_index(level, tick), reached_above(side));
}

Machine::Machine(Market market, Rank rank, Money* money, CallSteps call_steps,
                 std::optional<PriceSteps> declared)
    : market_(market), rank_(std::move(rank)), money_(money), call_steps_(std::move(call_steps)) {
    check(std::isfinite(market.step) && market.step > 0,
          "Market::step", "a finite number above 0", market.step);
    check(internal::PriceGrid{market.tick}.active(),
          "Market::tick", "a finite number above 0", market.tick);
    check(std::isfinite(market.unit) && market.unit >= 0 && market.unit <= market.tick,
          "Market::unit", "a finite price step from zero through the tick", market.unit);
    grid_ = declared.value_or(PriceSteps{market.unit});
    const auto distance = [&](const char* name, double value) {
        check(std::isfinite(value) && value >= 0
              && value == std::round(value / market.tick) * market.tick,
              name, "a finite, nonnegative whole number of ticks", value);
    };
    distance("Market::slippage", market.slippage);
    distance("Market::through", market.through);
    check(static_cast<bool>(rank_), "Rank", "a callable function", static_cast<bool>(rank_));
}

void Machine::restore(State state) {
    // Replaying first appearances puts each split before the same new id.
    // Only a repeat after the last insertion can have split the table again.
    const auto saved = state.name_places;
    Names names;
    names.nodes.reserve(state.seen.size());
    for (std::size_t i = 0; i < state.seen.size(); ++i) {
        names.lookup(state);
        names.add(state);
        if (i >= state.seen_at.size()) state.seen_at.insert_or_assign(state.seen[i], i);
    }
    while (names.places.size() < saved) names.grow(state);
    names_ = std::move(names);
    state_ = std::move(state);
}

double Machine::mark(double price) const {
    return order_action::nearest_tick(price, market_.tick, 0).mark;
}

Price Machine::trigger(Price price, Side side) const {
    if (price.kind == Price::Limit) {
        const double tick = market_.tick;
        price.level = order_action::limit_tick(order_action::tick_index(price.level, tick),
            sign(side), order_action::tick_index(market_.through, tick)) * tick;
    }
    return price;
}

OrderSize Machine::cut(double units) const {
    check_amount("units", units);
    return {units, order_action::whole_steps(units, market_.step)};
}

Steps OrderSize::clipped(std::optional<Steps> room) const {
    // Even an unrepresentably large request can fit after clipping.
    if (room && (!steps || *steps > *room)) return std::max<Steps>(0, *room);
    if (!steps) throw StepCountOverflow(units);
    return *steps;
}

Steps Machine::amount(const QuantityIntent& wish, Steps basis) const {
    if (wish.kind() == QuantityIntent::Kind::Units) return cut(wish.units()).clipped();
    if (wish.kind() == QuantityIntent::Kind::All) return basis;
    const auto share = static_cast<long double>(basis) * wish.numerator() / wish.denominator();
    return std::max<Steps>(1, static_cast<Steps>(share));
}

Steps Machine::held() const { return balance(lots()); }

Steps Machine::projected() const { return balance(book()); }

void Machine::reset_book() {
    // A calculation that sent nothing can reuse the lots already in order.
    if (std::equal(state_.book.begin(), state_.book.end(), lots().begin(), lots().end(),
                   [](const BookLot& row, const Lot& lot) {
                       return lot.steps && row.lot == lot.number && row.steps == lot.steps
                           && row.id == lot.id;
                   })) return;
    state_.book.clear();
    for (const auto& lot : lots())
        if (lot.steps) state_.book.push_back({lot.id, lot.steps, lot.number});
}

Steps Machine::waiting() const {
    Steps total = 0;
    for (const auto& order : orders())
        if (order.margin) total += order.steps;
    return total;
}

void Machine::update(Due due, Steps direction) {
    check(due.steps >= 0, "Due::steps", "at least 0", due.steps);
    if (due.steps > 0 && due.highest)
        check(!std::isnan(*due.highest), "Due::highest", "a number other than NaN", *due.highest);
    auto& orders = state_.orders;
    // An unissued call has only an amount. Once issued, it keeps its
    // place until collection.
    if (due.steps && !due.sent) {
        Steps left = due.steps;
        for (auto& order : orders) {
            if (!order.margin) continue;
            order.steps = reserve(left, order.steps);
            if (awaiting_number(order)) order.terms.highest = due.highest;
        }
        if (!left) {
            erase_if(orders, [](const Order& o) { return o.margin && !o.steps; });
            return;
        }
    }
    erase_if(orders, [&](const Order& o) {
        if (!o.margin) return false;
        end_cover(o.place);
        return true;
    });
    if (!due.steps) return;
    // A fill records one shortage, without spending or splitting it.
    Order call;
    call.margin = true;
    call.side = direction > 0 ? Side::Sell : Side::Buy;
    call.steps = due.steps;
    call.terms.highest = due.highest;
    call.place = ++state_.tail;
    orders.push_back(std::move(call));
}

void Machine::booked(const Booked& lot) {
    // A fill can take the last lot before opening another. In between
    // there is no book to cap a new order against. A covered fill also
    // leaves the quantity of an earlier order alone.
    const auto due = money_->booked(lot, waiting());
    update(due, lot.steps);
}

// A shortage found while booking becomes an order only at
// the halt look or at collection.
void Machine::issue_waiting_call() {
    const auto pending = std::find_if(state_.orders.begin(), state_.orders.end(),
        [](const Order& o) { return o.margin && awaiting_number(o); });
    if (pending == state_.orders.end()) return;
    const Steps position = held();
    if (!position) {
        state_.orders.erase(pending);
        return;
    }
    auto& order = *pending;
    order.steps = std::min(order.steps, std::abs(position));
    order.side = position > 0 ? Side::Sell : Side::Buy;
    // Issuing the order puts every exit to sleep.
    for (auto& lot : state_.lots) sleep_exits(lot);
    const auto number = state_.margin_calls++;
    order.terms.lot_id = money_ ? money_->margin_call_id(number) : std::to_string(number);
    reset_book();
    if (order.terms.highest) return;
    // Without a price cap the call is an immediate close of its size on
    // every lot, sent by the account. The order only holds back the exits
    // until its turn. Each trades by the place a look last gave it.
    Cover call{order.terms, {},
               QuantityIntent::units(order_action::step_units(order.steps, market_.step)),
               {{Price::Market}}, false, order.place};
    call.terms.from = From::ThisPoint;
    Round round{mark(state_.here), state_.here};
    for (auto* lot : ranked({})) attach(*lot, call, round, false);
    keep_cover(std::move(call), state_.cover.end());
}

void Machine::look(double price) {
    check_finite("price", price);
    if (!money_) return;
    const Steps position = held();
    auto due = money_->look(mark(price), waiting());
    if (due.close) {
        account_close(std::move(*due.close));
        return; // The account close replaces any waiting or new margin call.
    }
    update(due, position);
    issue_waiting_call();
}

// Send at the account look and
// take the order in the second round, even with a calculation between.
void Machine::account_close(Instruction terms) {
    const auto position = held();
    const auto units = std::abs(position);
    if (!units) return;
    update({units, std::numeric_limits<double>::infinity(), true}, position);
    auto& order = state_.orders.back();
    order.terms = std::move(terms);
    order.close = Scope{};
    closing_order(order.place);
    reset_book();
    for (auto& lot : state_.lots) sleep_exits(lot);
}

void Machine::take_call(Round& round) {
    // Collect the whole call before its first fill can send another.
    issue_waiting_call();
    const auto found = std::find_if(state_.orders.begin(), state_.orders.end(),
                                    [](const Order& o) { return o.margin; });
    if (found == state_.orders.end()) return;
    Order call = std::move(*found);
    state_.orders.erase(found);
    if (call.close) {
        if (lots().empty()) return;
        call.steps = std::abs(held());
        call.side = exit_side(lots().front());
        call.margin = false; // the caller's close keeps its own fill reason
    } else if (!call.terms.highest) {
        for (const auto& lot : lots())
            for (const auto& x : lot.exits)
                if (x.cover == call.place) collect(lot, x, round, false);
        return;
    }
    round.later.push_back({std::move(call), 0, 0});
}

void Machine::start() {
    reset_book();
    for (auto& order : state_.orders)
        if (order.price.kind != Price::Market) order.first_leg = Passage::Continuous;
}

void Machine::rest_limits() {
    for (auto& lot : state_.lots)
        for (auto& exit : lot.exits)
            for (auto& work : exit.work)
                if (work.kind == Price::Limit && working(work) && !exit.asleep)
                    work.first_leg = Passage::Continuous;
}

std::vector<Order>::iterator Machine::previous(Ticket ticket) {
    return std::find_if(state_.orders.begin(), state_.orders.end(),
                        [ticket](const Order& old) { return !old.margin && old.place == ticket; });
}

std::vector<Outcome> Machine::refuse(Ticket ticket, const std::string& key) {
    std::vector<Outcome> result{{What::Refused, key, 0, 0, Why::None, state_.here}};
    const auto old = previous(ticket);
    if (old != state_.orders.end()) {
        leave(old->terms.group, std::exchange(old->team, 0));
        state_.orders.erase(old);
    }
    return result;
}

Machine::Quote Machine::closing(Instruction terms, Scope scope, QuantityIntent wish) {
    check_reduction(terms, wish);
    terms.group.kind = Group::None;
    Steps held = 0;
    std::size_t count = 0;
    for (auto& lot : state_.lots) {
        if (!scope.includes(lot.id)) continue;
        sleep_exits(lot);
        held += lot.steps;
        ++count;
    }
    // An accepted close that names an id looks it up at the call.
    if (count && !scope.id.empty()) remember(scope.id);
    const auto side = held > 0 ? Side::Sell : Side::Buy;
    if (!held || book().size() < count)
        return {{std::move(terms), side, 0, {}, std::move(scope)}, Why::NothingToCover};
    const Steps have = std::abs(held);
    const Steps steps = std::min({amount(wish, have), have, -sign(side) * reducible(terms)});
    return {{std::move(terms), side, std::max<Steps>(0, steps), {}, std::move(scope)}};
}

void Machine::play(const Order& order, Steps change, Ticket owner, const Round* round) {
    const Steps rest = spend(state_.book, change, [&](const BookLot& lot) {
        if (owner) return lot.lot == owner;
        return !order.close || order.close->includes(lot.id);
    }, [&](const BookLot& spent, Steps) {
        if (!spent.lot) return;
        const auto found = std::find_if(state_.lots.begin(), state_.lots.end(),
            [&](const Lot& lot) { return lot.number == spent.lot; });
        if (found != state_.lots.end()) sleep_exits(*found, round);
    });
    erase_if(state_.book, [](const BookLot& lot) { return !lot.steps; });
    if (rest) state_.book.push_back({order.terms.lot_id, rest, 0});
}

void Machine::withdrawn(const Cover& cover, std::vector<Outcome>& result) {
    result.push_back({What::Cancelled, cover.terms.key, 0, 0, Why::Withdrawn, state_.here});
}

void Machine::withdrawn(const Exit& exit, std::vector<Outcome>& result) {
    result.push_back({What::Cancelled, exit.terms.key, 0, 0, Why::Withdrawn, state_.here});
}

struct Machine::Withdrawals {
    std::vector<Outcome>& result;
    double here;
    const Order* replaced = nullptr; // already has its own outcome

    void order(const Order& order) {
        if (&order != replaced)
            result.push_back({What::Cancelled, order.terms.key, 0, 0, Why::Withdrawn, here});
    }
};

bool Machine::member(Address target, const Order& old, const Order& next) {
    return target.owns(old, next) && old.price.kind == next.price.kind
        && (next.price.kind == Price::Market || old.terms.group.kind == next.terms.group.kind)
        && old.terms.group.name == next.terms.group.name;
}

Machine::Quote Machine::quote(Instruction terms, Side side, Steps steps, Price price,
                              std::optional<std::size_t> cap, Address target) {
    return quote(std::move(terms), side, OrderSize{0, steps}, price, cap, target, {});
}

Machine::Quote Machine::quote(Instruction terms, Side side, OrderSize size, Price price,
                              std::optional<std::size_t> cap, Address target, std::optional<Steps> room) {
    check_order(terms, size.steps.value_or(0), price);
    if (price.kind == Price::Market) terms.group.kind = Group::None;
    Order next{std::move(terms), side, 0,
               on_tick(price, side, market_.tick, grid_),
               cap ? Order::Target{Order::Entry{}} : Order::Target{Order::Plain{}}};
    const auto old = previous(target.place);
    const bool same_member = old != state_.orders.end() && member(target, *old, next);
    const Steps on_side = cap ? projected() * sign(next.side) : 0;
    const Steps to_close = std::max<Steps>(0, -on_side);
    // Only an increase needs room. The working order includes what it would close.
    if (room && same_member && old->side == side) {
        const Steps opening = std::max<Steps>(0, old->steps - to_close);
        const Steps max_increase = std::numeric_limits<Steps>::max() - to_close - opening;
        *room = opening + std::clamp<Steps>(*room, 0, max_increase);
    }
    const Steps own = size.clipped(room);
    next.steps = own + to_close;
    if (old != state_.orders.end() && !old->close && old->side != next.side)
        return {std::move(next), Why::DirectionChange};
    Why why = Why::NoUnits;
    if (money_) {
        const auto answer = money_->asked({cap.has_value(), next.side, own, next.steps,
                                           next.price, held(), mark(state_.here)});
        check(answer.units >= 0, "Allowed::units", "at least 0", answer.units);
        check(!std::isnan(answer.highest), "Allowed::highest", "a number other than NaN",
              answer.highest);
        if (answer.refused) why = Why::Money;
        next.steps = answer.refused ? 0 : answer.units;
        next.terms.highest = answer.highest;
    }
    const bool correction = same_member && next.price.kind == Price::Market;
    if (on_side > 0 && book().size() >= *cap && !correction) {
        if (next.steps) why = Why::EntryLimit;
        next.steps = 0;
    }
    if (next.steps) why = Why::None;
    return {std::move(next), why};
}

std::vector<Outcome> Machine::place(Quote next, Ticket replace) {
    return submit(std::move(next), {replace, 0}, 0);
}

std::vector<Outcome> Machine::replace(Ticket ticket, Quote next) {
    return place(std::move(next), ticket);
}

std::vector<Outcome> Machine::amend(Address target, Quote next) {
    const auto old = previous(target.place);
    check(old != state_.orders.end(), "ticket", "a working order", target.place);
    // With no allowance and no granted units, new terms cannot replace
    // the order. Ownership and the admission result decide what stays.
    if (!member(target, *old, next.order) && (next.order.steps || call_steps()))
        return replace(target.place, std::move(next));
    const Ticket continuing = next.order.steps ? target.place : 0;
    return submit(std::move(next), target, continuing);
}

std::vector<Outcome> Machine::submit(Quote quote, Address target, Ticket continuing) {
    auto& orders = state_.orders;
    auto& next = quote.order;
    const auto why = quote.why;
    const Ticket before = target.place;
    const auto old = previous(before);
    const bool found = old != orders.end();
    check(found == (before != 0), "ticket", "a working order or zero", before);
    const bool amend = found && target.owns(*old, next);
    if (next.close && !next.steps)
        return {{why == Why::None ? What::Nothing : What::Refused,
                 next.terms.key, before, before, why, state_.here}};
    if (why == Why::DirectionChange || (amend && why == Why::Money))
        return {{What::Refused, next.terms.key, before, before, why, state_.here}};
    const bool correction = amend && next.price.kind == Price::Market;
    // At the same price, the first call sets a new order's place and
    // the last sets its size. Once it rests, the size must match too.
    if (amend && next.steps && old->price.level == next.price.level
        && old->price.limit == next.price.limit
        && (old->steps == next.steps || (!correction && old->first_leg == Passage::Jump))) {
        old->terms = std::move(next.terms);
        old->side = next.side;
        old->steps = next.steps;
        return {{correction ? What::Corrected : What::Kept, old->terms.key,
                 before, before, Why::None, state_.here}};
    }
    if (next.steps && next.price.kind == Price::Market) {
        // A correction changes the magnitude already played, irrespective
        // of side. Replacing an order never undoes its earlier play.
        play(next, correction ? next.steps - old->steps : sign(next.side) * next.steps);
        if (correction) next.close = old->close; // the fill still starts in the first scope
    }
    std::vector<Outcome> result;
    if (next.steps) {
        const auto what = correction ? What::Corrected : found ? What::Replaced : What::Placed;
        result.push_back({what, next.terms.key, 0, before, Why::None, state_.here});
    } else {
        const auto what = found && why == Why::NoUnits ? What::Cancelled : What::Refused;
        result.push_back({what, next.terms.key, 0, 0, why, state_.here});
    }
    if (found) displace(old, continuing, result);
    if (!next.steps) return result;
    next.place = ++state_.tail;
    next.team = join(next.terms.group, next.place);
    result.front().place = next.place;
    orders.push_back(std::move(next));
    return result;
}

void Machine::displace(std::vector<Order>::iterator old, Ticket continuing,
                       std::vector<Outcome>& result) {
    if (old->team && old->terms.group.kind == Group::Cancel && !continuing) {
        const auto group = old->terms.group;
        Withdrawals withdrawals{result, state_.here, &*old};
        act(group, nullptr, nullptr, &withdrawals);
    } else {
        leave(old->terms.group, std::exchange(old->team, 0));
        state_.orders.erase(old);
    }
}

// The filling order has already left the queue. Only working members
// participate; a call that covers future lots is not itself an order.
bool Machine::act(const Group& group, const Turn* filled, Round* round, Withdrawals* withdrawals) {
    if (filled ? !filled->order.team : group.kind != Group::Cancel) return false;
    const auto belongs = [&](const auto& item) {
        return item.team && (filled ? item.team == filled->order.team : item.terms.group == group);
    };
    const auto withdraw = [&](Side side) {
        return group.kind == Group::Cancel || side != filled->order.side;
    };
    // Plain orders have left the book of orders. A collected exit
    // still answers to its group only while it works on its lot.
    const auto withdraw_turns = [&](Ticket exit) {
        if (!round) return;
        for (auto* list : {&round->turn, &round->later})
            for (auto& due : *list)
                if (due.exit == exit && belongs(due.order) && withdraw(due.order.side))
                    due.order.steps = 0;
    };
    withdraw_turns(0);
    struct Survivor { bool own; Ticket first; Ticket* place; };
    std::vector<Survivor> queue;
    const auto lower = [&](Steps& steps, Side side) {
        steps -= withdraw(side) ? steps : std::min(steps, filled->order.steps);
    };
    for (auto& order : state_.orders) {
        if (!belongs(order)) continue;
        lower(order.steps, order.side);
        order.armed = false;
        if (order.steps) queue.push_back({false, order.place, &order.place});
        else if (withdrawals) withdrawals->order(order);
    }
    for (auto& lot : state_.lots) {
        for (auto& x : lot.exits) {
            if (!belongs(x)) continue;
            if (round && round->collected.count(x.number)) withdraw_turns(x.number);
            if (group.kind == Group::Cancel) {
                if (withdrawals) withdrawn(x, withdrawals->result);
                continue;
            }
            Ticket first = x.work.front().place;
            for (auto& work : x.work) {
                first = std::min(first, work.place);
                if (!work.steps) continue;
                lower(work.steps, exit_side(lot));
                round->reduced.emplace(x.number, work.kind);
            }
            if (std::none_of(x.work.begin(), x.work.end(), working)) {
                x.team = 0; // leave below frees the name after all reductions
                continue;
            }
            for (auto& work : x.work)
                queue.push_back({lot.number == filled->owner, first, &work.place});
        }
        if (group.kind == Group::Cancel)
            erase_if(lot.exits, belongs);
    }
    // An exit takes its turn by its oldest leg. Keep its legs together,
    // and put the neighbours of the filling exit last.
    std::stable_sort(queue.begin(), queue.end(), [](const Survivor& a, const Survivor& b) {
        return std::tie(a.own, a.first) < std::tie(b.own, b.first);
    });
    for (const auto& member : queue) {
        const auto old = std::exchange(*member.place, ++state_.tail);
        // A reduction changes the turn, not where the price was met.
        if (round->met.erase(old)) round->met.insert(*member.place);
        requeued(old, *member.place);
    }
    const bool removed = erase_if(state_.orders, [&](const Order& order) {
        return belongs(order) && !order.steps;
    });
    if (filled) leave(group, filled->order.team, round);
    else state_.groups.erase({group.kind, group.name});
    return removed;
}

std::vector<Outcome> Machine::cancel(const std::set<Ticket>& tickets) {
    std::vector<Outcome> result;
    Withdrawals withdrawals{result, state_.here};
    std::vector<std::pair<Group, Ticket>> groups;
    const auto matches = [&](const auto& item, Ticket ticket) {
        if (!tickets.count(ticket)) return false;
        if (item.team) groups.emplace_back(item.terms.group, item.team);
        return true;
    };
    bool removed = erase_if(state_.orders, [&](const Order& o) {
        if (o.margin || !matches(o, o.place)) return false;
        withdrawals.order(o);
        return true;
    });
    removed |= erase_if(state_.cover, [&](const Cover& c) {
        if (!tickets.count(c.number) || queued(c)) return false;
        withdrawn(c, result);
        return true;
    });
    // A call can end while its orders on other lots keep working.
    // Withdrawing those alone does not undo earlier plays.
    for (auto& lot : state_.lots) {
        erase_if(lot.exits, [&](const Exit& x) {
            const bool take = matches(x, x.number);
            if (take) withdrawn(x, result);
            return take;
        });
    }
    for (const auto& [group, team] : groups) {
        if (group.kind == Group::Cancel) removed |= act(group, nullptr, nullptr, &withdrawals);
        else leave(group, team);
    }
    Round round{mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    for (auto* lot : ranked({})) review(*lot, round, round.price);
    if (removed) reset_book();
    return result;
}

std::vector<Outcome> Machine::cancel_all() {
    std::vector<Outcome> result;
    Withdrawals withdrawals{result, state_.here};
    for (const auto& order : orders()) {
        if (!order.margin) withdrawals.order(order);
        else end_cover(order.place);
    }
    // Only the account's compulsory close has a scope in the margin slot.
    erase_if(state_.orders, [](const Order& o) { return !o.margin || !o.close; });
    for (const auto& c : cover()) withdrawn(c, result);
    state_.cover.clear();
    state_.groups.clear();
    for (auto& lot : state_.lots) {
        for (const auto& x : lot.exits) withdrawn(x, result);
        lot.exits.clear();
    }
    reset_book();
    return result;
}

std::vector<Lot*> Machine::ranked(const Scope& scope) {
    std::vector<Lot*> selected;
    for (auto& lot : state_.lots)
        if (scope.includes(lot.id)) selected.push_back(&lot);
    if (scope.id.empty() && selected.size() > 1) {
        const auto count = state_.seen.size();
        const auto span = State::first_places * std::max<std::size_t>(count, 1);
        using Position = std::pair<std::size_t, std::size_t>;
        std::vector<std::pair<Position, Lot*>> ranks;
        ranks.reserve(selected.size());
        for (auto* lot : selected) {
            const auto at = state_.seen_at.find(lot->id);
            const auto* node = at == state_.seen_at.end() ? nullptr : &names_.nodes[at->second];
            const auto younger = node ? count - 1 - at->second : count;
            const auto hash = node ? node->hash : name_hash(lot->id);
            const auto split = hash & (state_.name_places - State::first_places);
            auto base = rank_(lot->id, count, younger) % span;
            if (node && node->order != at->second)
                base = base - base % count + (count - 1 - node->order);
            ranks.emplace_back(Position{split, base}, lot);
        }
        std::stable_sort(ranks.begin(), ranks.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        for (std::size_t i = 0; i < ranks.size(); ++i) selected[i] = ranks[i].second;
    }
    return selected;
}

// A start has one halt per place in its call. On removal the younger
// trails take the marks of their predecessors, in trail order.
void Machine::release_start(Ticket cover, const TrailState& old, Ticket kept) {
    if (!old.place || old.place == kept) return;
    std::map<Ticket, TrailState::Halt*> younger;
    for (auto& lot : state_.lots)
        for (auto& x : lot.exits)
            if (x.cover == cover && x.trail.start == old.start && x.trail.place > old.place)
                younger.emplace(x.trail.place, &x.trail.halt);
    auto mark = old.halt;
    for (const auto& item : younger) std::swap(*item.second, mark);
}

What Machine::make(Lot& lot, Exit& x, Round& round, double at, Steps wanted, Steps units,
                   Ticket target, const Cover* terms) {
    const auto& instruction = terms ? terms->terms : x.terms;
    const auto& legs = terms ? terms->legs : x.legs;
    const auto old = x.trail;
    // A new claim sees the price that gave it units. An existing
    // claim made anew between looks waits for the next one.
    const auto now = !old.place || round.visit == Visit::Calculation
                   ? std::optional{at} : std::nullopt;
    auto next = old;
    auto work = resolve(lot, legs, market_, round.chart, grid_,
                        money_ ? money_->exit_level() : nullptr, next, wanted, state_.tail, now);
    release_start(x.cover, old, next.place);
    x.trail = next;
    if (money_ && next.best && (!old.best || old.place != next.place))
        money_->activated(instruction, next.place, next.trigger(), *next.best, exit_side(lot), units, lot.number);
    if (terms) attached(x.number, terms->number);
    bool kept = work.size() == x.work.size();
    for (auto& p : work) {
        // Only an awake exit can reuse a priced leg of the same kind and group.
        const auto prev = std::find_if(x.work.begin(), x.work.end(),
            [&](const Working& w) { return w.kind == p.kind; });
        const bool same = !x.asleep && prev != x.work.end() && x.terms.group == instruction.group;
        p.client_terms = legs[p.leg].client_terms;
        p.steps = units;
        if (units && p.level) p.valuation = Grant{p.level, units, p.client_terms};
        p.reservation = p.valuation;
        // Compare the grant recorded before the group cut.
        if (same && p.valuation && prev->reservation == p.valuation
            && (target == x.number || x.made == wanted || x.made != units)) {
            p.reservation = prev->reservation;
            p.place = prev->place;
            p.first_leg = prev->first_leg;
            p.steps = prev->steps;
            if (Grant{prev->level, prev->steps, prev->client_terms} == *p.valuation) {
                priced(x.number, p);
            } else {
                p.level = prev->level;
                p.leg = prev->leg;
                p.client_terms = prev->client_terms;
            }
            continue;
        }
        // A cut has already assigned this price its size and turn.
        if (target != x.number && !x.asleep && prev != x.work.end()
            && round.reduced.count({x.number, p.kind})
            && (!prev->steps || (x.made == wanted && units == wanted))) {
            p.place = prev->place;
            p.first_leg = prev->first_leg;
            p.steps = prev->steps;
        } else {
            const bool retain = same && Grant{prev->level, prev->steps} == Grant{p.level, units};
            const Ticket accepted = terms && x.work.empty() && money_
                ? money_->pending_ticket(lot.number, terms->number, p.leg) : 0;
            p.place = retain ? prev->place : accepted ? accepted : ++state_.tail;
            if (p.kind == Price::Limit) p.first_leg = retain ? prev->first_leg : round.passage();
            if (same && !prev->steps && prev->reservation && p.valuation)
                p.reservation = prev->reservation;
            kept &= retain;
        }
        priced(x.number, p);
    }
    // A claim can outlive every order in the group.
    const auto member = std::find_if(work.begin(), work.end(), working);
    if (x.team && (member == work.end() || !(x.terms.group == instruction.group)))
        leave(x.terms.group, std::exchange(x.team, 0), &round);
    if (member != work.end() && !x.team) x.team = join(instruction.group, member->place);
    if (terms) {
        x.terms = instruction;
        x.legs = legs;
        x.cover = terms->number;
        x.scope = terms->scope;
    }
    x.work = std::move(work);
    x.made = units;
    x.asleep = false;
    if (round.visit == Visit::OnTheWay) round.made.insert(x.number);
    return kept ? What::Kept : What::Replaced;
}

What Machine::review(Lot& lot, Round& round, double at, Exit* target, const Cover* terms, bool birth) {
    What result = What::Nothing;
    const auto side = exit_side(lot);
    Steps left = std::abs(lot.steps);
    for (auto& x : lot.exits) {
        const Steps wanted = reserve(left, x.plan);
        const bool selected = &x == target;
        if (birth && !selected) continue;
        const auto* next = selected ? terms : nullptr;
        const bool market = at_market(next ? next->legs : x.legs);
        const Steps old = x.work.empty() ? 0 : x.work.front().steps;
        const bool fresh = x.asleep || (market && (selected || !old));
        // Compare with the claim before the book limits the grant.
        const bool changed = x.made != wanted
            || ((x.trail.price || x.trail.distance) && (x.trail.place != 0) != (wanted != 0));
        const auto revalued = [](const Working& price) {
            return price.reservation && !(price.reservation == price.valuation);
        };
        if (!fresh && !selected && !changed
            && std::none_of(x.work.begin(), x.work.end(), revalued)) continue;
        if (fresh && round.collected.count(x.number)) round.collected[x.number] = false;
        const Steps units = std::min(wanted, std::max<Steps>(0,
            -sign(side) * reducible(next ? next->terms : x.terms)));
        const auto made = make(lot, x, round, at, wanted, units, target ? target->number : 0, next);
        if (selected) result = made;
        if (market && units) {
            const Steps change = fresh ? sign(side) * units : units - old;
            play({x.terms, side, units, {}, {}, x.work.front().place, false}, change, lot.number, &round);
            x.asleep = false;
        }
    }
    return result;
}

What Machine::attach(Lot& lot, const Cover& cover, Round& round, bool birth, Ticket replace) {
    auto& exits = lot.exits;
    auto it = std::find_if(exits.begin(), exits.end(),
        [replace](const Exit& x) { return x.number == replace; });
    const bool found = it != exits.end();
    if (!found) {
        if (!birth && is_close(cover.legs))
            it = std::find_if(exits.begin(), exits.end(), [](const Exit& x) { return !is_close(x.legs); });
        it = exits.emplace(it);
        // The reservation can use its first accepted leg's ticket. It
        // needs no extra queue position just to bind the opening.
        if (birth && money_) {
            for (std::size_t i = 0; i < cover.legs.size() && !it->number; ++i)
                it->number = money_->pending_ticket(lot.number, cover.number, i);
        }
        if (!it->number) it->number = ++state_.tail;
    }
    // The plan reserves units even when there is no price to trade at.
    it->plan = amount(cover.wish, lot.size);
    if (!birth) {
        const auto made = review(lot, round, round.price, &*it, &cover);
        return found ? made : What::Placed;
    }
    // Distances start at the booked price. A due child joins this round.
    review(lot, round, lot.opened_at, &*it, &cover, true);
    collect(lot, *it, round, false);
    return What::Placed;
}

bool Machine::has_exit_target(const Scope& scope) const {
    // With no lot in scope, only a working opening can carry the exit.
    return std::any_of(lots().begin(), lots().end(),
                       [&](const Lot& lot) { return scope.includes(lot.id); })
        || std::any_of(orders().begin(), orders().end(), [&](const Order& order) {
               return !order.margin && !order.close && scope.includes(order.terms.lot_id);
           });
}

Outcome Machine::protect(Cover next, const Targets& targets) {
    return reserve_cover(std::move(next), 0, targets);
}

Outcome Machine::amend(Ticket ticket, Cover next, const Targets& targets) {
    return reserve_cover(std::move(next), ticket, targets);
}

Outcome Machine::close_lots(Ticket ticket, Cover next, const Targets& targets) {
    if (std::none_of(lots().begin(), lots().end(),
                     [&](const Lot& lot) { return next.scope.includes(lot.id); })) {
        check_reduction(next.terms, next.wish);
        return {What::Nothing, next.terms.key, 0, 0, Why::None, state_.here};
    }
    return ticket ? amend(ticket, std::move(next), targets) : protect(std::move(next), targets);
}

Outcome Machine::reserve_cover(Cover next, Ticket replace, const Targets& targets) {
    Outcome result{What::Nothing, next.terms.key, 0, 0, Why::None, state_.here};
    if (!has_exit_target(next.scope)) return result;
    check_reduction(next.terms, next.wish);
    const auto project = money_ ? money_->exit_level() : nullptr;
    for (auto& leg : next.legs) {
        check(leg.kind != Price::StopLimit, "Leg::kind", "Market, Limit, Stop or Trail", leg.kind);
        if (leg.from_opening)
            leg.level = std::isfinite(leg.level) ? leg.level : std::numeric_limits<double>::quiet_NaN();
        else if (!project && leg.kind != Price::Market)
            check_finite("Leg::level", leg.level);
        if (leg.kind == Price::Trail && !std::isnan(leg.offset)) check_amount("Leg::offset", leg.offset);
    }
    const auto mine = ranked(next.scope);
    if (at_market(next.legs)) {
        next.terms.group = {};
        for (auto* lot : mine) sleep_exits(*lot);
    }
    // An accepted exit that names an id puts it in the table at the call.
    if (!next.scope.id.empty()) remember(next.scope.id);
    const auto old = std::find_if(state_.cover.begin(), state_.cover.end(), [replace](const Cover& c) {
        return c.number == replace;
    });
    next.waiting = mine.empty();
    next.number = ++state_.tail;
    reserved(replace, next.number);
    Round round{mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    auto& what = result.what;
    for (auto* lot : mine) {
        const auto target = targets.find(lot->number);
        if (target == targets.end()) continue;
        // An amendment never creates a new claim for a spent ticket.
        if (target->second && std::none_of(lot->exits.begin(), lot->exits.end(),
            [&](const Exit& x) { return x.number == target->second; })) continue;
        what = attach(*lot, next, round, false, target->second);
    }
    keep_cover(std::move(next), old);
    return result;
}

void Machine::keep_cover(Cover next, std::vector<Cover>::iterator old) {
    if (old == state_.cover.end()) state_.cover.push_back(std::move(next));
    else *old = std::move(next);
}

// A cover with an order's ticket waits for that order's turn. From then
// on it covers the position like any other.
bool Machine::queued(Ticket cover) const {
    return std::any_of(orders().begin(), orders().end(),
                       [&](const Order& order) { return order.place == cover; });
}

// A waiting call that is replaced or withdrawn takes its exits along.
void Machine::end_cover(Ticket place) {
    erase_if(state_.cover, [place](const Cover& c) { return c.number == place; });
    for (auto& lot : state_.lots)
        erase_if(lot.exits, [place](const Exit& x) { return x.cover == place; });
}

void Machine::open(const Fill& fill, Round& round) {
    Lot lot{fill.lot, fill.terms.lot_id, sign(fill.side) * fill.opened,
            fill.opened, fill.price, {}};
    reset_book();
    state_.book.push_back({lot.id, lot.steps, lot.number});
    remember(lot.id);
    // At birth a play can spend the lot without putting its neighbours to sleep.
    for (bool general : {false, true}) {
        for (bool close : {true, false}) {
            for (auto& c : state_.cover) {
                if (c.scope.id.empty() != general || !c.scope.includes(lot.id)
                    || is_close(c.legs) != close) continue;
                c.waiting = false;
                attach(lot, c, round, true);
            }
        }
    }
    state_.lots.push_back(std::move(lot));
}

Fill Machine::fill(const Turn& due, Round& round) {
    const auto& order = due.order;
    const auto working = order.working_price();
    const auto kind = working.kind;
    double price = round.booking(order, trigger(working, order.side));
    if (kind != Price::Limit) {
        price = mark(price + sign(order.side) * market_.slippage);
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
        price = internal::fixture_execution_value("slippage.fill", price);
#endif
        checked_slippage_fill_price(price);
    }
    // Each turn takes the whole working order, even when it spends several lots.
    Fill result{order.terms, order.side, order.steps, price, {}, 0, 0, due.owner, due.leg,
                order.margin, false, order.place, 0, working, 0, order.team};
    result.trigger = due.trigger;
    bool stands = false;
    if (due.exit) {
        for (auto& lot : state_.lots) {
            if (lot.number != due.owner) continue;
            erase_if(lot.exits, [&](const Exit& x) {
                if (x.number != due.exit) return false;
                // Taking the final lot can end the cover before delivery.
                // The reservation names its cover even when two scopes share a key.
                for (const auto& cover : state_.cover) {
                    if (cover.number != x.cover) continue;
                    if (cover.scope.id.empty()) result.general_cover = cover.number;
                    break;
                }
                stands = round.collected.at(x.number) && !x.asleep && x.made > 0;
                release_start(x.cover, x.trail);
                return true;
            });
            break;
        }
    }
    // The order is gone. A refusal leaves its play in the book and
    // spends nothing, even when part of the order could have closed a lot.
    if ((order.margin || round.at_print() || kind == Price::Stop)
        && order.terms.highest && price > *order.terms.highest) {
        result.left = order.steps;
        result.steps = 0;
        result.refused = true;
        // A refusal cancels peers but trades no units to reduce.
        if (order.terms.group.kind == Group::Cancel) act(order.terms.group, &due, &round);
        else leave(order.terms.group, order.team, &round);
        executed(result);
        return result;
    }
    act(order.terms.group, &due, &round);
    Ticket partial = 0; // Only the last cut can leave a lot to review.
    const Steps change = sign(order.side) * order.steps;
    const Steps rest = spend(state_.lots, change, [&](const Lot& lot) {
        if (due.owner) return lot.number == due.owner;
        return !order.close || order.close->includes(lot.id);
    }, [&](Lot& lot, Steps steps) {
        result.taken.push_back({lot.number, steps});
        if (!lot.steps) {
            remember(lot.id);
            for (auto& x : lot.exits) {
                release_start(x.cover, x.trail);
                leave(x.terms.group, std::exchange(x.team, 0), &round);
            }
            lot.exits.clear();
            // A named exit keeps its scope even after another
            // fill ended the call. Only spending its own lot ends its twin.
            const Ticket twin = due.exit && due.owner == lot.number && !order.close->id.empty()
                ? general_twin(order) : 0;
            erase_if(state_.cover, [&](const Cover& c) {
                if (!c.scope.id.empty()) return c.scope.id == lot.id;
                return twin && c.number == twin && !queued(c);
            });
            return;
        }
        // A later exit cannot take more from this lot under the same id.
        const auto matches = reduced(lot, order);
        if (due.exit && lot.number != due.owner) {
            const auto matched = [&](const Exit& x) { return matches.count(x.number) != 0; };
            for (auto& x : lot.exits)
                if (matched(x)) {
                    release_start(x.cover, x.trail);
                    leave(x.terms.group, std::exchange(x.team, 0), &round);
                }
            erase_if(lot.exits, matched);
        }
        // A standing exit spends its own reservation even if its group
        // took the working units to zero after collection.
        if (lot.number != due.owner || !stands) partial = lot.number;
    });
    if (money_ && !result.taken.empty())
        booked({result.taken.front().lot, rest - change, price, false,
                order.place, order.steps, result.taken});
    erase_if(state_.lots, [](const Lot& lot) { return !lot.steps; });
    if (partial) {
        for (auto& lot : state_.lots)
            if (lot.number == partial) review(lot, round, price);
    }
    if (lots().empty() && !result.taken.empty())
        erase_if(state_.cover, [](const Cover& c) { return !c.waiting; });
    if (rest) {
        result.opened = std::abs(rest);
        result.lot = order.place;
        open(result, round);
        for (const auto& exit : state_.lots.back().exits) {
            for (const auto& work : exit.work) {
                if (!work.steps || work.kind == Price::Market) continue;
                const auto& leg = exit.legs.at(work.leg);
                const auto level = leg.kind == Price::Trail ? exit.trail.start : work.level;
                if (level && std::isfinite(*level))
                    result.arms.push_back({exit.cover, work.leg, leg, *level, exit.terms.key, work.place});
            }
        }
        if (money_) booked({result.lot, rest, price, true, order.place, order.steps, {}});
    }
    round.reduced.clear();
    executed(result);
    if (money_) money_->traded(result);
    return result;
}

std::optional<double> Machine::next(double from, double to) const {
    check_finite("from", from);
    check_finite("to", to);
    from = mark(from);
    to = mark(to);
    std::optional<double> first;
    const auto consider = [&](Price price, Side side) {
        const auto due = trigger(price, side);
        // Shorten the move to the nearest crossing found so far.
        if (!due.reached(side, from, market_.tick)
            && due.reached(side, first.value_or(to), market_.tick))
            first = due.level;
    };
    for (const auto& order : orders()) consider(order.working_price(), order.side);
    for (const auto& lot : lots()) {
        const auto side = exit_side(lot);
        for (const auto& x : lot.exits) {
            const auto& trail = x.trail;
            if (trail.pending())
                consider({Price::Trail, trail.start}, to > from ? Side::Sell : Side::Buy);
            if (x.asleep) continue;
            for (const auto& p : x.work)
                if (p.steps && p.level) consider({p.kind, *p.level}, side);
        }
    }
    return first;
}

void Machine::begin_tick(double price) {
    ++state_.tick;
    state_.here = price;
}

std::vector<Fill> Machine::jump(double price) {
    check_finite("price", price);
    begin_tick(price);
    // A jump must reach the same distance as a move, but trades at the opening price.
    Round round{mark(price), price, From::NextPoint, Visit::Opening};
    take_call(round);
    return trade(std::move(round));
}

std::vector<Fill> Machine::point(double price, bool on_the_way) {
    return move_to(price, on_the_way ? Visit::OnTheWay : Visit::Point);
}

std::vector<Fill> Machine::extreme(double price) {
    return move_to(price, Visit::Extreme);
}

std::vector<Fill> Machine::move_to(double price, Visit visit) {
    check_finite("price", price);
    const double tick = mark(price);
    std::vector<Fill> fills;
    // A continuous move visits intervening starts. A jump does not.
    while (const auto level = next(state_.here, price)) {
        if ((*level == tick && visit != Visit::Extreme) || !start_at(*level)) break;
        for (auto& fill : between(*level)) fills.push_back(std::move(fill));
    }
    Round round{tick, visit == Visit::OnTheWay ? tick : price, From::NextPoint, visit};
    begin_tick(price);
    for (auto& fill : trade(std::move(round))) fills.push_back(std::move(fill));
    return fills;
}

std::vector<Fill> Machine::this_point() {
    return trade({mark(state_.here), state_.here, From::ThisPoint});
}

std::vector<Fill> Machine::immediate() {
    Round round{mark(state_.here), state_.here, From::ThisPoint, Visit::AfterClose};
    take_call(round);
    return rounds(round);
}

std::vector<Fill> Machine::margin_call(double price) {
    check_finite("price", price);
    // Only the exits made by these fills may follow the call here.
    Round round{mark(price), price};
    take_call(round);
    if (round.later.empty()) return {};
    round.after = state_.tail;
    return rounds(round);
}

bool Machine::advance(Lot& lot, Exit& x, Round& round, double print) {
    const auto best = next_best(lot, x.trail, print, round.price, market_.tick);
    if (!best) return false;
    if (money_ && !x.trail.best)
        money_->activated(x.terms, x.trail.place, x.trail.trigger(), *best, exit_side(lot), x.made, lot.number);
    x.trail.best = *best;
    review(lot, round, round.price, &x);
    return true;
}

bool Machine::trails(Round& round) {
    round.made.clear();
    const double print = round.chart;
    // Only a moving trail needs the original queue order preserved.
    const auto moves = [&](const Lot& lot) {
        return std::any_of(lot.exits.begin(), lot.exits.end(), [&](const Exit& exit) {
            return next_best(lot, exit.trail, print, round.price, market_.tick).has_value();
        });
    };
    if (std::none_of(lots().begin(), lots().end(), moves)) return false;
    std::vector<std::pair<Lot*, Exit*>> exits;
    for (auto& lot : state_.lots)
        for (auto& x : lot.exits)
            if (x.trail.place) exits.push_back({&lot, &x});
    std::sort(exits.begin(), exits.end(), [](const auto& a, const auto& b) {
        return a.second->trail.place < b.second->trail.place;
    });
    bool moved = false;
    for (const auto& [lot, x] : exits) {
        // On the way another trail can have remade this exit without
        // a look. Only a trail still waiting to start gets that look.
        if (x->trail.best && round.made.count(x->number)) continue;
        moved |= advance(*lot, *x, round, print);
    }
    return moved;
}

bool Machine::start_at(double tick) const {
    for (const auto& lot : lots())
        for (const auto& x : lot.exits)
            if (x.trail.pending() && x.trail.start == tick) return true;
    return false;
}

std::optional<double> Machine::stands(double tick) {
    std::optional<double> start;
    for (auto& lot : state_.lots) {
        for (auto& x : lot.exits) {
            auto& trail = x.trail;
            if (!trail.pending() || trail.start != tick) continue;
            start = tick;
            trail.halt = TrailState::Halt::Visited;
        }
    }
    return start;
}

// A reply stays at the same halt. On the way to the next print only
// a trail start gives the account a halt of its own.
void Machine::mark_arrival(const Round& round) {
    if (money_ && round.from == From::NextPoint
        && (round.visit != Visit::OnTheWay || start_at(round.price)))
        money_->arrive(round.price);
}

std::vector<Fill> Machine::trade(Round round) {
    mark_arrival(round);
    if (round.from == From::ThisPoint) trails(round);
    auto fills = rounds(round);
    const auto start = stands(round.price);
    if (round.visit == Visit::OnTheWay && !start) return fills;
    if (round.from == From::ThisPoint && std::none_of(fills.begin(), fills.end(),
        [](const Fill& fill) { return !fill.refused; })) return fills;
    if (trails(round))
        for (auto& fill : rounds(round)) fills.push_back(std::move(fill));
    return fills;
}

void Machine::drain(Round& round, std::vector<Fill>& fills) {
    for (auto& fill : rounds(round)) fills.push_back(std::move(fill));
}

void Machine::second(Round& round, std::vector<Fill>& fills) {
    take_call(round);
    drain(round, fills);
}

// Orders can remove a start. Decide whether the price is a halt
// after they trade and before the account can put exits to sleep.
bool Machine::steps(Round& round, std::vector<Fill>& fills) {
    mark_arrival(round);
    drain(round, fills);
    const auto start = stands(round.price);
    trails(round);
    look(round.price);
    return start.has_value();
}

// A start made at this price gets both rounds but no calculation.
void Machine::made_here(Round& round, std::vector<Fill>& fills) {
    while (start_at(round.price)) {
        steps(round, fills);
        second(round, fills);
    }
}

std::vector<Fill> Machine::halt(double price, Visit visit, const PriceLeg& leg) {
    check_finite("price", price);
    Round round{state_.here, state_.here, From::NextPoint, Visit::OnTheWay};
    round.leg = &leg;
    std::vector<Fill> fills;
    if (round.inside()) {
        // Continue from the first crossing. A trail start still gets
        // its look and reply. Keep any call it sends for the end.
        do {
            round.between(*this, fills);
            round.price = round.chart = next(state_.here, price).value_or(leg.to);
        } while (round.inside());
        if (start_at(leg.to)) round.between(*this, fills);
    }
    round.chart = price;
    round.visit = visit;
    begin_tick(price);
    // A carried call joins the opening round at its place in the queue.
    // A closing jump leaves it available to the calculation.
    if (visit == Visit::Opening) take_call(round);
    while (steps(round, fills)) second(round, fills);
    return fills;
}

std::vector<Fill> Machine::reply() {
    Round round{mark(state_.here), state_.here};
    std::vector<Fill> fills;
    second(round, fills);
    made_here(round, fills);
    return fills;
}

std::vector<Fill> Machine::between(double price, const PriceLeg* leg) {
    Round round{price, price, From::NextPoint, Visit::OnTheWay};
    round.leg = leg;
    std::vector<Fill> fills;
    round.between(*this, fills);
    return fills;
}

void Machine::closing_look() {
    Round round{mark(state_.here), state_.here};
    look(round.price);
    trails(round);
}

std::vector<Fill> Machine::on_close() {
    Round round{mark(state_.here), state_.here, From::NextPoint, Visit::AfterClose};
    std::vector<Fill> fills;
    second(round, fills);
    made_here(round, fills);
    // The final look moves stops for the next opening.
    trails(round);
    look(round.price);
    return fills;
}

void Machine::collect(const Lot& lot, const Exit& x, Round& round, bool limits) {
    if (x.asleep || !round.eligible(x.terms) || round.collected.count(x.number)) return;
    const auto side = exit_side(lot);
    for (const auto& p : x.work) {
        if (!p.steps || !p.level || p.place <= round.after || (p.kind == Price::Limit) != limits)
            continue;
        const Price price{p.kind, *p.level};
        if (!round.met.count(p.place)
            && !trigger(price, side).reached(side, round.price, market_.tick)) continue;
        // An exit of a waiting call trades at the call's turn.
        if (queued(x.cover)) return;
        Order order{x.terms, side, p.steps, price, x.scope, p.place, false};
        order.first_leg = p.first_leg;
        order.margin = is_account_call(x.terms);
        order.team = x.team;
        collected(x, p);
        round.later.push_back({std::move(order), lot.number, x.number, p.leg});
        if (x.legs[p.leg].kind == Price::Trail) round.later.back().trigger = x.trail.trigger();
        if (!limits) round.collected.emplace(x.number, true);
    }
}

std::vector<Fill> Machine::rounds(Round& round) {
    const auto reached_at_point = [&](const Order& order) {
        return trigger(order.working_price(), order.side).reached(order.side, round.price, market_.tick);
    };
    const auto ready = [&](const Order& order) {
        return !order.margin && order.place > round.after && round.eligible(order.terms);
    };
    std::vector<Fill> fills;
    auto& turn = round.turn;
    auto& later = round.later;
    const auto earlier = [](const Turn& a, const Turn& b) {
        return priority(a.order) < priority(b.order);
    };
    const auto collect_exits = [&](bool limits) {
        for (const auto& lot : lots())
            for (const auto& x : lot.exits) collect(lot, x, round, limits);
    };
    const auto arm = [&] {
        for (auto& o : state_.orders) {
            if (o.price.kind != Price::StopLimit || o.armed || !ready(o)
                || !reached_at_point(o)) continue;
            o.armed = true;
            // Rule 13: the stop consumed the jump. The limit works from
            // this point, including on a return through its trigger.
            o.first_leg = Passage::Continuous;
            const auto old = std::exchange(o.place, ++state_.tail);
            requeued(old, o.place);
            if (money_) money_->activated(o.terms, o.place, {o.price}, round.price, o.side, o.steps, 0);
        }
    };
    // Remember the working places at this crossing and at the final
    // tick, before arming or opening can put new prices on that tick.
    if (round.inside()) {
        const auto meet = [&](Ticket place, Price price, Side side) {
            const double level = trigger(price, side).level;
            if (level == round.price || level == round.leg->to) round.met.insert(place);
        };
        for (const auto& o : orders())
            if (ready(o)) meet(o.place, o.working_price(), o.side);
        for (const auto& lot : lots()) {
            for (const auto& x : lot.exits) {
                if (x.asleep) continue;
                for (const auto& p : x.work)
                    if (working(p)) meet(p.place, {p.kind, *p.level}, exit_side(lot));
            }
        }
        return fills;
    }
    arm();
    // No new plain order can be submitted during a point. Move the
    // reached markets and stops out of the working queue just once.
    erase_if(state_.orders, [&](const Order& o) {
        if (!ready(o) || o.working_price().kind == Price::Limit) return false;
        if (!reached_at_point(o)) return false;
        later.push_back({o, 0, 0});
        return true;
    });

    // Finish one side before collecting again. A withdrawn exit keeps
    // its turn until then, even when a cut has given it new units.
    for (;;) {
        collect_exits(false);
        std::sort(later.begin(), later.end(), earlier);
        for (auto& due : later) turn.push_back(std::move(due));
        later.clear();
        if (turn.empty()) {
            for (const auto& o : orders())
                if (ready(o) && reached_at_point(o)) later.push_back({o, 0, 0});
            collect_exits(true);
            if (later.empty()) break;
            turn.push_back(std::move(*std::min_element(later.begin(), later.end(), earlier)));
            later.clear();
            const auto& due = turn.front();
            if (due.exit) round.collected.emplace(due.exit, true);
            else erase_if(state_.orders, [&](const Order& o) { return o.place == due.order.place; });
        }
        const auto buy = [](const Turn& due) { return due.order.side == Side::Buy; };
        auto end = std::stable_partition(turn.begin(), turn.end(), buy);
        if (end == turn.begin()) end = turn.end();
        for (auto it = turn.begin(); it != end; ++it) {
            const Turn due = std::move(*it);
            it->order.steps = 0; // no longer a pending member when its fill frees the name
            if (due.order.steps) fills.push_back(fill(due, round));
            if (due.exit) round.collected.erase(due.exit);
        }
        turn.erase(turn.begin(), end);
        arm(); // a reduction can put a limit back at its stop
    }
    return fills;
}

} // namespace pineforge::order_machine
