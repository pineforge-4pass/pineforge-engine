#include <pineforge/order_machine.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/run_failure.hpp>

#include "engine_value_invalid.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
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

constexpr double no_order_level = 0.0; // The walk rule's level of no order.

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

bool exceeds_whole(const QuantityIntent& wish) {
    return wish.kind() == QuantityIntent::Kind::Fraction && wish.numerator() > wish.denominator();
}

std::optional<Steps> counted(long double count) {
    if (!(count >= 0 && count < static_cast<long double>(std::numeric_limits<Steps>::max()) + 1))
        return {};
    return static_cast<Steps>(count);
}

Steps sign(Side side) { return side == Side::Buy ? 1 : -1; }

// A change of the position as a trade: above zero it buys, below it sells.
std::pair<Side, Steps> as_trade(Steps change) {
    return {change < 0 ? Side::Sell : Side::Buy, std::abs(change)};
}

template<class Items, class Predicate>
bool erase_if(Items& items, Predicate remove) {
    const auto end = std::remove_if(items.begin(), items.end(), remove);
    if (end == items.end()) return false;
    items.erase(end, items.end());
    return true;
}

struct Spent {
    Steps rest;        // units of the order, on its side
    std::size_t clean; // leading nonempty lots on that side
};

// An order goes through the lots of the other side, preferred ones first,
// then the others in age order. From each it takes the smaller of what it
// has left and the lot, both with their sign, until it has nothing left. A
// cut can empty a lot, but cannot change its side or move another lot.
template<class Lots, class First, class Record>
Spent spend(Lots& lots, const LotBalance& balance, Side side, Steps steps, First first, Record record) {
    // A restored book can still need compaction even when nothing is cut.
    if (!balance.against(side)) return {steps, balance.live() == lots.size() ? lots.size() : 0};
    const Side against = other_side(side);
    std::size_t other = lots.size(), clean = 0;
    const auto take = [&](std::size_t i, bool preferred) {
        for (; steps && i < lots.size(); ++i) {
            auto&& lot = lots[i];
            if (!lot.steps) continue;
            if (lot.side() == side) {
                if (i == clean) ++clean;
                continue;
            }
            other = std::min(other, i);
            if (first(lot) != preferred) continue;
            const Steps held = along(against, lot.steps), used = std::min(steps, held);
            steps = difference(steps, used);
            record(lot, used, i, along(against, difference(held, used)));
        }
    };
    take(0, true);
    if (other < lots.size()) take(other, false);
    return {steps, clean};
}

Side exit_side(const Lot& lot) { return other_side(lot.side()); }

constexpr std::size_t tree_size = 8;     // grow a long list into a tree
constexpr std::size_t tree_places = 64;  // smaller tables grow first
constexpr std::size_t list_size = 6;     // a short split returns to a list

std::uint32_t name_hash(std::string_view id) {
    std::uint32_t hash = 0;
    for (unsigned char c : id) hash = 31U * hash + c;
    return hash ^ (hash >> 16); // mix the high bits into the low bits
}

// Only a close takes its place before existing exit plans.
bool is_close(const storage::Held<Leg>& legs) {
    return legs.size() == 1 && legs.front().kind == Price::Market;
}

// Select the same leg for the book and at resolution.
// A limit without a price is met at once, unless another term prices it.
std::optional<std::size_t> market_leg(const storage::Held<Leg>& legs) {
    if (is_close(legs)) return 0;
    std::optional<std::size_t> limit;
    for (std::size_t i = 0; i < legs.size(); ++i) {
        if (legs[i].kind != Price::Limit) continue;
        if (!std::isnan(legs[i].level)) return {};
        if (!limit) limit = i;
    }
    return limit;
}

bool at_market(const storage::Held<Leg>& legs) {
    return market_leg(legs).has_value();
}

bool working(const Working& work) {
    return work.level && work.steps;
}

// A withdrawal follows the name. A fill follows its original team even
// if the name has since been reused. Both require a standing member.
template<class Item>
bool group_member(const Item& item, const Group& group, Ticket filled_team = 0) {
    return item.team && (filled_team ? item.team == filled_team : item.terms.group == group);
}

// A plan claims the smaller of its units and what is left, both with their
// sign. So a lot below zero goes whole at its first claim, whatever the plan.
Steps claimed(Steps left, Steps plan) { return std::min(left, plan); }

// Only an earlier plan from the same sender holds units back. Each
// sender starts with the whole lot, even when another has claimed it.
struct LotClaims {
    const Lot& lot;
    Steps left = lot.units();
    Ticket sender = 0, highest = 0;

    Steps take(Ticket from, Steps plan, const Exit* before = nullptr) {
        if (from != sender) {
            sender = from;
            left = lot.units();
            // Keep one running balance. Only a return to a previous
            // sender can need a recount, so ordered senders take one pass.
            if (from > highest) {
                highest = from;
            } else {
                for (const auto& older : lot.exits) {
                    if (&older == before) break;
                    if (older.sender == from) left -= claimed(left, older.plan);
                }
            }
        }
        const Steps wanted = claimed(left, plan);
        left -= wanted;
        return wanted;
    }

    Steps take(const Exit& x) { return take(x.sender, x.plan, &x); }
};

// Whether a look leaves an exit with this claim as it is.
bool stays(const Exit& x, Steps wanted) {
    // Compare with the claim before the book limits the grant.
    if (x.asleep || x.made != wanted
        || ((x.trail.price || x.trail.distance) && (x.trail.place != 0) != (wanted != 0))) return false;
    const auto revalued = [&](const Working& price) {
        // The latest look granted x.made, even when a group then cut it.
        return price.reservation
            && !(*price.reservation == Grant{price.level, x.made, price.client_terms});
    };
    if (std::any_of(x.work.begin(), x.work.end(), revalued)) return false;
    // Every look asks again for a market exit without units.
    return (!x.work.empty() && x.work.front().steps) || !at_market(x.legs);
}

// Whether a look leaves every exit of this lot as it is.
bool stays(const Lot& lot) {
    LotClaims claims{lot};
    for (const auto& x : lot.exits)
        if (!stays(x, claims.take(x))) return false;
    return lot.spent.empty();
}

// To the last bit. A number that is missing both times is the same.
bool same_number(double a, double b) { return !std::memcmp(&a, &b, sizeof a); }

bool same_wish(const QuantityIntent& a, const QuantityIntent& b) {
    if (a.kind() != b.kind()) return false;
    if (a.kind() == QuantityIntent::Kind::Units) return same_number(a.units(), b.units());
    return a.kind() == QuantityIntent::Kind::All
        || (same_number(a.numerator(), b.numerator()) && same_number(a.denominator(), b.denominator()));
}

// Whether two calls say the same, their legs aside.
bool same_words(const Cover& a, const Cover& b) {
    const auto& left = a.terms;
    const auto& right = b.terms;
    return left.key == right.key && left.lot_id == right.lot_id && left.from == right.from
        && left.group.kind == right.group.kind && left.group.name == right.group.name
        && left.highest.has_value() == right.highest.has_value()
        && (!left.highest || same_number(*left.highest, *right.highest))
        && a.scope.id == b.scope.id && same_wish(a.wish, b.wish);
}

// A distance that isn't finite has no level.
double leg_level(const Leg& leg) {
    return leg.from_opening && !std::isfinite(leg.level) ? std::numeric_limits<double>::quiet_NaN()
                                                         : leg.level;
}

} // namespace

std::optional<double> Machine::initial_best(const TrailState& trail) const {
    return trail_best_at_call(trail.start);
}

// A better print earns a review even when it saves the same tick, at the call not by its last bit.
std::optional<double> Machine::next_best(const Lot& lot, const TrailState& trail, double print,
                                         std::optional<double> call) const {
    if (!trail.place) return {};
    const auto side = exit_side(lot);
    if (!trail.best) {
        if (trail.waiting_for_print()) return print;
        const double seen = call && trail.pending() ? mark(*call) : print;
        if (!Price{Price::Trail, trail.start}.reached(side, seen, 0)
            && !initial_best(trail)) return {};
        return side == Side::Buy ? std::min(trail.start, print) : std::max(trail.start, print);
    } else if (sign(side) * (print - *trail.best) >= 0) return {};
    if (call && *trail.best == *call && std::nextafter(*call, print) == print) return {};
    return print;
}

namespace {
// The receipt records the reached price, even if a prior best improves
// the first stop. Later observations compete with that best as usual.
double trail_best(const Money* money, const Instruction& terms, const TrailState& trail,
                  Side side, double reached) {
    if (trail.best || !money) return reached;
    const auto prior = money->trail_seed(terms);
    if (!prior) return reached;
    return side == Side::Buy ? std::min(reached, *prior) : std::max(reached, *prior);
}
} // namespace

// Only a strictly nearer level replaces the one already supplied.
// A market leg stands alone. Otherwise only a limit and the nearer stop
// survive, even when the exit also has a moving trail.
std::size_t Machine::resolve(const Lot& lot, const storage::Held<Leg>& legs, const Market& market,
                             double chart, PriceSteps grid, const Instruction& terms,
                             const Money* money, TrailState& trail, double& reached,
                             Steps wanted, Ticket& tail, std::optional<double> now,
                             std::array<Working, 2>& work) const {
    const double tick = market.tick;
    const auto project = money ? money->exit_level() : nullptr;
    const auto side = exit_side(lot);
    TrailState next;
    if (const auto due = market_leg(legs)) {
        trail = next;
        work[0] = {Price::Market, 0, *due};
        return 1;
    }
    const auto prices = grid.grid(tick);
    double fixed = std::numeric_limits<double>::quiet_NaN(); // the nearest fixed stop's bare number
    const auto level = [&](Price::Kind kind) {
        const int d = Price{kind}.reached_above(side) ? 1 : -1;
        const auto project_level = [&](double value) {
            if (project) return project(tick, grid, {kind, value}, side);
            return kind == Price::Trail ? prices.directional(value, d > 0)
                                        : prices.exit_level(value, d > 0);
        };
        Working p{kind, {}, legs.size()};
        for (std::size_t i = 0; i < legs.size(); ++i) {
            const auto& leg = legs[i];
            if (leg.kind != kind) continue;
            if (std::isnan(leg.level)) {
                if (leg.implicit_trail() && !p.level) {
                    p.leg = i;
                    next.offset = leg.offset;
                }
                continue;
            }
            if (kind == Price::Trail) {
                (leg.from_opening ? next.distance : next.price) = leg.level;
                next.offset = leg.offset;
            }
            const double value = leg.from_opening ? lot.opened_at + d * leg.level : leg.level;
            if (kind == Price::Stop) fixed = d > 0 ? std::fmin(fixed, value) : std::fmax(fixed, value);
            const double candidate = project_level(value);
            // Compare working levels: a wrapped product can reverse their order.
            if (!p.level || d * (candidate - *p.level) < 0)
                p = {kind, candidate, i};
        }
        return p;
    };
    std::size_t count = 0;
    if (auto limit = level(Price::Limit); limit.level)
        work[count++] = limit;
    auto stop = level(Price::Stop);
    const auto start = level(Price::Trail);
    if (start.leg != legs.size()) {
        // An implicit start has a place, but no crossing or stop at the
        // calculation. Only a matching visit supplies its first print.
        next.start = start.level.value_or(std::numeric_limits<double>::quiet_NaN());
        if (!start.level) next.halt = TrailState::Halt::Visited;
        if (wanted && trail.place && next.price == trail.price && next.distance == trail.distance) {
            next.place = trail.place;
            next.best = trail.best;
            next.halt = trail.halt;
            if (!start.level) next.start = trail.start;
        } else if (wanted) next.place = ++tail;
        if (now && start.level) {
            // Once under way, and in a place whose halt is used, it sees the chart's own price.
            const double seen = next.best || !next.pending() ? chart : *now;
            if (const auto best = next_best(lot, next, seen, now)) {
                reached = *best;
                next.best = trail_best(money, terms, next, side, reached);
            }
        }
        if (next.best && !std::isnan(next.offset)) {
            const double p = trail_stop(*next.best, next.offset, side, tick, grid);
            const double bare = prices.trail_level(*next.best, next.offset, side == Side::Buy);
            // At one tick the nearer of the bare numbers counts, the fixed one when they are equal.
            if (!stop.level || sign(side) * (p == *stop.level ? bare - fixed : p - *stop.level) < 0)
                stop = {Price::Stop, p, start.leg};
        } else if (!stop.level) stop.leg = start.leg;
    }
    if (stop.level || start.leg != legs.size()) work[count++] = stop;
    trail = next;
    return count;
}

namespace {
// A call gets its number when it joins the round.
bool awaiting_number(const Order& order) {
    return !order.close && order.terms.lot_id.empty();
}

// The ordinary fill priorities: buy market, buy stop, sell market, sell
// stop. Limits compete separately, one at a time.
constexpr std::uint64_t point_rank(Price::Kind kind, Side side) {
    if (kind == Price::Limit) return side == Side::Buy ? 5 : 6;
    const std::uint64_t market = side == Side::Buy ? 1 : 3;
    return market + (kind == Price::Stop);
}

template<class Item>
auto priority(const Item& order, std::uint64_t rank) {
    const Price price = order.working_price();
    const bool limit = price.kind == Price::Limit;
    const double harder = price.kind == Price::Market ? 0 :
        (order.side == Side::Buy) == limit ? price.level : -price.level;
    return std::make_tuple(rank, price.kind == Price::Stop, harder, order.place);
}

} // namespace

// The key tree and the sequence of visits use the same red-black insertion.
template<class Row>
struct State::Names::Tree {
    storage::NameRows<Row>& nodes;
    std::size_t& root;
    void turn(std::size_t pivot, bool left, bool paint);
    void balance(std::size_t id);
};

// Child zero is left, child one is right. A left turn raises the right
// child. Rotations only change search links, never the visit chain.
template<class Row>
void State::Names::Tree<Row>::turn(std::size_t pivot, bool left, bool paint) {
    auto down = nodes[pivot];
    const auto up = down.child[left];
    auto raised = nodes[up];
    const auto inner = raised.child[!left];
    const auto parent = down.parent;
    down.child[left] = inner;
    down.parent = up;
    raised.parent = parent;
    raised.child[!left] = pivot;
    if (paint) {
        down.red = true;
        raised.red = false;
    }
    if constexpr (std::is_same_v<Row, Visit>) {
        if (left) raised.before += down.before + down.live;
        else down.before -= raised.before + raised.live;
    }
    nodes.set(pivot, down);
    nodes.set(up, raised);
    if (inner != none) {
        auto row = nodes[inner];
        row.parent = pivot;
        nodes.set(inner, row);
    }
    if (parent == none) root = up;
    else {
        auto row = nodes[parent];
        row.child[row.child[1] == pivot] = up;
        nodes.set(parent, row);
    }
}

template<class Row>
void State::Names::Tree<Row>::balance(std::size_t id) {
    // The new leaf was written red. A turn writes its final colours;
    // a recolour at the root leaves the already black root alone.
    while (id != root) {
        const auto parent = nodes[id].parent;
        auto p = nodes[parent];
        if (!p.red) return;
        const auto grand = p.parent;
        auto g = nodes[grand];
        const bool left = g.child[0] == parent;
        const auto other = g.child[left];
        if (other != none) {
            auto uncle = nodes[other];
            if (uncle.red) {
                p.red = uncle.red = false;
                nodes.set(parent, p);
                nodes.set(other, uncle);
                if (grand == root) return;
                g.red = true;
                nodes.set(grand, g);
                id = grand;
                continue;
            }
        }
        if (p.child[left] == id) turn(parent, left, false);
        turn(grand, !left, true);
        return;
    }
}

// Compare the folded bits as signed, breaking a tie by the id itself.
// Only a fresh insertion splices the visit chain. A rebuild already
// has its chain and installs visits after the final root is known.
void State::Names::hang(Place& place, std::size_t id, Node value, std::string_view name) {
    constexpr auto sign_bit = std::numeric_limits<std::int32_t>::max() + 1U;
    auto parent = place.root;
    for (;;) {
        auto row = nodes[parent];
        const bool right = row.hash == value.hash ? nodes.pool()->load(row.key) < name
                                                 : (row.hash ^ sign_bit) < (value.hash ^ sign_bit);
        const auto child = row.child[right];
        if (child == none) {
            row.child[right] = id;
            value.parent = parent;
            value.red = true;
            if (id == nodes.size()) {
                value.previous = parent;
                value.next = std::exchange(row.next, id);
                if (value.next != none) change(value.next, [&](Node& node) { node.previous = id; });
                value.visit = visit(place, position(row.visit) + 1);
                nodes.push_back(value);
            } else nodes.set(id, value);
            nodes.set(parent, row);
            Tree<Node>{nodes, place.root}.balance(id);
            return;
        }
        parent = child;
    }
}

// Count earlier live visits, without numbering every id after an insertion.
std::size_t State::Names::position(std::size_t index) const {
    auto row = visits[index];
    auto before = row.before;
    while (row.parent != none) {
        const auto parent = row.parent;
        row = visits[parent];
        if (row.child[1] == index) before += row.before + row.live;
        index = parent;
    }
    return before;
}

std::size_t State::Names::visit(Place& place, std::size_t before) {
    const auto index = visits.size();
    Visit added;
    for (auto i = place.visits; i != none;) {
        auto row = visits[i];
        const bool right = before > row.before;
        if (right) before -= row.before + row.live;
        else ++row.before;
        const auto child = row.child[right];
        if (child == none) {
            row.child[right] = index;
            added.parent = i;
        }
        if (!right || child == none) visits.set(i, row);
        i = child;
    }
    added.red = place.visits != none;
    visits.push_back(added);
    if (place.visits == none) place.visits = index;
    else Tree<Visit>{visits, place.visits}.balance(index);
    return index;
}

void State::Names::lift(Place& place) {
    if (place.first == place.root) return;
    const auto root = nodes[place.root];
    change(root.previous, [&](Node& node) { node.next = root.next; });
    if (root.next != none) change(root.next, [&](Node& node) { node.previous = root.previous; });
    change(place.first, [&](Node& node) { node.previous = place.root; });
    change(place.root, [&](Node& node) { node.next = place.first; node.previous = none; });
    place.first = place.root;
    if (place.visits == none) return; // tree() installs the sequence after lifting

    // Moving a root retires only its old visit, never its name.
    auto i = root.visit;
    auto row = visits[i];
    row.live = false;
    visits.set(i, row);
    while (row.parent != none) {
        const auto parent = row.parent;
        row = visits[parent];
        if (row.child[0] == i) {
            --row.before;
            visits.set(parent, row);
        }
        i = parent;
    }
    const auto first = visit(place, 0);
    change(place.root, [&](Node& node) { node.visit = first; });
}

void State::Names::tree(Place& place, bool from_list) {
    place.root = place.first;
    auto previous = none;
    for (auto i = place.first; i != none;) {
        auto node = nodes[i];
        if (from_list) node.next = routes[i].next;
        node.previous = previous;
        node.parent = node.child[0] = node.child[1] = none;
        node.red = false;
        if (i == place.root) nodes.set(i, node);
        else hang(place, i, node, nodes.pool()->load(node.key));
        previous = i;
        i = node.next;
    }
    lift(place);
    std::size_t before = 0;
    for (auto i = place.first; i != none;) {
        auto node = nodes[i];
        node.visit = visit(place, before++);
        nodes.set(i, node);
        i = node.next;
    }
}

// A wider mask sorts short lists directly by hash. Materialize its splits
// only on a path that can form a tree or already has one. Split in bit
// order: a tree rebuilt at an intermediate width determines the next split.
std::size_t State::Names::slot(std::uint32_t hash, const State& state) {
    auto i = hash & (State::first_places - 1);
    for (auto bit = State::first_places; bit < state.name_places; bit *= 2) {
        const auto old = places[i];
        const bool upper_half = (hash & bit) != 0;
        if (old.halves != none) {
            i = old.halves + upper_half;
            continue;
        }
        if (old.size + 1 < tree_size) break;
        const auto differing = (old.any ^ hash) | (old.all ^ hash);
        if (!(differing & (state.name_places - 1))) break;
        const auto halves = places.size();
        Place low, high;
        if (!((old.any ^ old.all) & bit)) {
            // Even a large collision tree moves intact in constant work.
            (old.any & bit ? high : low) = old;
        } else {
            std::size_t lower = none, upper = none;
            const auto link = [&](std::size_t tail, std::size_t next) {
                if (old.root != none) {
                    change(tail, [&](Node& node) { node.next = next; });
                } else {
                    auto row = routes[tail];
                    if (row.next == next) return;
                    row.next = next;
                    routes.set(tail, row);
                }
            };
            for (auto j = old.first; j != none;) {
                auto node = routes[j];
                if (old.root != none) node.next = nodes[j].next;
                const bool up = (node.hash & bit) != 0;
                auto& tail = up ? upper : lower;
                auto& half = up ? high : low;
                if (tail == none) half.first = j;
                else link(tail, j);
                tail = j;
                half.include(node.hash);
                j = node.next;
            }
            for (auto tail : {lower, upper}) link(tail, none);
            for (auto* half : {&low, &high}) {
                if (old.root == none) continue;
                if (half->size <= list_size) {
                    // Preserve visit order; subsequent list insertions precede these.
                    auto order = nodes.size();
                    for (auto j = half->first; j != none;) {
                        auto node = nodes[j];
                        node.visit = none;
                        node.order = --order;
                        nodes.set(j, node);
                        routes.set(j, {node.next, node.hash});
                        j = node.next;
                    }
                } else tree(*half, false);
            }
        }
        places.push_back(low);
        places.push_back(high);
        Place branch;
        branch.halves = halves;
        places.set(i, branch);
        i = halves + upper_half;
    }
    return i;
}

// The ids already placed decide whether the table doubles before the next.
void State::Names::lookup(State& state) {
    if (places.empty()) {
        places.prefer(24 * 1024);
        routes.prefer(32 * 1024);
    }
    while (places.size() < State::first_places) places.push_back({});
    // Each insertion adds at most one name. Test the current table's
    // threshold directly, including any earlier split due to collisions.
    if (nodes.size() > state.name_places - state.name_places / State::load_divisor)
        state.name_places *= 2;
}

std::optional<std::size_t> State::Names::find(storage::Key key) const {
    if (key.number || key.part) return {};
    return find(key.name, name_hash(key.name));
}

std::optional<std::size_t> State::Names::find(std::string_view name, std::uint32_t hash) const {
    if (nodes.empty()) return {};
    auto place = places[hash & (first_places - 1)];
    for (auto bit = first_places; place.halves != none; bit *= 2)
        place = places[place.halves + ((hash & bit) != 0)];
    if ((hash & place.all) != place.all || (hash | place.any) != place.any) return {};
    if (place.root == none) {
        for (auto i = place.first; i != none;) {
            const auto row = routes[i];
            if (row.hash == hash && nodes.pool()->equal(nodes[i].key, name)) return i;
            i = row.next;
        }
    } else {
        constexpr auto sign_bit = std::numeric_limits<std::int32_t>::max() + 1U;
        for (auto i = place.root; i != none;) {
            const auto row = nodes[i];
            bool right = (row.hash ^ sign_bit) < (hash ^ sign_bit);
            if (row.hash == hash) {
                const auto key = nodes.pool()->load(row.key);
                if (key == name) return i;
                right = key < name;
            }
            i = row.child[right];
        }
    }
    return {};
}

void State::Names::add(State& state, std::uint32_t hash, storage::Text key, std::string_view name) {
    const auto id = nodes.size();
    const auto index = slot(hash, state);
    auto place = places[index];
    const bool full = place.size + 1 >= tree_size;
    routes.push_back({place.first, hash});
    Node node{{}, hash, key, id, place.first};
    place.include(hash);
    if (place.root != none) {
        hang(place, id, node, name);
        lift(place);
        places.set(index, place);
        return;
    }
    nodes.push_back(node);
    place.first = id;
    if (full && state.name_places >= tree_places) tree(place, true);
    places.set(index, place);
    if (full && state.name_places < tree_places) state.name_places *= 2;
}

void Machine::remember(const std::string& id) {
    auto& names = state_.seen_at;
    names.lookup(state_); // even an existing id can trigger a pending split
    const auto hash = name_hash(id);
    if (names.find(id, hash)) return;
    const auto at = state_.seen.size();
    const auto key = state_.seen.pool()->save(id);
    state_.seen.rows_.push_back(key);
    try {
        names.add(state_, hash, key, id);
    } catch (...) {
        state_.seen.pop_back();
        if (names.routes.size() > at) names.routes.pop_back();
        if (names.size() > at) names.nodes.pop_back();
        throw;
    }
}

struct Machine::Turn {
    Order order;
    Ticket owner, exit;
    std::size_t leg = 0;
    Trigger trigger{order.price};
    // A reserved portion of a single order still pays on the order's size.
    Steps ticket_steps = 0;
};

namespace {
using storage::SavedTerms;

struct SavedOrder {
    SavedTerms terms;
    Side side;
    Steps steps;
    Price price;
    bool entry;
    std::optional<storage::Text> scope;
    Ticket place;
    bool armed, margin;
    Ticket team;
    Passage first_leg;

    static SavedOrder save(storage::Pool& pool, const Order& order) {
        return {SavedTerms::save(pool, order.terms), order.side, order.steps, order.price,
                std::holds_alternative<Order::Entry>(order.close),
                order.close ? std::optional{pool.save(order.close->id)} : std::nullopt,
                order.place, order.armed, order.margin, order.team, order.first_leg};
    }
    Price working_price() const { return armed ? Price{Price::Limit, price.limit} : price; }
    Order read(const storage::Pool& pool) const {
        Order::Target target;
        if (scope) target = Scope{pool.load(*scope)};
        else if (entry) target = Order::Entry{};
        return {terms.read(pool), side, steps, price, std::move(target),
                place, armed, margin, team, first_leg};
    }
};
} // namespace

struct Machine::Round {
    struct SavedTurn {
        SavedOrder order;
        Ticket owner, exit;
        std::size_t leg;
        Trigger trigger;
        std::uint64_t rank;
        bool first;
    };
    // One owner keeps the round's storage live through callbacks. The
    // other tables borrow it for the same round.
    static storage::Shared borrow(const storage::Shared& pool) noexcept {
        return {storage::Shared{}, pool.get()};
    }
    Round(const storage::Shared& pool, double price, double chart,
          From from = From::NextPoint, Visit visit = Visit::Point)
        : price(price), chart(chart), from(from), visit(visit),
          turn(pool), later(borrow(pool)), collected(borrow(pool)),
          made(borrow(pool)), reduced(borrow(pool)), met(borrow(pool)) {
#ifndef NDEBUG
        if (auto* work = order_action::TradeWork::active) ++work->rounds;
#endif
    }

    void enqueue(const Turn& due, const TieRank& rank) {
        const auto& order = due.order;
        const auto value = rank && order.price.kind == Price::Market
            ? rank(order.terms.key, order.side) : std::nullopt;
        const auto position = value.value_or(point_rank(order.working_price().kind, order.side));
        // Recollect at the usual sell boundary without splitting equal ranks.
        const bool first = position < point_rank(Price::Market, Side::Sell);
        later.push_back({SavedOrder::save(*later.pool(), order), due.owner, due.exit,
                         due.leg, due.trigger, position, first});
    }
    Turn load(const SavedTurn& due) const {
        return {due.order.read(*turn.pool()), due.owner, due.exit, due.leg, due.trigger};
    }
    double price; // the tick for orders
    double chart; // the print for trails
    From from = From::NextPoint;
    Visit visit = Visit::Point;
    Ticket after = 0, through = std::numeric_limits<Ticket>::max();
    storage::Rows<SavedTurn> turn, later;
    std::size_t pending = 0; // live turns on either side
    storage::Index<Ticket> tickets{borrow(turn.pool())};
    Ticket first_ticket(Ticket place) const { return tickets.find(place).value_or(place); }
    void moved(Ticket old, Ticket place) {
        const auto first = first_ticket(old);
        tickets.erase(old);
        tickets.insert(place, first);
    }
    storage::Index<> collected; // still the order that was collected?
    storage::Index<> made; // remade in this pass of the trails
    storage::Index<> reduced; // until a fill: {exit, kind} cut or {0, place} sent back
    const PriceLeg* leg = nullptr;
    std::optional<double> paused; // the last tick where a start halted the walk
    storage::Index<> met; // working prices crossed before the round

    bool inside() const { return leg && price != leg->to; }

    // Past its own tick, the way the price came, an extreme is as new to the trails as any point.
    void arrived_from(double origin) {
        if (visit == Visit::Extreme && (chart - origin) * (chart - price) > 0) visit = Visit::Point;
    }

    bool reached(Price due, Side side, double tick) const {
        return due.reached(side, price, tick);
    }

    // The queue bounds cover plain orders only. A call can trade without a
    // crossing, and even a sleeping exit can have a pending trail start.
    static bool needed(const Machine& machine, double tick) {
        return machine.may_have_margin() || machine.exit_count() || machine.may_reach(tick);
    }

    // Without a working price there is no tick to find. Otherwise use
    // the same marked destination for the bounds and for the round.
    static std::optional<double> reachable_tick(const Machine& machine, double print) {
        if (machine.orders().empty()) {
            if (!machine.exit_count()) return {};
            return machine.mark(print);
        }
        const double tick = machine.mark(print);
        if (!needed(machine, tick)) return {};
        return tick;
    }

    void begin_move(Machine& machine, double print) {
        const double origin = leg ? leg->from : machine.state_.here;
        machine.begin_tick(print);
        // A step across the hidden level can cross limits without visiting them.
        // Remember only prices working before the first fill at this point.
        if (inside() || (leg && leg->passage == Passage::Jump)
            || std::min(origin, price) >= no_order_level || std::max(origin, price) <= no_order_level)
            return;
        const double tick = machine.market_.tick;
        const auto meet = [&](Ticket place, Price order, Side side, const Instruction& terms) {
            if (order.kind != Price::Limit) return;
            const auto due = machine.trigger(order, side, terms);
            if (!due.reached(side, origin, tick) && due.reached(side, price, tick)) met.insert(place);
        };
        for (const auto& order : machine.orders())
            meet(order.place, order.working_price(), order.side, order.terms);
        if (!machine.exits_) return;
        for (const auto& lot : machine.lots()) {
            for (const auto& x : lot.exits) {
                if (x.asleep) continue;
                for (const auto& p : x.work)
                    if (working(p)) meet(p.place, {p.kind, *p.level}, exit_side(lot), machine.working_terms(x, p));
            }
        }
    }

    void between(Machine& machine, Fills& fills, const AtTurn& receive = as_placed,
                 const TieRank& rank = queue_order) {
        begin_move(machine, price);
        machine.drain(*this, fills, receive, rank);
        machine.made_here(*this, fills, receive, rank);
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

    // Test the working leg, not its cover: siblings can have different
    // births. Ask before arming or removing anything from the queue.
    bool eligible(const Order& order, const Eligible& born, const TieRank& rank,
                  std::optional<Ticket> cover = {}) const {
        const bool immediate = order.terms.from == From::ThisPoint;
        if (from == From::ThisPoint && !immediate) return false;
        // Arming and group cuts can move an older ticket. A new leg
        // inherits the place of its cover, not the place of its parent.
        if (cover) {
            if (*cover > through && !immediate) return false;
        } else if (!order.armed && first_ticket(order.place) > through) {
            if (!immediate) return false;
            if (order.price.kind == Price::Market && (!rank || !rank(order.terms.key, order.side)))
                return false;
        }
        return !born || born(order);
    }
};

Ticket Machine::join(const Group& group, Ticket place) {
    if (group.kind == Group::None) return 0;
    // The first member's ticket identifies the group even after that order moves.
    const storage::Key key{group.kind, group.name};
    return state_.groups.insert(key, place) ? place : state_.groups.at(key);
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
                if (!due.exit && due.order.place && due.order.team == team) return;
    }
    // A late fill frees the name even if a newer group has claimed it.
    state_.groups.erase({group.kind, group.name});
}

void Machine::sleep_exits(Lot& lot, const Round* round) {
    ++book_revision_;
    for (auto& x : lot.exits) {
        x.asleep = true;
        for (auto& price : x.work.edit()) {
            price.reservation.reset();
            price.last_call.reset();
            price.entry = std::string::npos;
        }
        leave(x.terms.group, std::exchange(x.team, 0), round);
    }
}

// A market order is due at the end of every leg, so the first leg to end takes it.
// In a live update that is the new high or low since the order was sent, the farther
// one when there are both, or else the update's own price. Any other order needs the
// price at its level or beyond, in whole ticks.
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
    // An explicitly empty price grid uses raw prices. A caller that omits
    // the grid still needs a tick from which to infer it.
    check(internal::PriceGrid{market.tick}.active()
              || (market.tick == 0 && declared && declared->unit == 0
                  && declared->move == 0 && declared->scale == 0),
          "Market::tick", "a finite number above 0", market.tick);
    check(std::isfinite(market.unit) && market.unit >= 0 && market.unit <= market.tick,
          "Market::unit", "a finite price step from zero through the tick", market.unit);
    grid_ = declared.value_or(PriceSteps{market.unit});
    const auto distance = [&](const char* name, double value) {
        check(value == 0
                  || (std::isfinite(value) && value > 0
                      && value == std::round(value / market.tick) * market.tick),
              name, "a finite, nonnegative whole number of ticks", value);
    };
    distance("Market::slippage", market.slippage);
    distance("Market::through", market.through);
    check(static_cast<bool>(rank_), "Rank", "a callable function", static_cast<bool>(rank_));
}

// The last row of this name, none without one.
template<class Row>
std::size_t RowsByName<Row>::last_row(const std::vector<Row>& rows, const std::string& name) {
    const auto place = [&](const std::string& wanted) {
        const auto mask = last_.size() - 1;
        auto at = name_hash(wanted) & mask;
        while (last_[at] != none && name_of(rows[last_[at]]) != wanted) at = (at + 1) & mask;
        return at;
    };
    // At most half of the places are taken.
    if (last_.size() < 2 * rows.size()) {
        std::size_t places = 16;
        while (places < 2 * rows.size()) places *= 2;
        last_.assign(places, none);
        next_.clear();
    }
    for (auto row = next_.size(); row < rows.size(); ++row) {
        auto& last = last_[place(name_of(rows[row]))];
        const auto first = last == none ? row : std::exchange(next_[last], row);
        next_.push_back(first);
        last = row;
    }
    const auto last = last_[place(name)];
#ifndef NDEBUG
    // The table has to say what the list says.
    auto expected = last == none ? none : next_[last];
    for (std::size_t row = 0; row < rows.size(); ++row) {
        if (name_of(rows[row]) != name) continue;
        assert(row == expected);
        expected = row == last ? none : next_[row];
    }
    assert(expected == none);
#endif
    return last;
}
template class RowsByName<Lot>;
template class RowsByName<Cover>;
template class RowsByName<Order>;

void Machine::restore(State state) {
    // Replaying first appearances puts each split before the same new id.
    // Only a repeat after the last insertion can have split the table again.
    const auto saved = state.name_places;
    state.seen_at = State::Names(state.seen.pool());
    state.name_places = State::first_places;
    for (std::size_t i = 0; i < state.seen.size(); ++i) {
        state.seen_at.lookup(state);
        const auto name = state.seen[i];
        state.seen_at.add(state, name_hash(name), state.seen.rows_[i], name);
    }
    state.name_places = std::max(state.name_places, saved);
    changed_orders();
    state_ = std::move(state);
    lots_by_name_.clear();
    calls_by_name_.clear();
    holdings_ = {};
    common_ = exits_ = 0;
    for (const auto& lot : lots()) {
        holdings_.add(lot.steps, lot.below);
        exits_ += lot.exits.size();
    }
}

template<class Predicate>
bool Machine::erase_exits(Lot& lot, Predicate drop) {
    const auto before = lot.exits.size();
    if (!erase_if(lot.exits, [&](const Exit& x) {
            if (!drop(x)) return false;
            ended(x);
            return true;
        })) return false;
    exits_ -= before - lot.exits.size();
    return true;
}

template<class Predicate>
bool Machine::erase_covers(Predicate drop) {
    if (!erase_if(state_.cover, [&](const Cover& c) {
            if (!drop(c)) return false;
            ended(c);
            return true;
        })) return false;
    calls_by_name_.clear();
    return true;
}

double Machine::mark(double price) const {
    if (!(market_.tick > 0)) return price;
    // A walk asks again and again for the price it comes to and for the one it has left.
    for (const auto& last : marked_)
        if (price == last.price) return last.tick;
#ifndef NDEBUG
    if (auto* work = order_action::TradeWork::active) ++work->marks;
#endif
    marked_[1] = marked_[0];
    marked_[0] = {price, order_action::nearest_tick(price, market_.tick, 0).mark};
    return marked_[0].tick;
}

Price Machine::trigger(Price price, Side side, const Instruction& terms) const {
    if (price.kind == Price::Limit) {
        const double tick = market_.tick;
        const double distance = money_ && market_.through
            ? money_->limit_distance(terms, market_.through) : market_.through;
        price.level = order_action::tick_price(order_action::limit_tick(order_action::tick_index(price.level, tick),
            sign(side), order_action::tick_index(distance, tick)), tick);
    }
    return price;
}

OrderSize Machine::cut(double units) const {
    check_amount("units", units);
    return whole_step_size(units, market_.step);
}

Steps OrderSize::clipped(std::optional<Steps> room) const {
    // Even an unrepresentably large request can fit after clipping.
    if (room && (!steps || *steps > *room)) return std::max<Steps>(0, *room);
    if (!steps) throw StepCountOverflow(units);
    return *steps;
}

std::optional<Steps> Machine::amount(const QuantityIntent& wish, Steps basis) const {
    if (wish.kind() == QuantityIntent::Kind::Units) return cut(wish.units()).steps;
    if (wish.kind() == QuantityIntent::Kind::All) return basis;
    const auto share = static_cast<long double>(basis) * wish.numerator() / wish.denominator();
    const auto count = std::max(1.L, std::floor(share));
    return counted(count);
}

Steps Machine::held() const { return holdings_.net; }

Steps ProjectedBook::total_steps() const { return balance_.net; }

Steps Machine::projected() const { return book().total_steps(); }

void Machine::reset_book() {
    ++book_revision_;
    // A play or cut invalidates the suffix from its first changed row.
    // A projected opening never belongs to the numbered prefix.
    auto& book = state_.book;
    book.erase_from({&book, common_});
    for (auto i = common_; i < lots().size(); ++i) {
        const auto& lot = lots()[i];
        if (lot.steps) book.push_back({lot.id, lot.steps, lot.number, lot.below});
    }
    common_ = book.size() == lots().size() ? lots().size() : 0;
}

// A money hook's answer is checked before any use, also at a look with
// nothing held.
static void check_due(const Due& due) {
    check(due.steps >= 0, "Due::steps", "at least 0", due.steps);
    if (due.steps > 0 && due.highest)
        check(!std::isnan(*due.highest), "Due::highest", "a number other than NaN", *due.highest);
}

Steps Machine::waiting() const {
    if (!may_have_margin()) return 0;
    Steps total = 0;
    for (const auto& order : orders())
        if (order.margin) total += order.steps;
    return total;
}

void Machine::update(Due due, Steps direction) {
    check_due(due);
    if (!due.steps) return;
    auto& orders = state_.orders;
    // A fresh shortage throws away a call that has its number and makes a new one.
    // The account's close has a count of its own.
    for (auto& order : orders) {
        if (!order.margin) continue;
        ++book_revision_;
        // A fresh shortage recounts the units. The look that issues the call
        // sets its price ceiling, even if the account has recovered by then.
        if (awaiting_number(order)) {
            if (due.sent) order.steps = due.steps;
            order.terms.highest = due.highest;
        } else if (due.sent) {
            if (!order.close) { withdraw_call(); break; }
            if (recounts_close()) order.steps = std::min(due.steps, std::abs(held()));
        }
        return;
    }
    admit_working_order();
    changed_prices();
    // A fill records one shortage, without spending or splitting it.
    Order call;
    call.margin = true;
    call.side = direction > 0 ? Side::Sell : Side::Buy;
    call.steps = due.steps;
    call.terms.highest = due.highest;
    call.place = ++state_.tail;
    orders.push_back(std::move(call));
}

void Machine::withdraw_call() {
    if (!may_have_margin()) return;
    erase_if(state_.orders, [&](const Order& order) {
        // A scoped order in this slot is the account's compulsory close.
        if (!order.margin || order.close) return false;
        removing(order);
        end_cover(order.place);
        return true;
    });
}

void Machine::booked(const Booked& lot) {
    // A fill can take the last lot before opening another. In between
    // there is no book to cap a new order against. A covered fill also
    // leaves the quantity of an earlier order alone.
    const auto due = money_->booked(lot, waiting());
    update(due, lot.steps);
}

// A lot's request waits for a fresh shortfall at a pause or for its turn
// in the queue (rules :716-:718, :728-:729).
void Machine::issue_waiting_call() {
    if (!may_have_margin()) return;
    const auto pending = std::find_if(state_.orders.begin(), state_.orders.end(),
        [](const Order& o) { return o.margin && awaiting_number(o); });
    if (pending == state_.orders.end()) return;
    const Steps position = held();
    // A stopped call takes its number even with no unit left to keep (derived).
    if (!position || keeps_nothing(*pending)) {
        state_.margin_calls += position != 0;
        return erase_order(pending);
    }
    changed_prices();
    auto& order = *pending;
    order.steps = std::min(order.steps, std::abs(position));
    order.side = position > 0 ? Side::Sell : Side::Buy;
    // Issuing the order puts every exit to sleep.
    for (auto& lot : state_.lots) sleep_exits(lot);
    const auto number = state_.margin_calls++;
    order.terms.lot_id = money_ ? money_->margin_call_id(number) : std::to_string(number);
    orders_by_name_.clear();
    reset_book();
    if (order.terms.highest) return;
    // Without a price cap the call is an immediate close of its size on
    // every lot, sent by the account. The order only holds back the exits
    // until its turn. Each trades by the place a look last gave it.
    Cover call{order.terms, {},
               QuantityIntent::units(book_units(order.steps, market_.step)),
               {{Price::Market}}, false, order.place};
    call.terms.from = From::ThisPoint;
    Round round{match_, mark(state_.here), state_.here};
    for (auto row : ranked({})) attach(state_.lots[row.index], call, round, false, 0, order.steps);
    keep_cover(std::move(call), state_.cover.end());
    if (call_stopped()) erase_order(pending); // its exits keep their units without it
}

void Machine::look(double price) {
    look_with_position(price, money_ ? held() : 0);
}

void Machine::look_with_position(double price, Steps position) {
    check_finite("price", price);
    if (!money_) return;
    auto due = money_->look(mark(price), waiting());
    if (due.close) {
        account_close(std::move(*due.close));
        return; // The account close replaces any waiting or new margin call.
    }
    check_due(due);
    // Nothing held, or a new shortage, takes the waiting call away: a later one is a new call, with
    // a new place and the next number. It is made at every halt's look, also after a recovery.
    if (!position || due.sent) withdraw_call();
    if (!position) return;
    if (due.steps) update(due, position);
    issue_waiting_call();
}

// Send at the account look, for all that is held there, and
// take the order in the second round, even with a calculation between.
void Machine::account_close(Instruction terms) {
    const auto position = held();
    if (!position) return;
    withdraw_call();
    update({std::abs(position), std::numeric_limits<double>::infinity(), true}, position);
    auto& order = state_.orders.back();
    count_held(order); // a close that waits already is made anew
    order.terms = std::move(terms);
    orders_by_name_.clear();
    order.close = Scope{};
    closing_order(order.place);
    reset_book();
    for (auto& lot : state_.lots) sleep_exits(lot);
}

void Machine::take_call(Round& round, const TieRank& rank) {
    // Collect the whole call before its first fill can send another.
    if (!may_have_margin()) return;
    issue_waiting_call();
    const auto found = std::find_if(state_.orders.begin(), state_.orders.end(),
                                    [](const Order& o) { return o.margin; });
    if (found == state_.orders.end()) return;
    removing(*found);
    Order call = std::move(*found);
    state_.orders.erase(found);
    if (call.close) {
        if (lots().empty()) return;
        // The look counted it. An order that filled since then changes nothing.
        if (recounts_close()) count_held(call);
        call.margin = false; // the caller's close keeps its own fill reason
    } else if (!call.terms.highest) {
        // Like any other exit, each trades with its own units.
        for (const auto& lot : lots())
            for (const auto& x : lot.exits)
                if (x.cover == call.place)
                    collect(lot, x, round, false, [](const Working& p) { return p.steps; },
                            {}, rank);
        return;
    }
    round.enqueue({std::move(call), 0, 0}, rank);
}

void Machine::admit_working_order(bool exit) const {
    if (state_.orders.size() + state_.cover.size() < max_unfilled_orders_) return;
    const std::uint64_t exits = standing_exits() + exit;
    const std::uint64_t count = state_.orders.size() + exits + !exit;
    if (count <= max_unfilled_orders_) return;
    std::ostringstream text;
    text << "max_unfilled_orders: placing this order would make " << count
         << " unfilled orders open in the book, more than the limit of " << max_unfilled_orders_;
    if (exits) text << "; exit instructions among them: " << exits;
    throw coded<std::runtime_error>(RunFailureCode::max_unfilled_orders_exceeded,
                                    {{"count", count}, {"limit", max_unfilled_orders_}}, text.str());
}

void Machine::index_orders() {
    while (standing_.counted < orders().size()) {
        count_work(&order_action::TradeWork::indexed);
        const auto& order = orders()[standing_.counted++];
        standing_.margin |= order.margin;
        standing_.unnumbered |= !order.place;
        const auto due = trigger(order.working_price(), order.side, order.terms);
        if (due.kind == Price::Market || !std::isfinite(due.level)
            || order.terms.from == From::ThisPoint) {
            standing_.market = true;
            continue;
        }
        // The fixed grid preserves order. Store both bounds in the same
        // ticks used to compare each incoming price.
        const double tick = order_action::tick_index(due.level, market_.tick);
        standing_.ticks.add(due.reached_above(order.side), tick);
    }
}

// An order that leaves takes only itself out of the index. After one that
// may have set a bound, the next question reads the whole queue again.
void Machine::removing(const Order& order) {
    removing_order(order);
    auto kept = standing_;
    changed_orders();
    if (!kept.counted || kept.unnumbered || order.margin) return;
    const auto due = order.working_price();
    if (due.kind == Price::Market || !std::isfinite(due.level)
        || order.terms.from == From::ThisPoint) return;
    // A group disarms a stop-limit before taking it out. Which of its two
    // prices the index holds can no longer be told.
    if (order.team && order.price.kind == Price::StopLimit) return;
    count_work(&order_action::TradeWork::indexed);
    // The distance a limit asks for can only take its tick further away.
    const double tick = order_action::tick_index(due.level, market_.tick);
    if (due.reached_above(order.side) ? tick <= kept.ticks.above : tick >= kept.ticks.below) return;
    --kept.counted;
    kept.rested = 0;
    standing_ = kept;
}

bool Machine::may_reach(double price) const {
    if (orders().empty()) return false;
    if (standing_.counted != orders().size() || standing_.market) return true;
    const auto tick = order_action::tick_index(price, market_.tick);
    return !standing_.ticks.contains(tick);
}

bool Machine::index_band(double from) {
    index_orders();
    if (standing_.market || may_have_margin()) return false;
    for (const auto& plan : cover())
        if (plan.waiting) return false;
    Band band{standing_.ticks, {}, book_revision_};
    const auto index = [&](double price) { return order_action::tick_index(price, market_.tick); };
    for (const auto& lot : lots()) {
        const auto side = exit_side(lot);
        for (const auto& x : lot.exits) {
            const auto& trail = x.trail;
            if (trail.place) {
                const bool up = Price{Price::Trail}.reached_above(side);
                const double start = index(trail.start);
                if (!std::isfinite(start)) return false;
                // Even on the way back a pending pause splits the leg.
                if (trail.pending()) band.ticks.add(start >= from, start);
                if (!trail.best) {
                    if (initial_best(trail)) return false;
                    band.ticks.add(up, start);
                } else {
                    if (!std::isfinite(*trail.best)) return false;
                    const double toward = std::numeric_limits<double>::infinity();
                    band.prints.add(up, std::nextafter(*trail.best, up ? toward : -toward));
                }
            }
            if (x.asleep) continue;
            for (const auto& p : x.work) {
                if (!p.steps || !p.level) continue;
                if (x.terms.from == From::ThisPoint) return false;
                const auto due = trigger({p.kind, *p.level}, side, working_terms(x, p));
                if (due.kind == Price::Market || !std::isfinite(due.level)) return false;
                band.ticks.add(due.reached_above(side), index(due.level));
            }
        }
    }
    standing_.band = band;
    return true;
}

void Machine::start() {
    // Returned fills, slices and outcomes can outlive a calculation.
    // Reuse each workspace only when the machine is its last owner.
    for (auto* pool : {&match_, &output_})
        if (pool->use_count() == 1) (*pool)->rewind();
    // Without a play or a trade since the last calculation the projected
    // book still repeats the lots, and what was read from both holds.
    if (common_ != lots().size() || state_.book.size() != common_) reset_book();
    index_orders();
    for (auto it = state_.orders.begin() + standing_.rested; it != state_.orders.end(); ++it)
        it->first_leg = Passage::Continuous;
    standing_.rested = orders().size();
}

void Machine::rest_limits() {
    if (!exits_) return;
    for (auto& lot : state_.lots)
        for (auto& exit : lot.exits) {
            if (exit.asleep || exit.work.empty()) continue;
            const auto& limit = exit.work.front();
            if (limit.kind != Price::Limit || !working(limit)
                || limit.first_leg == Passage::Continuous) continue;
            exit.work.edit()[0].first_leg = Passage::Continuous;
        }
}

std::vector<Order>::iterator Machine::previous(Ticket ticket) {
    if (!ticket && !standing_.unnumbered && standing_.counted == orders().size())
        return state_.orders.end();
    return state_.orders.begin() + static_cast<std::ptrdiff_t>(row_of(ticket));
}

std::size_t Machine::row_of(Ticket ticket) const {
    const auto& rows = orders();
    const auto sought = [&](std::size_t row) {
        count_work(&order_action::TradeWork::queued);
        return rows[row].place == ticket && !rows[row].margin;
    };
    const auto search = [&]() -> std::size_t {
        // A call asks for its order a few times. A script sends its orders again as they
        // stand, one behind the other, or takes the oldest one first and moves it.
        for (const auto row : {found_, found_ + 1, std::size_t{0}})
            if (row < rows.size() && sought(row)) return row;
        // The rows stand in the order of their tickets. Only one that was put back, or that
        // took a new ticket where it stands, can lead this search astray.
        std::size_t row = 0, end = rows.size();
        while (row < end) {
            const auto middle = row + (end - row) / 2;
            count_work(&order_action::TradeWork::queued);
            if (rows[middle].place < ticket) row = middle + 1;
            else end = middle;
        }
        if (row < rows.size() && sought(row)) return row;
        for (row = 0; row < rows.size() && !sought(row);) ++row;
        return row;
    };
    const auto row = search();
    assert(rows.begin() + static_cast<std::ptrdiff_t>(row)
           == std::find_if(rows.begin(), rows.end(), [ticket](const Order& old) {
                  return old.place == ticket && !old.margin;
              }));
    return found_ = row;
}

Outcomes Machine::refuse(Ticket ticket, const std::string& key) {
    Outcomes result{{What::Refused, key, 0, 0, Why::None, state_.here}};
    const auto old = previous(ticket);
    if (old != state_.orders.end()) {
        leave(old->terms.group, std::exchange(old->team, 0));
        removing(*old);
        state_.orders.erase(old);
    }
    return result;
}

std::pair<Steps, std::size_t> Machine::prepare_close(const Scope& scope) {
    Steps held = 0;
    std::size_t count = 0;
    each_lot(scope, [&](std::size_t place, const Lot& lot) {
        sleep_exits(state_.lots[place]);
        held += lot.steps;
        ++count;
    });
    // An accepted close that names an id looks it up at the call.
    if (count && !scope.id.empty()) remember(scope.id);
    return {held, count};
}

Machine::Quote Machine::closing(Instruction terms, Scope scope, QuantityIntent wish) {
    check_reduction(terms, wish);
    terms.group.kind = Group::None;
    // Check a fixed amount before putting any exits to sleep. Only a
    // share above the whole can outgrow a balance that already fits.
    std::optional<Steps> requested;
    if (wish.kind() == QuantityIntent::Kind::Units || exceeds_whole(wish)) {
        Steps basis = 0;
        if (exceeds_whole(wish))
            each_lot(scope, [&](std::size_t, const Lot& lot) { basis += lot.steps; });
        requested = amount(wish, std::abs(basis));
        if (!requested)
            return {{std::move(terms), Side::Buy, 0, {}, std::move(scope)}, Why::UnrepresentableQuantity};
    }
    const auto [held, count] = prepare_close(scope);
    const auto side = held > 0 ? Side::Sell : Side::Buy;
    if (!held || book().size() < count)
        return {{std::move(terms), side, 0, {}, std::move(scope)}, Why::NothingToCover};
    const Steps have = std::abs(held);
    if (!requested) requested = amount(wish, have);
    if (!requested)
        return {{std::move(terms), side, 0, {}, std::move(scope)}, Why::UnrepresentableQuantity};
    const Steps steps = std::min({*requested, have, -sign(side) * reducible(terms)});
    return {{std::move(terms), side, std::max<Steps>(0, steps), {}, std::move(scope)}};
}

Fill Machine::allocation(Steps change, const Preferred& first) const {
    Fill fill;
    std::tie(fill.side, fill.steps) = as_trade(change);
    fill.taken = storage::Slice<Taken>(match_);
    fill.opened = spend(lots(), holdings_, fill.side, fill.steps, first,
        [&](const Lot& lot, Steps used, std::size_t i, Steps left) {
            fill.taken.push_back({lot.number, used, i, left, lot.opened_at});
        }).rest;
    return fill;
}

namespace {
// Direct settlement lends the machine a physical book. Requests already
// have a working book. Both size the change here and spend it with spend().
template<class Lots, class Includes>
execution::Status allocation_change(Steps& result, const Machine::Action& action,
        const Lots& lots, Side side, Includes includes, const std::function<double(std::size_t)>& quantity,
        const order_action::SizeStep& unit, double step, double tolerance) {
    using execution::Status;
    const auto* reduce = std::get_if<order_action::Reduce>(&action);
    const auto* flow = std::get_if<order_action::Transact>(&action);
    const auto* target = std::get_if<execution::ReverseTo>(&action);
    const double signed_units = flow ? flow->signed_units : target ? target->signed_units : 0;
    const double requested = reduce ? reduce->units : std::abs(signed_units);
    if (!std::isfinite(requested) || requested < 0 || (target && !requested))
        return Status::InvalidQuantity;

    // Preference is not a cap: spend can continue into nonmembers. Measure
    // the eligible book here, at this turn, before offering it a reduction.
    const bool short_book = side == Side::Sell;
    const bool opposite = !lots.empty() && (signed_units > 0) == short_book;
    order_action::BookSteps book{step};
    double held = 0;
    Steps available = 0;
    std::optional<Steps> boundary;
    bool progress = true;
    for (std::size_t i = 0; i < lots.size(); ++i) {
        const auto& lot = lots[i];
        if (!includes(lot)) continue;
        const double units = quantity(i);
        if (!(units > 0) || !std::isfinite(held + units)) return Status::InvalidBook;
        book.add(units);
        if ((reduce || (flow && opposite)) && requested > held)
            progress = progress && order_action::can_charge(held, units, requested, tolerance);
        held += units;
        const auto size = std::abs(lot.steps);
        if (size > std::numeric_limits<Steps>::max() - available) throw StepCountOverflow(held);
        available += size;
        // At the host's resolution a nearby FIFO boundary ends the cut.
        // Use its actual count so the book cannot retain a fractional lot.
        if (!step && tolerance > 0 && (reduce || (flow && opposite))
            && !boundary && std::abs(held - requested) <= tolerance)
            boundary = available;
    }
    const double position = short_book ? -held : held;
    if (target && !opposite) return Status::InvalidCloseTarget;
    if (target && !std::isfinite(held + requested)) return Status::UnrepresentableQuantity;
    if (!lots.empty() && !held) return Status::InvalidCloseTarget;
    if (reduce && !order_action::plan(position, *reduce, book)) return Status::UnrepresentableQuantity;
    if (flow && !order_action::plan(position, *flow, book)) return Status::UnrepresentableQuantity;
    // If a FIFO debit disappears off grid, only a reduction covering the
    // entire scope can spend its known count instead of the rounded request.
    const bool stalled = !progress && !order_action::on_quantity_grid(requested, book.step());
    if (stalled && (!reduce || requested < book.units(held)))
        return Status::UnrepresentableQuantity;
    // A same-side opening must not swallow the book already there. Check
    // before conversion: the opening itself may exceed the step count.
    if (flow && !opposite && held > tolerance && held + requested == requested)
        return Status::UnrepresentableQuantity;

    // An admitted quantity can be a rounded spelling of a whole count.
    // Never floor a sum of lot quantities to recover their step count.
    const auto count = [&](std::optional<Steps> room = {}) {
        if (const auto whole = order_action::grid_count(requested, unit))
            return room ? std::min(*whole, *room) : *whole;
        const auto size = whole_step_size(requested, unit);
        // A large count can round up when printed in units. Reading that
        // decimal again must not buy more steps than the grant supplied.
        if (size.units > requested) {
            const auto held = counted(order_action::held_step_count(requested, unit));
            if (held && book_units(*held, unit) == requested)
                return room ? std::min(*held, *room) : *held;
        }
        return size.clipped(room);
    };
    Steps change = available;
    if (reduce && !stalled) change = count(available);
    if (flow || target) {
        const auto amount = count();
        if (target && amount > std::numeric_limits<Steps>::max() - available)
            throw StepCountOverflow(held + requested);
        change = target ? available + amount : amount;
    }
    if (change && boundary) change = *boundary;
    if (!change) return Status::NoEffect;
    const bool buy = flow || target ? signed_units > 0 : short_book;
    result = buy ? change : -change;
    return Status::Applied;
}
} // namespace

execution::Status Machine::allocation(Fill& quote, const Action& action, const Preferred& first,
        const std::function<double(std::size_t)>& quantity, double step, double tolerance) const {
    using execution::Status;
    if (first && lots().empty()) return Status::InvalidCloseTarget;
    Steps signed_change;
    const auto status = allocation_change(signed_change, action, lots(),
        !lots().empty() && lots().front().steps < 0 ? Side::Sell : Side::Buy,
        [&](const Lot& lot) { return !first || first(lot); }, quantity, market_.step, step, tolerance);
    if (status != Status::Applied) return status;
    quote = first ? allocation(signed_change, first)
                  : allocation(signed_change, [](const Lot&) { return true; });
    return Status::Applied;
}

// The host lends its lots by index. A zero quantity excludes a nonmember
// without losing the indices that identify the closed trades.
execution::Status allocate_lots(const Machine::Action& action, double position, std::size_t count,
        const std::function<double(std::size_t)>& quantity, const order_action::SizeStep& unit,
        double step, double tolerance, const std::function<void(std::size_t, double, double)>& record,
        double& closed, double& opening) {
    using execution::Status;
    const auto* reduce = std::get_if<order_action::Reduce>(&action);
    const auto* flow = std::get_if<order_action::Transact>(&action);
    const auto* target = std::get_if<execution::ReverseTo>(&action);
    const double request = reduce ? reduce->units : flow ? std::abs(flow->signed_units)
                         : target ? std::abs(target->signed_units) : 0;
    struct Book {
        std::size_t length;
        const std::function<double(std::size_t)>& quantity;
        const order_action::SizeStep& unit;
        Steps direction;
        struct Holding {
            Steps steps;
            Side side() const { return lot_side(steps, false); }
        };
        Holding operator[](std::size_t i) const {
            return {direction * order_action::grid_count(quantity(i), unit).value_or(0)};
        }
        std::size_t size() const { return length; }
        bool empty() const { return !length; }
    };
    const auto side = position < 0 ? Side::Sell : Side::Buy;
    const Book lots{count, quantity, unit, sign(side)};
    LotBalance balance;
    bool counted = !request || order_action::on_quantity_grid(request, unit);
    for (std::size_t i = 0; counted && i < count; ++i) {
        if (!quantity(i)) continue;
        const Steps n = lots[i].steps;
        counted = n && trade_steps(std::abs(n), std::abs(balance.net)).has_value();
        if (counted) balance.add(n);
    }
    closed = opening = 0;
    if (counted) {
        Steps change;
        const auto member = [](Book::Holding lot) { return lot.steps != 0; };
        try {
            const auto status = allocation_change(change, action, lots, side, member, quantity,
                                                  unit, step, tolerance);
            if (status != Status::Applied) return status;
        } catch (const StepCountOverflow&) {
            return Status::UnrepresentableQuantity;
        }
        const auto [way, traded] = as_trade(change);
        const auto rest = spend(lots, balance, way, traded, member,
            [&](Book::Holding, Steps used, std::size_t i, Steps left) {
                record(i, left ? book_units(used, unit) : quantity(i), book_units(std::abs(left), unit));
            }).rest;
        closed = book_units(traded - rest, unit);
        opening = book_units(rest, unit);
        if (!step && tolerance > 0 && closed && !opening && (reduce || flow)
            && std::abs(request - closed) <= tolerance) closed = request;
        return Status::Applied;
    }

    // Direct imports may carry a fraction of a book unit or exceed the
    // step counter. Plan in their original units until the book fits.
    const bool against = flow && position && (flow->signed_units > 0) != (position > 0);
    const double demand = target || (!reduce && !flow) ? std::abs(position)
                        : reduce || against ? request : 0;
    if (reduce && !order_action::plan(position, *reduce)) return Status::UnrepresentableQuantity;
    if (flow && !order_action::plan(position, *flow)) return Status::UnrepresentableQuantity;
    const bool whole = target || (!reduce && !flow);
    for (std::size_t i = 0; i < count && (whole || closed < demand); ++i) {
        const double qty = quantity(i);
        if (!qty) continue;
        const double due = demand - closed;
        if (!whole && closed && due <= tolerance && qty > tolerance) break;
        if (!whole && !order_action::can_charge(closed, qty, demand, tolerance))
            return Status::UnrepresentableQuantity;
        const bool full = whole || qty - due <= tolerance || closed + qty == demand;
        const double units = full ? qty : due;
        record(i, units, full ? 0 : qty - units);
        closed = full ? closed + units : demand;
        if (!std::isfinite(closed)) return Status::UnrepresentableQuantity;
    }
    if (!whole && closed && std::abs(demand - closed) <= tolerance) closed = demand;
    if (target) opening = request;
    if (flow) opening = flow->opening_magnitude(order_action::StepBalance::uncharged(request, closed));
    return std::isfinite(closed + opening) ? Status::Applied : Status::UnrepresentableQuantity;
}

void Machine::play(const Order& order, Side side, Steps steps, Ticket owner, const Round* round,
                   storage::Index<>* touched) {
    ++book_revision_;
    auto& book = state_.book;
    const auto [rest, clean] = spend(book.rows_, book.balance(), side, steps, [&](const auto& lot) {
        if (owner) return lot.lot == owner;
        return !order.close || order.close->id.empty() || book.pool()->equal(lot.id, order.close->id);
    }, [&](auto& spent, Steps, std::size_t i, Steps left) {
        common_ = std::min(common_, i);
        book.set_steps(i, left);
        if (!spent.lot) return;
        if (touched) touched->insert(spent.lot);
        const auto found = std::find_if(state_.lots.begin(), state_.lots.end(),
            [&](const Lot& lot) { return lot.number == spent.lot; });
        if (found != state_.lots.end()) sleep_exits(*found, round);
    });
    if (clean < book.size()) book.remove_spent(clean);
    if (rest) book.push_back({order.terms.lot_id, sign(side) * rest, 0, rest < 0});
}

void Machine::withdrawn(const Cover& cover, Outcomes& result) {
    result.push_back({What::Cancelled, cover.terms.key, 0, 0, Why::Withdrawn, state_.here});
}

void Machine::withdrawn(const Exit& exit, Outcomes& result) {
    result.push_back({What::Cancelled, exit.terms.key, 0, 0, Why::Withdrawn, state_.here});
}

struct Machine::Withdrawals {
    Outcomes& result;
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
                              std::optional<std::size_t> cap, Address target, std::optional<OrderSize> limit) {
    Steps before_funds{};
    // The limit on the position applies only to an entry.
    return quote(std::move(terms), side, size, price, cap, target, cap ? limit : std::nullopt, before_funds);
}

Machine::Quote Machine::quote(Instruction terms, Side side, OrderSize size, Price price,
                              std::optional<std::size_t> cap, Address target, std::optional<OrderSize> limit,
                              Steps& before_funds) {
    check_order(terms, size.steps.value_or(0), price);
    if (price.kind == Price::Market) terms.group.kind = Group::None;
    Order next{std::move(terms), side, 0,
               on_tick(price, side, market_.tick, grid_),
               cap ? Order::Target{Order::Entry{}} : Order::Target{Order::Plain{}}};
    const auto old = previous(target.place);
    const bool same_member = old != state_.orders.end() && member(target, *old, next);
    const Steps on_side = cap ? projected() * sign(next.side) : 0;
    const Steps to_close = std::max<Steps>(0, -on_side);
    // Refuse an order the book cannot count. It takes no place and
    // leaves any standing order under the same name alone.
    if (!size.steps) return {std::move(next), Why::UnrepresentableQuantity};
    Steps own = *size.steps;
    if (limit) {
        // The limit, less how far the position and the older order are apart.
        // The older order is the one this call corrects. It counts with the
        // units of its call: what it closes, its sign, and what its group has
        // taken since. A call that corrects none counts 0 for it. What comes
        // out can lie below zero.
        const Steps older = same_member ? old->called() : 0;
        const Steps apart = on_side < 0 ? 0 : std::abs(difference(on_side, older));
        if (limit->steps) {
            own = std::min(own, *limit->steps - apart);
        } else {
            // A fine grid can count the order but not the whole limit. That
            // limit is more than the book can hold, so left is never below 0.
            const double left = limit->units - book_units(apart, market_.step);
            if (size.units > left) own = whole_step_size(left, market_.step).steps.value_or(own);
        }
    }
    const auto total = trade_steps(own, to_close);
    if (!total) return {std::move(next), Why::UnrepresentableQuantity};
    next.steps = *total;
    before_funds = next.steps;
    if (old != state_.orders.end() && !old->close && old->side != next.side)
        return {std::move(next), Why::DirectionChange};
    Why why = Why::NoUnits;
    if (money_) {
        // The funds count what the order does to the position. Units below
        // zero lower what this side holds, and need funds only beyond that.
        const bool below = next.steps < 0;
        const Steps units = std::abs(next.steps);
        const auto answer = money_->asked({cap.has_value(), below ? other_side(next.side) : next.side,
                                           below ? std::max<Steps>(0, units - on_side) : own, units,
                                           next.price, held(), mark(state_.here)});
        check(answer.units >= 0, "Allowed::units", "at least 0", answer.units);
        check(!std::isnan(answer.highest), "Allowed::highest", "a number other than NaN",
              answer.highest);
        if (answer.refused) why = Why::Money;
        next.steps = answer.refused ? 0 : below ? -answer.units : answer.units;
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

Outcomes Machine::place(Quote next, Ticket replace) {
    return submit(std::move(next), {replace, 0}, 0);
}

Outcomes Machine::replace(Ticket ticket, Quote next) {
    return place(std::move(next), ticket);
}

Outcomes Machine::amend(Address target, Quote next) {
    const auto old = previous(target.place);
    check(old != state_.orders.end(), "ticket", "a working order", target.place);
    // Only the same order can stay when this call gets no units. A call of
    // another kind of price or another group takes the older one away.
    if (!member(target, *old, next.order))
        return submit(std::move(next), {target.place, 0}, 0);
    const Ticket continuing = next.order.steps ? target.place : 0;
    return submit(std::move(next), target, continuing);
}

Outcomes Machine::submit(Quote quote, Address target, Ticket continuing, storage::Index<>* spent) {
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
    if (why == Why::UnrepresentableQuantity || why == Why::DirectionChange || (amend && why == Why::Money))
        return {{What::Refused, next.terms.key, before, before, why, state_.here}};
    const bool correction = amend && next.price.kind == Price::Market;
    // The same order called again keeps its turn. Compare the working ticks,
    // not the raw call prices. Another size, tick, function or group takes a
    // new turn, also in the calculation that sent the first one.
    const bool keep_place = amend && next.steps && member(target, *old, next)
        && old->price.level == next.price.level && old->price.limit == next.price.limit
        && old->steps == next.steps;
    if (keep_place) {
        if (old->terms.key != next.terms.key) changed_orders();
        else if (old->side != next.side) changed_prices();
        else ++book_revision_;
        if (old->terms.lot_id != next.terms.lot_id) orders_by_name_.clear();
        old->terms = std::move(next.terms);
        old->side = next.side;
        old->steps = next.steps;
        old->lowered = 0;
        return {{correction ? What::Corrected : What::Kept, old->terms.key,
                 before, before, Why::None, state_.here}};
    }
    if (next.steps && next.price.kind == Price::Market) {
        // A correction changes the magnitude already played, irrespective
        // of side. Replacing an order never undoes its earlier play.
        const auto [way, units] = correction ? as_trade(difference(next.steps, old->steps))
                                             : std::pair(next.side, next.steps);
        play(next, way, units, 0, nullptr, spent);
        if (correction) next.close = old->close; // the fill still starts in the first scope
    }
    Outcomes result(output_);
    if (next.steps) {
        const auto what = correction ? What::Corrected : found ? What::Replaced : What::Placed;
        result.push_back({what, next.terms.key, 0, before, Why::None, state_.here});
    } else {
        const auto what = found && why == Why::NoUnits ? What::Cancelled : What::Refused;
        result.push_back({what, next.terms.key, 0, 0, why, state_.here});
    }
    if (found) displace(old, continuing, result);
    if (!next.steps) return result;
    result.front().place = enqueue(std::move(next));
    return result;
}

void Machine::place_price(Instruction terms, Side side, Price price, Steps units, Order::Target target) {
    check_order(terms, units, price);
    if (price.kind == Price::Market) terms.group.kind = Group::None;
    enqueue({std::move(terms), side, units, price, std::move(target)});
}

// A deferred price stays addressable while its owner waits for units.
// It can arm at collection. Its sender checks the balance at the turn.
void Machine::sleep_prices(const storage::Index<>& spent,
                           const std::function<bool(const std::string&, const Lot&)>& belongs) {
    auto* const work = order_action::TradeWork::active;
    // Which lots were spent doesn't depend on the waiting price.
    storage::Rows<std::size_t> selected(match_);
    for (std::size_t i = 0; i < state_.lots.size() && selected.size() < spent.size(); ++i) {
        if (work) ++work->spent_looks;
        if (spent.count(state_.lots[i].number)) selected.push_back(i);
    }
    if (selected.empty()) return;
    for (const auto& order : orders()) {
        if (order.margin || order.price.kind == Price::Market) continue;
        for (const auto i : selected) {
            if (work) ++work->spent_looks;
            auto& lot = state_.lots[i];
            if (!belongs(order.terms.key, lot)) continue;
            if (std::any_of(lot.exits.begin(), lot.exits.end(),
                    [&](const Exit& x) { return x.terms.key == order.terms.key; })) continue;
            if (!lot.exits.capacity()) lot.exits.swap(exit_storage_);
            auto& exit = lot.exits.emplace_back();
            ++exits_;
            exit.number = order.place;
            exit.terms = order.terms;
            exit.asleep = true;
        }
    }
}

void Machine::retire_price(const std::string& key, const std::function<void(const Lot&, Exit&)>& retain) {
    for (auto& lot : state_.lots) {
        const auto deferred = [&](const Exit& x) { return !x.cover && x.terms.key == key; };
        if (erase_exits(lot, [&](const Exit& x) { return deferred(x) && !x.asleep; })) ++book_revision_;
        for (auto& x : lot.exits) {
            if (!deferred(x)) continue;
            retain(lot, x);
            ++book_revision_;
        }
    }
}

void Machine::return_price(const Order& order) {
    // Collection removed this ticket, not its priority or group.
    state_.orders.push_back(order);
    changed_orders();
}

void Machine::turn_price(Ticket place, Side side, Price price) {
    const auto order = previous(place);
    if (order == state_.orders.end() || order->side == side) return;
    order->side = side;
    order->price = price;
    order->armed = false;
    changed_orders();
}

Ticket Machine::enqueue(Order order) {
    admit_working_order();
    order.place = ++state_.tail;
    // A working price joins its group even when its size comes at the match.
    order.team = join(order.terms.group, order.place);
    state_.orders.push_back(std::move(order));
    ++book_revision_;
    index_orders();
    return state_.tail;
}

void Machine::displace(std::vector<Order>::iterator old, Ticket continuing,
                       Outcomes& result) {
    if (old->team && old->terms.group.kind == Group::Cancel && !continuing) {
        const auto group = old->terms.group;
        Withdrawals withdrawals{result, state_.here, &*old};
        act(group, nullptr, nullptr, &withdrawals);
    } else {
        leave(old->terms.group, std::exchange(old->team, 0));
        removing(*old);
        state_.orders.erase(old);
    }
}

bool Machine::in_group(Ticket ticket, const Group& group) const {
    if (!ticket) return false;
    for (const auto& order : orders())
        if (order.place == ticket) return group_member(order, group);
    for (const auto& lot : lots())
        for (const auto& x : lot.exits)
            if ((x.number == ticket || x.cover == ticket) && group_member(x, group)) return true;
    return false;
}

// The filling order has already left the queue. Only working members
// participate; a call that covers future lots is not itself an order.
bool Machine::act(const Group& group, const Turn* filled, Round* round, Withdrawals* withdrawals,
                  const Affected& affected) {
    if (filled ? !filled->order.team : group.kind != Group::Cancel) return false;
    ++book_revision_;
    const auto belongs = [&](const auto& item) {
        return group_member(item, group, filled ? filled->order.team : 0);
    };
    const auto withdraw = [&](Side side) {
        return group.kind == Group::Cancel || side != filled->order.side;
    };
    // Plain orders have left the book of orders. A collected exit
    // still answers to its group only while it works on its lot.
    const auto withdraw_turns = [&](Ticket exit) {
        if (!round) return;
        for (auto* list : {&round->turn, &round->later})
            for (std::size_t i = 0; i < list->size(); ++i) {
                auto due = (*list)[i];
                if (due.exit == exit && due.order.team && due.order.team == filled->order.team
                    && withdraw(due.order.side)) {
                    if (due.order.place == filled->order.place || !due.order.place) continue;
                    if (affected && !exit && !affected(list->pool()->load(due.order.terms.key))) continue;
                    if (list == &round->turn) --round->pending;
                    due.order.place = 0;
                    list->set(i, due);
                    round->collected.erase(exit); // made anew, it gets a turn again
                }
            }
    };
    withdraw_turns(0);
    struct Survivor {
        bool own;
        Ticket first;
        std::size_t index, exit = std::string::npos, leg = 0;
    };
    storage::Rows<Survivor> queue(match_);
    // A fill lowers the others by its units, with their sign: units below
    // zero raise them. An order brought down to zero or past it is gone.
    const auto lower = [&](Steps& steps, Side side) {
        steps = withdraw(side) ? 0 : std::max<Steps>(0, difference(steps, filled->order.steps));
    };
    for (std::size_t i = 0; i < state_.orders.size(); ++i) {
        auto& order = state_.orders[i];
        if (!belongs(order)) continue;
        if (affected && !affected(order.terms.key)) continue;
        // A same-side cut waits for the size. Only a withdrawal or a cut
        // that spends known units takes the price out of the queue.
        const auto before = order.steps, called = order.called();
        lower(order.steps, order.side);
        order.lowered = difference(called, order.steps);
        order.armed = false;
        if (order.steps || (!before && !withdraw(order.side))) {
            queue.push_back({false, order.place, i});
        } else {
            if (withdrawals) withdrawals->order(order);
            removing(order);
            order.place = 0;
        }
    }
    for (std::size_t i = 0; i < state_.lots.size(); ++i) {
        auto& lot = state_.lots[i];
        if (group.kind == Group::Cancel) {
            erase_exits(lot, [&](const Exit& x) {
                if (!belongs(x) || (affected && !affected(x.terms.key))) return false;
                if (round && round->collected.count(x.number)) withdraw_turns(x.number);
                if (withdrawals) withdrawn(x, withdrawals->result);
                return true;
            });
            continue;
        }
        for (std::size_t j = 0; j < lot.exits.size(); ++j) {
            auto& x = lot.exits[j];
            if (!belongs(x)) continue;
            const bool collected = round && round->collected.count(x.number);
            if (affected && (!collected || withdraw(exit_side(lot))) && !affected(x.terms.key)) continue;
            if (collected) withdraw_turns(x.number);
            Ticket first = x.work.front().place;
            for (auto& work : x.work.edit()) {
                first = std::min(first, work.place);
                if (!work.steps) continue;
                lower(work.steps, exit_side(lot));
                round->reduced.insert({x.number, work.kind});
            }
            if (std::none_of(x.work.begin(), x.work.end(), working)) {
                x.team = 0; // leave below frees the name after all reductions
                continue;
            }
            for (std::size_t k = 0; k < x.work.size(); ++k)
                queue.push_back({lot.number == filled->owner, first, i, j, k});
        }
    }
    // An exit takes its turn by its oldest leg. Keep its legs together,
    // and put the neighbours of the filling exit last.
    queue.stable_sort([](const Survivor& a, const Survivor& b) {
        return std::tie(a.own, a.first) < std::tie(b.own, b.first);
    });
    for (const auto& member : queue) {
        const Ticket place = ++state_.tail;
        Ticket old;
        if (member.exit == std::string::npos) {
            changed_orders();
            old = std::exchange(state_.orders[member.index].place, place);
            round->moved(old, place);
        } else {
            auto& work = state_.lots[member.index].exits[member.exit].work;
            old = std::exchange(work.edit()[member.leg].place, place);
        }
        // A reduction changes the turn, not where the price was met.
        if (round->met.erase(old)) round->met.insert(place);
        requeued(old, place);
    }
    const bool removed = erase_if(state_.orders, [](const Order& order) {
        return !order.place;
    });
    if (filled) leave(group, filled->order.team, round);
    else state_.groups.erase({group.kind, group.name});
    return removed;
}

Outcomes Machine::cancel(const std::set<Ticket>& tickets) {
    storage::Index<> selected(match_);
    for (auto number : tickets) selected.insert(number);
    return cancel_index(selected);
}

Outcomes Machine::cancel_index(const storage::Index<>& tickets, const Cover* successor,
                               const Group& continuing) {
    return cancel_selected(tickets, nullptr, successor, continuing);
}

Outcomes Machine::cancel_selected(const storage::Index<>& tickets, const Targets* targets,
                                  const Cover* successor, const Group& continuing) {
    return remove_selected(tickets, targets, successor, &continuing);
}

Outcomes Machine::remove_selected(const storage::Index<>& tickets, const Targets* targets,
                                  const Cover* successor, const Group* continuing) {
    Outcomes result(output_);
    // A call that finds nothing takes nothing out. Its look comes all the same.
    if (tickets.empty() && (!targets || targets->empty())) {
        if (exits_) look_at_lots();
        return result;
    }
    ++book_revision_;
    Withdrawals withdrawals{result, state_.here};
    struct Removal { Group::Kind kind; storage::Text name; Ticket team; };
    storage::Rows<Removal> groups(match_);
    const auto matches = [&](const auto& item, bool selected) {
        if (!selected) return false;
        if (item.team)
            groups.push_back({item.terms.group.kind, match_->save(item.terms.group.name), item.team});
        return true;
    };
    // One ticket is known by its number. Several are looked up only for
    // what lies within their range.
    const auto range = tickets.span();
    const auto listed = [&](Ticket number) {
        if (number < range.first || number > range.second) return false;
        if (range.first == range.second) return true;
        count_work(&order_action::TradeWork::lookups);
        return tickets.count(number);
    };
    bool removed = erase_if(state_.orders, [&](const Order& o) {
        if (o.margin || !matches(o, listed(o.place))) return false;
        withdrawals.order(o);
        removing(o);
        return true;
    });
    removed |= erase_covers([&](const Cover& c) {
        if (!listed(c.number) || queued(c)) return false;
        withdrawn(c, result);
        return true;
    });
    // A call can end while its orders on other lots keep working.
    // Withdrawing those alone does not undo earlier plays.
    Ticket continuing_team = 0;
    // While no lot has an exit there is no lot to ask, now or below.
    const auto asked = exits_ ? state_.lots.size() : 0;
    count_work(&order_action::TradeWork::asked, asked);
    for (std::size_t i = 0; i < asked; ++i) {
        auto& lot = state_.lots[i];
        if (lot.exits.empty()) continue;
        Ticket replaced_team = 0;
        const Ticket target = targets ? targets->find(lot.number).value_or(0) : 0;
        erase_exits(lot, [&](const Exit& x) {
            const bool take = matches(x, targets ? target == x.number : listed(x.number));
            if (take && x.team && successor && successor->terms.group.kind == Group::Cancel
                && successor->terms.group == x.terms.group && successor->scope.includes(lot.id)
                && std::equal(x.legs.begin(), x.legs.end(), successor->legs.begin(), successor->legs.end(),
                              [](const Leg& a, const Leg& b) { return a.kind == b.kind; }))
                replaced_team = x.team;
            if (take) withdrawn(x, result);
            return take;
        });
        // A replacement joins the back of the lot's list. Only a grant
        // after the older plans keeps the other cancel members standing.
        if (replaced_team) {
            LotClaims claims{lot};
            for (const auto& peer : lot.exits) claims.take(peer);
            if (claims.take(successor->sender, amount(successor->wish, lot.size).value_or(0)))
                continuing_team = replaced_team;
        }
    }
    for (const auto& [kind, name, team] : groups) {
        const Group group{kind, match_->load(name)};
        if (continuing && group.kind == Group::Cancel && team != continuing_team && !(group == *continuing))
            removed |= act(group, nullptr, nullptr, &withdrawals);
        else leave(group, team);
    }
    if (asked) look_at_lots();
    if (removed) reset_book();
    return result;
}

void Machine::look_at_lots() {
    // Where every exit stays as it is, no lot needs the look or its place in the order.
    if (std::all_of(lots().begin(), lots().end(), [](const Lot& lot) { return stays(lot); })) return;
    Round round{match_, mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    for (auto row : ranked({}, true)) review(state_.lots[row.index], round, round.price);
}

Outcomes Machine::cancel_all() {
    Outcomes result(output_);
    Withdrawals withdrawals{result, state_.here};
    for (const auto& order : orders()) {
        if (!order.margin) withdrawals.order(order);
        else {
            // A call cancelled before issue still spends its number.
            state_.margin_calls += awaiting_number(order);
            end_cover(order.place);
        }
    }
    // Only the account's compulsory close has a scope in the margin slot.
    if (erase_if(state_.orders, [](const Order& o) { return !o.margin || !o.close; }))
        changed_orders();
    erase_covers([&](const Cover& c) { withdrawn(c, result); return true; });
    state_.groups.clear();
    for (auto& lot : state_.lots) {
        erase_exits(lot, [&](const Exit& x) { withdrawn(x, result); return true; });
        lot.spent = {};
    }
    reset_book();
    return result;
}

storage::Rows<Machine::RankedLot> Machine::ranked(const Scope& scope, bool with_exits) {
    storage::Rows<RankedLot> selected(match_);
    each_lot(scope, [&](std::size_t place, const Lot& lot) {
        if (!with_exits || !lot.exits.empty() || !lot.spent.empty()) selected.push_back({place});
    });
    if (scope.id.empty() && selected.size() > 1) {
        count_work(&order_action::TradeWork::ranked, selected.size());
        const auto count = state_.seen.size();
        const auto span = State::first_places * std::max<std::size_t>(count, 1);
        for (std::size_t i = 0; i < selected.size(); ++i) {
            const auto index = selected[i].index;
            const auto& lot = lots()[index];
            auto& names = state_.seen_at;
            const auto at = names.find({0, lot.id});
            auto node = at ? names.nodes[*at] : State::Names::Node{};
            if (at && node.visit != State::Names::none) {
                names.slot(node.hash, state_);
                node = names.nodes[*at];
            }
            const auto younger = at ? count - 1 - *at : count;
            const auto hash = at ? node.hash : name_hash(lot.id);
            const auto split = hash & (state_.name_places - State::first_places);
            auto base = rank_(lot.id, count, younger) % span;
            if (at && node.visit != State::Names::none)
                base = base - base % count + names.position(node.visit);
            else if (at && node.order != *at)
                base = base - base % count + (count - 1 - node.order);
            selected.set(i, {index, split, base});
        }
        selected.stable_sort([](const auto& a, const auto& b) {
            return std::tie(a.split, a.base) < std::tie(b.split, b.base);
        });
    }
    return selected;
}

namespace {
struct TrailPosition {
    Ticket place;
    std::size_t lot, exit;
    Ticket number = 0;
    bool operator<(const TrailPosition& other) const { return place < other.place; }
};
} // namespace

// A start has one halt per place in its call. On removal the younger
// trails take the marks of their predecessors, in trail order.
void Machine::release_start(Ticket cover, const TrailState& old, Ticket kept) {
    if (!old.place || old.place == kept) return;
    storage::Rows<TrailPosition> younger(match_);
    for (std::size_t i = 0; i < lots().size(); ++i)
        for (std::size_t j = 0; j < lots()[i].exits.size(); ++j) {
            const auto& x = lots()[i].exits[j];
            if (x.cover == cover && x.trail.start == old.start && x.trail.place > old.place)
                younger.push_back({x.trail.place, i, j});
        }
    younger.stable_sort(std::less<TrailPosition>{});
    auto mark = old.halt;
    for (auto row : younger) std::swap(state_.lots[row.lot].exits[row.exit].trail.halt, mark);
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
    double reached = at;
    std::array<Working, 2> work{};
    const auto count = resolve(lot, legs, market_, round.chart, grid_, instruction, money_,
                               next, reached, wanted, state_.tail, now, work);
    release_start(x.cover, old, next.place);
    x.trail = next;
    if (money_ && next.best && (!old.best || old.place != next.place))
        money_->activated(instruction, next.place, next.trigger(), reached, exit_side(lot), units, lot.number);
    // An activation callback could have read the previous grant.
    ++book_revision_;
    if (terms) attached(x.number, terms->number);
    bool kept = count == x.work.size();
    const bool continuing = !x.asleep && x.terms.group == instruction.group
        && (!terms || x.sender == terms->sender);
    // A direct repeat compares the whole bracket before the individual
    // records. A trail's start and offset matter only through its stop.
    bool repeat = terms && continuing && kept && x.terms.key == instruction.key
        && x.scope.id == terms->scope.id;
    for (std::size_t i = 0; i < count; ++i) {
        auto& p = work[i];
        p.client_terms = legs[p.leg].client_terms;
        p.steps = units;
        if (units && p.level) p.reservation = Grant{p.level, units, p.client_terms};
        if (terms) p.last_call = p.reservation;
        if (repeat) {
            const auto& prior = x.work[i];
            repeat = prior.kind == p.kind && prior.last_call == p.last_call;
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        auto& p = work[i];
        // Only an awake exit can reuse a priced leg of the same kind and group.
        const auto found = std::find_if(x.work.begin(), x.work.end(),
            [&](const Working& w) { return w.kind == p.kind; });
        const auto prev = found == x.work.end() ? std::nullopt : std::optional{*found};
        const bool same = continuing && prev;
        // A group may have cut the price to zero without ending its
        // reservation. A fresh grant after sleep or absence starts anew.
        if (p.reservation) {
            const auto& scope = terms ? terms->scope : x.scope;
            if (same && prev->reservation) p.entry = prev->entry;
            else if (!scope.id.empty()) p.entry = state_.seen_at.at({0, scope.id});
        }
        if (!terms && same) p.last_call = prev->last_call;
        // A group cut to zero leaves the order in place for a repeat.
        if (same && p.reservation && (repeat
            || (prev->reservation == p.reservation
                && (target == x.number || x.made == wanted || x.made != units)))) {
            const auto grant = *p.reservation;
            p.reservation = prev->reservation;
            p.place = prev->place;
            p.first_leg = prev->first_leg;
            p.steps = prev->steps;
            if (Grant{prev->level, prev->steps, prev->client_terms} == grant) {
                priced(x.number, p);
            } else {
                p.level = prev->level;
                // Invariant: every work row's leg indexes the x.legs it is read against (legs, from here on).
                if (prev->leg < legs.size() && prev->leg < x.legs.size()
                    && legs[prev->leg].kind == x.legs[prev->leg].kind)
                    p.leg = prev->leg;
                p.client_terms = prev->client_terms;
            }
            continue;
        }
        // A cut has already assigned this price its size and turn.
        if (target != x.number && !x.asleep && prev
            && round.reduced.count({x.number, p.kind})
            && !prev->steps) {
            p.place = prev->place;
            p.first_leg = prev->first_leg;
            p.steps = prev->steps;
        } else {
            const bool retain = same && Grant{prev->level, prev->steps} == Grant{p.level, units};
            const Ticket accepted = terms && x.work.empty() && money_
                ? money_->pending_ticket(lot.number, terms->number, p.leg) : 0;
            p.place = retain ? prev->place : accepted ? accepted : ++state_.tail;
            if (p.kind == Price::Limit) p.first_leg = retain ? prev->first_leg : round.passage();
            if (same && !prev->steps && prev->reservation && p.reservation)
                p.reservation = prev->reservation;
            if (!terms && !retain) p.last_call.reset();
            kept &= retain;
        }
        priced(x.number, p);
    }
    // A claim can outlive every order in the group.
    const auto end = work.begin() + count;
    const auto member = std::find_if(work.begin(), end, working);
    if (x.team && (member == end || !(x.terms.group == instruction.group)))
        leave(x.terms.group, std::exchange(x.team, 0), &round);
    if (member != end && !x.team) x.team = join(instruction.group, member->place);
    if (terms) {
        x.terms = instruction;
        x.legs = legs;
        x.cover = terms->number;
        x.sender = terms->sender;
        x.scope = terms->scope;
        x.wish = terms->wish;
    }
    x.work.assign(work.data(), work.data() + count);
    x.made = units;
    x.asleep = false;
    if (round.visit == Visit::OnTheWay) round.made.insert(x.number);
    return kept ? What::Kept : What::Replaced;
}

What Machine::review(Lot& lot, Round& round, double at, Ticket target, const Cover* terms, bool birth) {
    // An own fill can leave a second reservation standing until this
    // look. Release it before any plan takes a share of the remainder.
    if (!lot.spent.empty()) {
        const auto spent = [&](const Exit& x) { return lot.spent_exit(x.number); };
        for (auto& x : lot.exits) {
            if (!spent(x)) continue;
            release_start(x.cover, x.trail);
            leave(x.terms.group, std::exchange(x.team, 0), &round);
        }
        if (erase_exits(lot, spent)) ++book_revision_;
        lot.spent = {};
    }
    What result = What::Nothing;
    const auto side = exit_side(lot);
    LotClaims claims{lot};
    for (auto& x : lot.exits) {
        const bool selected = target && x.number == target;
        const auto* next = selected ? terms : nullptr;
        const Steps wanted = claims.take(next ? next->sender : x.sender, x.plan, &x);
        if (!selected && (birth || stays(x, wanted))) continue;
        const bool market = at_market(next ? next->legs : x.legs);
        const Steps old = x.work.empty() ? 0 : x.work.front().steps;
        const bool fresh = x.asleep || (market && (selected || !old));
        if (fresh && round.collected.count(x.number)) round.collected.set(x.number, false);
        // The position on the lot's side cuts the claim. Without one there is no grant.
        const Steps on_side = -sign(side) * reducible(next ? next->terms : x.terms);
        const Steps units = on_side > 0 ? std::min(wanted, on_side) : 0;
        const Ticket tracking = x.trail.best ? x.trail.place : 0;
        const auto made = make(lot, x, round, at, wanted, units, target, next);
        // The lot sees the first best even when this print improves it.
        if (!birth && money_ && x.trail.best && x.trail.place != tracking)
            money_->observe_lot(lot.number, initial_best(x.trail).value_or(*x.trail.best));
        if (selected) result = made;
        if (market && units) {
            const auto [way, more] = fresh ? std::pair(side, units) : as_trade(units - old);
            play({x.terms, side, units, {}, {}, x.work.front().place, false}, way, more, lot.number, &round);
            x.asleep = false;
        }
    }
    return result;
}

What Machine::attach(Lot& lot, const Cover& cover, Round& round, bool birth, Ticket replace,
                     std::optional<Steps> plan) {
    // A waiting share first has a basis when its lot opens.
    if (!plan) {
        if (is_account_call(cover.terms)) {
            plan = counted(order_action::held_step_count(cover.wish.units(), market_.step));
        } else {
            plan = amount(cover.wish, lot.size);
        }
        if (!plan) return What::Refused;
    }
    auto& exits = lot.exits;
    if (!exits.capacity()) exits.swap(exit_storage_);
    auto it = std::find_if(exits.begin(), exits.end(),
        [replace](const Exit& x) { return x.number == replace; });
    const bool found = it != exits.end();
    if (!found) {
        ++book_revision_;
        if (!birth && is_close(cover.legs))
            it = std::find_if(exits.begin(), exits.end(), [](const Exit& x) { return !is_close(x.legs); });
        it = exits.emplace(it);
        ++exits_;
        // The reservation can use its first accepted leg's ticket. It
        // needs no extra queue position just to bind the opening.
        if (birth && money_) {
            for (std::size_t i = 0; i < cover.legs.size() && !it->number; ++i)
                it->number = money_->pending_ticket(lot.number, cover.number, i);
        }
        if (!it->number) it->number = ++state_.tail;
    }
    // The plan reserves units even when there is no price to trade at.
    it->plan = *plan;
    if (!birth) {
        const auto made = review(lot, round, round.price, it->number, &cover);
        return found ? made : What::Placed;
    }
    // Distances start at the booked price. A due child joins this round.
    review(lot, round, lot.opened_at, it->number, &cover, true);
    collect(lot, *it, round, false);
    return What::Placed;
}

bool Machine::has_exit_target(const Scope& scope) const {
    // With no lot in scope, only a working opening can carry the exit.
    if (has_lot(scope)) return true;
    const auto opens = [](const Order& order) { return !order.margin && !order.close; };
    // Most scripts send an exit right behind its entry.
    if (!orders().empty() && opens(orders().back()) && scope.includes(orders().back().terms.lot_id)) return true;
    bool found = false;
    each_order(scope, [&](std::size_t, const Order& order) { return !(found = opens(order)); });
    return found;
}

Outcome Machine::protect(Cover next, const Targets& targets) {
    return reserve_cover(std::move(next), 0, targets);
}

Outcome Machine::amend(Ticket ticket, Cover next, const Targets& targets) {
    return reserve_cover(std::move(next), ticket, targets);
}

Outcome Machine::close_lots(Ticket ticket, Cover next, const Targets& targets) {
    if (!has_lot(next.scope)) {
        check_reduction(next.terms, next.wish);
        return {What::Nothing, next.terms.key, 0, 0, Why::None, state_.here};
    }
    return ticket ? amend(ticket, std::move(next), targets) : protect(std::move(next), targets);
}

Outcome Machine::reserve_cover(Cover next, Ticket replace, const Targets& targets) {
    Outcome result{What::Nothing, next.terms.key, 0, 0, Why::None, state_.here};
    if (!has_exit_target(next.scope)) return result;
    check_reduction(next.terms, next.wish);
    std::optional<Steps> fixed;
    if (next.wish.kind() == QuantityIntent::Kind::Units) {
        fixed = amount(next.wish, 0);
        if (!fixed)
            return {What::Refused, next.terms.key, replace, replace, Why::UnrepresentableQuantity, state_.here};
    }
    const auto project = money_ ? money_->exit_level() : nullptr;
    for (auto& leg : next.legs.edit()) {
        check(leg.kind != Price::StopLimit, "Leg::kind", "Market, Limit, Stop or Trail", leg.kind);
        leg.level = leg_level(leg);
        if (!leg.from_opening && !project && leg.kind != Price::Market && !leg.implicit_trail())
            check_finite("Leg::level", leg.level);
        if (leg.kind == Price::Trail && !std::isnan(leg.offset)) check_amount("Leg::offset", leg.offset);
    }
    const auto mine = ranked(next.scope);
    if (exceeds_whole(next.wish)) {
        for (auto row : mine) {
            const auto& lot = state_.lots[row.index];
            if (targets.count(lot.number) && !amount(next.wish, lot.size))
                return {What::Refused, next.terms.key, replace, replace, Why::UnrepresentableQuantity, state_.here};
        }
    }
    auto old = state_.cover.end();
    if (replace) {
        const auto wanted = [replace](const Cover& c) { return c.number == replace; };
        old = state_.cover.begin() + static_cast<std::ptrdiff_t>(find_call(next.scope, wanted));
        // It can have been a call for other lots.
        if (old == state_.cover.end()) old = std::find_if(state_.cover.begin(), state_.cover.end(), wanted);
    }
    if (old != state_.cover.end()) next.sender = old->sender;
    else admit_working_order(true);
    if (at_market(next.legs)) {
        next.terms.group = {};
        for (auto row : mine) sleep_exits(state_.lots[row.index]);
    }
    // An accepted exit that names an id puts it in the table at the call.
    if (!next.scope.id.empty()) remember(next.scope.id);
    next.waiting = mine.empty();
    next.number = ++state_.tail;
    reserved(replace, next.number);
    Round round{match_, mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    auto& what = result.what;
    for (auto row : mine) {
        auto* lot = &state_.lots[row.index];
        const auto target = targets.find(lot->number);
        if (!target) continue;
        // A spent id no longer covers this lot, so its call brings no look.
        if (*target && std::none_of(lot->exits.begin(), lot->exits.end(),
            [&](const Exit& x) { return x.number == *target; })) continue;
        what = attach(*lot, next, round, false, *target, fixed);
    }
    keep_cover(std::move(next), old);
    return result;
}

// Whether the exit stands as its cover's call made it: awake, with the units
// its plan claims now, each price with the level, the units and the turn it
// got there. No other exit of the lot waits for a look.
bool Machine::as_called(const Lot& lot, const Exit& called, const Cover& cover, Steps room) const {
    // A cut of the request changes the wish of the cover alone.
    if (called.asleep || !lot.spent.empty() || !same_wish(called.wish, cover.wish)) return false;
    LotClaims claims{lot};
    Steps wanted = 0;
    for (const auto& x : lot.exits) {
        const Steps claim = claims.take(x);
        if (&x == &called) wanted = claim;
        else if (!stays(x, claim)) return false;
    }
    const Steps on_side = -sign(exit_side(lot)) * room;
    const Steps units = on_side > 0 ? std::min(wanted, on_side) : 0;
    if (called.made != units) return false;
    const bool works = units && !called.work.empty();
    if (works ? cover.terms.group.kind != Group::None && !called.team : called.team != 0) return false;
    for (const auto& price : called.work) {
        std::optional<Grant> grant;
        if (units) grant = Grant{price.level, units, price.client_terms};
        if (price.steps != units || !(price.reservation == grant) || !(price.last_call == grant)) return false;
    }
#ifndef NDEBUG
    // Making the exit anew has to end at the very same prices.
    assert(called.plan == amount(cover.wish, lot.size));
    auto trail = called.trail;
    auto reached = state_.here;
    auto tail = state_.tail;
    std::array<Working, 2> made{};
    const auto count = resolve(lot, cover.legs, market_, state_.here, grid_, cover.terms, money_,
                               trail, reached, wanted, tail, mark(state_.here), made);
    assert(count == called.work.size() && !trail.place && tail == state_.tail);
    for (std::size_t i = 0; i < count; ++i) {
        const auto price = called.work[i];
        assert(made[i].kind == price.kind && made[i].level == price.level && made[i].leg == price.leg
               && cover.legs[price.leg].client_terms == price.client_terms);
    }
#endif
    return true;
}

// The same for every lot that the call means. Without one, it still waits.
bool Machine::as_called(const Cover& cover, Steps room, const std::function<bool(const Lot&)>& used_up) const {
    bool waiting = true, same = true;
    each_lot(cover.scope, [&](std::size_t, const Lot& lot) {
        waiting = false;
        // A call reaches the first exit of its key on each lot.
        const auto x = std::find_if(lot.exits.begin(), lot.exits.end(), [&](const Exit& exit) {
            return exit.cover == cover.number || exit.terms.key == cover.terms.key;
        });
        if (x == lot.exits.end()) return same = used_up(lot);
        return same = x->cover == cover.number && as_called(lot, *x, cover, room);
    });
    return same && waiting == cover.waiting && (!waiting || has_exit_target(cover.scope));
}

std::optional<Outcome> Machine::repeated(Ticket ticket, const Cover& next,
                                         const std::function<bool(const Lot&)>& used_up) {
    const auto standing = find_call(next.scope, [ticket](const Cover& c) { return c.number == ticket; });
    if (standing == state_.cover.size()) return {};
    auto* cover = &state_.cover[standing];
    if (is_account_call(next.terms) || !same_words(*cover, next)
        || cover->legs.size() != next.legs.size()) return {};
    for (std::size_t i = 0; i < next.legs.size(); ++i) {
        const auto old = cover->legs[i], leg = next.legs[i];
        // A trail follows the price of the call, not its words alone.
        if (leg.kind == Price::Trail || leg.kind != old.kind || leg.from_opening != old.from_opening
            || !same_number(leg_level(leg), old.level) || !same_number(leg.offset, old.offset)
            || leg.client_terms != old.client_terms) return {};
    }
    if (at_market(cover->legs)) return {};
    const Steps room = reducible(cover->terms);
    if (known_.revision != book_revision_ || known_.room != room) known_ = {book_revision_, room, state_.tail};
    const bool known = ticket > known_.last;
    assert(!known || as_called(*cover, room, used_up));
    if (!known) {
        count_work(&order_action::TradeWork::rechecked);
        if (!as_called(*cover, room, used_up)) return {};
    }
    // The table of names has this one since the call was first taken. The
    // question whether the table grows comes with every call.
    if (!cover->scope.id.empty()) state_.seen_at.lookup(state_);
    cover->number = ++state_.tail;
    bool covers = false;
    each_lot(cover->scope, [&](std::size_t place, const Lot&) {
        for (auto& x : state_.lots[place].exits) {
            if (x.cover != ticket) continue;
            x.cover = cover->number;
            covers = true;
        }
    });
    reserved(ticket, cover->number);
    return Outcome{covers ? What::Kept : What::Nothing, cover->terms.key, 0, 0, Why::None, state_.here};
}

void Machine::keep_cut(Ticket cover, const QuantityIntent& wish, Steps left) {
    ++book_revision_;
    for (auto& c : state_.cover)
        if (c.number == cover) c.wish = wish;
    for (auto& lot : state_.lots) {
        for (auto& x : lot.exits) {
            if (x.cover != cover) continue;
            x.plan = std::min(x.plan, left);
            if (x.asleep || x.work.empty()) continue;
            // The fill's own look still counted from the old plan, so its
            // grant can be too large or too small.
            const Steps units = claimed(lot.units(), x.plan);
            for (auto& work : x.work.edit()) {
                work.steps = units;
                if (work.reservation) work.reservation->units = units;
                // Asking for the first size again is a new size, not a repeat.
                if (work.last_call) work.last_call->units = units;
            }
            x.made = units;
            const auto member = std::find_if(x.work.begin(), x.work.end(), working);
            if (member == x.work.end()) leave(x.terms.group, std::exchange(x.team, 0));
            else if (!x.team) x.team = join(x.terms.group, member->place);
        }
    }
}

void Machine::keep_cover(Cover next, std::vector<Cover>::iterator old) {
    ++book_revision_;
    if (old == state_.cover.end()) return state_.cover.push_back(std::move(next));
    if (old->scope.id != next.scope.id) calls_by_name_.clear();
    *old = std::move(next);
}

// A cover with an order's ticket waits for that order's turn. From then
// on it covers the position like any other.
bool Machine::queued(Ticket cover) const {
    return std::any_of(first_possible_call(), orders().end(),
                       [&](const Order& order) { return order.place == cover; });
}

// A waiting call that is replaced or withdrawn takes its exits along.
void Machine::end_cover(Ticket place) {
    erase_covers([place](const Cover& c) { return c.number == place; });
    for (auto& lot : state_.lots)
        erase_exits(lot, [place](const Exit& x) { return x.cover == place; });
}

// A new lot is looked at by the account first, then its exits are made. If that
// look finds that a limit is reached, they get no order.
Due Machine::open(const Fill& fill, Round& round, Steps whole) {
    Lot lot{fill.lot, fill.terms.lot_id, sign(fill.side) * fill.opened,
            std::abs(fill.opened), fill.price, {}};
    lot.below = fill.opened < 0;
    reset_book();
    state_.book.push_back({lot.id, lot.steps, lot.number, lot.below});
    if (common_ == lots().size()) ++common_;
    remember(lot.id);
    Due due;
    if (money_)
        due = money_->booked({lot.number, lot.steps, lot.opened_at, true, fill.place, whole, {}, 0, lot.below},
                             waiting());
    // At birth a play can spend the lot without putting its neighbours to sleep.
    const std::string everything;
    for (bool general : {false, true}) {
        const auto& name = general ? everything : lot.id;
        if (name.empty() != general) continue;
        for (bool close : {true, false}) {
            calls_by_name_.each(cover(), name, [&](std::size_t place) {
                auto& c = state_.cover[place];
                if (is_close(c.legs) != close) return true;
                c.waiting = false;
                attach(lot, c, round, true);
                return true;
            });
        }
    }
    state_.lots.push_back(std::move(lot));
    holdings_.add(lots().back().steps, lots().back().below);
    ++book_revision_;
    return due;
}

void Machine::as_placed(const Order& order, double, double price,
                        const Preferred& first, const Take& take, std::size_t) {
    if (order.steps) take(order.steps, price, first, order.terms.highest, {}, {});
}

// The one admission (Money::admits) is asked on this book: what the order
// would close of the other side, and open. A limit reached inside the bar
// does not test its price again. Asking changes nothing.
bool Machine::can_fill(const Order& order, double price, bool at_print) const {
    const Steps position = held();
    const Steps against = position != 0 && ((position > 0) == (order.side == Side::Sell))
        ? std::abs(position) : 0;
    const bool admitted = order.margin || !money_
        || money_->admits(order, price, std::max<Steps>(0, order.steps - against),
                          std::min(order.steps, against));
    return admitted && !((order.margin || at_print || order.working_price().kind == Price::Stop)
        && order.terms.exceeds_limit(price));
}

// An order taken at once trades at a print and keeps the price limit it
// had while waiting.
std::vector<Order>::iterator Machine::waiting_order(Order& taken) {
    const auto pending = previous(taken.place);
    if (pending != state_.orders.end() && !taken.terms.highest)
        taken.terms.highest = pending->terms.highest;
    return pending;
}

bool Machine::can_take_current(Order order, double price) {
    waiting_order(order);
    return can_fill(order, price, true);
}

Fill Machine::take_current(Order order, double price, const Preferred& first) {
    const auto pending = waiting_order(order);
    if (pending != state_.orders.end()) {
        removing(*pending);
        state_.orders.erase(pending);
    } else {
        order.place = ++state_.tail;
    }
    Round round{match_, price, price, From::ThisPoint, Visit::AfterClose};
    auto result = fill({std::move(order), 0, 0}, round, price, price, first);
    reset_book();
    return result;
}

bool Machine::offer(Turn& due, Round& round, Fills& fills, const AtTurn& receive,
                    std::size_t pending, const storage::SavedTerms& terms) {
    auto& order = due.order;
    // The last lot after earlier turns gives a scoped market its side
    // before slippage, even if the position turned at this print.
    if (order.close && !order.steps && !due.exit)
        order.side = !lots().empty() && lots().back().steps < 0 ? Side::Buy : Side::Sell;
    const auto working = order.working_price();
    const auto kind = working.kind;
    const double raw = round.booking(order, trigger(working, order.side, order.terms));
    double price = raw;
    if (kind != Price::Limit) {
        price = mark(price + sign(order.side) * market_.slippage);
    }
    const auto first = [&](const Lot& lot) {
        if (due.owner) return lot.number == due.owner;
        return !order.close || order.close->includes(lot.id);
    };
    bool traded = false;
    const auto take = [&](Steps amount, double at, const Preferred& preferred,
                          std::optional<double> highest, const Affected& affected,
                          const storage::Slice<Taken>& exits) {
        if (!exits.empty()) {
            // A preferred book supplies the cuts of one order. Without
            // a book preference these are independent exit orders.
            Fill result;
            result.terms = order.terms;
            result.price = at;
            result.raw_price = raw;
            result.taken = storage::Slice<Taken>(match_);
            for (const auto cut : exits) {
                const auto own = [cut](const Lot& lot) { return lot.number == cut.lot; };
                const auto lot = std::find_if(lots().begin(), lots().end(), own);
                if (lot == lots().end() || cut.steps > lot->units())
                    throw std::logic_error("inspected exit exceeds its lot");
                result.side = exit_side(*lot);
                Order leg{order.terms, result.side, cut.steps, {}, Scope{}, ++state_.tail};
                leg.team = order.team ? order.team : join(leg.terms.group, leg.place);
                Ticket reservation = 0;
                for (const auto& exit : lot->exits) {
                    if (exit.terms.key != leg.terms.key) continue;
                    reservation = exit.number;
                    round.collected.insert(reservation, true);
                    break;
                }
                Turn portion{std::move(leg), cut.lot, reservation};
                portion.ticket_steps = preferred ? amount : cut.steps;
                const auto part = fill(portion, round, raw, at, std::cref(own), affected);
                if (!fills.output_) fills = Fills(output_, match_);
                fills.append(part, terms);
                if (part.refused) return part;
                if (part.taken.size() != 1 || part.taken.front().lot != cut.lot
                    || part.taken.front().steps != cut.steps)
                    throw std::logic_error("market exit did not take its inspected lot");
                auto taken = part.taken.front();
                taken.index = cut.index; // Earlier legs may have removed lots.
                result.taken.push_back(taken);
                result.steps += part.steps;
            }
            traded = true;
            return result;
        }
        due.order.steps = amount;
        due.order.terms.highest = highest;
        auto settled = fill(due, round, raw, at, preferred, affected);
        // Retain both pools on the first published row, even for a refusal.
        if (!fills.output_) fills = Fills(output_, match_);
        fills.append(settled, terms);
        traded = !settled.refused;
        return settled;
    };
    const auto allowed = [&](Steps amount, double at, std::optional<double> highest) {
        auto asked = order;
        asked.steps = amount;
        asked.terms.highest = highest;
        return can_fill(asked, at, round.at_print());
    };
    // The receiver finishes this turn before any callback leaves scope.
    receive(order, raw, price, std::cref(first), {std::cref(take), std::cref(allowed)}, pending);
    if (!traded && !due.exit && kind != Price::Market) {
        // A price that went back as it came waits for another fill.
        const auto back = previous(order.place);
        if (back != state_.orders.end() && back->side == order.side) round.reduced.insert({0, order.place});
    }
    // A price that found no units has left the queue without a fill.
    if (!order.steps) leave(order.terms.group, order.team, &round);
    return traded;
}

Fill Machine::fill(const Turn& due, Round& round, double raw, double price, const Preferred& first,
                   const Affected& affected) {
    const auto& order = due.order;
    const auto working = order.working_price();
    // Each turn takes the whole working order, even when it spends several lots.
    Fill result{order.terms, order.side, order.steps, price, {}, 0, 0, due.owner, due.leg,
                order.margin, false, order.place, 0, working, 0, order.team};
    result.trigger = due.trigger;
    result.taken = storage::Slice<Taken>(match_);
    result.arms = storage::Slice<Fill::Arm, Fill::ArmCodec>(match_);
    result.raw_price = raw;
    bool stands = false;
    if (due.exit) {
        ++book_revision_;
        for (auto& lot : state_.lots) {
            if (lot.number != due.owner) continue;
            erase_exits(lot, [&](const Exit& x) {
                if (x.number != due.exit) return false;
                // Taking the final lot can end the cover before delivery.
                // The reservation names its cover even when two scopes share a key.
                for (const auto& cover : state_.cover) {
                    if (cover.number != x.cover) continue;
                    if (cover.scope.id.empty()) result.general_cover = cover.number;
                    break;
                }
                stands = round.collected.at(x.number) && !x.asleep && x.made;
                release_start(x.cover, x.trail);
                return true;
            });
            break;
        }
        // Only taking the turn spends the reservation. An offered exit
        // that still stands has already had its turn at this point.
        round.collected.erase(due.exit);
    }
    // The order is gone. A refusal leaves its play in the book and
    // spends nothing, even when part of the order could have closed a lot.
    if (!can_fill(order, price, round.at_print())) {
        result.left = order.steps;
        result.steps = 0;
        result.refused = true;
        // A refusal cancels peers but trades no units to reduce.
        if (order.terms.group.kind == Group::Cancel)
            act(order.terms.group, &due, &round, nullptr, affected);
        else leave(order.terms.group, order.team, &round);
        executed(result);
        return result;
    }
    act(order.terms.group, &due, &round, nullptr, affected);
    Ticket partial = 0; // Only the last cut can leave a lot to review.
    ++book_revision_;
    const auto [rest, clean] = spend(state_.lots, holdings_, order.side, order.steps, first,
                                    [&](Lot& lot, Steps steps, std::size_t i, Steps left) {
        common_ = std::min(common_, i);
        holdings_.remove(lot.steps, lot.below);
        lot.below = lies_below(lot.side(), left);
        holdings_.add(left, lot.below);
        lot.steps = left;
        result.taken.push_back({lot.number, steps, i, left, lot.opened_at});
        if (!lot.steps) {
            remember(lot.id);
            for (auto& x : lot.exits) {
                release_start(x.cover, x.trail);
                leave(x.terms.group, std::exchange(x.team, 0), &round);
                ended(x);
            }
            exits_ -= lot.exits.size();
            lot.exits.clear();
            // Reuse one empty allocation without retaining an oversized book.
            if (lot.exits.capacity() > exit_storage_.capacity()
                && lot.exits.capacity() <= CacheDefaults::default_order_bytes / sizeof(Exit))
                exit_storage_.swap(lot.exits);
            erase_covers([&](const Cover& c) {
                return !c.scope.id.empty() && c.scope.id == lot.id;
            });
            return;
        }
        // A later exit cannot take more from this lot under the same id.
        const auto matches = reduced(lot, order);
        if (!matches.empty()) {
            if (lot.spent.empty()) lot.spent = storage::Slice<Ticket>(order_pool());
            for (const auto& x : lot.exits)
                if (matches.count(x.number)) lot.spent.push_back(x.number);
        }
        // A standing exit spends its own reservation even if its group
        // took the working units to zero after collection.
        if (lot.number != due.owner || !stands) partial = lot.number;
    });
    const auto whole = due.ticket_steps ? due.ticket_steps : order.steps;
    if (money_ && !result.taken.empty()) {
        // The lots taken can add up to zero or less. They stay on the other side.
        const Steps closed = along(order.side, difference(rest, order.steps));
        booked({result.taken.front().lot, closed, price, false, order.place, whole, result.taken,
                rest, lot_side(closed, false) == order.side});
    }
    // The booking callback can borrow the book before spent lots leave.
    ++book_revision_;
    if (clean < lots().size() && holdings_.live() < lots().size()) {
        erase_if(state_.lots, [&](const Lot& lot) {
            if (lot.steps) return false;
            for (const auto& x : lot.exits) ended(x);
            exits_ -= lot.exits.size();
            return true;
        });
        lots_by_name_.clear();
    }
    if (const auto ticket = cover_to_end(order, result))
        erase_covers([&](const Cover& c) { return c.number == ticket && !queued(c); });
    if (partial) {
        for (auto& lot : state_.lots)
            if (lot.number == partial) review(lot, round, price);
    }
    if (lots().empty() && !result.taken.empty())
        erase_covers([](const Cover& c) { return !c.waiting; });
    if (rest) {
        result.opened = rest;
        result.lot = order.place;
        const auto found = open(result, round, whole);
        for (const auto& exit : state_.lots.back().exits) {
            for (const auto& work : exit.work) {
                if (!work.steps || work.kind == Price::Market) continue;
                const auto& leg = exit.legs.at(work.leg);
                const auto level = leg.kind == Price::Trail ? exit.trail.start : work.level;
                if (level && std::isfinite(*level))
                    result.arms.push_back({exit.cover, work.leg, leg, *level, exit.terms.key, work.place});
            }
        }
        if (money_) {
            // A margin call found by that look goes into the queue behind the exits.
            update(found, along(order.side, rest));
            // The account has the lot already. Now it sees the first best of each trail.
            for (const auto& exit : lots().back().exits)
                if (exit.trail.best)
                    money_->observe_lot(result.lot, initial_best(exit.trail).value_or(*exit.trail.best));
        }
    }
    round.reduced.clear();
    executed(result);
    if (money_) money_->traded(result);
    return result;
}

std::optional<double> Machine::next(double from, double to) const {
    return next_to_tick(from, to, mark(to));
}

std::optional<double> Machine::next_to_tick(double from, double to, double end) const {
    check_finite("from", from);
    check_finite("to", to);
    if (orders().empty() && lots().empty()) return {};
    const auto reachable = may_reach(end);
    if (!reachable && !exits_) return {};
    from = mark(from);
    std::optional<double> stop, limit, other;
    const auto consider = [&](Price price, Side side, const Instruction& terms) {
        const auto due = trigger(price, side, terms);
        auto& nearest = due.kind == Price::Stop ? stop : due.kind == Price::Limit ? limit : other;
        if (!due.reached(side, from, market_.tick)
            && due.reached(side, nearest.value_or(end), market_.tick))
            nearest = due.level;
    };
    const auto next_point = [&] {
        // Decide visibility only after the nearest of each kind has hidden the rest.
        auto first = other;
        for (const auto& level : {stop, limit}) {
            if (!level || *level == no_order_level) continue;
            if (!first || (end > from ? *level < *first : *level > *first)) first = level;
        }
        return first;
    };
    if (reachable)
        for (const auto& order : orders()) consider(order.working_price(), order.side, order.terms);
    if (!exits_) return next_point();
    for (const auto& lot : lots()) {
        const auto side = exit_side(lot);
        for (const auto& x : lot.exits) {
            const auto& trail = x.trail;
            if (trail.pending())
                consider({Price::Trail, trail.start}, end > from ? Side::Sell : Side::Buy, x.terms);
            if (x.asleep) continue;
            for (const auto& p : x.work)
                if (p.steps && p.level) consider({p.kind, *p.level}, side, working_terms(x, p));
        }
    }
    return next_point();
}

void Machine::begin_tick(double price) {
    ++state_.tick;
    state_.here = price;
}

Fills Machine::jump(double price, const AtTurn& receive) {
    return jump(price, receive, {});
}

Fills Machine::jump(double price, const AtTurn& receive, const Eligible& eligible, const TieRank& rank) {
    check_finite("price", price);
    begin_tick(price);
    // A jump must reach the same distance as a move, but trades at the opening price.
    Round round{match_, mark(price), price, From::NextPoint, Visit::Opening};
    Fills fills;
    trade(round, fills, receive, rank, eligible);
    return fills;
}

Fills Machine::jump_to_close(double price, const AtTurn& receive, const TieRank& rank) {
    check_finite("price", price);
    begin_tick(price);
    Round round{match_, mark(price), price, From::NextPoint, Visit::CloseJump};
    Fills fills;
    // Only a start at the destination earns another round. The driver
    // takes the final account look after it delivers the fills.
    while (fills_and_trails(round, fills, receive, rank)) {
        look(round.price);
        second(round, fills, receive, rank);
    }
    return fills;
}

Fills Machine::point(double price, bool on_the_way, const AtTurn& receive) {
    return point(price, on_the_way, receive, {});
}

Fills Machine::point(double price, bool on_the_way, const AtTurn& receive, const Eligible& eligible,
                     const TieRank& rank) {
    return move_to(price, on_the_way ? Visit::OnTheWay : Visit::Point, receive, eligible, rank);
}

Fills Machine::extreme(double price) {
    return move_to(price, Visit::Extreme);
}

Fills Machine::move_to(double price, Visit visit, const AtTurn& receive, const Eligible& eligible,
                       const TieRank& rank) {
    check_finite("price", price);
    const double origin = state_.here;
    const double tick = mark(price);
    Fills fills;
    std::optional<double> paused;
    // A continuous move visits intervening starts. A jump does not.
    while (const auto level = next_to_tick(state_.here, price, tick)) {
        if ((*level == tick && visit != Visit::Extreme) || !start_at(*level)) break;
        Round crossing{match_, *level, *level, From::NextPoint, Visit::OnTheWay};
        crossing.between(*this, fills, receive, rank);
        paused = crossing.paused;
    }
    Round round{match_, tick, visit == Visit::OnTheWay ? tick : price, From::NextPoint, visit};
    round.paused = paused;
    round.arrived_from(origin);
    round.begin_move(*this, price);
    trade(round, fills, receive, rank, eligible);
    return fills;
}

Fills Machine::this_point(const AtTurn& receive, const TieRank& rank) {
    Round round{match_, mark(state_.here), state_.here, From::ThisPoint};
    Fills fills;
    trade(round, fills, receive, rank);
    return fills;
}

Fills Machine::immediate() {
    const auto tick = Round::reachable_tick(*this, state_.here);
    if (!tick) return {};
    Round round{match_, *tick, state_.here, From::ThisPoint, Visit::AfterClose};
    Fills fills;
    // The closing calculation has finished. Its cancellations are already
    // reflected in the queue; the next account look follows this round.
    second(round, fills);
    return fills;
}

Fills Machine::margin_call(double price, const AtTurn& receive) {
    check_finite("price", price);
    if (!may_have_margin()) return {};
    // Only the exits made by these fills may follow the call here.
    Round round{match_, mark(price), price};
    take_call(round);
    if (round.later.empty()) return {};
    round.after = state_.tail;
    Fills fills;
    drain(round, fills, receive);
    return fills;
}

bool Machine::advance(Lot& lot, Exit& x, Round& round, double print) {
    const auto best = next_best(lot, x.trail, print);
    if (!best) return false;
    if (lot.spent_exit(x.number)) {
        review(lot, round, round.price);
        return true;
    }
    if (x.trail.waiting_for_print()) x.trail.start = *best;
    if (money_ && !x.trail.best) {
        money_->observe_lot(lot.number, initial_best(x.trail).value_or(*best));
        money_->activated(x.terms, x.trail.place, x.trail.trigger(), *best, exit_side(lot), x.made, lot.number);
    }
    x.trail.best = trail_best(money_, x.terms, x.trail, exit_side(lot), *best);
    review(lot, round, round.price, x.number);
    return true;
}

bool Machine::trails(Round& round, std::size_t first, std::optional<double> tick,
                     const Eligible& eligible) {
    round.made.clear();
    const double print = tick.value_or(round.chart); // Only a start's own halt sends a tick.
    if (tick) round.paused = tick;
    // That halt has shown the trails all of an extreme that goes no farther than the start.
    if (!tick && round.visit == Visit::Extreme && round.paused == round.price) return false;
    // Only a moving trail needs the original queue order preserved.
    const auto moves = [&](const Lot& lot) {
        return std::any_of(lot.exits.begin(), lot.exits.end(), [&](const Exit& exit) {
            return next_best(lot, exit.trail, print).has_value();
        });
    };
    if (!exits_ || std::none_of(lots().begin() + first, lots().end(), moves)) return false;
    storage::Rows<TrailPosition> exits(Round::borrow(match_));
    for (std::size_t i = first; i < lots().size(); ++i)
        for (std::size_t j = 0; j < lots()[i].exits.size(); ++j) {
            const auto& x = lots()[i].exits[j];
            if (x.trail.place) exits.push_back({x.trail.place, i, j, x.number});
        }
    exits.stable_sort(std::less<TrailPosition>{});
    bool moved = false;
    for (auto row : exits) {
        auto* lot = &state_.lots[row.lot];
        // An earlier trail's look may have erased a spent predecessor.
        auto& list = lot->exits;
        auto x = row.exit < list.size() && list[row.exit].number == row.number
            ? list.begin() + row.exit
            : std::find_if(list.begin(), list.end(), [&](const Exit& e) { return e.number == row.number; });
        if (x == list.end()) continue;
        if (x->trail.waiting_for_print()) {
            if (x->asleep) continue;
            if (eligible && !eligible({x->terms, exit_side(*lot), x->made,
                                       {Price::Trail}, x->scope, x->trail.place})) continue;
        }
        // On the way another trail can have remade this exit without
        // a look. Only a trail still waiting to start gets that look.
        if (x->trail.best && round.made.count(x->number)) continue;
        moved |= advance(*lot, *x, round, print);
    }
    return moved;
}

bool Machine::start_at(double tick) const {
    if (!exits_) return false;
    for (const auto& lot : lots())
        for (const auto& x : lot.exits)
            if (x.trail.pending() && x.trail.start == tick) return true;
    return false;
}

std::optional<double> Machine::stands(double tick, std::size_t first) {
    if (!exits_) return {};
    std::optional<double> start;
    for (std::size_t i = first; i < lots().size(); ++i) {
        for (auto& x : state_.lots[i].exits) {
            auto& trail = x.trail;
            if (!trail.pending() || trail.start != tick) continue;
            standing_.band.reset();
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

void Machine::trade(Round& round, Fills& fills, const AtTurn& receive, const TieRank& rank,
                    const Eligible& eligible) {
    // Opening jumps and observed arrivals take a carried call in the
    // first collection, before a fill can issue a new one.
    if (round.visit == Visit::Opening || round.leg) take_call(round, rank);
    mark_arrival(round);
    if (round.from == From::ThisPoint) trails(round, 0, {}, eligible);
    const auto [traded, first] = rounds(round, fills, receive, rank, eligible);
    const auto start = stands(round.price, first);
    if (round.visit == Visit::OnTheWay && !start) return;
    if (round.from == From::ThisPoint && !traded) return;
    if (trails(round, first, start, eligible)) rounds(round, fills, receive, rank, eligible);
    if (start && trails(round, 0, {}, eligible)) rounds(round, fills, receive, rank, eligible);
}

void Machine::drain(Round& round, Fills& fills, const AtTurn& receive, const TieRank& rank) {
    rounds(round, fills, receive, rank);
}

void Machine::second(Round& round, Fills& fills, const AtTurn& receive, const TieRank& rank,
                     const Eligible& eligible) {
    // Collect once, before any fill can send a call for the next turn.
    take_call(round, rank);
    rounds(round, fills, receive, rank, eligible);
}

// Orders can remove a start. Decide whether the price is a halt
// after they trade and before the account can put exits to sleep.
bool Machine::fills_and_trails(Round& round, Fills& fills, const AtTurn& receive, const TieRank& rank,
                               const Eligible& eligible) {
    mark_arrival(round);
    // An opening call already collected by take_call is no longer in the queue.
    if (round.later.empty() && !Round::needed(*this, round.price)) return false;
    const auto first = rounds(round, fills, receive, rank, eligible).second;
    const auto start = stands(round.price, first);
    trails(round, first, start, eligible);
    return start.has_value();
}

bool Machine::steps(Round& round, Fills& fills, const AtTurn& receive, const TieRank& rank,
                    const Eligible& eligible) {
    const bool start = fills_and_trails(round, fills, receive, rank, eligible);
    look(round.price);
    return start;
}

// A start made at this price gets both rounds but no calculation.
void Machine::made_here(Round& round, Fills& fills, const AtTurn& receive, const TieRank& rank,
                        const Eligible& eligible) {
    while (start_at(round.price)) {
        steps(round, fills, receive, rank, eligible);
        second(round, fills, receive, rank, eligible);
    }
}

Machine::Round Machine::arrive(double price, Visit visit, const PriceLeg& leg,
                               Fills& fills, const AtTurn& receive, const TieRank& rank) {
    check_finite("price", price);
    Round round{match_, state_.here, state_.here, From::NextPoint, Visit::OnTheWay};
    round.leg = &leg;
    round.paused = leg.paused;
    if (round.inside()) {
        // Continue from the first crossing. A trail start still gets
        // its look and reply. Keep any call it sends for the end.
        do {
            round.between(*this, fills, receive, rank);
            round.price = round.chart = next_to_tick(state_.here, price, leg.to).value_or(leg.to);
        } while (round.inside());
        if (start_at(leg.to)) round.between(*this, fills, receive, rank);
    }
    round.chart = price;
    round.visit = visit;
    round.arrived_from(leg.from);
    round.begin_move(*this, price);
    return round;
}

Fills Machine::observed(double price, const AtTurn& receive, const TieRank& rank, const Eligible& eligible) {
    // Crossings belong to the orders already working on this leg. A stop
    // arms its limit only in the round at the print, after those crossings.
    const PriceLeg leg{state_.here, mark(price), Passage::Jump};
    state_.here = next_to_tick(leg.from, price, leg.to).value_or(leg.to);
    Fills fills;
    auto round = arrive(price, Visit::Extreme, leg, fills, receive, rank);
    trade(round, fills, receive, rank, eligible);
    rest_limits();
    // An order that has met a print is not asked again: the answer can take a look at
    // its row, which the book may have to read back.
    for (auto& order : state_.orders)
        if (order.first_leg != Passage::Continuous && (!eligible || eligible(order)))
            order.first_leg = Passage::Continuous;
    return fills;
}

Fills Machine::halt(double price, Visit visit, const PriceLeg& leg) {
    Fills fills;
    auto round = arrive(price, visit, leg, fills);
    // A carried call joins the opening round at its place in the queue.
    // A closing jump leaves it available to the calculation.
    if (visit == Visit::Opening) take_call(round);
    while (steps(round, fills)) second(round, fills);
    return fills;
}

Fills Machine::reply(const AtTurn& receive, const TieRank& rank) {
    return reply(receive, rank, {});
}

Fills Machine::reply(const AtTurn& receive, const TieRank& rank, const Eligible& eligible) {
    const auto tick = Round::reachable_tick(*this, state_.here);
    if (!tick) return {};
    Round round{match_, *tick, state_.here};
    Fills fills;
    // Repeating a halt cannot make an order from a later decision eligible.
    second(round, fills, receive, rank, eligible);
    made_here(round, fills, receive, rank, eligible);
    return fills;
}

Fills Machine::between(double price, PriceLeg* leg) {
    Round round{match_, price, price, From::NextPoint, Visit::OnTheWay};
    round.leg = leg;
    Fills fills;
    round.between(*this, fills);
    if (leg) leg->paused = round.paused; // for the round at the end of the leg
    return fills;
}

void Machine::closing_look() {
    const double chart = state_.here;
    const double tick = mark(chart);
    look(tick);
    if (!exits_) return;
    Round round{match_, tick, chart};
    trails(round);
}

Fills Machine::after_close(const AtTurn& receive, const TieRank& rank) {
    const auto tick = Round::reachable_tick(*this, state_.here);
    if (!tick) return {};
    Round round{match_, *tick, state_.here, From::NextPoint, Visit::AfterClose};
    // The look after immediate orders can have sent another call. Collect
    // it with the other orders of this round, at its own queue place.
    Fills fills;
    second(round, fills, receive, rank);
    made_here(round, fills, receive, rank);
    // The final look moves stops for the next opening.
    trails(round);
    return fills;
}

Fills Machine::on_close() {
    auto fills = after_close();
    look(mark(state_.here));
    return fills;
}

void Machine::collect(const Lot& lot, const Exit& x, Round& round, bool limits, const Eligible& eligible) {
    collect(lot, x, round, limits, [](const Working& price) { return price.steps; }, eligible);
}

template<class Units>
void Machine::collect(const Lot& lot, const Exit& x, Round& round, bool limits, Units units,
                      const Eligible& eligible, const TieRank& rank) {
    if (x.asleep || round.collected.count(x.number)) return;
    const auto side = exit_side(lot);
    for (const auto& p : x.work) {
        if (!p.steps || !p.level || p.place <= round.after || (p.kind == Price::Limit) != limits)
            continue;
        const Price price{p.kind, *p.level};
        auto terms = working_terms(x, p);
        if (!round.met.count(p.place)
            && !round.reached(trigger(price, side, terms), side, market_.tick)) continue;
        // An exit of a waiting call trades at the call's turn.
        if (queued(x.cover)) return;
        Scope scope;
        if (p.entry != std::string::npos) scope.id = state_.seen[p.entry];
        Order order{std::move(terms), side, units(p), price, std::move(scope), p.place, false};
        order.first_leg = p.first_leg;
        order.margin = is_account_call(x.terms);
        order.team = x.team;
        if (!round.eligible(order, eligible, rank, x.cover)) continue;
        collected(x, p);
        Turn due{std::move(order), lot.number, x.number, p.leg};
        if (x.legs[p.leg].kind == Price::Trail) due.trigger = x.trail.trigger();
        round.enqueue(due, rank);
        if (!limits) round.collected.insert(x.number, true);
    }
}

bool Machine::activate(Ticket place, double price) {
    const auto order = previous(place);
    return order != state_.orders.end() && arm_limit(*order, mark(price));
}

bool Machine::arm_limit(Order& order, double price) {
    if (order.price.kind != Price::StopLimit || order.armed
        || !order.price.reached(order.side, price, market_.tick)) return false;
    changed_orders();
    order.armed = true;
    // The stop consumed the jump. The limit works from this point.
    order.first_leg = Passage::Continuous;
    const auto old = std::exchange(order.place, ++state_.tail);
    requeued(old, order.place);
    return true;
}

std::pair<bool, std::size_t> Machine::rounds(Round& round, Fills& fills, const AtTurn& receive,
                                             const TieRank& rank, const Eligible& eligible) {
    const auto reached_at_point = [&](const Order& order) {
        return round.reached(trigger(order.working_price(), order.side, order.terms),
                             order.side, market_.tick);
    };
    round.through = state_.tail;
    const auto ready = [&](const Order& order) {
        return !order.margin && order.place > round.after && round.eligible(order, eligible, rank);
    };
    bool traded = false;
    auto& turn = round.turn;
    auto& later = round.later;
    const auto earlier = [](const Round::SavedTurn& a, const Round::SavedTurn& b) {
        return priority(a.order, a.rank) < priority(b.order, b.rank);
    };
    const auto collect_exits = [&](std::size_t first, bool limits) {
        if (!exits_) return;
        for (std::size_t i = first; i < lots().size(); ++i)
            for (const auto& x : lots()[i].exits)
                collect(lots()[i], x, round, limits, eligible);
    };
    const auto arm = [&] {
        if (!may_reach(round.price)) return false;
        for (auto& o : state_.orders) {
            if (o.price.kind != Price::StopLimit || o.armed) continue;
            const auto old = o.place;
            if (!ready(o) || !arm_limit(o, round.price)) continue;
            round.moved(old, o.place);
            if (money_) money_->activated(o.terms, o.place, {o.price}, round.price, o.side, o.steps, 0);
        }
        return true;
    };
    // Remember the working places at this crossing and at the final
    // tick, before arming or opening can put new prices on that tick.
    if (round.inside()) {
        const auto meet = [&](Ticket place, Price price, Side side, const Instruction& terms) {
            const double level = trigger(price, side, terms).level;
            if (level == round.price || level == round.leg->to) round.met.insert(place);
        };
        for (const auto& o : orders())
            if (ready(o)) meet(o.place, o.working_price(), o.side, o.terms);
        if (!exits_) return {false, lots().size()};
        for (const auto& lot : lots()) {
            for (const auto& x : lot.exits) {
                if (x.asleep) continue;
                for (const auto& p : x.work)
                    if (working(p)) meet(p.place, {p.kind, *p.level}, exit_side(lot), working_terms(x, p));
            }
        }
        return {false, 0};
    }
    // Move reached markets and stops out of the working queue just once.
    // A failed bounds check skipped the whole arming pass. Only a pass
    // that ran could have changed the queue before this second check.
    if (arm() && may_reach(round.price)) {
        erase_if(state_.orders, [&](const Order& o) {
            if (o.working_price().kind == Price::Limit || !reached_at_point(o) || !ready(o)) return false;
            round.enqueue({o, 0, 0}, rank);
            removing(o);
            return true;
        });
    }

    // Finish one pass before collecting again. A withdrawn exit keeps
    // its turn until then, even when a cut has given it new units.
    for (;;) {
        // A fill can change the first lot with exits. Only the final
        // collection also supplies the starting point for trails.
        std::size_t first_exit = exits_ ? 0 : lots().size();
        while (first_exit < lots().size() && lots()[first_exit].exits.empty()) ++first_exit;
        const auto revision = book_revision_;
        collect_exits(first_exit, false);
        later.stable_sort(earlier);
        for (const auto& due : later) turn.push_back(due);
        later.clear();
        if (turn.empty()) {
            if (may_reach(round.price)) {
                for (const auto& o : orders())
                    if (reached_at_point(o) && !round.reduced.count({0, o.place}) && ready(o))
                        round.enqueue({o, 0, 0}, rank);
            }
            if (book_revision_ != revision) first_exit = 0;
            collect_exits(first_exit, true);
            if (later.empty()) return {traded, book_revision_ == revision ? first_exit : 0};
            // The rows have an input iterator, which std::min_element does not
            // take in every C++ library.
            auto least = later.begin();
            for (auto row = least; ++row != later.end();)
                if (earlier(*row, *least)) least = row;
            turn.push_back(*least);
            later.clear();
            const auto& due = turn.front();
            if (due.exit) round.collected.insert(due.exit, true);
            else {
                erase_if(state_.orders, [&](const Order& o) {
                    if (o.place != due.order.place) return false;
                    removing(o);
                    return true;
                });
            }
        }
        const bool first = std::any_of(turn.begin(), turn.end(), [](const auto& row) { return row.first; });
        round.pending = turn.size();
        for (std::size_t i = 0; i < turn.size(); ++i) {
            auto row = turn[i];
            if (row.first != first || !row.order.place) continue;
            Turn due = round.load(row);
            row.order.place = 0; // no longer pending when its fill frees the name
            turn.set(i, row);
            traded |= offer(due, round, fills, receive, --round.pending, row.order.terms);
        }
        // A fill may have withdrawn a later turn. Compact only after the
        // entire pass, reading each survivor with its final quantity.
        std::size_t kept = 0;
        if (first)
            for (const auto& row : turn)
                if (!row.first && row.order.place) turn.set(kept++, row);
        turn.resize(kept);
        pass_ended();
        arm(); // a reduction can put a limit back at its stop
    }
}

// A stopped call takes only what the closes before it have left on each lot. Without this test a
// shortage that lasts would add an exit at every look.
bool Machine::keeps_nothing(const Order& call) const {
    if (call.terms.highest || !call_stopped()) return false;
    return std::all_of(lots().begin(), lots().end(), [](const Lot& lot) {
        LotClaims claims{lot};
        for (const auto& x : lot.exits)
            if (!x.sender && is_close(x.legs) && !lot.spent_exit(x.number)) claims.take(x);
        return !claims.take(0, 1);
    });
}

// Ask the queue, not the book: a cancellation resets the book while a close
// still waits, and a close put to sleep stays played but does not trade.
Steps Machine::position_at_turn(const Order& order) const {
    const auto turn = [](Side side, Ticket place) {
        return std::make_pair(point_rank(Price::Market, side), place);
    };
    const auto own = turn(order.side, order.place);
    Steps position = held();
    for (const auto& other : orders())
        if (!other.margin && other.price.kind == Price::Market && turn(other.side, other.place) < own)
            position += other.change();
    if (!exits_) return position;
    for (const auto& lot : lots()) {
        const auto side = exit_side(lot);
        for (const auto& x : lot.exits) {
            if (x.asleep || is_account_call(x.terms)) continue;
            for (const auto& p : x.work)
                if (p.kind == Price::Market && turn(side, p.place) < own) position += sign(side) * p.steps;
        }
    }
    return position;
}

} // namespace pineforge::order_machine
