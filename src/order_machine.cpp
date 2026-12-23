#include <pineforge/order_machine.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/run_failure.hpp>

#include "native_matching.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>

namespace pineforge::order_machine {
namespace {

using What = Outcome::What;
using Why = Outcome::Why;

template<class Value>
[[noreturn]] void wrong_value(const char* name, const char* requirement, Value value) {
    std::ostringstream text;
    text.precision(std::numeric_limits<double>::max_digits10);
    text << "order machine: " << name << " must be " << requirement << ", got " << value;
    throw std::invalid_argument(text.str());
}

// A wrong value from the caller would look like a wrong rule.
template<class Value>
void check(bool valid, const char* name, const char* requirement, Value value) {
    if (!valid) wrong_value(name, requirement, value);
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

[[gnu::always_inline]] inline void check_level(Steps steps, const Price& price) {
    check(steps >= 0, "steps", "at least 0", steps);
    if (price.kind == Price::Trail) return check_amount("Price::limit", price.limit);
    if (price.kind != Price::Market) check_finite("Price::level", price.level);
    if (price.kind == Price::StopLimit) check_finite("Price::limit", price.limit);
}

void check_order(const Instruction& terms, Steps steps, const Price& price) {
    check_highest(terms);
    check_level(steps, price);
}

void check_reduction(const Instruction& terms, const QuantityIntent& wish) {
    check_highest(terms);
    if (wish.kind() == QuantityIntent::Kind::Units)
        check_amount("QuantityIntent::units()", wish.units());
}

std::optional<Steps> counted(double count) {
    if (!(count >= 0 && count < 0x1p63)) return {};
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
// `named` may know where the preferred ones stand. While every lot is on the other side it is
// asked for their places, one behind the other until the order has nothing left, and none
// ahead of them is looked at. False: it does not know them.
template<class Lots, class First, class Named, class Record>
Spent spend(Lots& lots, const LotBalance& balance, Side side, Steps steps, First first, Named named,
            Record record) {
    // A restored book can still need compaction even when nothing is cut.
    if (!balance.against(side)) return {steps, balance.live() == lots.size() ? lots.size() : 0};
    const Side against = other_side(side);
    std::size_t other = lots.size(), clean = 0;
    const auto cut = [&](auto&& lot, std::size_t i) {
        const Steps held = along(against, lot.steps), used = std::min(steps, held);
        steps = difference(steps, used);
        record(lot, used, i, along(against, difference(held, used)));
    };
    const auto take = [&](std::size_t i, bool preferred) {
        for (; steps && i < lots.size(); ++i) {
            count_work(&order_action::TradeWork::spent_rows);
            auto&& lot = lots[i];
            if (!lot.steps) continue;
            if (lot.side() == side) {
                if (i == clean) ++clean;
                continue;
            }
            other = std::min(other, i);
            if (first(lot) == preferred) cut(lot, i);
        }
    };
    const auto next = [&](std::size_t i) {
        count_work(&order_action::TradeWork::spent_rows);
        cut(lots[i], i);
        return steps != 0;
    };
    if (steps && balance.against(side) == lots.size() && named(next)) other = 0;
    else take(0, true);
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
    for (const auto& leg : legs) {
        if (leg.kind != Price::Limit) continue;
        if (!std::isnan(leg.level)) return {};
        if (!limit) limit = &leg - legs.begin();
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

// Only an earlier plan of the same call number holds units back. Each
// number starts with the whole lot, even when another has claimed it.
struct LotClaims {
    const Lot& lot;
    Steps left = lot.units();
    std::uint64_t call = 0, highest = 0;

    // The smaller of the plan, with its sign, and what earlier plans leave. A lot
    // below zero goes whole at its first claim, whatever the plan.
    Steps claim(Steps plan) {
        if (lot.below) return std::exchange(left, 0);
        const Steps wanted = std::min(plan, std::max<Steps>(0, left));
        left = difference(left, plan);
        return wanted;
    }

    Steps take(std::uint64_t number, Steps plan, const Exit* before = nullptr) {
        if (number != call) {
            call = number;
            left = lot.units();
            // Keep one running balance. Only a return to a previous
            // number can need a recount, so ordered numbers take one pass.
            if (number > highest) {
                highest = number;
            } else {
                for (const auto& older : lot.exits) {
                    if (&older == before) break;
                    if (older.terms.call == number) claim(older.plan);
                }
            }
        }
        return claim(plan);
    }

    Steps take(const Exit& x) { return take(x.terms.call, x.plan, &x); }
};

// Stands for the last call of an order that is back from zero and on record as it stands. No
// call has these terms, so the next look at the lot asks the exit again.
constexpr Grant came_back{};

// Whether a look leaves an exit with this claim as it is.
bool stays(const Exit& x, Steps wanted) {
    // Compare with the claim before the book limits the grant.
    if (x.asleep || x.made != wanted
        || ((x.trail.price || x.trail.distance) && (x.trail.place != 0) != (wanted != 0))) return false;
    const auto revalued = [&](const Working& price) {
        // The latest look granted x.made, even when a group then cut it. A call back to
        // the record leaves another order standing, and that is on record all the same.
        return price.reservation && !(price.reservation == price.last_call)
            && (price.last_call == came_back
                || !(*price.reservation == Grant{price.level, x.made, price.client_terms}));
    };
    if (std::any_of(x.work.begin(), x.work.end(), revalued)) return false;
    // Every look asks again for a market exit without units.
    return (!x.work.empty() && x.work.front().steps) || !at_market(x.legs);
}

// Whether a look at a lot leaves all its exits as they are.
bool stays(const Lot& lot) {
    if (!lot.spent.empty()) return false;
    LotClaims claims{lot};
    return std::all_of(lot.exits.begin(), lot.exits.end(),
                       [&](const Exit& x) { return stays(x, claims.take(x)); });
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
        && left.group.subgroup == right.group.subgroup
        && left.highest.has_value() == right.highest.has_value()
        && (!left.highest || same_number(*left.highest, *right.highest))
        && left.once_per_lot == right.once_per_lot && left.ticks_through == right.ticks_through
        && left.batch == right.batch && left.call == right.call && left.opened == right.opened
        && left.rank.open == right.rank.open && left.rank.path == right.rank.path
        && a.scope.id == b.scope.id && a.scope.closed_by == b.scope.closed_by
        && a.scope.complete == b.scope.complete && same_wish(a.wish, b.wish);
}

// A distance that isn't finite has no level.
double leg_level(const Leg& leg) {
    return leg.from_opening && !std::isfinite(leg.level) ? std::numeric_limits<double>::quiet_NaN()
                                                         : leg.level;
}

} // namespace

// A better print earns a review even when it saves the same tick, at the call not by its last bit.
std::optional<double> Machine::next_best(const Lot& lot, const TrailState& trail, double print,
                                         std::optional<double> call) const {
    if (!trail.place) return {};
    count_work(&order_action::TradeWork::trail_looks);
    const auto side = exit_side(lot);
    if (!trail.best) {
        const double met = call && trail.pending() ? mark(*call) : print;
        if (!Price{Price::Trail, trail.start}.reached(side, met, 0)
            && !runs_from_call(trail)) return {};
        return side == Side::Buy ? std::min(trail.start, print) : std::max(trail.start, print);
    }
    if (sign(side) * (print - *trail.best) >= 0) return {};
    if (call && *trail.best == *call && std::nextafter(*call, print) == print) return {};
    return print;
}

// Only a strictly nearer level replaces the one already supplied.
// A market leg stands alone. Otherwise only a limit and the nearer stop
// survive, even when the exit also has a moving trail.
std::size_t Machine::resolve(const Lot& lot, const storage::Held<Leg>& legs, const Market& market,
                             double chart, PriceSteps grid, TrailState& trail, double& reached,
                             Steps wanted, Ticket& tail, std::optional<double> now,
                             std::array<Working, 2>& work) const {
    const double tick = market.tick;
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
            // An infinite price counts like the largest number of its sign: that count
            // stops at the end of its range, or wraps past it on the rising side.
            if (std::isinf(value)) value = std::copysign(std::numeric_limits<double>::max(), value);
            if (kind != Price::Trail) return prices.exit_level(value, d > 0);
            const double counted = prices.directional(value, d > 0);
            // The price steps can wrap a huge start to exactly zero. Only a start of
            // zero ticks runs from the call, so that one stays at the smallest count.
            return counted == 0 && std::abs(value) > tick ? -0x1p63 * tick : counted;
        };
        Working p{kind, {}, legs.size()};
        for (const auto& leg : legs) {
            if (leg.kind != kind || std::isnan(leg.level)) continue;
            const std::size_t i = &leg - legs.begin();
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
    if (start.level) {
        next.start = *start.level;
        if (wanted && trail.place && next.price == trail.price && next.distance == trail.distance) {
            next.place = trail.place;
            next.best = trail.best;
            next.halt = trail.halt;
        } else if (wanted) next.place = ++tail;
        // What this calculation has put under way sees no other price before it ends.
        const bool begun_here = next.best && next.place > before_calculation_;
        if (now && !begun_here) {
            // Once under way, and in a place whose halt is used, it sees the chart's own price.
            const double seen = next.best || !next.pending() ? chart : *now;
            if (const auto best = next_best(lot, next, seen, now)) next.best = reached = *best;
        }
        if (next.best && !std::isnan(next.offset)) {
            const double p = trail_stop(*next.best, next.offset, side, tick, grid);
            const double bare = prices.trail_level(*next.best, next.offset, side == Side::Buy);
            // At one tick the nearer of the bare numbers counts, the fixed one when they are equal.
            if (!stop.level || sign(side) * (p == *stop.level ? bare - fixed : p - *stop.level) < 0)
                stop = {Price::Stop, p, start.leg};
        } else if (!stop.level) stop.leg = start.leg;
    }
    if (stop.level || start.level) work[count++] = stop;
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
auto priority(const Item& order, std::uint64_t number, std::uint64_t rank) {
    const Price price = order.working_price();
    const bool limit = price.kind == Price::Limit;
    const double harder = price.kind == Price::Market ? 0 :
        (order.side == Side::Buy) == limit ? price.level : -price.level;
    return std::make_tuple(number, rank, price.kind == Price::Stop, harder, order.place);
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

void Machine::remember_letters(const Name& id) {
    const auto name = id.letters();
    auto& names = state_.seen_at;
    names.lookup(state_); // even an existing id can trigger a pending split
    const auto hash = name_hash(name);
    if (names.find(name, hash)) return;
    const auto at = state_.seen.size();
    const auto key = state_.seen.pool()->save(name);
    state_.seen.rows_.push_back(key);
    try {
        names.add(state_, hash, key, name);
    } catch (...) {
        state_.seen.pop_back();
        if (names.routes.size() > at) names.routes.pop_back();
        if (names.size() > at) names.nodes.pop_back();
        throw;
    }
}

// The same grid as Market::levels.
static native_matching::GridThreshold ticks_of(const Market& market) noexcept {
    return {market.levels.tick, market.levels.nearest};
}

struct Machine::Round {
    // A table that is made with its first row: at most prices none of them gets one. It
    // then keeps its pool alive, through callbacks too. The rows borrow it.
    template<class T = bool>
    class Table {
        const storage::Shared* source_;
        storage::Shared pool_;
        std::optional<storage::Index<T>> rows_;
        storage::Index<T>& rows() {
            if (!rows_) {
                pool_ = *source_;
                rows_.emplace(storage::Shared{storage::Shared{}, pool_.get()});
            }
            return *rows_;
        }
    public:
        explicit Table(const storage::Shared& pool) noexcept : source_(&pool) {}
        std::optional<T> find(storage::Key key) const {
            return rows_ ? rows_->find(key) : std::nullopt;
        }
        bool count(storage::Key key) const { return find(key).has_value(); }
        T at(storage::Key key) { return rows().at(key); }
        bool insert(storage::Key key, const T& value = T{}) { return rows().insert(key, value); }
        void set(storage::Key key, const T& value) { rows().set(key, value); }
        bool erase(storage::Key key) { return rows_ && rows_->erase(key); }
        void clear() { if (rows_) rows_->clear(); }
    };
    Round(const storage::Shared& pool, double price, double chart,
          From from = From::NextPoint, Visit visit = Visit::Point)
        : price(price), chart(chart), from(from), visit(visit),
          tickets(pool), collected(pool), made(pool), reduced(pool), met(pool) {
#ifndef NDEBUG
        if (auto* work = order_action::TradeWork::active) ++work->rounds;
#endif
    }
    Round(Round&&) = default;
    ~Round() {
        // Don't retain the lists of a crowded price.
        const auto longest = std::max(turn.capacity(), later.capacity());
        if (!lists || !longest || longest > CacheDefaults::default_order_bytes / sizeof(Queued)) return;
        turn.clear();
        later.clear();
        swap_lists();
    }
    void swap_lists() {
        turn.swap((*lists)[0]);
        later.swap((*lists)[1]);
    }

    // What a market order says of its turn at this price.
    std::uint64_t number(const Order& order) const {
        if (order.price.kind != Price::Market) return 0;
        return opens ? order.terms.rank.open : order.terms.rank.path;
    }
    template<class Due> // an order from the queue, or the turn of an exit
    void enqueue(Due&& due) {
        if (lists && !turn.capacity() && !later.capacity()) swap_lists();
        auto& row = later.emplace_back(std::move(due));
        row.number = number(row.order);
        row.rank = point_rank(row.order.working_price().kind, row.order.side);
        // Recollect at the usual sell boundary without splitting equal ranks.
        row.first = !row.number && row.rank < point_rank(Price::Market, Side::Sell);
        closes |= !row.exit && row.order.ends_with_lots();
    }
    double price; // the tick for orders
    double chart; // the print for trails
    From from = From::NextPoint;
    Visit visit = Visit::Point;
    Ticket after = 0, through = std::numeric_limits<Ticket>::max();
    const Eligible* admitted = nullptr; // which orders may trade here
    bool opens = false; // a bar opens at this price
    bool only_markets = false; // no order at a price has a turn here
    std::optional<std::uint64_t> announced; // the number of this price among the calls
    // Behind a closing calculation the orders look at the last print once more. That print's number.
    std::optional<std::uint64_t> repeats;
    std::uint64_t unasked = 0; // a short row of an earlier call may trade without a question
    // Was it sent at this very price, before its round?
    bool sent_here(const Instruction& terms) const { return announced && terms.call > *announced; }
    // Does an order see the print of this round, at which it was armed? Nothing for any other order,
    // and nothing on a way, where the price is looked at again.
    std::optional<bool> sees(const Instruction& terms) const {
        const auto print = repeats ? repeats : announced;
        return print ? sees_opening(terms, *print) : std::nullopt;
    }
    std::array<Queue, 2>* lists = nullptr; // the machine's, for a round whose turns come
    Round* outer = nullptr; // the round in which this one runs
    Queue turn, later;
    Queue calls; // the account's orders, out of the queue until the batch of each has the turn
    // The close of a limit stays among them, a margin call doesn't.
    void drop_calls() { erase_if(calls, [](const Queued& row) { return !row.order.close; }); }
    bool closes = false; // a close that can end with its lots has been collected
    std::size_t pending = 0; // live turns on either side
    // The first ticket of an order that has moved, 0 for one that has joined this round.
    Table<Ticket> tickets;
    // Mostly a stop and a target join it, behind their entry. These two lie in the round itself.
    std::array<Ticket, 2> joined{};
    Ticket first_ticket(Ticket place) const {
        if (place == joined[0] || place == joined[1]) return 0;
        return tickets.find(place).value_or(place);
    }
    void join(Ticket place) {
        const auto free = std::find(joined.begin(), joined.end(), Ticket{0});
        if (free != joined.end()) *free = place;
        else tickets.insert(place, 0);
    }
    // The batch sent first has the turn, and in it the order sent first, also after it has moved.
    template<class Sent>
    std::pair<std::uint64_t, Ticket> since(const Sent& order) const {
        return {order.terms.batch, first_ticket(order.place)};
    }
    void moved(Ticket old, Ticket place) {
        const auto here = std::find(joined.begin(), joined.end(), old);
        if (here != joined.end()) {
            *here = place;
            return;
        }
        const auto first = first_ticket(old);
        tickets.erase(old);
        tickets.insert(place, first);
    }
    Table<> collected; // still the order that was collected?
    Table<> made; // remade in this pass of the trails
    Table<> reduced; // until a fill: {exit, kind} cut
    const PriceLeg* leg = nullptr;
    std::optional<double> paused; // the last tick where a start halted the walk
    Table<> met; // working prices crossed before the round: true for one that was run past unseen
    // The prices whose turn comes behind this round (State::run_past). Without any, no order
    // is asked about it.
    const storage::Index<>* behind = nullptr;
    std::optional<double> onward; // the way goes on from here to this price
    bool departs = false; // only the stops of trails are asked, the others have had their turn here
    // At a print that the walk leaves again the trails that are orders look behind the orders, as those
    // of the exits do. This is the last lot that stood when the print came (Lot::arrival).
    std::optional<std::uint64_t> stood;
    bool jumps = false; // and it has jumped over the start of one of them
    // The last ticket given before the way came to this price. The way of a younger order begins here.
    Ticket came = std::numeric_limits<Ticket>::max();
    bool takes_call = false; // the account's order joins the first round where the leg ends

    bool inside() const { return leg && price != leg->to; }

    // The way of every order begins at this price.
    void begins_here() { came = 0; }

    // Behind a closing calculation its price is looked at once more. Where that price doesn't
    // count for what it has sent, no trail starts there that a fill hasn't started.
    bool starts_none(const Machine& machine) const {
        return visit == Visit::AfterClose && !machine.market_.trail_counts_call;
    }

    // Past its own tick, the way the price came, an extreme is as new to the trails as any point.
    void arrived_from(double origin) {
        if (visit == Visit::Extreme && (chart - origin) * (chart - price) > 0) visit = Visit::Point;
    }

    // `beyond`: a price at the level leaves it alone. The way that leaves the level there reaches it.
    bool reached(Price due, Side side, double tick, bool beyond = false) const {
        return due.reached(side, price, tick, beyond)
            || (onward && beyond && due.reached(side, price, tick) && due.reached(side, *onward, tick, true));
    }
    // The same for a price of this order. One that goes on no tick meets the print itself. Only where
    // both name a tick, that is what counts.
    bool reached(const Machine& machine, const Order& order, const Price& own, bool beyond = false) const {
        const auto due = machine.trigger(own, order.side, order.terms);
        if (!order.terms.as_sent || (machine.on_a_tick(due.level) && machine.on_a_tick(chart)))
            return reached(due, order.side, machine.market_.tick, beyond);
        return due.reached(order.side, chart, 0, beyond)
            || (onward && beyond && due.reached(order.side, chart, 0) && due.reached(order.side, *onward, 0, true));
    }

    // The queue bounds cover plain orders only. A call can trade without a
    // crossing, and even a sleeping exit can have a pending trail start.
    static bool needed(const Machine& machine, double tick) {
        return machine.may_have_margin() || machine.exit_count() || machine.closes_ || machine.may_reach(tick);
    }

    // Without a working price there is no tick to find. Otherwise use
    // the same marked destination for the bounds and for the round.
    static std::optional<double> reachable_tick(const Machine& machine, double print) {
        if (machine.orders().empty() && machine.state_.at_market.empty()) {
            if (!machine.exit_count() && !machine.closes_) return {};
            return machine.mark(print);
        }
        const double tick = machine.mark(print);
        if (!needed(machine, tick)) return {};
        return tick;
    }

    void begin_move(Machine& machine, double print) {
        const double origin = leg ? leg->from : machine.state_.here;
        machine.begin_tick(print);
        // A step across the unseen level can run past prices without visiting them. Their turn
        // comes behind the first round here, but for a price at this very tick.
        // Remember only prices working before the first fill at this point.
        auto unseen = machine.market_.unseen;
        if (!unseen || inside()) return;
        // Where raw prices count as ticks, the way comes to it with the first one on its tick.
        unseen = native_matching::grid_region_threshold(*unseen, /*le=*/price < origin, ticks_of(machine.market_));
        if (std::min(origin, price) >= *unseen || std::max(origin, price) <= *unseen) return;
        const double tick = machine.market_.tick, before = machine.mark(origin);
        const auto meet = [&](Ticket place, Price order, Side side, const Instruction& terms) {
            if (order.kind == Price::Market || order.kind == Price::Trail) return;
            const auto due = machine.trigger(order, side, terms);
            if (due.reached(side, before, tick) || !due.reached(side, price, tick)) return;
            if (due.reached(side, price, tick, true) && !machine.on_tick_of(due, side, price))
                machine.state_.run_past.insert(place);
            else if (order.kind == Price::Limit) met.insert(place);
        };
        for (const auto& order : machine.orders())
            if (order.has_side()) meet(order.place, order.working_price(), order.side, order.terms);
        if (!machine.exits_) return;
        for (const auto& lot : machine.lots()) {
            for (const auto& x : lot.exits) {
                if (x.asleep) continue;
                for (const auto& p : x.work)
                    if (working(p)) meet(p.place, {p.kind, *p.level}, exit_side(lot), x.terms);
            }
        }
    }

    // What has been run past unseen has its turn from now on, a limit at its own level.
    void meet_run_past(Machine& machine) {
        machine.state_.run_past.erase_if([&](Ticket place) {
            met.insert(place, true);
            return true;
        });
    }

    void between(Machine& machine, Fills& fills, const AtTurn& receive, const Eligible& eligible = {}) {
        begin_move(machine, price);
        if (!inside() && std::exchange(takes_call, false)) machine.take_call(*this);
        machine.drain(*this, fills, receive, eligible);
        machine.take_run_past(*this, fills, receive, eligible);
        machine.made_here(*this, fills, receive, eligible);
    }

    bool at_print() const {
        return visit == Visit::Opening || visit == Visit::Carried || visit == Visit::CloseJump
            || visit == Visit::AfterClose;
    }

    // A price that starts during a walk cannot take its opening jump.
    Passage passage() const { return leg && !at_print() ? Passage::Continuous : Passage::Jump; }

    // An order whose prices stay what they are pays the print itself, and its own level where the
    // print is that price or the way has crossed it.
    double booking_as_sent(const Machine& machine, const Order& order, const Price& due) const {
        const auto own = order.working_price();
        if (own.kind == Price::Market) return chart;
        const double here = machine.tick_or_price(chart);
        if (here == machine.tick_or_price(own.level)) return own.level;
        const bool jumped = leg && leg->passage == Passage::Jump && order.first_leg == Passage::Jump;
        if (own.kind != Price::Limit || at_print() || jumped) return chart;
        return met.count(order.place) || here == due.level ? own.level : chart;
    }

    double booking(const Machine& machine, const Order& order, Price due) const {
        if (order.terms.as_sent) return booking_as_sent(machine, order, due);
        if (due.kind != Price::Limit || at_print()) return price;
        if (leg && leg->passage == Passage::Jump && order.first_leg == Passage::Jump) return leg->to;
        // A limit pays its own level if the leg crossed it or came exactly to its
        // required depth, regardless of other orders. For one whose way begins at
        // that depth nothing has been crossed: the run says which of the two it pays.
        // A way halts at the raw price from which a level counts. It begins at a print or
        // at another level, and these can lie anywhere in the tick.
        const bool begins = order.place > came;
        const bool crossed = met.count(order.place) != 0
            || (begins ? machine.market_.limit_level_at_start && machine.on_tick_of(due, order.side, price)
                       : price == due.level);
        return crossed ? order.working_price().level : price;
    }

    // Test the working leg, not its cover: siblings can have different
    // births. Ask before arming or removing anything from the queue.
    bool eligible(const Order& order, const Eligible& born, std::optional<Ticket> cover = {}) const {
        if (behind && behind->count(order.place)) return false;
        const bool immediate = order.terms.from == From::ThisPoint;
        if (from == From::ThisPoint && !immediate) return false;
        if (departs && !cover && !order.trailing()) return false;
        if (only_markets && order.price.kind != Price::Market) return false;
        if (visit == Visit::Carried && !order.price.trades_without_print()) return false;
        // One that didn't see the last print waits for the next one.
        if (repeats && !sees(order.terms).value_or(true)) return false;
        // Arming and group cuts can move an older ticket. A new leg
        // inherits the place of its cover, not the place of its parent.
        if (cover) {
            if (first_ticket(*cover) > through && !immediate) return false;
        } else if (!order.armed && first_ticket(order.place) > through && !immediate) return false;
        return !born || born(order);
    }
    // The same for one in a short row, but for its birth. It is at market and can trade from
    // this very point on.
    bool eligible(const State::AtMarket& row) const {
        return !departs && !(behind && behind->count(row.place));
    }
};

// Orders that end the others and orders that lower both sides share the group
// of their name.
static storage::Key group_key(const Group& group) {
    const Ticket kind = group.kind == Group::ReduceAll ? Group::Cancel : group.kind;
    if (const auto number = group.name.number()) return {kind, number};
    return {kind, group.name.letters()};
}

Ticket Machine::join(const Group& group, Ticket place) {
    if (group.kind == Group::None) return 0;
    // The first member's ticket identifies the group even after that order moves.
    const auto team = state_.groups.claim(group_key(group), place);
    names_ += team == place;
    return team;
}

void Machine::enter(Order& order, std::size_t row, std::uint64_t named) {
    if (order.trailing()) trails_.add(order.place, row);
    order.looked = 0;
    if (!order.team) return;
    order.joined = order.place;
    members_[{order.team, order.joined}] = {Member::Kind::Order, 0, row, named};
}

void Machine::enter(const Lot& lot, const Exit& exit) {
    if (exit.team)
        members_[{exit.team, exit.number}] = {Member::Kind::Exit, lot.number,
                                              static_cast<std::size_t>(&lot - lots().data())};
}

// The row where this member stands now, or npos if it stands nowhere.
std::size_t Machine::locate(Ticket number, Member& member) const {
    auto* const work = order_action::TradeWork::active;
    // From where it was last to the front. One that can have gone behind the others is looked
    // for at the end too, row by row in turn.
    const auto search = [&](const auto& rows, bool behind, const auto& found) {
        const auto here = [&](std::size_t row) {
            if (work) ++work->member_rows;
            return found(rows[row]);
        };
        const auto last = std::min(member.row + 1, rows.size()); // 0: it has left the queue
        auto front = last, back = behind && last ? rows.size() : last;
        while (front || back > last) {
            if (front && here(--front)) return member.row = front;
            if (back > last && here(--back)) return member.row = back;
        }
        return member.row = std::string::npos;
    };
    if (member.kind == Member::Kind::Order)
        return search(orders(), true, [&](const Order& order) { return order.joined == number; });
    return search(lots(), false, [&](const Lot& lot) { return lot.number == member.lot; });
}

void Machine::leave(const Group& group, Ticket team, Ticket number) {
    if (!team) return;
    members_.erase(std::pair{team, number});
    free_name(group, team);
}

bool Machine::accompanied(const Order& order) {
    const auto member = members_.find({order.team, order.joined});
    return member != members_.end() && member->second.named == names_ && members_.accompanied(member);
}

bool Machine::look_for_member(Order& order) {
    ++rows_touched_;
    if (!accompanied(order)) return false;
    order.looked = names_ + members_.departures();
    return true;
}

void Machine::free_name(const Group& group, Ticket team) {
    if (!team) return;
    const auto next = members_.lower_bound({team, 0});
    if (next != members_.end() && next->first.first == team) return;
    // A late fill frees the name even if a newer group has claimed it.
    lose_name(group);
}

void Machine::lose_name(const Group& group) {
    state_.groups.erase(group_key(group));
    ++names_;
}

// A sleep leaves a price the name of the call that made it. An exit whose own play cuts the
// lot is awake again at once and trades under it. Any other gets a new order when it wakes.
void Machine::sleep_exits(Lot& lot) {
    ++book_revision_;
    if (!lot.exits.empty()) ask_again(lot);
    for (auto& x : lot.exits) {
        x.asleep = true;
        for (auto& price : x.work.edit()) {
            price.reservation.reset();
            price.last_call.reset();
        }
        leave(x.terms.group, std::exchange(x.team, 0), x.number);
    }
}

// A market order is due at the end of every leg, so the first leg to end takes it.
// In a live update that is the new high or low since the order was sent, the farther
// one when there are both, or else the update's own price. Any other order needs the
// price at its level or beyond, in whole ticks.
bool Price::reached(Side side, double price, double tick, bool beyond) const {
    if (kind == Market) return true;
    const double at = order_action::tick_index(price, tick), due = order_action::tick_index(level, tick);
    return internal::PriceGrid::reached(at, due, reached_above(side)) && !(beyond && at == due);
}

std::optional<Ticket> Openings::read_number(std::string_view letters) {
    Ticket number = 0;
    const char* const end = letters.data() + letters.size();
    const auto read = std::from_chars(letters.data(), end, number);
    if (read.ec != std::errc{} || read.ptr != end) return {};
    return number;
}

bool Openings::includes(const Name& lot_id) const {
    if (elsewhere) return !numbers.empty();
    const auto number = number_of(lot_id);
    return number && std::binary_search(numbers.begin(), numbers.end(), *number);
}

bool Scope::takes(const Lot& lot) const {
    count_work(&order_action::TradeWork::scope_looks);
    return (!closed_by || *closed_by == exit_side(lot)) && names(lot.id);
}

Machine::Machine(Market market, Money* money, const Limits* limits, std::optional<PriceSteps> declared)
    : market_(market),
      band_gap_(market.tick == 0 ? 0
                                 : (1 + order_action::print_reach(market.tick, market.unit) / market.tick) / 2),
      money_(money), limits_(limits) {
    check(std::isfinite(market.step) && market.step > 0,
          "Market::step", "a finite number above 0", market.step);
    // An explicit grid without a tick uses raw prices: its unit only measures
    // distances. A caller that omits the grid still needs a tick from which to infer it.
    const bool raw = market.tick == 0 && declared && declared->move == 0 && declared->scale == 0;
    check(raw || internal::PriceGrid{market.tick}.active(),
          "Market::tick", "a finite number above 0", market.tick);
    check(std::isfinite(market.unit) && market.unit >= 0 && (raw || market.unit <= market.tick),
          "Market::unit", "a finite price step from zero through the tick", market.unit);
    check(market.levels.tick == 0 || (raw && native_matching::grid_active(market.levels.tick)),
          "Market::levels", "0, or for raw prices a finite number above 0", market.levels.tick);
    grid_ = declared.value_or(PriceSteps{market.unit});
    const auto distance = [&](const char* name, double value) {
        check(value == 0
                  || (std::isfinite(value) && value > 0
                      && (raw || value == std::round(value / market.tick) * market.tick)),
              name, "a finite, nonnegative whole number of ticks", value);
    };
    // Ticks past every number are an endless slippage: a fill that takes it has no price.
    if (market.slippage != std::numeric_limits<double>::infinity())
        distance("Market::slippage", market.slippage);
    distance("Market::through", market.through);
}

// The place in the table where the last row of this name stands, a free one without such a row.
template<class Row, class List>
std::size_t RowsByName<Row, List>::place_of(const List& rows, const Name& name) const {
    const auto mask = last_.size() - 1;
    auto at = name.spell(name_hash) & mask;
    while (last_[at] != none && name_of(rows[last_[at] - gone_]) != name) at = (at + 1) & mask;
    return at;
}

// The number of the last row of this name, none without one.
template<class Row, class List>
std::size_t RowsByName<Row, List>::last_row(const List& rows, const Name& name) {
    // At most half of the places are taken.
    if (last_.size() < 2 * rows.size()) {
        std::size_t places = 16;
        while (places < 2 * rows.size()) places *= 2;
        last_.assign(places, none);
        next_.assign(places / 2, none);
        gone_ = known_ = 0;
    }
    for (; known_ < gone_ + rows.size(); ++known_) {
        auto& last = last_[place_of(rows, name_of(rows[known_ - gone_]))];
        next(known_) = last == none ? known_ : std::exchange(next(last), known_);
        last = known_;
    }
    const auto last = last_[place_of(rows, name)];
#ifndef NDEBUG
    // The table has to say what the list says.
    auto expected = last == none ? none : next(last);
    for (std::size_t row = gone_; row < known_; ++row) {
        if (name_of(rows[row - gone_]) != name) continue;
        assert(row == expected);
        expected = row == last ? none : next(row);
    }
    assert(expected == none);
#endif
    return last;
}

template<class Row, class List>
void RowsByName<Row, List>::first_leave(const List& rows, std::size_t count) {
    if (last_.empty()) return;
    if (count == rows.size()) return clear();
    const auto mask = last_.size() - 1;
    // The table does not know the rows that have come since the last question.
    const auto end = std::min(gone_ + count, known_);
    for (auto row = gone_; row < end; ++row) {
        auto hole = place_of(rows, name_of(rows[row - gone_]));
        if (const auto last = last_[hole]; last != row) {
            next(last) = next(row);
            continue;
        }
        // It was the only one left of its name. The search for another name ends at a free
        // place, so a row behind this one that stands past its own place moves up.
        for (auto at = (hole + 1) & mask; last_[at] != none; at = (at + 1) & mask) {
            const auto wanted = name_of(rows[last_[at] - gone_]).spell(name_hash) & mask;
            if (((at - wanted) & mask) < ((at - hole) & mask)) continue;
            last_[hole] = last_[at];
            hole = at;
        }
        last_[hole] = none;
    }
    gone_ += count;
    known_ = std::max(known_, gone_);
}
template class RowsByName<Lot>;
template class RowsByName<Cover>;
template class RowsByName<Order, OrderQueue>;

Machine::Machine(const Machine& held, const order_action::SizeStep& unit) : Machine(Market{unit, 1.0}) {
    const auto& from = held.market_.step;
    State state;
    state.lots.reserve(held.lots().size());
    for (const auto& lot : held.lots()) {
        state.lots.push_back({lot.number, lot.id, recount(lot.steps, from, unit), recount(lot.size, from, unit),
                              lot.opened_at, {}});
        state.lots.back().below = lot.below;
    }
    restore(std::move(state));
}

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
    common_ = {};
    awaited_ = 0;
    exits_ = closes_ = 0;
    arrivals_ = indexed_ = 0;
    // The next print shows its price to every running trail and counts every lot, so none of them is
    // left as new here.
    shown_ = every_lot;
    due_looks_.clear();
    trails_.clear();
    members_.clear();
    for (std::size_t i = 0; i < orders().size(); ++i) {
        const auto& order = orders()[i];
        closes_ += order.ends_with_lots();
        if (!order.close && !order.margin) awaited_ += book_units(std::abs(order.steps), market_.step);
        // Its group goes on under the number that it knows the order by.
        if (!order.joined) enter(state_.orders[i], i);
        else if (order.team) members_[{order.team, order.joined}] = {Member::Kind::Order, 0, i};
    }
    for (const auto& row : state_.at_market)
        if (row.opens()) awaited_ += book_units(std::abs(row.steps), market_.step);
    for (auto& lot : state_.lots) {
        lot.arrival = ++arrivals_;
        holdings_.add(lot.steps, lot.below);
        exits_ += lot.exits.size();
        for (const auto& x : lot.exits) enter(lot, x);
        lot.due = false;
        if (!lot.exits.empty() || !lot.spent.empty()) ask_again(lot);
    }
    ++book_revision_;
    ++legs_left_;
    new_exit_key();
}

bool Machine::may_have_exit(const std::string& key) const {
    const auto rows = cover().size() + exits_;
    // To go over a few rows, or over all of them a few times, costs less than to gather.
    if (rows <= 8 || (exit_keys_.empty() && ++keys_asked_ <= 8)) return rows > 0;
    if (exit_keys_.empty()) {
        count_work(&order_action::TradeWork::asked, rows);
        exit_keys_.reserve(rows);
        for (const auto& call : cover()) exit_keys_.push_back(call.terms.key.spell(name_hash));
        for (const auto& lot : lots())
            for (const auto& x : lot.exits) exit_keys_.push_back(x.terms.key.spell(name_hash));
        std::sort(exit_keys_.begin(), exit_keys_.end());
        exit_keys_.erase(std::unique(exit_keys_.begin(), exit_keys_.end()), exit_keys_.end());
    }
    const bool found = std::binary_search(exit_keys_.begin(), exit_keys_.end(), name_hash(key));
#ifndef NDEBUG
    const auto carries = [&](const auto& row) { return row.terms.key == key; };
    assert(found || (std::none_of(cover().begin(), cover().end(), carries)
        && std::none_of(lots().begin(), lots().end(), [&](const Lot& lot) {
               return std::any_of(lot.exits.begin(), lot.exits.end(), carries);
           })));
#endif
    return found;
}

template<class Self, class Use>
void Machine::each_count(Self& self, Use use) {
    constexpr bool reads = std::is_const_v<Self>;
    // Of the calls only one of the account's keeps a count, for the lots that open later.
    const auto wished = [&](auto& wish) {
        auto steps = wish.steps();
        if (!steps) return;
        use(*steps);
        if constexpr (!std::is_const_v<std::remove_reference_t<decltype(wish)>>)
            wish = QuantityIntent::counted(*steps, wish.units());
    };
    const auto each_price = [&](auto& prices) {
        for (auto& price : prices) {
            use(price.steps);
            if (price.reservation) use(price.reservation->units);
            if (price.last_call) use(price.last_call->units);
        }
    };
    auto& state = self.state_;
    for (auto& call : state.cover) wished(call.wish);
    for (auto& lot : state.lots) {
        use(lot.steps);
        use(lot.size);
        for (auto& x : lot.exits) {
            wished(x.wish);
            use(x.plan);
            use(x.made);
            if constexpr (reads) {
                each_price(x.work);
            } else {
                const auto own = x.work.edit();
                each_price(own);
            }
        }
    }
    const auto both = [&](auto& order) {
        use(order.steps);
        use(order.lowered);
    };
    for (auto& order : state.orders) both(order);
    for (auto& row : state.at_market) use(row.steps);
    auto& book = state.book;
    if (!book.pool()) use(book.balance_.net); // the sum alone
    for (std::size_t i = 0; i < book.size(); ++i) {
        const Steps before = book.slot(book.vacant_ + i).steps;
        Steps steps = before;
        use(steps);
        if constexpr (!reads) {
            if (steps != before) book.set_steps(i, steps);
        }
    }
    for (auto* round = self.round_; round; round = round->outer) {
        for (auto* turns : {&round->turn, &round->later}) {
            for (auto& due : *turns) {
                if (!due.waits()) continue;
                both(due.order);
                use(due.rest);
                use(due.beside);
            }
        }
        for (auto& due : round->calls) both(due.order);
    }
}

void Machine::count_in(const order_action::SizeStep& unit) {
    each_count(*this, [&](Steps& steps) { steps = recount(steps, market_.step, unit); });
    holdings_ = {};
    for (const auto& lot : lots()) holdings_.add(lot.steps, lot.below);
    market_.step = unit;
    ++book_revision_;
}

bool Machine::may_grow(double units) const noexcept {
    return market_.grows && market_.step.decimal().digits == 1 && units >= 0 && std::isfinite(units);
}

bool Machine::finest_counts(double units) const noexcept {
    return market_.step == order_action::quantity_unit
        && units / market_.step + std::abs(static_cast<double>(held())) < 0x1p63;
}

bool Machine::look_for_room(double units, Ticket replaced) {
    if (!money_ || !may_grow(units)) return false;
    awaited_ = awaited() + units;
    if (finest_counts(awaited_)) return false;
    const auto [unit, waiting] = room_for(units, replaced);
    awaited_ = waiting + units;
    if (unit == market_.step) return false;
    money_->count_in(unit);
    return true;
}

order_action::SizeStep Machine::unit_for(double units) const {
    return !may_grow(units) || finest_counts(awaited() + units) ? market_.step : room_for(units).first;
}

std::pair<order_action::SizeStep, double> Machine::room_for(double units, Ticket replaced) const {
    const auto now = market_.step;
    // How many tens divide every count, the largest of them, and what waits to open.
    Steps most = 0, divisor = 1'000'000'000'000'000'000;
    int tens = 18;
    const auto read = [&](Steps count) {
        if (count == all_there_is) return;
        most = std::max(most, std::abs(count));
        for (; count % divisor; --tens) divisor /= 10;
    };
    each_count(*this, read);
    read(held());
    read(projected());
    double waiting = 0, older = 0;
    const auto opens = [&](const Order& order, double& sum) {
        if (!order.close && !order.margin) sum += book_units(std::abs(order.steps), now);
    };
    // One at market was played at its call, and the projected book keeps that when it is replaced.
    // A book without rows plays none, and an order in a short row never was.
    for (const auto& order : orders()) {
        const bool played = order.price.kind == Price::Market && state_.book.pool();
        opens(order, order.place == replaced && !played ? older : waiting);
    }
    for (const auto& row : state_.at_market)
        if (row.opens()) (row.place == replaced ? older : waiting) += book_units(std::abs(row.steps), now);
    for (const auto* round = round_; round; round = round->outer)
        for (const auto* turns : {&round->turn, &round->later})
            for (const auto& due : *turns)
                if (due.waits() && !due.exit) opens(due.order, waiting);
    // A refused call leaves the older order, so there has to be room for the larger of the two.
    waiting += std::max(0.0, older - units);
    const double own = book_units(std::abs(held()), now) + units;

    // The finest unit with room: 0.00000001, or the next decimal place up to a whole unit.
    const auto finest = [&](double wanted, bool whole) -> std::optional<order_action::SizeStep> {
        for (double scale = order_action::counts_in_unit; scale >= 1; scale /= 10) {
            const order_action::SizeStep next{1 / scale, now.arithmetic()};
            const int up = next.decimal().power - now.decimal().power;
            Steps limit = std::numeric_limits<Steps>::max();
            for (int p = up; p < 0; ++p) limit /= 10;
            if (up <= tens && most <= limit && wanted / next < 0x1p63
                && (!whole || !units || order_action::whole_in(units, next))) return next;
        }
        return {};
    };
    // A size worked out from money can be cut, so a unit that does not hold it whole comes last.
    // Where nothing has room for all that waits, the order alone can still fit.
    for (const bool whole : {true, false}) {
        for (const double wanted : {own + waiting, own}) {
            const auto unit = finest(wanted, whole);
            if (unit && (*unit == now || !money_ || money_->can_count_in(*unit))) return {*unit, waiting};
        }
    }
    return {now, waiting};
}

// The rows of the lots that have come in since the last question. With more than two rows
// for each lot most of them are of lots that have left, and the table starts anew.
void Machine::index_lots() const {
    const auto& held = lots();
    auto fresh = held.size();
    while (fresh && held[fresh - 1].arrival > indexed_) --fresh;
    const bool anew = !fresh || by_opening_.size() + (held.size() - fresh) > 2 * held.size();
    if (anew) {
        by_opening_.clear();
        fresh = 0;
    }
    if (auto* work = order_action::TradeWork::active) work->lot_rows += held.size() - fresh;
    by_opening_.reserve(2 * held.capacity()); // It grows only when the book does.
    for (; fresh < held.size(); ++fresh) {
        const auto opening = Openings::number_of(held[fresh].id);
        if (!opening) continue;
        const OpenedLot row{*opening, held[fresh].arrival};
        by_opening_.insert(anew ? by_opening_.end()
                                : std::upper_bound(by_opening_.begin(), by_opening_.end(), row), row);
    }
    if (anew) std::sort(by_opening_.begin(), by_opening_.end());
    indexed_ = arrivals_;
}

std::optional<std::size_t> Machine::find_lot(std::uint64_t arrival) const {
    const auto lot = std::lower_bound(lots().begin(), lots().end(), arrival,
        [](const Lot& held, std::uint64_t wanted) { return held.arrival < wanted; });
    if (lot == lots().end() || lot->arrival != arrival) return {};
    return static_cast<std::size_t>(lot - lots().begin());
}

Machine::Places Machine::find_lots(const Openings& named) const {
    Places places;
    places.swap(place_storage_);
    places.reserve(named.numbers.size());
    for (const auto opening : named.numbers)
        each_opened(opening, [&](std::size_t place) {
            places.push_back(place);
            return true;
        });
    // A list that nobody has checked yet can name an opening twice.
    std::sort(places.begin(), places.end());
    places.erase(std::unique(places.begin(), places.end()), places.end());
    return places;
}

template<class Predicate>
bool Machine::erase_exits(Lot& lot, Predicate drop) {
    const auto before = lot.exits.size();
    if (!erase_if(lot.exits, [&](const Exit& x) {
            if (!drop(x)) return false;
            exit_gone(x);
            return true;
        })) return false;
    exits_ -= before - lot.exits.size();
    if (!lot.exits.empty()) ask_again(lot); // what is left can claim more
    return true;
}

template<class Predicate>
bool Machine::erase_calls(Predicate drop) {
    if (!erase_if(state_.cover, [&](const Cover& call) {
            if (!drop(call)) return false;
            ended(call);
            return true;
        })) return false;
    calls_by_name_.clear();
    return true;
}

template<class Predicate>
void Machine::erase_calls(const Name& name, Predicate drop) {
    for (;;) {
        auto found = cover().size();
        calls_by_name_.each(cover(), name, [&](std::size_t place) {
            if (!drop(cover()[place])) return true;
            found = place;
            return false;
        });
        if (found == cover().size()) return;
        if (found) {
            erase_calls([&](const Cover& call) { return call.scope.id == name && drop(call); });
            return;
        }
        ended(cover().front());
        calls_by_name_.first_leave(cover(), 1);
        state_.cover.erase(state_.cover.begin(), state_.cover.begin() + 1);
    }
}

template<class Leaves>
bool Machine::erase_orders(std::size_t slot, Leaves leaves) {
    auto& levels = standing_.levels;
    auto to = slot;
    std::size_t lost = 0; // of the levels
    const bool any = state_.orders.erase_if(slot, [&](Order& order, std::size_t at) {
        if (leaves(order, at)) { // removing() can make the index forget them all
            standing_.priced -= to < standing_.priced;
            standing_.rested -= to < standing_.rested;
            lost += at < levels.size();
            return true;
        }
        if (to != at && at < levels.size()) levels[to] = levels[at];
        ++to;
        return false;
    });
    if (any && !levels.empty()) levels.resize(levels.size() - lost);
    return any;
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
    // The way compares it with levels, and those are their number of ticks times the tick.
    const double ticks = order_action::print_index(price, market_.tick, market_.unit);
    marked_[0] = {price, order_action::tick_price(ticks, market_.tick)};
    return marked_[0].tick;
}

double TickGrid::on_tick(double price, Side side, bool limit) const noexcept {
    return nearest ? native_matching::grid_round_half_up(price, tick)
                   : native_matching::grid_round_directional(price, tick, (side == Side::Buy) != limit);
}

double Market::fill_price(double start, Side side, bool limit, std::optional<double> level) const noexcept {
    double price = fills.on_tick(start, side, limit);
    // A level is its number of ticks times the tick. What is paid there counts in the chart's units.
    if (limit && !limits_slip)
        return unit > 0 && unit < tick ? order_action::nearest_tick(price, tick, 0, unit).mark : price;
    price = order_action::nearest_tick(price + sign(side) * slippage, tick, 0, unit).mark;
    // An account in ten digits counts the slippage in ticks, so what it adds up to is a tick again.
    if (step.arithmetic() == order_action::Arithmetic::TenDigits) price = fills.on_tick(price, side, limit);
    if (!limit || !level || !std::isfinite(price)) return price;
    return native_matching::protect_limit(price, *level, side == Side::Buy);
}

double Machine::limit_distance(const Instruction& terms) const {
    // No way begins at the opening of a bar without a print.
    if (!market_.limit_distance_at_opening && round_ && round_->opens
        && (round_->visit == Visit::Carried || !round_->sent_here(terms))) return 0;
    if (!terms.ticks_through) return market_.through;
    // Without a grid the unit is one tick.
    return *terms.ticks_through * (market_.tick == 0 ? grid_.unit : market_.tick);
}

// The limit behind a stop can go without the distance of the run.
static void name_distance(Order& next, const Market& market) {
    if (next.sent.kind == Price::StopLimit && !market.limit_distance_behind_stop && !next.terms.ticks_through)
        next.terms.ticks_through = 0;
}

Price Machine::counts_from(Price sent, Side side) const {
    const auto grid = ticks_of(market_);
    if (!grid.tick) return on_tick(sent, side, market_.tick, grid_);
    if (sent.kind == Price::Market) return sent;
    const bool above = sent.reached_above(side);
    sent.level = level_counts().wrapped(sent.level, above);
    if (sent.kind == Price::StopLimit) sent.limit = level_counts().wrapped(sent.limit, !above);
    auto price = sent;
    price.level = native_matching::grid_region_threshold(sent.level, /*le=*/!above, grid);
    if (sent.kind != Price::StopLimit) return price;
    price.limit = native_matching::grid_region_threshold(sent.limit, /*le=*/above, grid);
    // The stop as written says whether the limit is reached where the stop is crossed.
    if (native_matching::in_region(sent.level, price.limit, /*le=*/above))
        price.limit = above ? std::max(price.limit, price.level) : std::min(price.limit, price.level);
    return price;
}

// Where raw prices count as ticks, the limit is the one from which its tick counts. The same
// price of a tick some ticks farther on is worked out anew, because a plain sum can miss it by
// its last digit. A quarter of a tick past the limit is still inside its tick.
double Machine::past_limit(double limit, double distance, bool above) const {
    if (distance == 0) return limit;
    const auto grid = ticks_of(market_);
    if (!grid.tick) return grid_.grid(market_.tick).past(limit, distance, above);
    const double ticks = std::round(distance / grid.tick);
    const double index = above ? native_matching::grid_index_up(limit + grid.tick / 4, grid.tick) + ticks
                               : native_matching::grid_index_down(limit - grid.tick / 4, grid.tick) - ticks;
    return native_matching::grid_tick_threshold(index, /*le=*/!above, grid);
}

bool Machine::on_tick_of(Price due, Side side, double price) const {
    const double tick = market_.levels.tick;
    if (tick == 0) return price == due.level;
    due.level = past_limit(due.level, tick, due.reached_above(side));
    return !due.reached(side, price, market_.tick);
}

Price Machine::trigger(Price price, Side side, const Instruction& terms) const {
    if (price.kind == Price::Limit) {
        const double tick = market_.tick, distance = limit_distance(terms);
        if (tick == 0 || (terms.as_sent && !on_a_tick(price.level))) {
            price.level = past_limit(price.level, distance, side == Side::Sell);
        } else {
            price.level = order_action::tick_price(order_action::limit_tick(order_action::tick_index(price.level, tick),
                sign(side), order_action::tick_index(distance, tick)), tick);
        }
    } else if (terms.as_sent) {
        price.level = tick_or_price(price.level);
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

Steps Machine::amount(const QuantityIntent& wish, Steps basis) const {
    if (const auto known = wish.steps()) return *known;
    if (wish.kind() == QuantityIntent::Kind::All) return basis;
    if (wish.kind() == QuantityIntent::Kind::Units) return cut(wish.units()).steps.value_or(all_there_is);
    // A share has the sign of its basis. If nothing is left of it, the least of one step is above zero.
    const Steps share = order_action::share_steps(std::abs(basis), wish.numerator(), wish.denominator())
                            .value_or(all_there_is);
    const Steps steps = std::max<Steps>(wish.least_is_one_step() ? 1 : 0, share);
    return basis < 0 && share > 0 ? -steps : steps;
}

Steps Machine::held() const { return holdings_.net; }

Steps ProjectedBook::total_steps() const { return balance_.net; }

Steps Machine::projected() const { return book().total_steps(); }

Steps Machine::left_to(const Instruction& terms) const {
    return limits_ ? limits_->left_to_call(is_account_call(terms)) : std::numeric_limits<Steps>::max();
}

bool Machine::full(Side side, std::size_t openings) const {
    return projected() * sign(side) > 0 && book().size() >= openings;
}

void Machine::reset_book() {
    changed_queue();
    auto& book = state_.book;
    if (!book.pool()) {
        book.balance_ = holdings_;
        return;
    }
    // Write anew only what a play or cut has changed, before the common
    // rows and behind them. A projected opening always stands behind.
    const auto held = [](const Lot& lot) { return BookLot{lot.id, lot.steps, lot.number, lot.below}; };
    if (!common_.count || common_.lot > common_.row + book.vacant_) {
        book.clear();
        common_ = {};
    } else {
        book.erase_from({&book, common_.row + common_.count});
        for (; common_.row; --common_.row) book.pop_front();
        for (auto i = common_.lot; i-- > 0;)
            if (lots()[i].steps) book.push_front(held(lots()[i]));
    }
    for (auto i = common_.lot + common_.count; i < lots().size(); ++i)
        if (lots()[i].steps) book.push_back(held(lots()[i]));
    common_ = {};
    if (book.size() == lots().size()) common_.count = lots().size();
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

void Machine::update(const Due& due, Steps direction) {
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
        } else if (due.sent && !order.close) {
            withdraw_call();
            break;
        }
        return;
    }
    auto call = call_for(due, direction);
    if (!call) return;
    admit_working_order();
    changed_prices();
    call->terms.batch = newest_batch();
    // A fill records one shortage, without spending or splitting it.
    call->place = ++state_.tail;
    orders.emplace_back(std::move(*call));
}

// An order of the account has its turn with the newest batch that waits when it is made.
std::uint64_t Machine::newest_batch() const {
    std::uint64_t batch = 0;
    for (const auto& order : orders()) batch = std::max(batch, order.terms.batch);
    return batch;
}

// False where a margin call trades at once: no call waits for a turn here.
bool Machine::calls_wait() const {
    const auto* account = payer();
    return !account || account->terms().call_waits;
}

// Every margin call is made here, and gets its number later. A position can be without a price
// at which its money ends. A sale would restore nothing there, so the account says whether it
// gets a call at all.
std::optional<Order> Machine::call_for(const Due& due, Steps direction) const {
    const auto* account = payer();
    if (account && !account->terms().call_without_level && !account->liquidation_price()) return {};
    Order call;
    call.margin = call.terms.account_call = true;
    call.side = direction > 0 ? Side::Sell : Side::Buy;
    call.steps = due.steps;
    call.terms.highest = due.highest;
    return call;
}

// A call sells at most what is held when it is sent.
void Machine::name_call(Order& call) {
    const Steps position = held();
    call.steps = std::min(call.steps, std::abs(position));
    call.side = position > 0 ? Side::Sell : Side::Buy;
    const auto number = state_.margin_calls++;
    if (money_) money_->call_issued(number);
    call.terms.key = call.terms.lot_id = margin_call_name(number);
    call.terms.once_per_lot = true;
}

std::optional<Order> Machine::call_here(double price, const CallSize& size) {
    check_finite("price", price);
    if (!money_ || calls_wait()) return {};
    auto due = money_->look(price, waiting());
    // A call that is due sells units of the book, so the book counts in its finest one again.
    if (due.steps && make_room(0)) due = money_->look(price, waiting());
    check_due(due);
    const Steps position = held(), waited = size ? waiting() : 0;
    // What a look within the fill has found is counted anew here.
    withdraw_call();
    if (!position || !due.steps) return {};
    auto call = call_for(due, position);
    if (!call || refuses(call->terms)) return {};
    if (size) call->steps = size(*call, waited);
    if (!call->steps) return {};
    name_call(*call);
    return call;
}

void Machine::withdraw_call() {
    if (!may_have_margin()) return;
    erase_orders(0, [&](const Order& order, std::size_t) {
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

// A call that is stopped for good only keeps units of each lot. If the exit right before the place
// of its own is such a call's too, that one can keep the units of both: all later exits are left the
// same units, and a lack of money that lasts doesn't add an exit at every look.
static Exit* keeping_exit(Lot& lot) {
    auto& exits = lot.exits;
    const auto place = std::find_if(exits.begin(), exits.end(), [](const Exit& x) { return !is_close(x.legs); });
    if (place == exits.begin()) return nullptr;
    auto& last = *(place - 1);
    const bool trades = std::any_of(last.work.begin(), last.work.end(), [](const Working& p) { return p.steps != 0; });
    return is_account_call(last.terms) && !trades && !lot.spent_exit(last.number) ? &last : nullptr;
}

// The same for a lot that opens later: the last terms that close every lot keep these units as well.
// False if they aren't the account's, or if there are too many units to count.
bool Machine::keeps_in_last_cover(Steps steps) {
    const auto last = std::find_if(state_.cover.rbegin(), state_.cover.rend(),
        [](const Cover& c) { return c.scope.id.empty() && is_close(c.legs); });
    if (last == state_.cover.rend() || !is_account_call(last->terms)) return false;
    const auto kept = last->wish.steps();
    if (!kept || *kept > std::numeric_limits<Steps>::max() - steps) return false;
    last->wish = QuantityIntent::counted(*kept + steps, book_units(*kept + steps, market_.step));
    return true;
}

// A lot's request waits for a fresh shortfall at a pause or for its turn
// in the queue (rules :716-:718, :728-:729).
void Machine::issue_waiting_call() {
    if (!may_have_margin() || !calls_wait()) return;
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
    // Issuing the order puts every exit to sleep.
    for (auto& lot : state_.lots) sleep_exits(lot);
    name_call(order);
    orders_by_name_.clear();
    reset_book();
    if (order.terms.highest) return;
    // Without a price cap the call is an immediate close of its size on
    // every lot, sent by the account. The order only holds back the exits
    // until its turn. Each trades by the place a look last gave it.
    Cover call{order.terms, {},
               QuantityIntent::counted(order.steps, book_units(order.steps, market_.step)), {{Price::Market}}};
    call.number = order.place;
    call.terms.from = From::ThisPoint;
    Round round{match_, mark(state_.here), state_.here};
    const bool stopped = refuses(order.terms), for_good = stopped && limits_->stopped_for_good();
    bool joined = for_good;
    for (auto row : ranked({})) {
        auto& lot = state_.lots[row.index];
        if (auto* const exit = for_good ? keeping_exit(lot) : nullptr) {
            exit->plan = std::min(exit->plan, std::numeric_limits<Steps>::max() - order.steps) + order.steps;
            review(lot, round, round.price);
        } else {
            attach(lot, call, round, false, 0, order.steps);
            joined = false;
        }
    }
    if (!joined || !keeps_in_last_cover(order.steps)) keep_cover(std::move(call), state_.cover.end());
    if (stopped) erase_order(pending); // its exits keep their units without it
}

void Machine::look(double price) {
    look_with_position(price, money_ ? held() : 0);
}

void Machine::look_with_position(double price, Steps position) {
    check_finite("price", price);
    if (!money_) return;
    if (!calls_wait()) return money_->pass(price);
    auto due = money_->look(price, waiting()); // The account puts the print on its own tick.
    if (due.close) return replace_call(std::move(*due.close));
    check_due(due);
    // Nothing held, or a new shortage, takes the waiting call away: a later one is a new call, with
    // a new place and the next number. It is made at every halt's look, also after a recovery.
    // Where a limit leaves a call no units, none is made that is one order. A count that is due has
    // been found by this look, whether the program has heard of it or not.
    const bool stopped = due.highest && limits_ && !limits_->left_to_call(limits_->due().empty());
    if (!position || due.sent || stopped) withdraw_call();
    if (!position || stopped) return;
    if (due.steps) update(due, position);
    issue_waiting_call();
}

// Send it for all that is held here, behind what waits already, and
// take the order in the second round, even with a calculation between.
void Machine::account_close(Instruction terms) {
    if (!held()) return;
    admit_working_order();
    changed_prices();
    Order order;
    order.margin = true;
    order.terms = std::move(terms);
    order.terms.batch = newest_batch();
    order.close = Scope{};
    count_held(order);
    order.place = ++state_.tail;
    state_.orders.emplace_back(std::move(order));
    closing_order(state_.tail);
    reset_book();
    for (auto& lot : state_.lots) sleep_exits(lot);
}

void Machine::replace_call(Instruction close) {
    withdraw_call();
    // What waits for its batch has left the queue.
    bool waits = false;
    for (auto* round = round_; round; round = round->outer) {
        round->drop_calls();
        waits |= !round->calls.empty();
    }
    if (!waits && std::none_of(orders().begin(), orders().end(),
                               [](const Order& order) { return order.margin && order.close; }))
        account_close(std::move(close));
}

std::optional<Order> Machine::take_waiting(const Eligible& eligible) {
    const auto may_trade = [&](const Order& o) { return o.margin && (!eligible || eligible(o)); };
    if (std::none_of(first_possible_call(), orders().end(), may_trade)) return {};
    issue_waiting_call();
    // Without a number it is left for the look behind the round.
    const auto found = std::find_if(orders().begin(), orders().end(),
                                    [](const Order& o) { return o.margin && !awaiting_number(o); });
    if (found == orders().end()) return {};
    return leave_for_turn(found - orders().begin());
}

void Machine::collect_call(Round& round, const Eligible& eligible) {
    round.lists = &lists_;
    while (auto due = take_waiting(eligible)) {
        Order& call = *due;
        if (call.close) {
            if (lots().empty()) continue;
            // It was counted when it was made. An order that filled since then changes nothing.
            call.margin = false; // the caller's close keeps its own fill reason
        } else if (!call.terms.highest) {
            // Like any other exit, each trades with its own units.
            for (const auto& lot : lots())
                for (const auto& x : lot.exits)
                    if (x.cover == call.place) collect(lot, x, round, false);
            continue;
        }
        round.enqueue(std::move(call));
    }
}

void Machine::count_working_orders(bool exit) const {
    const std::uint64_t exits = standing_exits() + exit;
    const std::uint64_t count = state_.orders.size() + state_.at_market.size() + exits + !exit;
    if (count <= max_unfilled_orders_) return;
    std::ostringstream text;
    text << "max_unfilled_orders: placing this order would make " << count
         << " unfilled orders open in the book, more than the limit of " << max_unfilled_orders_;
    if (exits) text << "; exit instructions among them: " << exits;
    throw coded<std::runtime_error>(RunFailureCode::max_unfilled_orders_exceeded,
                                    {{"count", count}, {"limit", max_unfilled_orders_}}, text.str());
}

// Does it wait for a level? Not at market, nor at an infinite price.
static bool has_level(const Price& due) { return due.kind != Price::Market && std::isfinite(due.level); }

#ifndef NDEBUG
// By their bits: two that are no numbers are the same as well.
static bool same_edges(const Band& a, const Band& b) { return !std::memcmp(&a, &b, sizeof a); }
#endif

Band Machine::leaves_alone(const Order& order) const {
    const auto due = order.working_price();
    if (!order.has_side() || !has_level(due)) return Standing::reachable;
    // The fixed grid preserves order. Store both bounds in the same
    // ticks used to compare each incoming price. A limit counts at its
    // level: not every price asks for its distance.
    Band own;
    own.edge(due.reached_above(order.side), order_action::tick_index(due.level, market_.tick));
    return own;
}

void Machine::index_orders() {
    assert(standing_.counted() <= orders().size());
    // Those behind an order without a level belong to the front once it has left.
    for (; standing_.priced < standing_.counted()
           && has_level(orders()[standing_.priced].working_price()); ++standing_.priced)
        count_work(&order_action::TradeWork::indexed);
    for (auto slot = standing_.counted(); slot < orders().size(); ++slot) {
        count_work(&order_action::TradeWork::indexed);
        const auto& order = orders()[slot];
        standing_.margin |= order.margin;
        standing_.unnumbered |= !order.place;
        standing_.unmet |= !order.has_side();
        standing_.ascending &= !slot || orders()[slot - 1].terms.batch <= order.terms.batch;
        standing_.last_call = std::max(standing_.last_call, order.terms.call);
        const auto own = leaves_alone(order);
        standing_.ticks.edge(own);
        // A close at market can lose its lots and get others while it stands. So it never
        // counts among those at the front, with a side or without one.
        standing_.count(own, has_level(order.working_price()));
    }
}

bool Machine::may_bound(const Order& order) const {
    const auto due = order.working_price();
    if (!has_level(due)) return true;
    count_work(&order_action::TradeWork::indexed);
    const double tick = order_action::tick_index(due.level, market_.tick);
    return due.reached_above(order.side) ? tick <= standing_.ticks.above : tick >= standing_.ticks.below;
}

void Machine::removing(const Order& order) {
    removing_order(order);
    leave_index(order);
}

// An order that leaves takes only itself out of the index. One that may have set a bound
// leaves it to the next price that comes to it: the levels of the others say where the
// bounds are then. An order without a level sets none.
void Machine::leave_index(const Order& order) {
    closes_ -= order.ends_with_lots();
    if (order.trailing()) trails_.remove(order.place);
    // While an order has the number of a call, the exits of that call wait. When it has
    // left they get their turns.
    losses_ -= order.margin || (order.close && may_have_margin());
    // It can't be told whether a close at market was the one that had no lots yet when
    // it was counted.
    if (!standing_.counted() || standing_.unnumbered || order.margin || !order.has_side()
        || (standing_.unmet && order.close && !order.closes_at_price()))
        return changed_orders();
    // A group disarms a stop-limit before taking it out. Which of its two prices the
    // index holds can no longer be told.
    standing_.narrow |= (order.team && order.price.kind == Price::StopLimit)
        || (has_level(order.working_price()) && may_bound(order));
    standing_.shorter = true;
    changed_queue();
    changed_rows();
}

bool Machine::may_reach(double price) const {
    if (orders().empty()) return !state_.at_market.empty(); // every price reaches those
    if (standing_.counted() != orders().size() || standing_.priced != standing_.counted() || standing_.unmet)
        return true;
    const auto tick = order_action::tick_index(price, market_.tick);
    return !standing_.ticks.holds(tick, tick);
}

std::size_t Machine::first_due(double price) {
    if (standing_.narrow) {
        const auto tick = order_action::tick_index(price, market_.tick);
        if (!standing_.ticks.holds(tick, tick)) standing_.widen();
    }
    return due_from(0, price);
}

std::size_t Machine::due_from(std::size_t slot, double price, std::optional<double> start) const {
    const auto& levels = standing_.levels;
    // Mostly none is left, or the next one is at market.
    if (slot >= levels.size() || std::isnan(levels[slot].above)) return slot;
    [[maybe_unused]] const auto from = slot;
    const auto tick = order_action::tick_index(price, market_.tick);
    const auto begin = start ? order_action::tick_index(*start, market_.tick) : tick;
    const double low = std::min(tick, begin), high = std::max(tick, begin);
    if (!standing_.unmet && standing_.ticks.holds(low, high)) slot = std::max(slot, standing_.priced);
    while (slot < levels.size() && levels[slot].holds(low, high)) ++slot;
    assert(std::none_of(orders().begin() + from, orders().begin() + slot, [&](const Order& order) {
        const auto reached = [&](double at) {
            return order.working_price().reached(order.side, at, market_.tick);
        };
        return order.has_side() && (reached(price) || (start && reached(*start)));
    }));
    return slot;
}

bool Machine::quiet(double low, double high, bool meet) {
    auto& band = standing_.band;
    if (!state_.at_market.empty()) { // each has its turn at the next price
        band.reset();
        return false;
    }
    const auto drawn = [&] {
        ++bands_drawn_;
        draw_band(low);
        return band->holds(low, high);
    };
    if (band && band->revision == book_revision_) {
        if (band->holds(low, high)) {
#ifndef NDEBUG
            // The book as it stands now has to say the same.
            const auto kept = *band;
            const auto closes = unmet();
            draw_band(low);
            assert(band->holds(low, high) && unmet() == closes);
            band = kept;
#endif
            return meet || !unmet();
        }
        // From the same levels it would come out the same again.
        if (standing_.narrow) standing_.widen();
        else if (!band->sided) return false;
    }
    // Mostly the order that was sent last is the one with a turn at the next price. Then there is
    // nothing to draw.
    if (!orders().empty() && turn_next(orders().back())) {
        band.reset();
        return false;
    }
    if (!drawn()) {
        if (!standing_.narrow) return false;
        standing_.widen();
        if (!drawn()) return false;
    }
    return meet || !unmet();
}

// Without a tick a price is what it is.
void Machine::cut_band(bool up, double ticks) {
    const double tick = market_.tick;
    const double price = tick == 0 ? ticks : (ticks + (up ? -band_gap_ : band_gap_)) * tick;
    standing_.band->edge(up, price);
    standing_.band->turns.edge(up, price);
}

std::optional<Band> Machine::cut_band(const Price& due, Side side) {
    if (!has_level(due)) return {};
    const bool up = due.reached_above(side);
    const double tick = order_action::tick_index(due.level, market_.tick);
    cut_band(up, tick);
    Band own;
    own.edge(up, tick);
    return own;
}

bool Machine::turn_next(const Order& order) const {
    if (has_level(order.working_price())) return false;
    // While none of its lots is held and others can come, a close only waits.
    return order.has_side() || (!lots().empty() && (order.close->complete || closing_side(order)));
}

void Machine::draw_band(double price) {
    index_orders();
    standing_.met.clear();
    standing_.waits = false;
    auto& band = standing_.band.emplace();
    band.revision = book_revision_;
    const double tick = market_.tick;
    const auto index = [&](double level) { return order_action::tick_index(level, tick); };
    // Farther out the quarters of a tick begin to get lost in the last bits.
    const double most = tick == 0 ? std::numeric_limits<double>::infinity() : 0x1p48;
    cut_band(true, std::min(most, standing_.ticks.above));
    cut_band(false, std::max(-most, standing_.ticks.below));
    const auto shut = [&] { // no price is inside, whichever it is
        band.edge(true, -std::numeric_limits<double>::infinity());
        band.turns = band;
        band.sided = false;
    };
    const auto next = [&](const Order& order) { return turn_next(order); };
    if (may_have_margin() || std::any_of(orders().begin() + standing_.priced, orders().end(), next)) return shut();
    // A trail moves at the first print beyond its best price.
    const auto moves_beyond = [&](double best, bool up) {
        const double toward = std::numeric_limits<double>::infinity();
        band.edge(up, std::nextafter(best, up ? toward : -toward));
    };
    each_trail([&](const Order& order) {
        if (order.has_side()) moves_beyond(order.price.level, order.price.reached_above(order.side));
    });
    // While nothing is held, a close without its lots can only wait. One that waits for
    // none ends at its turn.
    if (lots().empty()) {
        if (!standing_.unmet) return;
        for (const auto& order : orders())
            if (order.no_side && order.close->complete) return shut();
        return;
    }
    // Else a close meets them at the next price and waits for its own from there on.
    // A trail also counts that price.
    if (standing_.unmet)
        for (std::size_t slot = 0; slot < orders().size(); ++slot) {
            const auto& order = orders()[slot];
            if (order.has_side()) continue;
            const auto side = closing_side(order);
            // None of its lots is held, but others can come. No price before that counts for it.
            if (!side && !order.close->complete) {
                standing_.waits = true;
                continue;
            }
            if (!side || order.price.kind == Price::Trail) return shut();
            const auto met = counts_from(order.sent, *side, order.terms, true);
            const auto at = cut_band(order.armed ? met.behind_stop() : met, *side);
            if (!at) return shut();
            standing_.met.push_back({slot, *side, met, *at});
        }
    // While no lot has an exit there is no lot to ask. An exit for an entry that waits has no
    // price before that entry has opened its lot.
    if (!exits_) return;
    count_work(&order_action::TradeWork::asked, lots().size());
    Ticket last = 0;
    for (const auto& lot : lots()) {
        const auto side = exit_side(lot);
        for (const auto& x : lot.exits) {
            const auto& trail = x.trail;
            if (trail.place) {
                band.in_order &= last <= trail.place;
                last = trail.place;
                const bool up = Price{Price::Trail}.reached_above(side);
                const double start = index(trail.start);
                if (!std::isfinite(start)) return shut();
                // Even on the way back a pending pause splits the leg.
                if (trail.pending()) {
                    cut_band(start >= print_tick(price), start);
                    band.sided = true;
                }
                if (!trail.best) {
                    if (runs_from_call(trail)) return shut();
                    cut_band(up, start);
                } else {
                    if (!std::isfinite(*trail.best)) return shut();
                    moves_beyond(*trail.best, up);
                }
            }
            if (x.asleep) continue;
            for (const auto& p : x.work) {
                if (!p.steps || !p.level) continue;
                if (!cut_band({p.kind, *p.level}, side)) return shut();
            }
        }
    }
}

void Machine::start() { rest(true); }

void Machine::rest(bool calculates) {
    assert(!calculates || sides_follow());
    rested();
    // The last matches are read by now. What somebody still holds of
    // them stays, and so does the workspace that it lies in. Each call
    // of this calculation starts its lists in the same way.
    call_pool();
    if (tables_due())
        storage::renew(order_pool(), match_, [this](const storage::Shared& pool) { move_rows(pool); });
    // Without a play or a trade since the last calculation the projected
    // book still repeats the lots, and what was read from both holds.
    if (calculates && !shows_lots()) reset_book();
    index_orders();
    auto& queue = state_.orders;
    auto& at_market = state_.at_market;
    for (auto slot = standing_.rested; slot < queue.size(); ++slot) queue[slot].first_leg = Passage::Continuous;
    for (auto slot = standing_.rested; slot < at_market.size(); ++slot)
        at_market[slot].first_leg = Passage::Continuous;
    standing_.rested = queue.size() + at_market.size(); // one of the two is empty
    before_calculation_ = state_.tail;
    standing_.shorter = false;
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

OrderQueue::iterator Machine::previous(Ticket ticket) {
    if (!ticket && !standing_.unnumbered && standing_.counted() == orders().size())
        return state_.orders.end();
    if (!state_.at_market.empty()) write_out();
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

std::pair<Steps, std::size_t> Machine::prepare_close(const Scope& scope) {
    Steps held = 0;
    std::size_t count = 0;
    each_named(scope.id, [&](std::size_t place, const Lot& lot) {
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
    const auto [held, count] = prepare_close(scope);
    const auto side = held > 0 ? Side::Sell : Side::Buy;
    if (!held || book().size() < count)
        return {{std::move(terms), side, 0, {}, std::move(scope)}, Why::NothingToCover};
    const Steps have = std::abs(held);
    const Steps steps = std::min({amount(wish, have), have, -sign(side) * reducible(terms)});
    return {{std::move(terms), side, std::max<Steps>(0, steps), {}, std::move(scope)}};
}

void Machine::allocation(Deal& quote, Steps change, const Preferred& first, const Scope* scope) const {
    if (auto* work = order_action::TradeWork::active) ++work->quotes;
    std::tie(quote.side, quote.steps) = as_trade(change);
    quote.taken.clear();
    quote.opened = spend(lots(), holdings_, quote.side, quote.steps, std::cref(first),
        [&](const auto& use) { return named_lots(scope, use); },
        [&](const Lot& lot, Steps used, std::size_t i, Steps left) {
            quote.taken.emplace_back(match_, lot.number, used, i, left, lot.opened_at, lot.id.number());
        }).rest;
}

void Machine::size_up(Deal& quote, Steps change) const {
    std::tie(quote.side, quote.steps) = as_trade(change);
    quote.taken.clear();
    const Steps against = along(other_side(quote.side), held());
    quote.opened = against > 0 ? difference(quote.steps, std::min(quote.steps, against)) : quote.steps;
}

namespace {
// Where does an order end among lots that hold a little more or less than
// their counts? The lot it ends in, or opens, takes the difference along.
struct LotEnd {
    Steps whole;       // the order's size as a count
    double named;      // and as the order names it
    double part = 0;   // of a unit beyond this count
    double extra = 0;  // or what a size taken as this count names beside it
    double bits;       // four last bits of the size, in units
    double least;      // one unit, or these bits if they are more
    double tolerated = 0;  // the run's tolerance, in units
    Steps passed = 0;  // the counts of the lots closed whole
    double over = 0;   // what was asked for them beyond these counts
    OwnSum sum = {};   // of their sizes as asked for
    std::optional<Steps> change = {};
    double left = 0;
    bool goes_on = false;  // it ended with a rest that only the tolerance covers

    LotEnd(double own, double size, Steps count, const order_action::SizeStep& unit, double tolerance)
        : whole(count), named(own) {
        bits = order_action::last_bits(size) / unit;
        least = std::max(1.0, bits);
        if (tolerance != 0) {
            const auto limit = order_action::grid_count(tolerance, unit);
            tolerated = limit ? static_cast<double>(*limit) : tolerance / unit;
        }
        const double beyond = beyond_steps(size, count, unit);
        const bool counts = count >= order_action::max_exact_steps || beyond <= tolerated
            || order_action::grid_count(size, unit);
        (counts ? extra : part) = beyond;
    }

    bool nothing(double units) const { return units < least || units <= tolerated; }

    // Has it ended in the middle of a lot?
    bool inside() const { return change && *change != passed; }

    // The part less what the lots before were asked for beyond their counts, where
    // the last bits of the size alone keep this from being a whole count.
    std::optional<double> whole_rest(double before) const {
        const double rest = part - before, nearest = std::round(rest);
        if (part > 0 && before > 0 && std::abs(rest - nearest) <= bits) return nearest;
        return {};
    }

    // Close a lot whole unless something would stay, both by the counts and by
    // the sizes as asked for. Behind it the order is over, unless something of
    // it is left by both. Lots within the tolerance go along with such a rest.
    // A long sum that a program added up itself can stand units beside both. An order
    // for that number ends with these lots, too.
    void meet(Steps count, double beyond, double units, const order_action::SizeStep& unit) {
        goes_on = goes_on && static_cast<double>(count) <= tolerated;
        if (change && !goes_on) return;
        const double before = over;
        over += beyond;
        sum.add(units, count, beyond, unit);
        const bool all = sum.is(named);
        const double by_count = static_cast<double>(passed + count - whole) - part;
        const double by_size = by_count + over - extra;
        if (!all && !nothing(std::min(by_count, by_size))) {
            // It ends inside this lot, at a whole count or at the next unit above.
            const double up = whole_rest(before).value_or(part > 0);
            change = whole + static_cast<Steps>(up);
            left = over + (up - part) - extra;
            return;
        }
        passed += count;
        const double rest = all ? 0 : -std::max(by_count, by_size);
        if (!nothing(rest)) return;
        change = passed;
        goes_on = rest >= least;
    }

    // It goes beyond every lot. A whole count opens what it goes beyond the
    // counts, any other size what it goes beyond the larger sum, cut down.
    void open() {
        const double rest = part > 0 ? part - std::max(0.0, over) : 0;
        const double cut = whole_rest(over).value_or(std::floor(rest));
        change = whole + static_cast<Steps>(cut);
        left = part > 0 ? part - cut - std::min(0.0, over) : extra - over;
    }
};

// The units that an action names. A close of everything names none.
double units_of(const Machine::Action& action) {
    if (const auto* reduce = std::get_if<order_action::Reduce>(&action)) return reduce->units;
    const auto* flow = std::get_if<order_action::Transact>(&action);
    return flow ? std::abs(flow->signed_units) : 0;
}

// An admitted quantity can be a rounded spelling of a whole count.
// Never floor a sum of lot quantities to recover their step count.
// `whole` is the count of these units, if they are one.
Steps admitted_steps(double units, std::optional<Steps> whole, const order_action::SizeStep& unit,
                     std::optional<Steps> room = {}) {
    if (whole) return room ? std::min(*whole, *room) : *whole;
    const auto size = whole_step_size(units, unit);
    // A large count can round up when printed in units. Reading that
    // decimal again must not buy more steps than the grant supplied.
    if (size.units > units) {
        const auto held = counted(order_action::held_step_count(units, unit));
        if (held && book_units(*held, unit) == units)
            return room ? std::min(*held, *room) : *held;
    }
    return size.clipped(room);
}

// The size of one change against the lots that it may take. spend() then
// picks the lots for that many units.
// `whole` is the count of the units that the action names, if they are one.
template<class Lots, class Includes>
execution::Status allocation_change(Steps& result, const Machine::Action& action, std::optional<Steps> whole,
        const Lots& lots, Side side, Includes includes, const std::function<double(std::size_t)>& quantity,
        const order_action::SizeStep& unit, const order_action::SizeStep& step, double tolerance,
        Machine::AskedSizes& asked) {
    using execution::Status;
    const auto* reduce = std::get_if<order_action::Reduce>(&action);
    const auto* flow = std::get_if<order_action::Transact>(&action);
    const double signed_units = flow ? flow->signed_units : 0;
    const double requested = units_of(action);
    if (!std::isfinite(requested) || requested < 0) return Status::InvalidQuantity;

    // Preference is not a cap: spend can continue into nonmembers. Measure
    // the eligible book here, at this turn, before offering it a reduction.
    const bool short_book = side == Side::Sell;
    const bool opposite = !lots.empty() && (signed_units > 0) == short_book;

    // The size as it was asked for. With a declared step the plan has it, and one that
    // reads as a whole count is this count.
    const double wanted = asked.order && !step ? asked.order : requested;
    std::optional<LotEnd> end;
    if (reduce || (flow && opposite)) {
        const Steps count = admitted_steps(requested, whole, unit, std::numeric_limits<Steps>::max());
        end.emplace(wanted, step && whole ? book_units(count, unit) : wanted, count, unit, tolerance);
    }

    Steps available = 0;
    // A close between two declared steps came in because it ended with a lot. What is left
    // of it at its turn has to end with one too, or take all there is.
    const auto between = [step](double units) {
        // Past 2^53 steps the doubles stand more than a step apart, so none lies between two.
        return !order_action::on_quantity_grid(units, step)
            && order_action::held_step_count(units, step) <= order_action::max_exact_steps;
    };
    const bool edge = step && asked.order > 0 && reduce && between(asked.order) && between(requested);
    for (std::size_t i = 0; i < lots.size(); ++i) {
        const auto& lot = lots[i];
        if (!includes(lot)) continue;
        const double units = quantity(i);
        if (!(units > 0) || !std::isfinite(units)) return Status::InvalidBook;
        const auto size = std::abs(lot.steps);
        if (size > std::numeric_limits<Steps>::max() - available)
            throw StepCountOverflow(book_units(available, unit));
        available += size;
        // The lots behind its end are only counted.
        if (end && (!end->change || end->goes_on)) end->meet(size, asked.lot(i), units, unit);
    }
    if (!lots.empty() && !available) return Status::InvalidCloseTarget;
    if (edge && end->inside()) return Status::UnrepresentableQuantity;

    Steps change = available;
    if (reduce) change = admitted_steps(requested, whole, unit, available);
    if (flow) change = admitted_steps(requested, whole, unit);
    if (end && change) {
        if (flow && !end->change) end->open();
        if (end->change) change = *end->change;
        asked.spent = end->change.has_value();
        asked.left = end->left;
    } else if (!step && change && flow) {
        // An opening on a declared step is whole steps, with nothing beyond them.
        asked.left = beyond_steps(wanted, change, unit);
    }
    if (!change) return Status::NoEffect;
    const bool buy = flow ? signed_units > 0 : short_book;
    result = buy ? change : -change;
    return Status::Applied;
}
} // namespace

// A size that the book cannot count is refused: one below its unit or beyond its
// count. A book of larger steps does not cut the units named at a turn to them either.
std::optional<Steps> Machine::named_steps(double units) const {
    const auto size = counted_size(units, market_.step);
    if (!size.steps.value_or(0) || (market_.step != order_action::quantity_unit && size.units != units
                                    && !order_action::whole_in(units, market_.step)))
        return {};
    return admitted_steps(units, order_action::grid_count(units, market_.step), market_.step);
}

execution::Status Machine::allocation(Deal& quote, const Action& action, const Preferred& first,
        const std::function<double(std::size_t)>& quantity, const order_action::SizeStep& step,
        double tolerance, AskedSizes& asked) const {
    using execution::Status;
    const double units = units_of(action);
    auto whole = asked.count;
    if (units > 0 && !whole && !(whole = order_action::grid_count(units, market_.step)) && !named_steps(units)) {
        // But a close goes through that names all there is, or more than the book can count.
        if (!std::holds_alternative<order_action::Reduce>(action)) return Status::UnrepresentableQuantity;
        const Steps count = counted_size(units, market_.step).steps.value_or(all_there_is);
        Steps held = 0;
        for (const auto& lot : lots())
            if (!first || first(lot)) held = difference(held, -std::abs(lot.steps));
        if (!count || count < held) return Status::UnrepresentableQuantity;
    }
    if (first && lots().empty()) return Status::InvalidCloseTarget;
    Steps signed_change;
    const auto status = allocation_change(signed_change, action, whole, lots(),
        !lots().empty() && lots().front().steps < 0 ? Side::Sell : Side::Buy,
        [&](const Lot& lot) { return !first || first(lot); }, quantity, market_.step, step, tolerance, asked);
    if (status == Status::Applied) size_up(quote, signed_change);
    return status;
}

void Machine::play(const Order& order, Side side, Steps steps, Ticket owner, bool sleeps) {
    ++book_revision_;
    auto& book = state_.book;
    assert(book.pool());
    const ProjectedBook::Standing rows{book};
    const auto [rest, clean] = spend(rows, book.balance(), side, steps, [&](const auto& lot) {
        if (owner) return lot.lot == owner;
        return !order.close || order.close->id.empty() || lot.id.is(*book.pool(), order.close->id);
    }, [](const auto&) { return false; }, [&](const auto& spent, Steps, std::size_t i, Steps left) {
        common_.part(i - common_.row);
        book.set_steps(i, left);
        // Without an exit on any lot there is none to put to sleep.
        if (!spent.lot || !exits_ || !sleeps) return;
        // A lot can be spent while its own exits are made. They stay awake.
        const auto found = std::find_if(state_.lots.begin(), state_.lots.end(),
            [&](const Lot& lot) { return lot.number == spent.lot; });
        if (found != state_.lots.end() && found->arrival) sleep_exits(*found);
    });
    if (clean < book.size())
        common_.row -= book.close_up(common_.row, common_.row + common_.count);
    if (rest) book.push_back({order.terms.lot_id, sign(side) * rest, 0, rest < 0});
}

// Each order and each market exit that waits, in the order of the calls. An order that goes by a
// number is none of them.
template<class Each>
void Machine::each_called(const Each& each) {
    struct Row {
        Ticket place;
        Order* order;
        const Lot* lot = nullptr; // of an exit
        Steps steps = 0;
    };
    std::vector<Row, detail::Live<Row>> rows;
    const auto add = [&](Order& order) {
        if (!order.margin && !order.terms.key.number()) rows.push_back({order.place, &order});
    };
    for (auto& order : state_.orders) add(order);
    for (auto* round = round_; round; round = round->outer)
        for (auto* list : {&round->turn, &round->later})
            for (auto& due : *list)
                if (due.waits() && !due.exit) add(due.order);
    if (exits_)
        for (const auto& lot : lots())
            for (const auto& x : lot.exits) {
                if (x.asleep || is_account_call(x.terms)) continue;
                for (const auto& price : x.work)
                    if (price.kind == Price::Market && price.steps)
                        rows.push_back({price.place, nullptr, &lot, price.steps});
            }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.place < b.place; });
    for (const auto& row : rows) each(row.place, row.order, row.lot, row.steps);
}

void Machine::trade_first(const detail::Borrowed<bool()>& trade) {
    const auto against = [](Side side, Steps position) { return std::max<Steps>(0, -along(side, position)); };
    // Each order that waits, with the position as the calls ahead of it leave it. `look` can give
    // the order another size.
    const auto each = [&](const auto& look) {
        Steps position = held();
        each_called([&](Ticket, Order* order, const Lot* lot, Steps steps) {
            if (order) {
                look(*order, position);
                if (order->price.kind != Price::Market) return;
                steps = order->steps;
            }
            const auto side = order ? order->side : exit_side(*lot);
            // A close takes at most what is there.
            if (!order || order->close) steps = std::min(steps, against(side, position));
            position += along(side, steps);
        });
    };
    struct Seen {
        Ticket place;
        Steps units; // that stood against the order
    };
    std::vector<Seen, detail::Live<Seen>> seen;
    each([&](const Order& order, Steps position) {
        seen.push_back({order.place, against(order.side, position)});
    });
    if (!trade()) return;
    auto row = seen.cbegin();
    each([&](Order& order, Steps position) {
        while (row != seen.cend() && row->place < order.place) ++row;
        if (row == seen.cend() || row->place != order.place) return;
        if (order.close.enters()) {
            order.steps += against(order.side, position) - row->units;
        } else if (order.close && order.price.kind == Price::Market) {
            // One that names no entry takes the lots on the side that they have now.
            const bool any = order.close->id.empty(), all = any && order.steps >= row->units;
            if (any && position) order.side = position > 0 ? Side::Sell : Side::Buy;
            const Steps there = against(order.side, position);
            order.steps = all ? there : std::min(order.steps, there);
        }
    });
}

void Machine::play_waiting() {
    each_called([&](Ticket place, const Order* order, const Lot* lot, Steps steps) {
        if (!order) {
            const auto side = exit_side(*lot);
            return play({{}, side, steps, {}, {}, place}, side, steps, lot->number, false);
        }
        if (order->price.kind == Price::Market && order->steps) play(*order, order->side, order->steps, 0, false);
    });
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
        && old.terms.group.kind == next.terms.group.kind
        && old.terms.group.name == next.terms.group.name;
}

Machine::Quote Machine::quote(Instruction terms, Side side, Steps steps, Price price,
                              std::optional<std::size_t> cap, Address target) {
    return quote(std::move(terms), side, OrderSize{0, steps}, price, cap, target, {});
}

Machine::Quote Machine::quote(Instruction terms, Side side, OrderSize size, Price price,
                              std::optional<std::size_t> cap, Address target, std::optional<OrderSize> limit) {
    check(price.kind != Price::Trail, "Price::kind", "Market, Stop, Limit or StopLimit", price.kind);
    check_order(terms, size.steps.value_or(0), price);
    // Every way out answers with this one, so the order is made where the caller reads it.
    Quote answered{{std::move(terms), side, 0,
                    counts_from(price, side),
                    cap ? Order::Target{Order::Entry{}} : Order::Target{Order::Plain{}}}};
    auto& [next, why] = answered;
    next.sent = price;
    if (next.terms.as_sent) next.price = price;
    name_distance(next, market_);
    const auto old = previous(target.place);
    const bool same_member = old != state_.orders.end() && member(target, *old, next);
    const Steps on_side = cap ? projected() * sign(next.side) : 0;
    const Steps to_close = std::max<Steps>(0, -on_side);
    // Refuse an order the book cannot count. It takes no place and
    // leaves any standing order under the same name alone.
    why = Why::UnrepresentableQuantity;
    if (!size.steps) return answered;
    Steps own = *size.steps;
    // The limit on the position applies only to an entry.
    if (cap && limit) {
        // The limit, less how far the position and the older order are apart.
        // The older order is the one this call corrects. It counts with the
        // units of its call: what it closes, its sign, and what its group has
        // taken since. A call that corrects none counts 0 for it. What comes
        // out can lie below zero.
        const Steps older = same_member ? old->called() : 0;
        const Steps apart = on_side < 0 ? 0 : std::abs(difference(on_side, older));
        if (limit->steps) {
            own = std::min(own, difference(*limit->steps, apart));
        } else {
            // A fine grid can count the order but not the whole limit. That
            // limit is more than the book can hold, so left is never below 0.
            const double left = limit->units - book_units(apart, market_.step);
            if (size.units > left) own = whole_step_size(left, market_.step).steps.value_or(own);
        }
    }
    const auto total = trade_steps(own, to_close);
    if (!total) return answered;
    next.steps = *total;
    why = Why::DirectionChange;
    if (old != state_.orders.end() && !old->close && old->side != next.side) return answered;
    why = Why::NoUnits;
    // The funds count what the order would leave of the position, so its
    // units go there with their sign.
    const double here = mark(state_.here);
    const auto* account = next.terms.funding.at == Funding::At::Call ? payer() : nullptr;
    Allowed answer{next.steps};
    if (limits_ && std::abs(next.steps) > limits_->left_to_call(false))
        answer = {0, !cap};
    else if (account)
        answer = account->asked({cap.has_value(), next.side, own, next.steps, next.price, held(), here});
    check(!std::isnan(answer.highest), "Allowed::highest", "a number other than NaN", answer.highest);
    // An entry loses its own units first. If it doesn't get those that end the other side
    // either, the call is refused, like a plain order.
    if (answer.refused || (to_close && answer.units < next.steps)) why = Why::Money;
    next.steps = answer.refused ? 0 : answer.units;
    if (account) next.terms.highest = answer.highest;
    if (const auto found = in_the_way_at_call(next, here); found != Why::None) {
        why = found;
        next.steps = 0;
    }
    const bool correction = same_member && next.price.kind == Price::Market;
    if (cap && full(next.side, *cap) && !correction) {
        if (next.steps) why = Why::EntryLimit;
        next.steps = 0;
    }
    if (next.steps) why = Why::None;
    return answered;
}

Outcomes Machine::place(Quote&& next, Ticket replace) {
    return submit(std::move(next), {replace, 0}, 0);
}

Outcomes Machine::amend(Address target, Quote&& next) {
    const auto old = previous(target.place);
    check(old != state_.orders.end(), "ticket", "a working order", target.place);
    // Only the same order can stay when this call gets no units. A call of
    // another kind of price or another group takes the older one away.
    if (!member(target, *old, next.order))
        return submit(std::move(next), {target.place, 0}, 0);
    const Ticket continuing = next.order.steps ? target.place : 0;
    return submit(std::move(next), target, continuing);
}

Outcomes Machine::submit(Quote&& quote, Address target, Ticket continuing) {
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
        else changed_queue();
        if (old->terms.lot_id != next.terms.lot_id) orders_by_name_.clear();
        next.terms.batch = old->terms.batch; // its turn among the batches too
        old->terms = std::move(next.terms);
        standing_.last_call = std::max(standing_.last_call, old->terms.call);
        standing_.ascending = false; // its batch can be a later one than those behind it have
        old->side = next.side;
        old->steps = next.steps;
        old->lowered = 0;
        old->sent = next.sent;
        return {{correction ? What::Corrected : What::Kept, old->terms.key,
                 before, before, Why::None, state_.here}};
    }
    if (next.steps && next.price.kind == Price::Market) {
        // A correction changes the magnitude already played, irrespective
        // of side. Replacing an order never undoes its earlier play.
        const Steps change = correction ? difference(next.steps, old->steps) : next.change();
        if (!book().balance().counts(change))
            return {{What::Refused, next.terms.key, before, before, Why::UnrepresentableQuantity, state_.here}};
        const auto [way, units] = correction ? as_trade(change) : std::pair(next.side, next.steps);
        play(next, way, units);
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
    // The same order at another price or with other units. Only its row goes behind the
    // others, but the client hears first that the old place is given up.
    if (continuing && next.steps && next.price.kind != Price::Market && !next.close
        && member(target, *old, next) && may_move(*old)) {
        auto& order = *old;
        const std::size_t slot = old - orders.begin();
        removing_order(order);
        order.terms = std::move(next.terms);
        [[maybe_unused]] const bool moved = move_order(slot, 0, order.terms.call, order.terms.batch,
                                                       next.side, next.sent, next.steps);
        assert(moved);
        join_round(order.terms.from, order.place);
    } else {
        if (found) displace(old, continuing, result);
        if (!next.steps) return result;
        put_last(std::move(next));
    }
    index_orders();
    result.front().place = state_.tail;
    return result;
}

// Behind all others with the next place. `make` gives the order for its place and its
// group. The list turns that into the row at the row's own place, so nothing is made
// beside the list and carried over.
template<class Make>
void Machine::enqueue(From& from, const Group& group, Price::Kind kind, const Make& make) {
    admit_working_order();
    const Ticket place = ++state_.tail;
    if (kind != Price::Market) join_round(from, place);
    // A working price joins its group even when its size comes at the match.
    const Ticket team = group.kind == Group::None ? 0 : join(group, place);
    struct Made {
        const Make& make;
        Ticket place, team;
        operator Order() const { return make(place, team); }
    };
    Order& order = state_.orders.emplace_back(Made{make, place, team});
    enter(order, orders().size() - 1);
    closes_ += order.ends_with_lots();
    changed_queue();
}

template<class Terms>
void Machine::place_order(From& from, const Group& group, const Terms& terms, Side side, const Price& price,
                          Steps units, Order::Target&& target, bool no_side, bool armed, Steps lowered, bool again,
                          const std::optional<double>& seed) {
    if (seed) check_finite("Order::seed", *seed);
    const bool priced = price.kind != Price::Market;
    const bool closes = target && priced; // only a close at a price can have no side
    no_side = no_side && closes;
    enqueue(from, group, price.kind, [&](Ticket place, Ticket team) {
        // Variables, all of them: for a constant between the braces, or a field left out, the
        // compiler clears the whole row first.
        bool margin = false;
        auto first_leg = Passage::Jump;
        Ticket joined = 0;
        std::uint64_t looked = 0;
        Order next{terms(), side, units, price, std::move(target), place, armed, margin, team,
                   first_leg, no_side, lowered, price, seed, joined, looked};
        name_distance(next, market_);
        // Without a side it has no ticks. An order at market has no level.
        if (closes) {
            if (!no_side) take_side(next, side);
        } else if (priced) {
            next.price = counts_from(price, side, next.terms, false);
        }
        return next;
    });
    // An order sent anew leaves this to the next question about the queue.
    if (!again) index_orders();
}

void Machine::place_price(Instruction&& terms, Side side, Price price, Steps units, Order::Target&& target,
                          bool no_side, bool armed, Steps lowered, std::optional<std::size_t> old, bool looks,
                          std::optional<double> seed) {
    if (old) take_out(*old, looks);
    check_order(terms, units, price);
    const auto given = [&]() -> Instruction&& { return std::move(terms); };
    place_order(terms.from, terms.group, given, side, price, units, std::move(target), no_side, armed, lowered,
                old.has_value(), seed);
}

void Machine::place_sent(Sent&& call, Side side, const Price& price, Steps units, Order::Target&& target,
                         bool no_side, bool armed, Steps lowered, const std::optional<std::size_t>& old,
                         bool looks, std::optional<double> seed) {
    if (old) take_out(*old, looks);
    check_level(units, price);
    const auto given = [&] { return call.terms(); };
    place_order(call.from, call.group, given, side, price, units, std::move(target), no_side, armed, lowered,
                old.has_value(), seed);
}

bool Machine::wait_at_market(Ticket number, std::uint64_t call, Side side, Steps units,
                             State::AtMarket::Target target, Funding funding) {
    auto& rows = state_.at_market;
    // In the order of the calls the first of them is the batch sent first.
    if (!orders().empty() || !cover().empty() || exits_ || call <= (rows.empty() ? 0 : rows.back().call))
        return false;
    check(units >= 0, "steps", "at least 0", units);
    if (rows.size() >= max_unfilled_orders_) count_working_orders(false);
    rows.push_back({number, ++state_.tail, call, units, side, target, Passage::Jump, funding});
    changed_queue();
    return true;
}

const State::AtMarket* Machine::market_row(Ticket number) const noexcept {
    for (const auto& row : state_.at_market)
        if (row.number == number) return &row;
    return nullptr;
}

// As place_sent() makes the order. What the row has no word for stays as it is.
inline void Machine::spell(const State::AtMarket& row, Order& order) {
    auto& terms = order.terms;
    assert(row.number); // the first order of a run has 1
    terms.key.renumber(row.number);
    terms.lot_id.renumber(row.number);
    terms.from = From::ThisPoint;
    terms.highest.reset();
    terms.once_per_lot = true;
    terms.funding = row.funding;
    terms.batch = terms.call = row.call;
    order.side = row.side;
    order.steps = row.steps;
    order.close.name_none(row.target == State::AtMarket::Entry, row.target == State::AtMarket::All);
    order.place = row.place;
    order.first_leg = row.first_leg;
}

void Machine::write_out() {
    assert(orders().empty());
    auto& rows = state_.at_market;
    for (const auto& row : rows) spell(row, state_.orders.emplace_back());
    rows.clear();
    index_orders();
}

// To the last bit: a zero of the other sign is another price.
static bool same_price(const Price& a, const Price& b) {
    const auto same = [](const double& x, const double& y) { return !std::memcmp(&x, &y, sizeof x); };
    return a.kind == b.kind && same(a.level, b.level) && same(a.limit, b.limit);
}

bool Machine::move_order(std::size_t slot, std::uint64_t number, Ticket call, std::uint64_t batch,
                         Side side, const Price& sent, Steps units, bool anew) {
    auto& orders = state_.orders;
    auto& band = standing_.band;
    auto& old = orders[slot];
    if (anew && !may_move(old)) return false;
    const bool close = old.close.has_value(), no_side = anew ? close : old.no_side;
    const Steps lowered = anew ? 0 : old.lowered;
    const Side met = old.side;
    const bool same = same_price(sent, old.sent);
    bool stays = band && band->revision == book_revision_ && old.has_side() && !old.armed
        && (close ? side_against(*old.close) : side) == met;
    // Where it counts from now on: a close once it has met its lots again.
    Price next = old.price;
    if (!stays || !same) {
        if (!close) next = counts_from(sent, side, old.terms, false);
        else if (stays || !no_side) next = counts_from(sent, met, old.terms, true);
    }
    // The band and the index have its own level already, so that one moves none of their edges.
    // Another level cuts both. The old one stays with them until a price comes that far.
    const bool narrow = stays && !same && may_bound(old);
    Band own; // the ticks that leave it alone where it counts from now on
    if (stays && same) {
        own = standing_.levels[slot];
    } else if (stays) {
        if (const auto cut = cut_band(next, met)) own = *cut;
        else stays = false;
    }

    const bool remains = !anew || old.terms.group.kind == Group::None || stays_member(old);
    const Ticket team = std::exchange(old.team, 0);
    if (!remains) leave(old.terms.group, team, old.joined);
    if (!stays) {
        leave_index(old);
        standing_.lose(slot);
    }
    orders.to_back(slot);
    auto& order = old; // it stands where it stood
    if (number) {
        order.terms.key.renumber(number);
        order.terms.lot_id.renumber(number);
    }
    order.terms.call = call;
    order.terms.batch = batch;
    order.terms.opened = 0;
    order.place = ++state_.tail;
    order.side = side;
    order.steps = units;
    // The price as it was sent is read from here: a copy of what the caller has just written
    // would wait for each part of it.
    if (!same) order.sent = sent;
    order.price = no_side ? order.sent : next;
    order.armed = false;
    order.first_leg = Passage::Jump;
    order.no_side = no_side;
    order.lowered = lowered;
    if (remains) {
        order.team = team;
    } else {
        order.team = join(order.terms.group, order.place);
        enter(order, orders.size() - 1, names_);
    }
    changed_queue();
    if (!stays) {
        closes_ += order.ends_with_lots();
        return true;
    }
    changed_rows();
    band->revision = book_revision_;
    const auto behind = orders.size() - 1;
    standing_.ascending &= !behind || orders[behind - 1].terms.batch <= batch;
    standing_.last_call = std::max(standing_.last_call, call);
    standing_.narrow |= narrow;
    // Those that stood behind it have come one slot nearer to the front.
    for (auto& other : standing_.met) other.slot -= other.slot > slot;
    if (no_side) {
        standing_.unmet = true;
        auto& last = standing_.met.emplace_back(); // written where it stays
        last.slot = behind;
        last.side = met;
        last.price = next;
        last.own = own;
    } else {
        standing_.ticks.edge(own);
    }
    assert(standing_.counted() == orders.size());
    standing_.to_back(slot, no_side ? Standing::reachable : own, has_level(next));
    return true;
}

void Machine::reprice(std::size_t slot, Ticket call, std::uint64_t batch, const Price& sent) {
    const auto& order = orders()[slot];
    move_order(slot, 0, call, batch, order.side, sent, order.steps, false);
}

std::optional<std::size_t> Machine::search_slot(std::uint64_t number, std::size_t likely) const {
    const auto rows = orders().size();
    likely = std::min(likely, rows - 1);
    for (std::size_t asked = 0; asked < rows; ++asked) {
        const auto at = asked <= likely ? likely - asked : rows + likely - asked;
        ++rows_touched_;
        if (orders()[at].terms.key.number() == number) return at;
    }
    return {};
}

void Machine::take_out(std::size_t slot, bool looks) {
    const auto old = state_.orders.begin() + slot;
    leave(old->terms.group, std::exchange(old->team, 0), old->joined);
    erase_order(old);
    if (!looks) return;
    look_at_lots();
    if (!shows_lots()) reset_book();
}

double Machine::first_best(const Order& order, double reached) const {
    const bool buy = order.side == Side::Buy;
    const auto grid = ticks_of(market_);
    native_order::Trail trail{order.sent.limit, {}, {}, order.seed};
    if (!std::isnan(order.sent.level))
        trail.arm_price = market_.tick == 0 ? level_counts().wrapped(order.sent.level, /*above=*/!buy)
                                            : order.price.level;
    // Where the way has halted at a level, that level is the price. A start that this price
    // has not reached, one at which the way itself has halted, and one to which the way had
    // to come is met at its own level.
    if (reached == way.crossed) reached = way.level;
    if (trail.arm_price && ((way.falls && came_late(order.terms)) || reached == order.price.level
                            || !native_matching::in_region(reached, order.price.level, /*le=*/buy)))
        reached = *trail.arm_price;
    return native_matching::first_trail_best(
        trail, native_matching::trail_start_print(trail, reached, buy, grid), buy, grid);
}

double Machine::trail_print(double price, Side side) const {
    // Where the way has halted, the trails of both sides see the same tick: the next one ahead.
    const bool buy = way.halted && price == state_.here ? way.falls == true : side == Side::Buy;
    return native_matching::grid_best_print(price, buy, ticks_of(market_));
}

void Machine::trail_from(Order& order, double best) const {
    const double offset = order.sent.limit;
    const bool buy = order.side == Side::Buy;
    double stop = buy ? best + offset : best - offset;
    if (market_.tick && !order.terms.as_sent) stop = trail_stop(best, offset, order.side, market_.tick, grid_);
    else // where a tick names it
        native_matching::ladder_trail_stop(best, offset, buy, market_.tick ? market_.tick : grid_.unit, &stop);
    order.armed = true;
    order.price.level = best;
    std::optional<double> ridden; // the best price that this stop leaves alone where both lie on one tick
    if (!market_.trail_meets_at_best) ridden = best;
    order.price.limit = native_matching::grid_stop_threshold(stop, ridden, buy, ticks_of(market_));
}

double Machine::best_after(double best, double price, Side side) const {
    const double seen = trail_print(price, side);
    return side == Side::Buy ? std::min(best, seen) : std::max(best, seen);
}

bool Machine::follow(Order& order, double print) const {
    count_work(&order_action::TradeWork::trail_looks);
    const double best = best_after(order.price.level, print, order.side);
    if (best == order.price.level) return false;
    trail_from(order, best);
    return true;
}

bool Machine::follow(const Round* round, double print) {
    if (round && round->only_markets) return false;
    const auto sees = [&](const Order& order) { return !round || !sent_since(order, *round); };
    bool moved = false;
    trails_.each(state_.orders, [&](Order& order) {
        if (order.has_side() && sees(order)) moved |= follow(order, print);
    });
    trails_.each_new([&](Ticket place) { return sees(*previous(place)); });
    shown_ = round ? every_lot : arrivals_;
    if (moved) changed_prices();
    return moved;
}

void Machine::bind_trails(const Eligible& eligible) {
    bool met = false;
    trails_.each(state_.orders, [&](Order& order) {
        // Every other close waits for its turn, and whoever keeps the orders hears of it.
        if (order.has_side() || order.close->complete || !eligible(order)) return;
        const auto side = closing_side(order);
        if (!side) return;
        take_side(order, *side);
        met = true;
    });
    if (met) changed_prices();
}

bool Machine::runs_from_call(const Order& close) const {
    const auto& sent = close.sent;
    const double tick = market_.tick == 0 ? market_.levels.tick : market_.tick;
    // Only a start within a tick can count as 0. One that is missing is no number.
    if (!market_.zero_start_is_none || sent.kind != Price::Trail || !(std::abs(sent.level) <= tick)) return false;
    return closing_price(sent, close.side).level == closing_price({sent.kind, 0, sent.limit}, close.side).level;
}

void Machine::take_side(Order& close, Side side) {
    close.side = side;
    close.no_side = false;
    // What has started goes on from its best price.
    if (close.trailing()) {
        trails_.meets(close.place);
        return trail_from(close, close.price.level);
    }
    // A start of 0 can be none. The trail has seen that price then.
    if (runs_from_call(close)) {
        close.sent.level = std::numeric_limits<double>::quiet_NaN();
        const double seen = close.seed.value_or(0);
        close.seed = side == Side::Buy ? std::min(seen, 0.0) : std::max(seen, 0.0);
    }
    // Every price has reached the start of a trail that has none.
    constexpr double endless = std::numeric_limits<double>::infinity();
    if (std::isnan(close.sent.level)) close.price.level = side == Side::Buy ? endless : -endless;
    else close.price = counts_from(close.sent, side, close.terms, true);
}

// A close that has met no lots yet would trade against the first in its scope.
std::optional<Side> Machine::closing_side(const Order& close) const {
    if (close.has_side()) return close.side;
    if (close.close->empty()) return {};
    return side_against(*close.close);
}

std::optional<Side> Machine::side_against(const Scope& scope) const {
    std::optional<Side> side;
    const auto first = [&](std::size_t, const Lot& lot) {
        side = exit_side(lot);
        return false; // one is enough
    };
    // Mostly it is the oldest lot of all.
    if (!lots().empty() && scope.takes(lots().front())) first(0, lots().front());
    else each_lot(scope, first);
    return side;
}

Price Machine::closing_price(Price sent, Side side) const {
    count_work(&order_action::TradeWork::close_prices);
    if (market_.tick == 0) return counts_from(sent, side);
    const auto grid = grid_.grid(market_.tick);
    const bool above = sent.reached_above(side);
    if (sent.kind == Price::Trail) { // its other number is a distance
        sent.level = grid.directional(sent.level, above);
        return sent;
    }
    sent.level = grid.exit_level(sent.level, above);
    sent.limit = grid.exit_level(sent.limit, !above);
    return sent;
}

Steps Machine::held_by(const Order& close) const {
    Steps units = 0;
    for (const auto& lot : lots())
        if (exit_side(lot) == close.side && close.close->takes(lot)) units += std::abs(lot.steps);
    return units;
}

// Who has a turn at this price before a close that waits for its lots? An order that
// was sent before it, another close as well. At the price where the close itself was
// sent every market order. The first turn of all is looked for once, when the first
// close has to know.
struct Machine::Ahead {
    const Machine& machine;
    const Round& round;
    // Nobody is due so far.
    std::pair<std::uint64_t, Ticket> first{std::numeric_limits<std::uint64_t>::max(),
                                           std::numeric_limits<Ticket>::max()};
    bool market = false; // one of those due is a market order
    bool known = false;

    bool of(const Order& close) {
        if (!std::exchange(known, true)) look();
        return first < round.since(close) || (market && round.sent_here(close.terms));
    }

    template<class Due>
    void add(const Due& order) {
        first = std::min(first, round.since(order));
        market |= order.price.kind == Price::Market;
    }

    // Does this order trade here? A trail that starts here does if its first stop is met at once.
    // Outside a round none starts.
    bool trades(const Order& order) const {
        const auto reached = [&](const Price& price) {
            return round.reached(machine, order, price, machine.rides_best(order));
        };
        return !order.margin && order.has_side() && !machine.jumped(order, round) && reached(order.working_price())
            && (order.armed || order.price.kind != Price::StopLimit
                || reached({Price::Limit, order.price.limit}))
            && round.eligible(order, *round.admitted) && !machine.sent_since(order, round)
            && (order.armed || order.price.kind != Price::Trail
                || (round.visit != Visit::Calculation && trades(machine.started(order, round.chart))));
    }

    // An order behind the first one found so far is asked nothing else.
    void look() {
        for (const auto* list : {&round.turn, &round.later})
            for (const auto& due : *list)
                if (due.waits()) add(due.order);
        for (const auto& due : round.calls) add(due.order);
        for (const auto& order : machine.orders())
            if ((round.since(order) < first || (!market && order.price.kind == Price::Market))
                && trades(order)) add(order);
        if (!machine.exits_) return;
        count_work(&order_action::TradeWork::asked, machine.lots().size());
        for (const auto& lot : machine.lots())
            for (const auto& x : lot.exits) {
                if (x.terms.batch > first.first) continue;
                machine.due_prices(lot, x, round, std::nullopt, *round.admitted,
                                   [&](const Working&, const Order& due) { if (!due.margin) add(due); });
            }
    }
};

// A close at a price gets its side at its turn, from the lots that the orders ahead
// of it have left. Whether the price has reached it plays no part.
void Machine::meet_closes(Round& round, std::optional<std::uint64_t> batch) {
    if (!round.admitted || round.departs) return;
    Ahead ahead{*this, round};
    if (lots().empty()) {
        // A batch that has the turn can still open a lot for its own closes.
        if (!batch) end_unmet(round, ahead);
        return;
    }
    closes_ = 0;
    bool unmet = false; // one that waits for no lot takes none of those held
    for (auto& order : state_.orders) {
        closes_ += order.ends_with_lots();
        if (order.has_side() || order.place <= round.after || (batch && order.terms.batch != *batch)
            || !round.eligible(order, *round.admitted)) continue;
        const auto side = closing_side(order);
        unmet |= !side && order.close->complete;
        if (!side || ahead.of(order)) continue;
        take_side(order, *side);
        changed_prices();
        if (money_) money_->activated(order.terms, order.place, {}, round.price, *side, order.steps, 0);
        if (ahead.trades(order)) ahead.add(order);
    }
    if (unmet && !batch) end_unmet(round, ahead);
}

// None of its lots is held. A close that doesn't wait for one ends at its turn, in
// the order of the places. It ends alone, and its group goes on.
void Machine::end_unmet(Round& round, Ahead& ahead) {
    std::vector<const Order*, detail::Live<const Order*>> ended; // they stay in the queue till the last is told
    for (const auto& order : orders())
        if (order.no_side && order.closes_at_price() && order.place > round.after && order.close->complete
            && !closing_side(order) && round.eligible(order, *round.admitted) && !ahead.of(order))
            ended.push_back(&order);
    if (ended.empty()) return;
    std::sort(ended.begin(), ended.end(), [](const Order* a, const Order* b) { return a->place < b->place; });
    storage::Index<> gone(match_);
    for (const auto* close : ended) {
        if (money_) money_->closed_nothing(close->terms, close->place, round.price, false);
        gone.insert(close->place);
    }
    remove_selected(gone);
}

// A close at a price that has a side has it against a lot of its own that is held. One without a
// side has none held, or its turn is still to come. Only a trail that names units has its side
// from the call, whatever is held. The look goes over all orders, so it leaves out a long queue.
bool Machine::sides_follow(const Round* round) const {
    if (!closes_ || orders().size() > 256) return true;
    return std::all_of(orders().begin(), orders().end(), [&](const Order& order) {
        if (!order.closes_at_price() || order.close->closed_by) return true;
        const auto side = side_against(*order.close);
        if (!order.no_side) return side == order.side;
        return !side || !round || round->departs || order.place <= round->after
            || !round->eligible(order, *round->admitted) || Ahead{*this, *round}.of(order);
    });
}

void Machine::take_sides(const Eligible& eligible) {
    if (!closes_) return;
    Round round{match_, mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    round.through = state_.tail;
    round.admitted = &eligible;
    bind_closes(round);
}

void Machine::meet_lots(bool tell) {
    if (!unmet()) return;
    assert(standing_.band->revision == book_revision_);
    changed_queue();
    standing_.band->revision = book_revision_;
    standing_.unmet = standing_.waits;
    for (const auto& met : standing_.met) {
        auto& order = state_.orders[met.slot];
        assert(!order.has_side());
        order.side = met.side;
        order.price = met.price;
        order.no_side = false;
        standing_.ticks.edge(met.own);
        assert(same_edges(met.own, leaves_alone(order)));
        standing_.levels[met.slot] = met.own;
        if (tell && money_)
            money_->activated(order.terms, order.place, {}, mark(state_.here), order.side, order.steps, 0);
    }
    standing_.met.clear();
}

// A close with none of its lots left waits for others that can still come into its
// scope: at its own place, at the price it was sent with, with no side yet. False
// if none can come. A trail that has started keeps its best price, and it has seen
// the price at which it loses the last lot, unless it was sent behind that price, only
// market orders have a turn there, or no price of the way has been shown since its lots
// came. In a calculation outside of a visit it has seen
// all that there was: a chart can close at a price that is none for it.
bool Machine::unbind(Order& close) {
    if (!close.close->waits_on(close.no_side)) return false;
    const bool visited = round_ ? !round_->only_markets
                                : newest_call != std::numeric_limits<std::uint64_t>::max();
    const bool unseen = shown_ != every_lot && trails_.is_new(close.place);
    if (!close.trailing()) close.price = close.sent;
    else if (visited && !unseen && close.terms.call <= newest_call) follow(close, state_.here);
    trails_.seen(close.place);
    close.no_side = true;
    changed_prices();
    return true;
}

// Back in the queue, with the ticket and the group it has.
void Machine::queue_again(Order order) {
    if (!state_.at_market.empty()) write_out();
    closes_ += order.ends_with_lots();
    enter(order, orders().size());
    state_.orders.emplace_back(std::move(order));
}

// The units of an order that its roster does not hold yet wait for the next lot, at the
// place of the order. A stop that has been met is met for them as well, also that of a
// trail, which follows the price no more.
void Machine::leave_rest(const Turn& due) {
    auto order = due.order;
    order.steps = due.rest;
    order.lowered = 0;
    if (order.trailing()) order.price = order.sent = order.working_price();
    order.armed = order.armed || order.price.kind == Price::Stop;
    order.team = join(order.terms.group, order.place);
    queue_again(std::move(order));
}

// A fill that spends the last lot of a close's scope ends the close if it had
// met its lots and no other can come. One that still waits is there for what
// the orders ahead of it leave, and one that names the side it closes asks what
// is held at its price. A close whose lots were held at its call never waits.
// The spent lots are still in the book here, and have no side any more.
void Machine::end_closes(Round& round, const Deal& deal) {
    if (holdings_.live() == lots().size()) return;
    const bool empty = !holdings_.live();
    // Only a close that has just lost a lot of its own looks for another in the book.
    const auto ends = [&](const Order& order) {
        if (!order.ends_with_lots()) return false;
        const auto& own = *order.close;
        if (!own.bound && (order.no_side || own.closed_by)) return false;
        if (empty || own.empty()) return true;
        return std::any_of(deal.taken.begin(), deal.taken.end(), [&](const Taken& cut) {
            return !cut.remaining && own.names(lots()[cut.index].id);
        }) && std::none_of(lots().begin(), lots().end(), [&](const Lot& lot) {
            return lot.steps && own.names(lot.id);
        });
    };
    for (auto* list : {&round.turn, &round.later}) {
        for (auto& due : *list) {
            auto& order = due.order;
            if (due.exit || !due.waits()) continue;
            // One that can wait for others learns at its turn that nothing is left.
            if (!ends(order) || order.close->waits_on(order.no_side)) continue;
            if (list == &round.turn) --round.pending;
            if (money_) money_->lost_lots(order.terms);
            order.place = 0;
            leave(order.terms.group, order.team, order.joined);
        }
    }
    bool unmet = false; // one leaves before it has met its lots, as a cancelled order does
    for (auto& order : state_.orders) {
        if (!ends(order) || unbind(order)) continue;
        unmet |= order.no_side || order.close->closed_by || !order.closes_at_price();
        if (money_) money_->lost_lots(order.terms);
        leave(order.terms.group, std::exchange(order.team, 0), order.joined);
    }
    erase_orders(0, [&](const Order& order, std::size_t) {
        if (!ends(order)) return false;
        removing(order);
        return true;
    });
    if (unmet) reset_book(); // the next call counts the lots that are left
}

// No fill has seen to the closes of a roster that lost its last lot in another way.
void Machine::rest_closes() {
    if (!closes_) return;
    for (auto& order : state_.orders)
        if (order.closes_at_price() && !order.no_side && order.close->empty()) unbind(order);
}

void Machine::join_round(From& from, Ticket ticket) {
    if (from != From::ThisPoint) return;
    from = From::NextPoint;
    if (round_) round_->join(ticket);
}

// A print and the round behind a calculation have this one look. An order that is armed there
// and sees the price has its turn in it, whenever it was called. On the way the price is
// looked at again.
bool Machine::sent_since(const Order& order, const Round& round) const {
    return order.terms.call > newest_call && !round.sees(order.terms).value_or(false);
}

void Machine::put_last(Order&& order) {
    enqueue(order.terms.from, order.terms.group, order.price.kind, [&](Ticket place, Ticket team) {
        order.place = place;
        order.team = team;
        return std::move(order);
    });
}

void Machine::displace(OrderQueue::iterator old, Ticket continuing,
                       Outcomes& result) {
    if (old->team && old->terms.group.kind == Group::Cancel && !continuing) {
        const auto group = old->terms.group;
        Withdrawals withdrawals{result, state_.here, &*old};
        act(group, old->team, nullptr, nullptr, &withdrawals);
    } else {
        leave(old->terms.group, std::exchange(old->team, 0), old->joined);
        erase_order(old);
    }
}

// The filling order has already left the queue. Only working members are
// lowered or ended here. The call behind an exit is not itself an order.
bool Machine::act(const Group& group, Ticket team, const Turn* filled, Round* round,
                  Withdrawals* withdrawals, const Affected& affected) {
    if (filled ? !team : group.kind != Group::Cancel) return false;
    // Only a fill that ends its order ends the others. Any fill lowers them.
    if (filled && filled->rest && group.kind == Group::Cancel) return false;
    ++book_revision_;
    const auto left_alone = [&](const std::optional<std::int64_t>& subgroup) {
        return group.subgroup && subgroup == group.subgroup;
    };
    const auto belongs = [&](const auto& item) {
        return group_member(item, group, filled ? team : 0) && !left_alone(item.terms.group.subgroup);
    };
    // Lowering all changes units alone. A member without units of its own
    // has none to lose.
    const bool units_only = group.kind == Group::ReduceAll;
    const auto withdraw = [&](Side side) {
        return group.kind == Group::Cancel || (!units_only && side != filled->order.side);
    };
    // A fill lowers the others by its size, with its sign: units below
    // zero raise them. An order brought down to zero or past it is gone.
    // One that names more than the book can count still does.
    const Steps taken = filled ? filled->order.steps + filled->beside : 0;
    const auto lower = [&](Steps& steps, Side side) {
        if (withdraw(side)) steps = 0;
        else if (steps != all_there_is) steps = std::max<Steps>(0, difference(steps, taken));
    };
    // A size that is still open has no units to lose yet. The cut waits for it.
    const auto keep = [&](Steps& lowered) { lowered = difference(lowered, -taken); };
    const auto tell = [&](const Order& order, Side side) {
        if (affected) affected(order.terms.key, withdraw(side) ? Group::Ends
            : order.steps && order.steps <= taken ? Group::LastUnit : Group::Units);
    };
    // Plain orders have left the book of orders. A collected exit
    // still answers to its group only while it works on its lot.
    // A turn that is only lowered still comes, with the units left.
    const auto act_on_turns = [&](Ticket exit) {
        if (!round) return;
        for (auto* list : {&round->turn, &round->later})
            for (auto& due : *list) {
                if (due.exit == exit && due.order.team && due.order.team == filled->order.team
                    && (units_only || withdraw(due.order.side))) {
                    if (due.order.place == filled->order.place || !due.waits()
                        || left_alone(due.order.terms.group.subgroup)) continue;
                    if (!exit) tell(due.order, due.order.side);
                    if (units_only) {
                        const bool open = !due.order.steps;
                        if (open) keep(due.order.lowered);
                        else lower(due.order.steps, due.order.side);
                        if (open || due.order.steps) continue;
                    }
                    if (list == &round->turn) --round->pending;
                    if (!exit) members_.erase(std::pair{team, due.order.joined});
                    due.order.place = 0;
                    round->collected.erase(exit); // made anew, it gets a turn again
                }
            }
    };
    // Look up the members, then take them in the order of the book: orders by
    // their rows, exits by their lots. A collected order has no row.
    struct Found { Member::Kind kind; std::size_t row; };
    storage::Rows<Found> members(match_);
    bool at_turn = false;
    for (auto next = members_.lower_bound({team, 0});
         next != members_.end() && next->first.first == team; ++next) {
        const auto row = locate(next->first.second, next->second);
        if (row == std::string::npos) at_turn = true;
        else members.push_back({next->second.kind, row});
    }
    members.stable_sort([](const Found& a, const Found& b) {
        return std::tie(a.kind, a.row) < std::tie(b.kind, b.row);
    });
    if (at_turn) act_on_turns(0);
    struct Survivor {
        bool own;
        Ticket first;
        std::size_t index, exit = std::string::npos, leg = 0;
    };
    storage::Rows<Survivor> queue(match_);
    // A close that waits with nothing held is there for what this fill opens.
    const auto side_of = [&](const Order& order) {
        if (order.has_side() || !filled) return order.side;
        return closing_side(order).value_or(other_side(filled->order.side));
    };
    bool removed = false;
    for (const auto& found : members) {
        if (found.kind != Member::Kind::Order) continue;
        auto& order = state_.orders[found.row];
        if (!belongs(order)) continue;
        const auto side = side_of(order);
        tell(order, side);
        // A cut waits for the size. Only a withdrawal or a cut
        // that spends known units takes the price out of the queue.
        const auto before = order.steps, called = order.called();
        lower(order.steps, side);
        order.lowered = difference(called, order.steps);
        if (!before && !withdraw(side)) keep(order.lowered);
        // It keeps its place, and a limit that met its stop stays a limit.
        if (units_only && (order.steps || !before)) continue;
        order.armed = order.trailing(); // a trail stays started
        if (order.steps || (!before && !withdraw(side))) {
            queue.push_back({false, order.place, found.row});
        } else {
            if (withdrawals) withdrawals->order(order);
            removing(order);
            members_.erase(std::pair{team, order.joined});
            order.place = 0;
            removed = true;
        }
    }
    // An exit is only in a group whose fills lower its own side and end the other one.
    std::size_t looked_at = std::string::npos;
    for (const auto& found : members) {
        // One look at a lot is for all its exits, in their order.
        if (found.kind != Member::Kind::Exit || std::exchange(looked_at, found.row) == found.row) continue;
        const auto i = found.row;
        auto& lot = state_.lots[i];
        ask_again(lot);
        for (std::size_t j = 0; j < lot.exits.size(); ++j) {
            auto& x = lot.exits[j];
            if (!belongs(x)) continue;
            const bool collected = round && round->collected.count(x.number);
            if (affected && (!collected || withdraw(exit_side(lot)))) affected(x.terms.key, Group::Units);
            if (collected) act_on_turns(x.number);
            Ticket first = x.work.front().place;
            for (auto& work : x.work.edit()) {
                first = std::min(first, work.place);
                if (!work.steps) continue;
                lower(work.steps, exit_side(lot));
                round->reduced.insert({x.number, work.kind});
            }
            if (std::none_of(x.work.begin(), x.work.end(), working)) {
                x.team = 0;
                members_.erase(std::pair{team, x.number}); // the name is freed below, after all reductions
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
            auto& order = state_.orders[member.index];
            old = std::exchange(order.place, place);
            if (order.trailing()) trails_.move(old, place, member.index);
            round->moved(old, place);
        } else {
            auto& work = state_.lots[member.index].exits[member.exit].work;
            old = std::exchange(work.edit()[member.leg].place, place);
        }
        // A reduction changes the turn, not where the price was met.
        if (const auto met = round->met.find(old)) {
            round->met.erase(old);
            round->met.insert(place, *met);
        }
        requeued(old, place);
    }
    if (removed) erase_orders(0, [](const Order& order, std::size_t) { return !order.place; });
    if (!filled) lose_name(group);
    else if (!filled->rest) free_name(group, team); // an order that goes on is still a member
    return removed;
}

Outcomes Machine::cancel_selected(const storage::Index<>& tickets, const Targets* targets) {
    return remove_selected(tickets, targets, true);
}

Outcomes Machine::remove_selected(const storage::Index<>& tickets, const Targets* targets,
                                  bool ends_group) {
    Outcomes result(output_);
    // A call that finds nothing takes nothing out. Its look comes all the same.
    if (tickets.empty() && (!targets || targets->empty())) {
        look_at_lots();
        return result;
    }
    changed_queue();
    Withdrawals withdrawals{result, state_.here};
    struct Removal { Group::Kind kind; storage::SavedName name; Ticket team; };
    storage::Rows<Removal> groups(match_);
    const auto matches = [&](const auto& item, Ticket number, bool selected) {
        if (!selected) return false;
        if (item.team) {
            members_.erase(std::pair{item.team, number});
            groups.push_back({item.terms.group.kind, storage::SavedName::save(*match_, item.terms.group.name),
                              item.team});
        }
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
    const auto& at_market = state_.at_market;
    if (std::any_of(at_market.begin(), at_market.end(), [&](const auto& row) { return listed(row.place); }))
        write_out();
    bool removed = erase_orders(0, [&](const Order& o, std::size_t) {
        if (o.margin || !matches(o, o.joined, listed(o.place))) return false;
        withdrawals.order(o);
        removing(o);
        return true;
    });
    removed |= erase_calls([&](const Cover& c) {
        if (!listed(c.number) || queued(c)) return false;
        withdrawn(c, result);
        return true;
    });
    // A call can end while its orders on other lots keep working.
    // Withdrawing those alone does not undo earlier plays.
    // While no lot has an exit there is no lot to ask, now or below. Targets name the
    // exits themselves. Without one no exit goes.
    const auto asked = exits_ && !(targets && targets->empty()) ? state_.lots.size() : 0;
    count_work(&order_action::TradeWork::asked, asked);
    for (std::size_t i = 0; i < asked; ++i) {
        auto& lot = state_.lots[i];
        if (lot.exits.empty()) continue;
        const Ticket target = targets ? targets->find(lot.number).value_or(0) : 0;
        book_revision_ += erase_exits(lot, [&](const Exit& x) {
            const bool take = matches(x, x.number, targets ? target == x.number : listed(x.number));
            if (take) withdrawn(x, result);
            return take;
        });
    }
    for (const auto& [kind, name, team] : groups) {
        const Group group{kind, name.read(*match_)};
        if (ends_group && group.kind == Group::Cancel)
            removed |= act(group, team, nullptr, nullptr, &withdrawals);
        else free_name(group, team);
    }
    look_at_lots();
    if (removed) reset_book();
    return result;
}

void Machine::ask_again(Lot& lot) {
    // A lot that opens is asked once it has arrived.
    if (lot.due || !lot.arrival) return;
    if (due_looks_.size() >= 2 * lots().size() + 8) {
        due_looks_.clear();
        for (const auto& held : lots())
            if (held.due) due_looks_.push_back(held.arrival);
    }
    lot.due = true;
    // The list grows only when the book does. A lot in the place of one that has left asks for no memory.
    due_looks_.reserve(2 * state_.lots.capacity() + 8);
    due_looks_.push_back(lot.arrival);
}

// Gives every exit the units and the turn that are still to come to it.
void Machine::look_at_lots() {
    // While no lot has an exit there is no lot to ask.
    if (!exits_) {
        settled_ = book_revision_;
        return;
    }
    assert(std::all_of(lots().begin(), lots().end(), [](const Lot& lot) { return lot.due || stays(lot); }));
    const bool settled = settled_ == book_revision_;
#ifdef NDEBUG
    if (settled) return;
#endif
    const auto before = book_revision_;
    Round round{match_, mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    auto due = due_lots();
    for (std::size_t i = 0; i < due.size(); ++i) {
        const auto index = due[i].index;
        if (i && due[i - 1].index == index) continue;
        const auto known = due_looks_.size();
        review(state_.lots[index], round, round.price);
        // The units that an exit gets can be those of another lot, whose exits go to sleep.
        // Behind this lot it has its look now, ahead of it with the next one.
        bool more = false;
        for (auto j = known; j < due_looks_.size(); ++j) {
            const auto other = find_lot(due_looks_[j]).value();
            if (other == index) continue;
            const auto row = rank_of(other);
            if (!(rank_of(index) < row)) continue;
            due.push_back(row);
            more = true;
        }
        if (more) due.stable_sort(std::less<RankedLot>{});
    }
    assert(!settled || book_revision_ == before);
    // While a limit gives calls no order, a look can leave an exit to the first one behind the limit.
    const bool limited = limits_ && limits_->left_to_call(false) == 0;
    if (book_revision_ == before && !limited) settled_ = before;
}

Outcomes Machine::cancel_all(const Stays& stays) {
    Outcomes result(output_);
    Withdrawals withdrawals{result, state_.here};
    if (!state_.at_market.empty()) write_out();
    const auto goes = [&](const Order& order) { return !stays || !stays(order); };
    for (const auto& order : orders()) {
        if (!goes(order)) continue;
        if (!order.margin) withdrawals.order(order);
        else {
            // A call cancelled before issue still spends its number.
            state_.margin_calls += awaiting_number(order);
            end_cover(order.place);
        }
        if (!stays) continue;
        leave(order.terms.group, order.team, order.joined);
        if (order.trailing()) trails_.remove(order.place);
    }
    // One that waits for its batch has left the queue.
    for (auto* round = round_; round; round = round->outer) round->drop_calls();
    // Only the account's compulsory close has a scope in the margin slot.
    if (erase_orders(0, [&](const Order& o, std::size_t) { return goes(o) && (!o.margin || !o.close); }))
        changed_orders();
    closes_ = 0;
    if (!stays) trails_.clear();
    for (const auto& c : cover()) {
        withdrawn(c, result);
        ended(c);
    }
    state_.cover.clear();
    calls_by_name_.clear();
    if (stays) {
        // The groups of the orders that stay go on.
        for (const auto& order : orders()) closes_ += order.ends_with_lots();
        for (const auto& lot : lots())
            for (const auto& x : lot.exits) leave(x.terms.group, x.team, x.number);
    } else {
        state_.groups.clear();
        members_.clear();
    }
    for (auto& lot : state_.lots) {
        erase_exits(lot, [&](const Exit& x) { withdrawn(x, result); return true; });
        lot.spent = {};
    }
    reset_book();
    return result;
}

void Machine::each_collected(const detail::Borrowed<void(const Order&)>& visit) const {
    if (!round_) return;
    for (const auto* list : {&round_->turn, &round_->later})
        for (const auto& due : *list)
            if (due.waits() && !due.exit && !due.order.margin) visit(due.order);
}

void Machine::end_collected(const detail::Borrowed<bool(const Order&, Ticket)>& goes, Outcomes& result) {
    if (!round_) return;
    Withdrawals withdrawals{result, state_.here};
    for (auto* list : {&round_->turn, &round_->later}) {
        for (auto& due : *list) {
            auto& order = due.order;
            if (order.margin || !due.waits() || !goes(order, due.exit)) continue;
            if (list == &round_->turn) --round_->pending;
            if (due.exit) {
                round_->collected.erase(due.exit);
            } else {
                withdrawals.order(order);
                leave(order.terms.group, order.team, order.joined);
            }
            order.place = 0;
        }
    }
}

storage::Rows<Machine::RankedLot> Machine::ranked(const Scope& scope) {
    storage::Rows<RankedLot> selected(call_pool()); // the first list of an exit call
    each_named(scope.id, [&](std::size_t place, const Lot&) { selected.push_back({place}); });
    if (scope.id.empty()) put_in_order(selected);
    return selected;
}

storage::Rows<Machine::RankedLot> Machine::due_lots() {
    storage::Rows<RankedLot> due(match_);
    const bool changed = settled_ != book_revision_; // else only an assertion asks again
    std::sort(due_looks_.begin(), due_looks_.end());
    for (const auto arrival : due_looks_) {
        const auto index = find_lot(arrival);
        if (!index) continue;
        auto& lot = state_.lots[*index];
        lot.due = false;
        rows_touched_ += changed;
        count_work(&order_action::TradeWork::asked);
        // Where every exit stays as it is, the lot needs neither the look nor its place in the order.
        if (!stays(lot)) due.push_back({*index});
    }
    due_looks_.clear();
    put_in_order(due);
    return due;
}

Machine::RankedLot Machine::rank_of(std::size_t index) {
    const auto& id = lots()[index].id;
    if (id.number()) return {index}; // in the order of the book, before the names
    auto& names = state_.seen_at;
    const auto at = names.at({0, id.letters()});
    auto node = names.nodes[at];
    if (node.visit != State::Names::none) {
        names.slot(node.hash, state_);
        node = names.nodes[at];
    }
    const auto before = node.visit != State::Names::none
        ? names.position(node.visit) : names.size() - 1 - node.order;
    return {index, node.hash & (state_.name_places - 1), before};
}

void Machine::put_in_order(storage::Rows<RankedLot>& rows) {
    // Where no id is a name, the lots stand in their order already.
    if (rows.size() < 2 || !state_.seen.size()) return;
    count_work(&order_action::TradeWork::ranked, rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) rows.set(i, rank_of(rows[i].index));
    rows.stable_sort(std::less<RankedLot>{});
}

// A start has one halt per place in its call. On removal the younger
// trails take the marks of their predecessors, in trail order.
void Machine::release_start(Ticket cover, const TrailState& old, Ticket kept) {
    if (!old.place || old.place == kept) return;
    auto mark = old.halt;
    for (auto place = old.place; place;) { // A round would keep a list of them for each of its fills.
        Exit* next = nullptr; // the next trail with another mark
        for (auto& lot : state_.lots)
            for (auto& x : lot.exits)
                if (x.cover == cover && x.trail.start == old.start && x.trail.halt != mark
                    && x.trail.place > place && (!next || x.trail.place < next->trail.place)) next = &x;
        if (next) std::swap(next->trail.halt, mark);
        place = next ? next->trail.place : 0;
    }
}

What Machine::make(Lot& lot, Exit& x, Round& round, double at, Steps wanted, Steps units,
                   Ticket target, const Cover* terms) {
    count_work(&order_action::TradeWork::exits_made);
    const auto& instruction = terms ? terms->terms : x.terms;
    const auto& legs = terms ? terms->legs : x.legs;
    const auto old = x.trail;
    // A new claim sees the price that gave it units, unless nobody
    // traded there. An existing claim made anew between looks waits
    // for the next one. Whether a call sees its price, the run says.
    const bool sees = round.visit == Visit::Calculation ? market_.trail_counts_call
                                                        : !old.place && round.visit != Visit::Carried;
    const auto now = sees ? std::optional{at} : std::nullopt;
    auto next = old;
    double reached = at;
    std::array<Working, 2> work{};
    auto count = resolve(lot, legs, market_, round.chart, grid_, next, reached, wanted, state_.tail, now, work);
    if (refuses(instruction)) count = 0; // the trail goes on, but there is no order
    release_start(x.cover, old, next.place);
    x.trail = next;
    if (money_ && next.best && (!old.best || old.place != next.place))
        money_->activated(instruction, next.place, next.trigger(), reached, exit_side(lot), units, lot.number);
    // An activation callback could have read the previous grant.
    ++book_revision_;
    if (terms) attached(x.number, terms->number);
    bool kept = count == x.work.size();
    const bool continuing = !x.asleep && x.terms.group == instruction.group
        && x.terms.call == instruction.call;
    // A better price of its trail works like the exit called again.
    const bool called = target == x.number;
    // A trail that waits for its start has no order, whatever units it will get.
    const bool empty = std::none_of(x.work.begin(), x.work.end(), working);
    const bool trailing = old.place && old.place == next.place && old.offset == next.offset;
    for (std::size_t i = 0; i < count; ++i) {
        auto& p = work[i];
        p.client_terms = legs[p.leg].client_terms;
        p.steps = units;
        if (units && p.level) p.reservation = Grant{p.level, units, p.client_terms};
        // Only an awake exit can reuse a priced leg of the same kind and group.
        const auto found = std::find_if(x.work.begin(), x.work.end(),
            [&](const Working& w) { return w.kind == p.kind; });
        // The exit keeps its rows until all the new ones are made.
        const Working* const prev = found == x.work.end() ? nullptr : found;
        const bool same = continuing && prev;
        // A group may have cut the price to zero without ending its
        // reservation. A fresh grant after sleep or absence starts anew.
        if (p.reservation) {
            const auto& scope = terms ? terms->scope : x.scope;
            if (same && prev->reservation) p.entry = prev->entry;
            else if (const auto number = scope.id.number()) p.entry = number;
            else if (!scope.id.empty()) p.entry = state_.seen_at.at({0, scope.id.letters()});
        }
        if (called) p.last_call = p.reservation;
        else if (same && !(prev->last_call == came_back)) p.last_call = prev->last_call;
        // Each price is compared for itself. A call leaves the order as its group left it if these
        // terms are on record or, while the exit has units, were those of the last call. A look
        // does so if the exit claims and gets just what is on record.
        if (same && p.reservation && (prev->reservation == p.reservation
                ? called || units == wanted
                : called && !empty && prev->last_call == p.reservation)) {
            p.place = prev->place;
            p.first_leg = prev->first_leg;
            p.steps = prev->steps;
            if (Grant{prev->level, prev->steps, prev->client_terms} == *p.reservation) {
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
        if (!called && !x.asleep && prev
            && round.reduced.count({x.number, p.kind})
            && !prev->steps) {
            p.place = prev->place;
            p.first_leg = prev->first_leg;
            p.steps = prev->steps;
        } else {
            const bool retain = same && Grant{prev->level, prev->steps} == Grant{p.level, units};
            p.place = retain ? prev->place : ++state_.tail;
            if (p.kind == Price::Limit) p.first_leg = retain ? prev->first_leg : round.passage();
            // An emptied exit that has units again stands beside its old record. A stop that
            // its trail has moved is on record where it stands now.
            if (same && empty && prev->reservation && p.reservation
                && !(trailing && p.kind == Price::Stop && prev->reservation->level != p.level))
                p.reservation = prev->reservation;
            kept &= retain;
        }
        priced(x.number, p);
    }
    // A look that has made one of its orders anew ends the memory of the last call.
    if (!called && !kept)
        for (auto& p : work) p.last_call.reset();
    // An exit that its group had emptied and that has units again is asked by the next look, also
    // where its order is on record.
    if (continuing && empty && std::any_of(x.work.begin(), x.work.end(),
            [](const Working& w) { return w.reservation.has_value(); }))
        for (auto& p : work)
            if (p.steps && p.reservation && (!p.last_call || p.last_call == p.reservation))
                p.last_call = came_back;
    // A claim can outlive every order in the group.
    const auto end = work.begin() + count;
    const auto member = std::find_if(work.begin(), end, working);
    if (x.team && (member == end || !(x.terms.group == instruction.group)))
        leave(x.terms.group, std::exchange(x.team, 0), x.number);
    if (member != end && !x.team) {
        x.team = join(instruction.group, member->place);
        enter(lot, x);
    }
    if (terms) {
        x.terms = instruction;
        x.legs = legs;
        x.cover = terms->number;
        x.scope = terms->scope;
        x.wish = terms->wish;
    }
    legs_left_ += std::any_of(x.work.begin(), x.work.end(), [&](const Working& was) {
        return std::none_of(work.begin(), end, [&](const Working& p) { return p.place == was.place; });
    });
    x.work.assign(work.data(), work.data() + count);
    x.made = units;
    x.asleep = false;
    if (round.visit == Visit::OnTheWay) round.made.insert(x.number);
    return kept ? What::Kept : What::Replaced;
}

What Machine::review(Lot& lot, Round& round, double at, Ticket target, const Cover* terms, bool birth,
                     const Order* ahead) {
    // An own fill can leave a second reservation standing until this
    // look. Release it before any plan takes a share of the remainder.
    if (!lot.spent.empty()) {
        const auto spent = [&](const Exit& x) { return lot.spent_exit(x.number); };
        for (auto& x : lot.exits) {
            if (!spent(x)) continue;
            release_start(x.cover, x.trail);
            leave(x.terms.group, std::exchange(x.team, 0), x.number);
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
        const Steps wanted = claims.take((next ? next->terms : x.terms).call, x.plan, &x);
        if (!selected && (birth || stays(x, wanted))) continue;
        ask_again(lot); // until a look leaves all of them as they are
        const bool market = at_market(next ? next->legs : x.legs);
        const Steps old = x.work.empty() ? 0 : x.work.front().steps;
        const bool fresh = x.asleep || (market && (selected || !old));
        // While a risk limit gives calls no order, one that stands stays as it was
        // made, also when its lot is cut. A round that has taken it trades it whole.
        if (!fresh && !selected && x.made && refuses(x.terms)) continue;
        if (fresh && round.collected.count(x.number)) round.collected.set(x.number, false);
        // The position on the lot's side cuts the claim. Without one there is no grant. For a
        // market exit that is played already and still has its turn, that is what is held. Only
        // an order of another batch leaves it its turn: with no batches this never asks.
        const bool played = market && !fresh && ahead && x.terms.batch != ahead->terms.batch;
        const Steps on_side = -sign(side) * reducible(next ? next->terms : x.terms, played ? held() : projected());
        const Steps units = on_side > 0 ? std::min(wanted, on_side) : 0;
        const auto made = make(lot, x, round, at, wanted, units, target, next);
        if (selected) result = made;
        if (market && units) {
            const auto [way, more] = fresh ? std::pair(side, units) : as_trade(units - old);
            play({x.terms, side, units, {}, {}, x.work.front().place, false}, way, more, lot.number);
            x.asleep = false;
        }
    }
    return result;
}

What Machine::attach(Lot& lot, const Cover& cover, Round& round, bool birth, Ticket replace,
                     std::optional<Steps> plan) {
    // A waiting share first has a basis when its lot opens.
    if (!plan) plan = amount(cover.wish, lot.size);
    auto& exits = lot.exits;
    if (!exits.capacity() && !exit_storage_.empty()) {
        exits.swap(exit_storage_.back());
        exit_storage_.pop_back();
    }
    auto it = std::find_if(exits.begin(), exits.end(),
        [replace](const Exit& x) { return x.number == replace; });
    const bool found = it != exits.end();
    if (!found) {
        ++book_revision_;
        if (!birth && is_close(cover.legs))
            it = std::find_if(exits.begin(), exits.end(), [](const Exit& x) { return !is_close(x.legs); });
        it = exits.emplace(it);
        ++exits_;
        it->number = ++state_.tail;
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
    assert(state_.at_market.empty()); // an order in a short row can carry the exit, too
    // With no lot in scope, only a working opening can carry the exit, or a
    // close at a price that waits for the same opening.
    if (has_named(scope.id)) return true;
    const auto carries = [](const Order& order) {
        return !order.margin && (!order.close || order.closes_at_price());
    };
    // Most scripts send an exit right behind its entry.
    if (!orders().empty() && carries(orders().back()) && scope.includes(orders().back().terms.lot_id)) return true;
    bool found = false;
    each_order(scope.id, [&](std::size_t, const Order& order) { return !(found = carries(order)); });
    return found;
}

void State::spend(Lot& lot, const Instruction& terms) {
    terms.key.spell([&](std::string_view text) {
        takers.set({lot.number, lot.takers++}, takers.pool()->save(text));
        spent_keys.insert({lot.number, text});
    });
}

void State::forget(const Lot& lot) {
    for (std::size_t i = 0; i < lot.takers; ++i) {
        spent_keys.erase({lot.number, takers.pool()->load(takers.at({lot.number, i}))});
        takers.erase({lot.number, i});
    }
}

// The exit of this lot that a call changes, 0 for a new one. Without an answer the call has no
// claim on the lot: its key is spent there, or the exit of the call it replaces has gone.
std::optional<Ticket> Machine::own_exit(const Cover& call, const Lot& lot, Ticket replaced) const {
    const auto first = [&](auto own) -> Ticket {
        const auto exit = std::find_if(lot.exits.begin(), lot.exits.end(), own);
        return exit == lot.exits.end() ? 0 : exit->number;
    };
    if (call.terms.takes_once()) {
        const auto spent = [&](std::string_view key) { return state_.spent_keys.count({lot.number, key}); };
        // A lot from which nothing was taken has no spent key.
        assert(lot.takers || !call.terms.key.spell(spent));
        if (lot.takers && call.terms.key.spell(spent)) return {};
        // Two scopes can have made exits of one key when the lot opened. A call changes the first.
        return first([&](const Exit& x) { return x.terms.counts_as_one_with(call.terms); });
    }
    if (!replaced) return 0;
    const auto own = first([&](const Exit& x) { return x.cover == replaced; });
    return own ? std::optional{own} : std::nullopt;
}

Outcome Machine::protect(Cover next) { return reserve_cover(std::move(next), 0); }

Outcome Machine::amend(Ticket ticket, Cover next) { return reserve_cover(std::move(next), ticket); }

Outcome Machine::close_lots(Ticket ticket, Cover next) {
    if (!has_named(next.scope.id)) {
        check_reduction(next.terms, next.wish);
        return {What::Nothing, next.terms.key, 0, 0, Why::None, state_.here};
    }
    return reserve_cover(std::move(next), ticket);
}

Outcome Machine::reserve_cover(Cover&& next, Ticket replace) {
    const auto kind = next.terms.group.kind;
    check(kind == Group::None || kind == Group::Reduce, "Group::kind of an exit",
          "None or Reduce (a close in a group of another kind is sent as an order, with Order::close)", kind);
    Outcome result{What::Nothing, next.terms.key, 0, 0, Why::None, state_.here};
    if (!state_.at_market.empty()) write_out();
    if (!has_exit_target(next.scope)) return result;
    check_reduction(next.terms, next.wish);
    std::optional<Steps> fixed;
    if (next.wish.kind() == QuantityIntent::Kind::Units) fixed = amount(next.wish, 0);
    for (auto& leg : next.legs.edit()) {
        check(leg.kind != Price::StopLimit, "Leg::kind", "Market, Limit, Stop or Trail", leg.kind);
        leg.level = leg_level(leg);
        if (!leg.from_opening && leg.kind != Price::Market)
            check(!std::isnan(leg.level), "Leg::level", "a number other than NaN", leg.level);
        if (leg.kind == Price::Trail && !std::isnan(leg.offset)) check_amount("Leg::offset", leg.offset);
    }
    const auto mine = ranked(next.scope);
    auto old = state_.cover.end();
    if (replace) {
        const auto wanted = [replace](const Cover& c) { return c.number == replace; };
        old = state_.cover.begin() + static_cast<std::ptrdiff_t>(find_call(next.scope, wanted));
        // It can have been a call for other lots.
        if (old == state_.cover.end()) old = std::find_if(state_.cover.begin(), state_.cover.end(), wanted);
    }
    if (old == state_.cover.end()) admit_working_order(true);
    const bool at_once = at_market(next.legs);
    if (at_once) {
        next.terms.group = {};
        for (auto row : mine) sleep_exits(state_.lots[row.index]);
    }
    // An accepted exit that names an id puts it in the table at the call. The id of the
    // call it replaces is there already. The table can still grow at every call.
    const auto& id = next.scope.id;
    if (old == state_.cover.end() || old->scope.id != id) {
        if (!id.empty()) remember(id);
    } else if (!id.letters().empty()) {
        assert(state_.seen_at.count({0, id.letters()}));
        state_.seen_at.lookup(state_);
    }
    next.waiting = mine.empty();
    next.number = ++state_.tail;
    if (!at_once) join_round(next.terms.from, next.number);
    reserved(replace, next.number);
    Round round{match_, mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    auto& what = result.what;
    for (auto row : mine) {
        auto& lot = state_.lots[row.index];
        // A spent key no longer covers this lot, so its call brings no look.
        if (const auto own = own_exit(next, lot, replace)) what = attach(lot, next, round, false, *own, fixed);
    }
    keep_cover(std::move(next), old);
    return result;
}

// Whether the exit stands as its cover's call made it: awake, with the units
// its plan claims now, each price with the level, the units and the turn it
// got there. No other exit of the lot waits for a look.
bool Machine::as_called(const Lot& lot, const Exit& called, const Cover& cover, Steps room) const {
    // A cut of the request changes the wish of the cover alone. In another unit of the book the
    // same wish can come to other units.
    if (called.asleep || called.work.empty() || !lot.spent.empty()
        || !same_wish(called.wish, cover.wish) || called.plan != amount(cover.wish, lot.size)) return false;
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
    if (units ? cover.terms.group.kind != Group::None && !called.team : called.team != 0) return false;
    for (const auto& price : called.work) {
        std::optional<Grant> grant;
        if (units) grant = Grant{price.level, units, price.client_terms};
        if (price.steps != units || !(price.reservation == grant) || !(price.last_call == grant)) return false;
    }
#ifndef NDEBUG
    // Making the exit anew has to end at the very same prices.
    auto trail = called.trail;
    auto reached = state_.here;
    auto tail = state_.tail;
    std::array<Working, 2> made{};
    const auto count = resolve(lot, cover.legs, market_, state_.here, grid_, trail, reached, wanted, tail,
                               mark(state_.here), made);
    assert(count == called.work.size() && !trail.place && tail == state_.tail);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& price = called.work[i];
        assert(made[i].kind == price.kind && made[i].level == price.level && made[i].leg == price.leg
               && cover.legs[price.leg].client_terms == price.client_terms);
    }
#endif
    return true;
}

// The same for every lot that the call means. Without one, it still waits.
bool Machine::as_called(const Cover& cover, Steps room) const {
    bool waiting = true, same = true;
    each_named(cover.scope.id, [&](std::size_t, const Lot& lot) {
        waiting = false;
        // A call reaches the first exit of its key on each lot.
        const auto x = std::find_if(lot.exits.begin(), lot.exits.end(), [&](const Exit& exit) {
            return exit.cover == cover.number || exit.terms.key == cover.terms.key;
        });
        const bool own = x != lot.exits.end() && x->cover == cover.number;
        same = own ? as_called(lot, *x, cover, room) : !own_exit(cover, lot, cover.number);
        assert(!same || !own || own_exit(cover, lot, cover.number) == std::optional{x->number});
        return same;
    });
    return same && waiting == cover.waiting && (!waiting || has_exit_target(cover.scope));
}

std::optional<Outcome> Machine::repeated(Ticket ticket, const Cover& next) {
    const auto standing = find_call(next.scope, [ticket](const Cover& c) { return c.number == ticket; });
    if (standing == state_.cover.size()) return {};
    auto* const cover = &state_.cover[standing];
    // A trail follows the price of the call, not its words alone.
    const auto same_leg = [](const Leg& leg, const Leg& old) {
        return leg.kind != Price::Trail && leg.kind == old.kind && leg.from_opening == old.from_opening
            && same_number(leg_level(leg), old.level) && same_number(leg.offset, old.offset)
            && leg.client_terms == old.client_terms;
    };
    // Most calls that say something else have another price, so the prices come before the words.
    if (is_account_call(next.terms)
        || !std::equal(next.legs.begin(), next.legs.end(), cover->legs.begin(), cover->legs.end(), same_leg)
        || !same_words(*cover, next)) return {};
    // A set of openings can change under its call. A refused call makes no order.
    if (next.waiting || next.scope.set || cover->scope.set || refuses(cover->terms)) return {};
    if (at_market(cover->legs)) return {};
    const Steps room = reducible(cover->terms);
    if (known_.revision != book_revision_ || known_.room != room) known_ = {book_revision_, room, state_.tail};
    const bool known = ticket > known_.last;
    assert(!known || as_called(*cover, room));
    if (!known) {
        count_work(&order_action::TradeWork::rechecked);
        if (!as_called(*cover, room)) return {};
    }
    // The table of names has this one since the call was first taken. The
    // question whether the table grows comes with every call.
    if (!cover->scope.id.letters().empty()) state_.seen_at.lookup(state_);
    cover->number = ++state_.tail;
    bool covers = false;
    each_named(cover->scope.id, [&](std::size_t place, const Lot&) {
        for (auto& x : state_.lots[place].exits) {
            if (x.cover != ticket) continue;
            x.cover = cover->number;
            covers = true;
        }
    });
    reserved(ticket, cover->number);
    return Outcome{covers ? What::Kept : What::Nothing, cover->terms.key, 0, 0, Why::None, state_.here};
}

void Machine::keep_cover(Cover&& next, Covers::iterator old) {
    ++book_revision_;
    if (old == state_.cover.end() || old->terms.key != next.terms.key) new_exit_key();
    if (old == state_.cover.end()) {
        state_.cover.push_back(std::move(next));
    } else {
        if (old->scope.id != next.scope.id) calls_by_name_.clear();
        *old = std::move(next);
    }
}

// A cover with an order's ticket waits for that order's turn. From then
// on it covers the position like any other.
bool Machine::queued(Ticket cover) const {
    return std::any_of(first_possible_call(), orders().end(),
                       [&](const Order& order) { return order.place == cover; });
}

// A waiting call that is replaced or withdrawn takes its exits along.
void Machine::end_cover(Ticket place) {
    erase_calls([place](const Cover& c) { return c.number == place; });
    for (auto& lot : state_.lots)
        book_revision_ += erase_exits(lot, [place](const Exit& x) { return x.cover == place; });
}

// An opening cuts no lot.
static const Cuts no_cuts{};

// A new lot is looked at by the account first, then its exits are made. If that
// look finds that a limit is reached, they get no order.
Due Machine::open(const Order& order, const Deal& deal, Round& round) {
    const Steps steps = sign(order.side) * deal.opened;
    const bool below = deal.opened < 0;
    remember(order.terms.lot_id);
    // The answer is written once, where the caller has it.
    Due due = money_ ? money_->booked({order.place, steps, deal.price, true, order.place, order.steps,
                                       no_cuts, 0, below}, waiting())
                     : Due{};
    // The lot is made where it stays. It arrives when its exits are made.
    auto& lot = state_.lots.emplace_back();
    lot.number = order.place;
    lot.id = order.terms.lot_id;
    lot.steps = steps;
    lot.size = deal.opened;
    lot.opened_at = deal.price;
    lot.below = below;
    holdings_.add(steps, below);
    reset_book();
    // From here on only the new lot gets exits.
    const auto gained = gains();
    const Name everything;
    for (bool general : {false, true}) {
        if (state_.cover.empty()) break;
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
    ++book_revision_;
    losses_ += gains() - gained;
    lot.arrival = ++arrivals_;
    if (!lot.exits.empty()) ask_again(lot);
    return due;
}

void Machine::as_placed(const Order& order, double, double price,
                        const Preferred& first, const Take& take, std::size_t) {
    if (order.steps) take(order.steps, price, first, order.terms.highest, {});
}

// An order with a highest price has its answer already.
bool Machine::funded(const Order& order, double price) const {
    const auto* account = payer();
    const auto& terms = order.terms;
    if (!account || terms.highest || terms.funding.at == Funding::At::Call) return true;
    const auto [side, units] = as_trade(order.change());
    // A close opens nothing. Where nothing is held on its side any more, it trades nothing.
    if (!order.close && account->shut(side, price, units)) return false;
    return account->affords(side, price, units)
        || (terms.funding.size == Funding::Size::Money && account->buys(side, price, units));
}

Deal::Refusal Machine::in_the_way(const Order& order, double price) const {
    if (limits_ && !limits_->open())
        if (const auto limit = limits_->refuses(*this, order.change())) return limit;
    return funded(order, price) ? Deal::None : Deal::Money;
}

// A limit reached inside the bar does not test its price again.
bool Machine::too_high(const Order& order, double price, bool at_print) const {
    const bool tested = at_print || order.working_price().kind != Price::Limit;
    return tested && order.terms.exceeds_limit(price);
}

// An order that lifts the position past the count is refused. Then comes its price: it
// counts whether the order would open on this book. The limits and the money come
// behind that. Asking changes nothing.
Deal::Refusal Machine::refusal(const Order& order, double price, bool at_print) const {
    if (!holdings_.counts(order.change())) return Deal::Count;
    if (!order.margin) {
        const bool opens = order.steps > std::max<Steps>(0, along(other_side(order.side), held()));
        if (!order.terms.funding.takes(price, opens)) return Deal::NoPrice;
        // A close of units that are all held meets no limit and needs no money.
        if (opens || order.steps <= 0 || !order.close)
            if (const auto found = in_the_way(order, price)) return found;
    }
    return too_high(order, price, at_print) ? Deal::TooHigh : Deal::None;
}

Order Machine::leave_for_turn(std::size_t slot) {
    auto& order = state_.orders[slot];
    removing(order);
    Order due = std::move(order);
    erase_row(slot);
    if (due.team) members_.erase(std::pair{due.team, due.joined});
    return due;
}

Fills Machine::trade_at_once(Order order, double price, const AtTurn& receive) {
    Round round{match_, price, price, From::ThisPoint, Visit::AfterClose};
    Fills fills;
    Turn due{std::move(order), 0, 0};
    offer(due, round, fills, receive, 0);
    reset_book();
    return fills;
}

// The turn while its receiver has it.
struct Machine::Take::Offer {
    Machine& machine;
    Turn& due;
    Round& round;
    Fills& fills;
    double raw;
    bool roster; // a close whose roster can still gain lots
    bool held; // it takes at most what is held of its lots
    bool asked = false, traded = false;

    void size(Amount amount, const std::optional<double>& highest) {
        asked = true;
        if (!due.order.place) { // it has never stood in the queue
            due.order.place = ++machine.state_.tail;
            due.order.team = machine.join(due.order.terms.group, due.order.place);
        }
        due.order.steps = held ? std::min(amount.steps, machine.held_by(due.order)) : amount.steps;
        due.rest = roster ? difference(amount.rest, due.order.steps - amount.steps) : amount.rest;
        due.beside = amount.beside;
        // Word by word: a copy of the whole would wait for the word just written.
        auto& limit = due.order.terms.highest;
        if (highest) limit = *highest;
        else limit.reset();
    }
};

Fill Machine::Take::operator()(Amount amount, double price, const Preferred& first,
                               const std::optional<double>& highest, const Affected& affected) const {
    offer_->size(amount, highest);
    auto settled = offer_->machine.fill(offer_->due, offer_->round, offer_->raw, price, first, affected);
    offer_->machine.publish(offer_->fills, settled);
    offer_->traded = !settled.refused;
    return settled;
}

void Machine::Take::book(Deal& deal, Amount amount, double price, const Preferred& first,
                         const std::optional<double>& highest, const Affected& affected,
                         const Scope* scope) const {
    offer_->size(amount, highest);
    offer_->machine.trade_turn(deal, offer_->due, offer_->round, offer_->raw, price, first, affected, scope);
    offer_->traded = !deal.refused;
}

bool Machine::Take::too_high(double price) const {
    return offer_->machine.too_high(offer_->due.order, price, offer_->round.at_print());
}

bool Machine::Take::run_past() const {
    return offer_->round.met.find(offer_->due.order.place).value_or(false);
}

void Machine::publish(Fills& fills, const Fill& fill) {
    // Retain both pools on the first published row, even for a refusal.
    if (!fills.output_) fills = Fills(output_, match_);
    fills.append(fill, storage::SavedTerms::save(*match_, fill.terms));
}

void Machine::offer(Turn& due, Round& round, Fills& fills, const AtTurn& receive,
                    std::size_t pending) {
    auto& order = due.order;
    const bool resting = !due.exit && order.closes_at_price();
    // Its roster can still gain lots. The units that it does not hold now wait for them.
    const bool roster = order.close && order.close->waits_on(false);
    // At market a close goes by its lots if it is on a roster, has no units of its own or
    // belongs only to the lots it finds here.
    const bool market = order.close && !due.exit && !resting
        && (roster || !order.steps || order.close->complete);
    if (resting || market) {
        // What have the turns before this one left of its lots?
        const Steps held = resting ? held_by(order) : 0;
        const auto side = market ? side_against(*order.close) : std::nullopt;
        const bool found = held > 0 || side;
        if (!found && roster) {
            // It stands for other lots, in the place it has.
            if (resting) unbind(order);
            queue_again(std::move(order));
            return;
        }
        if (!found) {
            // Any other close ends here, without a trade.
            if (money_) money_->closed_nothing(order.terms, order.place, round.chart, true);
            free_name(order.terms.group, order.team);
            return;
        }
        // What earlier turns have left gives a scoped market its side
        // before slippage, even if the position turned at this print.
        if (market) order.side = *side;
        // At a price it takes what is held of its lots, at most its own units.
        else if (!order.steps) order.steps = held;
        else if (!roster) order.steps = std::min(order.steps, held);
    }
    const auto working = order.working_price();
    const bool limit = working.kind == Price::Limit;
    const double raw = round.booking(*this, order, trigger(working, order.side, order.terms));
    // On no tick, the slippage is a plain sum.
    const double price = order.terms.as_sent && !limit
        ? raw + sign(order.side) * market_.slippage
        : market_.fill_price(raw, order.side, limit, working.level);
    const auto first = [&](const Lot& lot) {
        if (due.owner) return lot.number == due.owner;
        return !order.close || order.close->takes(lot);
    };
    // The receiver finishes this turn before the offer leaves scope.
    Take::Offer turn{*this, due, round, fills, raw, roster, resting || roster};
    receive(order, raw, price, std::cref(first), Take(turn), pending);
    // An order that nobody has taken is gone all the same, and its group has one member less. A
    // refusal takes the rest of its order along. An exit still stands on its lot.
    if (!turn.asked || (due.rest && !turn.traded)) free_name(order.terms.group, order.team);
}

Fill Machine::fill(const Turn& due, Round& round, double raw, double price, const Preferred& first,
                   const Affected& affected) {
    const auto& order = due.order;
    Fill result{order.terms, order.side, 0, price, storage::Slice<Taken>(match_), 0, 0, due.owner, due.leg,
                order.margin, Deal::None, order.place, 0, order.working_price(), 0, order.team};
    result.trigger = due.trigger;
    result.arms = storage::Slice<Fill::Arm, Fill::ArmCodec>(match_);
    result.raw_price = raw;
    Deal deal;
    trade_turn(deal, due, round, raw, price, first, affected, nullptr, &result);
    result.steps = deal.steps;
    result.refused = deal.refused;
    result.left = deal.left;
    for (const auto& cut : deal.taken) result.taken.push_back(cut);
    result.opened = deal.opened;
    if (deal.opened) result.lot = order.place;
    executed(result);
    return result;
}

// An exit leaves its lot for its turn. Did it stand there, awake and collected?
bool Machine::leave_lot(const Turn& due, Round& round, Fill* told) {
    bool stands = false;
    lose();
    for (auto& lot : state_.lots) {
        if (lot.number != due.owner) continue;
        erase_exits(lot, [&](const Exit& x) {
            if (x.number != due.exit) return false;
            // Taking the final lot can end the cover before delivery.
            // The reservation names its cover even when two scopes share a key.
            if (told) for (const auto& cover : state_.cover) {
                if (cover.number != x.cover) continue;
                if (cover.scope.id.empty()) told->general_cover = cover.number;
                break;
            }
            stands = round.collected.at(x.number) && !x.asleep && x.made;
            release_start(x.cover, x.trail);
            members_.erase(std::pair{x.team, x.number});
            return true;
        });
        break;
    }
    // Only taking the turn spends the reservation. An offered exit
    // that still stands has already had its turn at this point.
    round.collected.erase(due.exit);
    return stands;
}

// A refusal leaves the order's play in the book and spends nothing, even when part of the
// order could have closed a lot.
void Machine::refuse_turn(Deal& deal, const Turn& due, Round& round, const Affected& affected) {
    const auto& order = due.order;
    deal.left = difference(deal.left, -order.steps);
    deal.steps = 0;
    // Too high a price cancels peers but trades no units to reduce.
    if (order.terms.group.kind == Group::Cancel && deal.refused == Deal::TooHigh)
        act(order.terms.group, order.team, &due, &round, nullptr, affected);
    else free_name(order.terms.group, order.team);
}

// A trade has taken all of this lot, so its exits leave and the calls for it alone end.
void Machine::end_exits(Lot& lot) {
    for (auto& x : lot.exits) {
        release_start(x.cover, x.trail);
        leave(x.terms.group, std::exchange(x.team, 0), x.number);
        exit_gone(x);
    }
    exits_ -= lot.exits.size();
    lot.exits.clear();
    // Reuse the empty allocations without retaining those of an oversized book.
    if (lot.exits.capacity() && (exit_storage_.size() + 1) * lot.exits.capacity()
            <= CacheDefaults::default_order_bytes / sizeof(Exit))
        exit_storage_.push_back(std::move(lot.exits));
    if (!lot.id.empty()) erase_calls(lot.id, [](const Cover&) { return true; });
}

// It has taken a part. The exits that count as one with its order leave at the lot's next look.
void Machine::cut_exits(Lot& lot, const Instruction& terms) {
    ask_again(lot);
    for (const auto& x : lot.exits)
        if (x.terms.counts_as_one_with(terms)) lot.spent.push_back(x.number);
}

// When an exit sent for one entry's lots has traded and none of them is open, the call for all lots
// ends as well, whichever order closed the last.
void Machine::end_general_call(const Order& order) {
    if (!order.close || order.close->id.empty() || has_named(order.close->id)) return;
    erase_calls({}, [&](const Cover& c) { return c.terms.counts_as_one_with(order.terms); });
}

// The levels at which the exits of the lot that has just opened wait.
void Machine::tell_arms(Fill& told) const {
    for (const auto& exit : lots().back().exits) {
        for (const auto& work : exit.work) {
            if (!work.steps || work.kind == Price::Market) continue;
            const auto& leg = exit.legs.at(work.leg);
            const auto level = leg.kind == Price::Trail ? exit.trail.start : work.level;
            if (level && std::isfinite(*level))
                told.arms.push_back({exit.cover, work.leg, leg, *level, exit.terms.key, work.place});
        }
    }
}

// What only an exit, a refusal, a call for lots or a receiver of whole fills needs stands in the
// functions above, out of the way of every other turn.
void Machine::trade_turn(Deal& deal, const Turn& due, Round& round, double raw, double price,
                         const Preferred& first, const Affected& affected, const Scope* scope, Fill* told) {
    assert(!scope || std::all_of(lots().begin(), lots().end(),
                                 [&](const Lot& lot) { return first(lot) == scope->takes(lot); }));
    const auto& order = due.order;
    deal.side = order.side;
    deal.price = price;
    deal.raw_price = raw;
    deal.price_order = order.working_price();
    deal.place = order.place;
    // Each turn takes the whole working order, even when it spends several lots.
    deal.steps = order.steps;
    deal.opened = 0;
    deal.left = due.rest;
    deal.taken.clear();
    const bool stands = due.exit && leave_lot(due, round, told);
    // The order is gone, also one that is refused.
    deal.refused = refusal(order, price, round.at_print());
    if (deal.refused) return refuse_turn(deal, due, round, affected);
    if (order.team) act(order.terms.group, order.team, &due, &round, nullptr, affected);
    // It waits again before the fill is told: whoever listens can move or cancel it.
    if (due.rest) leave_rest(due);
    std::uint64_t partial = 0; // Only the last cut can leave a lot to review. This is its arrival.
    std::size_t emptied = 0, front = lots().size(), back = 0; // lots, and the places of the first and the last of them
    lose();
    const auto [rest, clean] = spend(state_.lots, holdings_, order.side, order.steps, std::cref(first),
                                    [&](const auto& use) { return named_lots(scope, use); },
                                    [&](Lot& lot, Steps steps, std::size_t i, Steps left) {
        common_.part(i - common_.lot);
        holdings_.remove(lot.steps, lot.below);
        lot.below = lies_below(lot.side(), left);
        holdings_.add(left, lot.below);
        lot.steps = left;
        deal.taken.emplace_back(match_, lot.number, steps, i, left, lot.opened_at, lot.id.number());
        if (!lot.steps) {
            ++emptied;
            front = std::min(front, i);
            back = std::max(back, i);
            remember(lot.id);
            if (lot.exits.capacity() || !state_.cover.empty()) end_exits(lot);
            return;
        }
        if (order.terms.takes_once()) state_.spend(lot, order.terms);
        if (!lot.exits.empty()) cut_exits(lot, order.terms);
        // A standing exit spends its own reservation even if its group
        // took the working units to zero after collection.
        if (lot.number != due.owner || !stands) partial = lot.arrival;
    });
    if (money_ && !deal.taken.empty()) {
        // The lots taken can add up to zero or less. They stay on the other side.
        const Steps closed = along(order.side, difference(rest, order.steps));
        booked({deal.taken.front().lot, closed, price, false, order.place, order.steps, deal.taken,
                rest, lot_side(closed, false) == order.side});
    }
    // The booking callback can borrow the book before spent lots leave.
    lose();
    if (closes_ || round.closes) end_closes(round, deal);
    const std::size_t gone = lots().size() - holdings_.live();
    if (gone && clean < lots().size()) {
        // Another empty lot than those that this trade has emptied stands there only if a
        // restored book brought it along.
        const bool known = emptied == gone;
        std::size_t index = known ? front : 0, before = 0; // the common ones
        const auto end = known ? back + 1 : lots().size();
        if (end == gone) lots_by_name_.first_leave(lots(), gone);
        else lots_by_name_.clear();
        const auto from = state_.lots.begin() + static_cast<std::ptrdiff_t>(index);
        const auto to = state_.lots.begin() + static_cast<std::ptrdiff_t>(end);
        state_.lots.erase(std::remove_if(from, to, [&](const Lot& lot) {
            const bool ahead = index++ < common_.lot;
            if (lot.steps) return false;
            for (const auto& x : lot.exits) exit_gone(x);
            before += ahead;
            exits_ -= lot.exits.size();
            state_.forget(lot);
            return true;
        }), to);
        common_.lot -= before;
    }
    if (due.owner && order.terms.takes_once()) end_general_call(order);
    if (partial)
        if (const auto i = find_lot(partial)) review(state_.lots[*i], round, price, 0, nullptr, false, &order);
    // An instruction for which an order can still open stands for the next lot.
    if (!state_.cover.empty() && lots().empty() && !deal.taken.empty())
        erase_calls([](const Cover& c) { return !c.waiting; });
    if (rest) {
        deal.opened = rest;
        const auto found = open(order, deal, round);
        if (told) tell_arms(*told);
        // A margin call found by that look goes into the queue behind the exits.
        if (money_) update(found, along(order.side, rest));
    }
    round.reduced.clear();
}

std::optional<double> Machine::next(double from, double to, bool leaving) const {
    return next_to_tick(from, to, mark(to), leaving);
}

std::optional<double> Machine::next_to_tick(double from, double to, double end, bool leaving) const {
    check_finite("from", from);
    check_finite("to", to);
    if (orders().empty() && lots().empty()) return {};
    const auto reachable = may_reach(end) || (leaving && may_reach(mark(from)));
    if (!reachable && !exits_) return {};
    from = mark(from);
    std::optional<double> stop, limit, other, inner;
    // Says whether the price is met at `from`.
    const auto consider = [&](Price price, Side side, const Instruction& terms, bool beyond = false) {
        const auto due = trigger(price, side, terms);
        // Between two ticks a level is asked with the prices themselves, from where the way stands.
        if (terms.as_sent && !(on_a_tick(due.level) && on_a_tick(state_.here))) {
            const bool met = due.reached(side, state_.here, 0, beyond && leaving);
            if (!met && due.reached(side, inner.value_or(to), 0, beyond)) inner = due.level;
            return met;
        }
        // A stop-limit that waits for its stop is one of the stops.
        auto& nearest = due.kind == Price::Stop || due.kind == Price::StopLimit ? stop
                      : due.kind == Price::Limit ? limit : other;
        const bool met = due.reached(side, from, market_.tick, beyond && leaving);
        if (!met && due.reached(side, nearest.value_or(end), market_.tick, beyond)) nearest = due.level;
        return met;
    };
    const auto next_point = [&] {
        // Decide visibility only after the nearest of each kind has hidden the rest.
        auto first = other;
        auto unseen = market_.unseen;
        // On a grid it counts from the same raw price as the level of an order that stands there.
        if (unseen) unseen = native_matching::grid_region_threshold(*unseen, /*le=*/end < from, ticks_of(market_));
        for (const auto& level : {stop, limit}) {
            if (!level || level == unseen) continue;
            if (!first || (end > from ? *level < *first : *level > *first)) first = level;
        }
        if (inner && (!first || (to > state_.here ? *inner < *first : *inner > *first))) first = inner;
        return first;
    };
    // An order that the way's end leaves alone has nothing on the way either. Where the way
    // begins it can only be the stop of a trail, and only for one that leaves from here.
    const auto start = leaving ? std::optional{from} : std::nullopt;
    if (reachable)
        for (auto slot = due_from(0, end, start); slot < orders().size(); slot = due_from(slot + 1, end, start)) {
            count_work(&order_action::TradeWork::queue_rows);
            const auto& order = orders()[slot];
            if (order.has_side() && consider(order.working_price(), order.side, order.terms, rides_best(order))
                && leaving && order.trailing()) return from;
        }
    if (!exits_) return next_point();
    for (const auto& lot : lots()) {
        const auto side = exit_side(lot);
        for (const auto& x : lot.exits) {
            const auto& trail = x.trail;
            if (trail.pending())
                consider({Price::Trail, trail.start}, end > from ? Side::Sell : Side::Buy, x.terms);
            if (x.asleep) continue;
            for (const auto& p : x.work)
                if (p.steps && p.level)
                    consider({p.kind, *p.level}, side, x.terms,
                             rides_best(x.legs, p.leg, x.trail.best, *p.level));
        }
    }
    return next_point();
}

void Machine::begin_tick(double price) {
    ++state_.tick;
    state_.here = price;
    state_.run_past.clear(); // one that had no turn at the last price is like any other now
}

Fills Machine::jump(double price, const AtTurn& receive) {
    return jump(price, receive, {});
}

Fills Machine::jump(double price, const AtTurn& receive, const Eligible& eligible,
                    std::optional<std::uint64_t> announced, bool opens, std::uint64_t unasked, bool leaves) {
    check_finite("price", price);
    begin_tick(price);
    // A jump must reach the same distance as a move, but trades at the opening price.
    Round round{match_, mark(price), price, From::NextPoint, Visit::Opening};
    round.announced = announced;
    round.unasked = unasked;
    round.opens = opens;
    if (leaves && market_.trail_meets_at_best) round.stood = arrivals_;
    Fills fills;
    trade(round, fills, receive, eligible);
    return fills;
}

Fills Machine::carried_open(double price, const AtTurn& receive, const Eligible& eligible,
                            std::optional<std::uint64_t> announced) {
    check_finite("price", price);
    begin_tick(price);
    Round round{match_, mark(price), price, From::NextPoint, Visit::Carried};
    round.announced = announced;
    round.opens = true;
    Fills fills;
    second(round, fills, receive, eligible);
    return fills;
}

Fills Machine::jump_to_close(double price, const AtTurn& receive) {
    check_finite("price", price);
    begin_tick(price);
    Round round{match_, mark(price), price, From::NextPoint, Visit::CloseJump};
    Fills fills;
    // Only a start at the destination earns another round. The driver
    // takes the final account look after it delivers the fills.
    while (fills_and_trails(round, fills, receive)) {
        look(round.chart);
        second(round, fills, receive);
    }
    return fills;
}

Fills Machine::point(double price, bool on_the_way, const AtTurn& receive) {
    return point(price, on_the_way, receive, {});
}

Fills Machine::point(double price, bool on_the_way, const AtTurn& receive, const Eligible& eligible,
                     std::optional<double> onward) {
    check_finite("price", price);
    const double origin = state_.here;
    check_finite("from", origin);
    const double tick = mark(price);
    Fills fills;
    // A continuous move visits intervening starts. A jump does not. Where no exit
    // stands there is no start to look for.
    while (exits_) {
        const auto level = next_to_tick(state_.here, price, tick);
        if (!level || *level == tick || !start_at(*level)) break;
        Round{call_pool(), *level, *level, From::NextPoint, Visit::OnTheWay}.between(*this, fills, receive);
    }
    Round round{match_, tick, on_the_way ? tick : price, From::NextPoint,
                on_the_way ? Visit::OnTheWay : Visit::Point};
    if (onward) round.onward = mark(*onward);
    if (price == origin) {
        round.begins_here();
        ++state_.tick;
        state_.here = price;
        // A host with a say knows whether the account's order may trade here.
        if (eligible) take_call(round, eligible);
        // What the way here has run past unseen has its turn in this round if the way goes on from
        // here, and still waits for it if not.
        if (onward) round.meet_run_past(*this);
    } else {
        // The way of a limit whose stop is met here, or that a fill makes here, begins at this price.
        round.came = state_.tail;
        round.begin_move(*this, price);
    }
    trade(round, fills, receive, eligible);
    return fills;
}

Fills Machine::depart(double to, const AtTurn& receive, const Eligible& eligible) {
    check_finite("to", to);
    Round round{match_, mark(state_.here), state_.here, From::NextPoint, Visit::OnTheWay};
    round.onward = mark(to);
    round.departs = true;
    Fills fills;
    rounds(round, fills, receive, eligible);
    return fills;
}

Fills Machine::immediate(const AtTurn& receive, const Eligible& eligible) {
    const auto tick = Round::reachable_tick(*this, state_.here);
    if (!tick) return {};
    Round round{match_, *tick, state_.here, From::ThisPoint, Visit::AfterClose};
    round.repeats = way.to;
    Fills fills;
    // The closing calculation has finished. Its cancellations are already
    // reflected in the queue; the next account look follows this round.
    second(round, fills, receive, eligible);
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

// The trails of one side that a price takes along.
struct Machine::Pushed {
    bool any = false;
    // The last distance, and the stop that far behind this price: many trails have the same.
    double offset = std::numeric_limits<double>::quiet_NaN();
    double stop = std::numeric_limits<double>::quiet_NaN();
    std::optional<double> nearest; // of the stops written
};

bool Machine::push(const Lot& lot, Exit& x, double best, Pushed& pushed) {
    // A group can have cut its members, so an exit with one is made anew.
    if (!in_place_ || !x.trail.best || x.terms.group.kind != Group::None || x.work.empty()) return false;
    const auto side = exit_side(lot);
    // The position still leaves it all its units.
    if (x.made <= 0 || x.made > -sign(side) * reducible(x.terms)) return false;
    const auto& stop = x.work.back();
    if (stop.kind != Price::Stop || stop.steps != x.made || !stop.level || !stop.reservation) return false;
    if (!same_number(pushed.offset, x.trail.offset)) {
        pushed.offset = x.trail.offset;
        pushed.stop = trail_stop(best, x.trail.offset, side, market_.tick, grid_);
    }
    const double level = pushed.stop;
    if (!std::isfinite(level)) return false;
    if (x.legs[stop.leg].kind != Price::Trail) {
        // A fixed stop stands there. It stays while the one of the trail is farther away.
        if (sign(side) * (level - *stop.level) <= 0) return false;
    } else {
        // Its own only comes nearer, so no fixed one takes the place back.
        auto& row = x.work.edit()[x.work.size() - 1];
        if (level != *row.level) {
            row.place = ++state_.tail;
            ++legs_left_;
            row.reservation = Grant{level, x.made, row.client_terms};
        }
        row.level = level;
        if (!pushed.nearest || sign(side) * (level - *pushed.nearest) < 0) pushed.nearest = level;
    }
    // A better price works like the exit called again.
    for (auto& price : x.work.edit()) price.last_call = price.reservation;
    x.trail.best = best;
    pushed.any = true;
    assert(as_resolved(lot, x));
    return true;
}

bool Machine::as_resolved(const Lot& lot, const Exit& x) const {
    auto trail = x.trail;
    auto tail = state_.tail;
    double reached = 0;
    std::array<Working, 2> work{};
    const auto count = resolve(lot, x.legs, market_, *trail.best, grid_, trail, reached, x.made, tail, {}, work);
    return tail == state_.tail && count == x.work.size()
        && std::equal(x.work.begin(), x.work.end(), work.begin(), [](const Working& a, const Working& b) {
               return a.kind == b.kind && a.level == b.level && a.leg == b.leg;
           });
}

bool Machine::push_trails(double print) {
    auto& band = *standing_.band;
    // The stops get their places in the order in which their trails were sent.
    if (closes_ || !band.in_order) return false;
    std::array<Pushed, 2> sides;
    const auto push_all = [&] {
        for (auto& lot : state_.lots) {
            bool looked = false;
            for (auto& x : lot.exits) {
                const auto best = next_best(lot, x.trail, print);
                if (!best) continue;
                if (!looked && !stays(lot)) return false;
                looked = true;
                if (!push(lot, x, *best, sides[exit_side(lot) == Side::Sell])) return false;
            }
        }
        return true;
    };
    const bool all = push_all();
    if (!sides[0].any && !sides[1].any) return all;
    stops_moved();
    if (!all) return false;
    constexpr double endless = std::numeric_limits<double>::infinity();
    for (const auto side : {Side::Buy, Side::Sell}) {
        const auto& pushed = sides[side == Side::Sell];
        if (!pushed.any) continue;
        // The nearest stop bounds the turns. The best prices of its side are at this print or beyond it.
        if (pushed.nearest) cut_band({Price::Stop, *pushed.nearest}, side);
        if (Price{Price::Trail}.reached_above(side))
            band.above = std::min(band.turns.above, std::nextafter(print, endless));
        else
            band.below = std::max(band.turns.below, std::nextafter(print, -endless));
    }
    band.revision = book_revision_;
    return true;
}

bool Machine::advance(Lot& lot, Exit& x, Round& round, double print) {
    const auto best = next_best(lot, x.trail, print);
    if (!best) return false;
    if (lot.spent_exit(x.number)) {
        review(lot, round, round.price);
        return true;
    }
    if (Pushed pushed; stays(lot) && push(lot, x, *best, pushed)) {
        stops_moved();
        return true;
    }
    if (money_ && !x.trail.best)
        money_->activated(x.terms, x.trail.place, x.trail.trigger(), *best, exit_side(lot), x.made, lot.number);
    x.trail.best = *best;
    review(lot, round, round.price, x.number);
    return true;
}

bool Machine::trails(Round& round, std::size_t first, std::optional<double> tick) {
    round.made.clear();
    const double print = tick.value_or(round.chart); // Only a start's own halt sends a tick.
    if (tick) round.paused = tick;
    // That halt has shown the trails all of an extreme that goes no farther than the start.
    if (!tick && round.visit == Visit::Extreme && round.paused == round.price) return false;
    const bool none_starts = round.starts_none(*this);
    // Only a moving trail needs the original queue order preserved.
    const auto moves = [&](const Lot& lot) {
        return std::any_of(lot.exits.begin(), lot.exits.end(), [&](const Exit& exit) {
            return (exit.trail.best || !none_starts) && next_best(lot, exit.trail, print).has_value();
        });
    };
    // No trail starts or moves at a price at which nobody traded, or where the way only goes on.
    if (round.visit == Visit::Carried || round.departs) return false;
    // One that is an order of its own starts at its turn and moves here. A print moves it ahead of
    // the round, unless the walk leaves that print again. What such a print has jumped over starts here.
    bool moved = follow(&round, print);
    if (std::exchange(round.jumps, false)) moved |= start_jumped(round);
    if (!exits_ || std::none_of(lots().begin() + first, lots().end(), moves)) return moved;
    TrailRows exits = std::move(trail_rows_); // A halt inside this one finds none and makes its own.
    exits.clear();
    // Mostly the lots stand in the order in which their trails were sent.
    bool in_order = true;
    Ticket last = 0;
    for (std::size_t i = first; i < lots().size(); ++i)
        for (std::size_t j = 0; j < lots()[i].exits.size(); ++j) {
            const auto& x = lots()[i].exits[j];
            if (!x.trail.place) continue;
            in_order &= last <= x.trail.place;
            last = x.trail.place;
            exits.push_back({x.trail.place, i, j, x.number});
        }
    if (!in_order) std::sort(exits.begin(), exits.end()); // no two trails have the same place
    for (const auto& row : exits) {
        auto* lot = &state_.lots[row.lot];
        // An earlier trail's look may have erased a spent predecessor.
        auto& list = lot->exits;
        auto x = row.exit < list.size() && list[row.exit].number == row.number
            ? list.begin() + row.exit
            : std::find_if(list.begin(), list.end(), [&](const Exit& e) { return e.number == row.number; });
        if (x == list.end()) continue;
        if (none_starts && !x->trail.best) continue;
        // On the way another trail can have remade this exit without
        // a look. Only a trail still waiting to start gets that look.
        if (x->trail.best && round.made.count(x->number)) continue;
        moved |= advance(*lot, *x, round, print);
    }
    trail_rows_ = std::move(exits);
    return moved;
}

bool Machine::start_at(double tick, bool started) const {
    if (!exits_) return false;
    for (const auto& lot : lots())
        for (const auto& x : lot.exits)
            if (x.trail.pending() && x.trail.start == tick && (x.trail.best || !started)) return true;
    return false;
}

std::optional<double> Machine::stands(double tick, std::size_t first, bool started) {
    if (!exits_) return {};
    std::optional<double> start;
    for (std::size_t i = first; i < lots().size(); ++i) {
        for (auto& x : state_.lots[i].exits) {
            if (!x.trail.pending() || x.trail.start != tick || (started && !x.trail.best)) continue;
            standing_.band.reset();
            start = tick;
            x.trail.halt = TrailState::Halt::Visited;
        }
    }
    return start;
}

[[gnu::always_inline]] inline void Machine::trade(Round& round, Fills& fills, const AtTurn& receive,
                                                  const Eligible& eligible) {
    if (round.visit == Visit::Opening || round.leg) {
        // Opening jumps and observed arrivals take a carried call in the
        // first collection, before a fill can issue a new one.
        take_call(round, eligible);
        // Such a print moves the trails that are orders before the first turn at it.
        if (!round.stood) follow(&round, round.chart);
    }
    const auto first = rounds(round, fills, receive, eligible);
    // If the walk leaves the print again, a stop that has moved to it has its turn there (depart()).
    if (round.stood) trails(round);
    // Without an exit and an order of its own no trail stands.
    else if (exits_ || closes_) trade_trails(round, first, fills, receive, eligible);
}

void Machine::trade_trails(Round& round, std::size_t first, Fills& fills, const AtTurn& receive,
                           const Eligible& eligible) {
    const auto start = stands(round.price, first);
    if (round.visit == Visit::OnTheWay && !start) return;
    if (trails(round, first, start)) rounds(round, fills, receive, eligible);
    if (start && trails(round)) rounds(round, fills, receive, eligible);
}

void Machine::drain(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    rounds(round, fills, receive, eligible);
}

// What the way here has run past unseen has its turn at once, unless a start stands here: that
// one brings a second round.
void Machine::take_run_past(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    if (state_.run_past.empty() || start_at(round.price)) return;
    round.meet_run_past(*this);
    drain(round, fills, receive, eligible);
}

void Machine::second(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    // Collect once, before any fill can send a call for the next turn.
    take_call(round, eligible);
    round.meet_run_past(*this);
    rounds(round, fills, receive, eligible);
}

// Orders can remove a start. Decide whether the price is a halt
// after they trade and before the account can put exits to sleep.
bool Machine::fills_and_trails(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    // An opening call already collected by take_call is no longer in the queue.
    if (round.later.empty() && !Round::needed(*this, round.price)) return false;
    const auto first = rounds(round, fills, receive, eligible);
    const auto start = stands(round.price, first, round.starts_none(*this));
    trails(round, first, start);
    return start.has_value();
}

bool Machine::steps(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    const bool start = fills_and_trails(round, fills, receive, eligible);
    look(round.chart);
    return start;
}

// A start made at this price gets both rounds but no calculation.
void Machine::made_here(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    while (start_at(round.price, round.starts_none(*this))) {
        steps(round, fills, receive, eligible);
        second(round, fills, receive, eligible);
    }
}

Machine::Round Machine::arrive(double price, Visit visit, const PriceLeg& leg,
                               Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    check_finite("price", price);
    Round round{match_, state_.here, state_.here, From::NextPoint, Visit::OnTheWay};
    round.leg = &leg;
    round.paused = leg.paused;
    round.takes_call = leg.takes_call;
    if (round.inside()) {
        // Continue from the first crossing. A trail start still gets
        // its look and reply. Keep any call it sends for the end.
        do {
            round.between(*this, fills, receive);
            // Between two ticks the orders that count in ticks have been passed up to the last one.
            const double from = eligible && !on_a_tick(round.price)
                ? tick_beside(round.price, price < round.price) : state_.here;
            round.price = round.chart = next_to_tick(from, price, leg.to).value_or(leg.to);
        } while (round.inside());
        // The first round here in which orders trade. Up to it they are only marked.
        if (start_at(leg.to)) round.between(*this, fills, receive, eligible);
    }
    round.chart = price;
    round.visit = visit;
    round.arrived_from(leg.from);
    round.begin_move(*this, price);
    return round;
}

Fills Machine::observed(double price, const AtTurn& receive, const Eligible& eligible,
                        std::optional<std::uint64_t> announced) {
    // Crossings belong to the orders already working on this leg. A stop
    // arms its limit only in the round at the print, after those crossings.
    const PriceLeg leg{state_.here, mark(price), Passage::Jump};
    state_.here = next_to_tick(leg.from, price, leg.to).value_or(leg.to);
    Fills fills;
    // A print is a price of its own: the trails see it even where a start has just halted.
    auto round = arrive(price, Visit::Point, leg, fills, receive, eligible);
    round.announced = announced;
    trade(round, fills, receive, eligible);
    take_run_past(round, fills, receive, eligible);
    return fills;
}

void Machine::met_print(const Eligible& met) {
    rest_limits();
    if (!state_.at_market.empty()) write_out();
    // The orders of the last calculation have rested already, as start() left
    // them. Nobody has to say of an order that has rested whether it met this print.
    for (auto it = state_.orders.begin() + standing_.rested; it != state_.orders.end(); ++it) {
        if (it->first_leg == Passage::Continuous || (met && !met(*it))) continue;
        it->first_leg = Passage::Continuous;
        changed_queue();
    }
}

Fills Machine::halt(double price, Visit visit, const PriceLeg& leg, const AtTurn& receive,
                    const Eligible& eligible, std::optional<std::uint64_t> announced) {
    Fills fills;
    auto round = arrive(price, visit, leg, fills, receive, eligible);
    // A carried call joins the round of a live chart's state, or of an opening, at its place in
    // the queue. A closing jump leaves it available to the calculation.
    if (std::exchange(round.takes_call, false)) take_call(round);
    round.opens = visit == Visit::Opening;
    if (round.opens) {
        round.announced = announced;
        take_call(round, eligible);
        // As a print does, an opening moves the trails that are orders before the first turn at it.
        follow(&round, round.chart);
    }
    while (steps(round, fills, receive, eligible)) second(round, fills, receive, eligible);
    return fills;
}

bool Machine::pass(double price, Visit visit, const PriceLeg& leg) {
    const double low = std::min(leg.from, price), high = std::max(leg.from, price);
    const bool still = quiet(low, high);
    // The question has drawn the band anew if the book had changed.
    if (!still && (!standing_.band || unmet() || !standing_.band->turns.holds(low, high))) return false;
    begin_tick(price);
    assert(nothing_due(price, visit, leg));
    if (visit == Visit::OnTheWay) return true;
    if (!still && !push_trails(price)) {
        Round round{match_, leg.to, price, From::NextPoint, visit};
        round.leg = &leg;
        round.arrived_from(leg.from);
        trails(round);
    }
    look(price);
    return true;
}

namespace {
// The tests count the work of the engine, not that of its assertions.
struct Uncounted {
    order_action::TradeWork* const active = std::exchange(order_action::TradeWork::active, nullptr);
    ~Uncounted() { order_action::TradeWork::active = active; }
};
} // namespace

bool Machine::nothing_due(double price, Visit visit, const PriceLeg& leg) {
    const Uncounted uncounted;
    if (mark(leg.from) != leg.to && next_to_tick(leg.from, price, leg.to)) return false;
    if (start_at(leg.to)) return false;
    const auto book = book_revision_;
    Round round{match_, leg.to, price, From::NextPoint, visit};
    round.leg = &leg;
    Fills fills;
    rounds(round, fills, as_placed, {});
    return fills.empty() && book_revision_ == book;
}

bool Machine::nothing_due(double price) {
    const Uncounted uncounted;
    const auto book = book_revision_;
    return !start_at(mark(price)) && reply().empty() && immediate(as_placed, {}).empty()
        && book_revision_ == book;
}

Fills Machine::reply(const AtTurn& receive, const Eligible& eligible) {
    const auto tick = Round::reachable_tick(*this, state_.here);
    if (!tick) return {};
    Round round{match_, *tick, state_.here};
    round.begins_here();
    Fills fills;
    // Repeating a halt cannot make an order from a later decision eligible.
    second(round, fills, receive, eligible);
    made_here(round, fills, receive, eligible);
    // A trail that didn't count the price of its call begins with the one from which the way goes on.
    if (!market_.trail_counts_call && trails(round)) rounds(round, fills, receive, eligible);
    return fills;
}

Fills Machine::between(double price, PriceLeg* leg, const AtTurn& receive, const Eligible& eligible) {
    Round round{call_pool(), price, price, From::NextPoint, Visit::OnTheWay};
    round.leg = leg;
    round.takes_call = leg && leg->takes_call;
    Fills fills;
    round.between(*this, fills, receive, eligible);
    if (leg) { // for the round at the end of the leg
        leg->paused = round.paused;
        leg->takes_call = round.takes_call;
    }
    return fills;
}

Fills Machine::leave_leg(const PriceLeg& leg, const AtTurn& receive, const Eligible& eligible) {
    Fills fills;
    if (state_.run_past.empty() && !exits_) return fills;
    Round round{match_, leg.to, state_.here};
    round.leg = &leg;
    if (!state_.run_past.empty()) {
        take_run_past(round, fills, receive, eligible);
        made_here(round, fills, receive, eligible);
    }
    // Then each stop that this very price has moved to itself: the price that has made the best
    // meets the stop too.
    round.lists = &lists_;
    for (const auto& lot : lots())
        for (const auto& x : lot.exits)
            if (x.trail.best == state_.here) collect(lot, x, round, false, eligible);
    if (round.later.empty()) return fills;
    round.after = state_.tail; // Only the exits made by these fills may follow. A call waits.
    drain(round, fills, receive, eligible);
    return fills;
}

void Machine::closing_look() {
    const double chart = state_.here;
    const double tick = mark(chart);
    look(chart);
    if (!exits_) return;
    Round round{match_, tick, chart, From::NextPoint, Visit::AfterClose};
    trails(round);
}

Fills Machine::after_close(const AtTurn& receive, const Eligible& eligible, bool only_markets,
                           std::optional<std::uint64_t> repeats) {
    const auto tick = Round::reachable_tick(*this, state_.here);
    if (!tick) return {};
    Round round{match_, *tick, state_.here, From::NextPoint, Visit::AfterClose};
    round.only_markets = only_markets;
    round.repeats = repeats.value_or(way.to);
    // The look after immediate orders can have sent another call. Collect
    // it with the other orders of this round, at its own queue place.
    Fills fills;
    second(round, fills, receive, eligible);
    made_here(round, fills, receive, eligible);
    // The final look moves stops for the next opening.
    trails(round);
    return fills;
}

bool Machine::only_markets() const { return round_ && round_->only_markets; }

bool Machine::call_follows(bool only_markets) const {
    const double tick = mark(state_.here);
    const auto call = std::find_if(first_possible_call(), orders().end(), [](const Order& o) { return o.margin; });
    return call != orders().end() && std::any_of(orders().begin(), call, [&](const Order& o) {
        return (!only_markets || o.price.kind == Price::Market) && o.has_side()
            && o.working_price().reached(o.side, tick, market_.tick);
    });
}

Fills Machine::on_close(const AtTurn& receive, const Eligible& eligible, bool only_markets) {
    auto fills = after_close(receive, eligible, only_markets);
    look(state_.here);
    return fills;
}

template<class Record>
void Machine::due_prices(const Lot& lot, const Exit& x, const Round& round, std::optional<bool> limits,
                         const Eligible& eligible, Record record) const {
    if (x.asleep || round.collected.count(x.number)) return;
    const auto side = exit_side(lot);
    for (const auto& p : x.work) {
        if (!p.steps || !p.level || p.place <= round.after
            || (limits && (p.kind == Price::Limit) != *limits)) continue;
        const Price price{p.kind, *p.level};
        if (!round.met.count(p.place)
            && !round.reached(trigger(price, side, x.terms), side, market_.tick,
                              rides_best(x.legs, p.leg, x.trail.best, *p.level))) continue;
        // An exit of a waiting call trades at the call's turn.
        if (queued(x.cover)) return;
        Scope scope;
        if (p.entry != std::string::npos) scope.id = lot.id; // a named price names its own lot
        scope.set = x.scope.set;
        Order order{x.terms, side, p.steps, price, std::move(scope), p.place, false};
        order.first_leg = p.first_leg;
        order.margin = is_account_call(x.terms);
        order.team = x.team;
        if (round.eligible(order, eligible, x.cover) && !sent_since(order, round))
            record(p, std::move(order));
    }
}

void Machine::collect_price(const Lot& lot, const Exit& x, const Working& p, Order&& order, Round& round) {
    collected(x, p);
    Turn due{std::move(order), lot.number, x.number, p.leg};
    if (x.legs[p.leg].kind == Price::Trail) due.trigger = x.trail.trigger();
    round.enqueue(std::move(due));
}

void Machine::collect(const Lot& lot, const Exit& x, Round& round, bool limits, const Eligible& eligible) {
    due_prices(lot, x, round, limits, eligible, [&](const Working& p, Order order) {
        collect_price(lot, x, p, std::move(order), round);
        if (!limits) round.collected.insert(x.number, true);
    });
}

bool Machine::activate(Ticket place, double price) {
    const auto order = previous(place);
    // At its own level, as it was sent, a stop is always reached.
    return order != state_.orders.end()
        && arm_limit(*order, price == order->sent.level ? order->price.level : mark(price));
}

bool Machine::start_trail(Ticket place, double price) {
    const auto order = previous(place);
    if (order == state_.orders.end() || order->price.kind != Price::Trail || order->armed) return false;
    // On the way of a bar it is an order that has seen this price.
    if (way.falls) order->terms.opened = way.to;
    const auto side = closing_side(*order);
    if (!side) return false;
    auto started = *order;
    if (!started.has_side()) take_side(started, *side);
    if (!started.price.reached(*side, mark(price), market_.tick)) return false;
    *order = std::move(started);
    begin_trail(order - state_.orders.begin(), price);
    return true;
}

// The price that a trail reaches where it starts: its start, or this one where it lies beyond.
static double reached_start(const Order& order, double price) {
    const double start = order.price.level;
    return order.side == Side::Buy ? std::min(start, price) : std::max(start, price);
}

Order Machine::started(Order order, double price) const {
    trail_from(order, first_best(order, reached_start(order, price)));
    return order;
}

// A print that the walk leaves again lies beyond the start of this trail. The trail starts in the look
// behind the orders there, if one of its lots stood before. A lot that comes at this price starts it
// at once, and a start at this very price is met like a level.
bool Machine::jumped(const Order& order, const Round& round) const {
    if (!round.stood || order.armed || order.price.kind != Price::Trail || sees_opening(order.terms)
        || on_tick_of(order.price, order.side, round.price)) return false;
    if (!order.close) return true; // it names units, and waits for no lot
    bool stood = false;
    each_lot(*order.close, [&](std::size_t, const Lot& lot) {
        stood = lot.arrival <= *round.stood;
        return false; // the first one is the oldest
    });
    return stood;
}

bool Machine::start_jumped(Round& round) {
    bool started = false;
    for (auto slot = first_due(round.price); slot < orders().size(); slot = due_from(slot + 1, round.price)) {
        const auto& order = orders()[slot];
        if (!order.has_side() || !order.price.reached(order.side, round.price, market_.tick) || !jumped(order, round)
            || order.place <= round.after || !round.eligible(order, *round.admitted) || sent_since(order, round))
            continue;
        begin_trail(slot, round.chart);
        started = true;
    }
    return started;
}

// The trail keeps its place. The report has the price that it has reached and its best one, which
// can be from before and gives it its first stop.
void Machine::begin_trail(std::size_t slot, double price) {
    auto& order = state_.orders[slot];
    const double reached = reached_start(order, price);
    const double best = first_best(order, reached);
    if (money_)
        money_->activated(order.terms, order.place, {order.price, 0, best}, reached, order.side, order.steps, 0);
    trail_from(order, best);
    trails_.add(order.place, slot);
    changed_prices();
}

bool Machine::arm_limit(Order& order, double price) {
    if (order.price.kind != Price::StopLimit || order.armed || !order.has_side()
        || !order.price.reached(order.side, price, market_.tick)) return false;
    changed_orders();
    order.armed = true;
    // The stop consumed the jump. The limit works from this point.
    order.first_leg = Passage::Continuous;
    const auto old = std::exchange(order.place, ++state_.tail);
    requeued(old, order.place);
    return true;
}

std::size_t Machine::rounds(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    round.through = state_.tail;
    round.admitted = &eligible;
    round.lists = &lists_;
    round.behind = state_.run_past.empty() ? nullptr : &state_.run_past;
    struct On {
        Round*& round;
        Round* before;
        ~On() { round = before; }
    } on{round_, std::exchange(round_, &round)};
    round.outer = on.before;
    for (;;) {
        std::optional<std::uint64_t> traded;
        if (!state_.at_market.empty() && !round.inside()) {
            // The turn of a short row has one place, and the round around this one may have it.
            // Beside the account's order every order needs a whole row.
            if (on.before || !round.later.empty()) write_out();
            else traded = trade_rows(round, fills, receive, eligible);
        }
        if (orders().empty() && !exits_ && round.later.empty()) return lots().size();
        const auto first = trade_batches(round, fills, receive, eligible, traded);
        if (state_.at_market.empty() || round.inside()) return first;
    }
}

// An order in a short row stands alone in its batch, and as long as it waits nothing of another
// kind does. So the next to trade is the first row that is due, with no list, index or batch to
// look at. That goes on until none is due, or until something else stands.
std::optional<std::uint64_t> Machine::trade_rows(Round& round, Fills& fills, const AtTurn& receive,
                                                 const Eligible& eligible) {
    const auto alone = [&] { return orders().empty() && !exits_; };
    auto& rows = state_.at_market;
    auto& due = market_turn_;
    auto& order = due.order;
    const auto takes = [&](const Lot& lot) { return !order.close || order.close->takes(lot); };
    std::optional<double> pays[2]; // by the side: all orders at market pay the same here
    for (std::size_t slot = 0; slot < rows.size();) {
        assert(alone());
        count_work(&order_action::TradeWork::queue_rows);
        const auto& row = rows[slot];
        const auto batch = row.call;
        const bool here = row.place > round.after && batch <= newest_call && round.eligible(row);
        if (here) spell(row, order);
        if (!here || (batch >= round.unasked && eligible && !eligible(order))) {
            ++slot;
            continue;
        }
        removing_order(order);
        rows.erase(rows.begin() + slot);
        changed_orders();
        due.rest = due.beside = 0;
        if (order.close && lots().empty()) {
            if (money_) money_->closed_nothing(order.terms, order.place, round.chart, true);
        } else {
            // A close has the side of its lots before slippage, even if the position turned at this print.
            if (order.close) order.side = exit_side(lots().front());
            auto& price = pays[order.side == Side::Sell];
            if (!price) price = market_.fill_price(round.price, order.side);
            Take::Offer turn{*this, due, round, fills, round.price, false, false};
            receive(order, round.price, *price, std::cref(takes), Take(turn), 0);
        }
        // An exit, the rest of this order or one sent in the middle of its turn.
        if (!alone()) return batch;
        batch_ended(batch);
        if (!alone()) break;
        slot = 0; // whoever has heard of it can have cancelled or replaced any of them
    }
    return {};
}

std::size_t Machine::trade_batches(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible,
                                   std::optional<std::uint64_t> traded) {
    const auto ready = [&](const Order& order) {
        return !order.margin && order.place > round.after && round.eligible(order, eligible)
            && !sent_since(order, round);
    };
    // Has this price come to where it trades? Its level comes first: a distance only takes a
    // limit farther away.
    const auto reaches = [&](const Order& order) {
        if (!order.has_side()) return false;
        if (order.price.kind == Price::Market) return true; // every price does
        const auto due = order.working_price();
        if (!due.reached(order.side, round.price, market_.tick) || !round.reached(*this, order, due, rides_best(order)))
            return false;
        const bool waits = jumped(order, round); // for the look behind the orders here
        round.jumps |= waits;
        return !waits;
    };
    const auto is_due = [&](const Order& order) { return reaches(order) && ready(order); };
    auto& turn = round.turn;
    auto& later = round.later;
    const auto earlier = [](const Queued& a, const Queued& b) {
        return priority(a.order, a.number, a.rank) < priority(b.order, b.number, b.rank);
    };
    const auto turn_of = [&](const Order& o) {
        return priority(o, round.number(o), point_rank(o.working_price().kind, o.side));
    };
    std::uint64_t batch = 0; // The one that has the turn. The others wait for theirs.
    bool others = false; // An exit of another batch stands, or an order where it can trade.
    // The order that gave its batch the turn. While the book stands as it did
    // then, it needs no second look, and if it stands alone nobody else needs one.
    struct {
        Ticket place = 0;
        std::uint64_t revision = 0;
        std::size_t slot = 0;
        bool alone = false;
    } found;
    const auto seen = [&](const Order& order) {
        return found.place && order.place == found.place && book_revision_ == found.revision;
    };
    // A trail before its start has no stop yet, so it has no turn either.
    const auto to_start = [](const Order& o) { return o.price.kind == Price::Trail && !o.armed; };
    // Take one order out of the working queue, whole.
    const auto collect_one = [&](std::size_t slot) {
        auto& order = state_.orders[slot];
        removing(order);
        round.enqueue(std::move(order));
        erase_row(slot);
    };
    // Take its due markets and stops out of the working queue, whole.
    const auto collect_orders = [&](bool closes) {
        auto due = first_due(round.price);
        erase_orders(due, [&](Order& o, std::size_t slot) {
            if (slot != due) return false;
            due = due_from(slot + 1, round.price);
            count_work(&order_action::TradeWork::queue_rows);
            if (o.terms.batch != batch || (closes && !o.closes_at_price()) || to_start(o)
                || o.working_price().kind == Price::Limit || !(seen(o) || is_due(o))) return false;
            removing(o);
            // A member still, but it waits for its turn elsewhere.
            if (o.team) members_[{o.team, o.joined}].row = std::string::npos;
            round.enqueue(std::move(o));
            return true;
        });
    };
    // The due markets and stops of the exits.
    const auto collect_exits = [&](std::size_t first) {
        if (!exits_) return;
        for (std::size_t i = first; i < lots().size(); ++i) {
            for (const auto& x : lots()[i].exits) {
                count_work(&order_action::TradeWork::exit_rows);
                if (x.terms.batch != batch) others = true;
                else collect(lots()[i], x, round, false, eligible);
            }
        }
    };
    // The limit of an exit that was due here when the lots were walked.
    struct Due {
        decltype(priority(std::declval<const Order&>(), 0, 0)) turn;
        std::size_t nth; // in the walk, which decides between equal turns
        std::uint64_t lot; // its arrival
        Ticket exit;
        bool operator<(const Due& other) const {
            return std::tie(turn, nth) < std::tie(other.turn, other.nth);
        }
    };
    // All of them, as one walk has found them: the next one, and the rest in no order
    // until a second one is asked for. That one is asked again at its turn, since a fill
    // can have cut it or taken it away. While the book gains nothing but new lots no other
    // limit of the lots before them becomes due, so no fill needs another walk over those.
    struct {
        std::optional<Due> next;
        std::vector<Due, detail::Live<Due>> rest;
        bool ordered = false; // the rest is a heap with the next one on top
        bool others = false; // an exit of another batch stood
        std::size_t nth = 0; // so many have been found
        std::uint64_t last = 0; // the arrival of the last lot asked
        // The batch that has been asked, and what the book had gained when the pass began
        // that found none of its stops and markets due and asked for its limits.
        std::optional<std::pair<std::uint64_t, std::uint64_t>> walked;
    } limits;
    const auto behind = [](const Due& a, const Due& b) { return b < a; };
    // Where the lots begin that have come since then.
    const auto newer_lots = [&] {
        auto place = lots().size();
        while (place && lots()[place - 1].arrival > limits.last) --place;
        return place;
    };
    // Walks over the lots from this one on and puts the next limit into the list of this
    // pass. `known`: what the last walk has found still stands.
    const auto find_limits = [&](std::size_t first, bool known) {
        if (!known) {
            limits.next.reset();
            limits.rest.clear();
            limits.ordered = limits.others = false;
            limits.nth = 0;
        }
        for (std::size_t i = first; i < lots().size(); ++i) {
            const auto& lot = lots()[i];
            for (const auto& x : lot.exits) {
                count_work(&order_action::TradeWork::exit_rows);
                if (x.terms.batch != batch) {
                    limits.others = true;
                    continue;
                }
                due_prices(lot, x, round, true, eligible, [&](const Working& p, Order order) {
                    auto due = std::make_optional(Due{turn_of(order), limits.nth++, lot.arrival, x.number});
                    // Without a next one it can still be among the rest.
                    if (limits.next ? *due < *limits.next : limits.rest.empty()) {
                        later.clear();
                        collect_price(lot, x, p, std::move(order), round);
                        due.swap(limits.next);
                    }
                    if (!due) return;
                    limits.rest.push_back(*due);
                    if (limits.ordered) std::push_heap(limits.rest.begin(), limits.rest.end(), behind);
                });
            }
        }
        limits.last = lots().back().arrival;
    };
    // If the walk has put none there, the next of them that is still due.
    const auto collect_limit = [&] {
        auto& rest = limits.rest;
        while (later.empty()) {
            if (!limits.next) {
                if (rest.empty()) return;
                if (!std::exchange(limits.ordered, true)) std::make_heap(rest.begin(), rest.end(), behind);
                std::pop_heap(rest.begin(), rest.end(), behind);
                limits.next = rest.back();
                rest.pop_back();
            }
            if (const auto i = find_lot(limits.next->lot))
                for (const auto& x : lots()[*i].exits)
                    if (x.number == limits.next->exit) collect(lots()[*i], x, round, true, eligible);
            if (later.empty()) limits.next.reset();
        }
    };
    // Builds with assertions walk over the lots all the same, and find no other exit.
    [[maybe_unused]] const auto walk_finds = [&](const std::optional<Due>& expected, bool of_limits) {
        std::optional<Due> first;
        std::size_t nth = 0;
        for (const auto& lot : lots())
            for (const auto& x : lot.exits)
                if (x.terms.batch == batch)
                    due_prices(lot, x, round, of_limits, eligible, [&](const Working&, const Order& order) {
                        const Due due{turn_of(order), nth++, lot.arrival, x.number};
                        if (!first || due < *first) first = due;
                    });
        return first ? expected && first->turn == expected->turn && first->exit == expected->exit
                     : !expected;
    };
    // The price comes first: a stop beyond it is not asked for its birth.
    const auto meets_stop = [&](const Order& o) {
        return o.terms.batch == batch && o.price.kind == Price::StopLimit && !o.armed && o.has_side()
            && o.price.reached(o.side, round.price, market_.tick) && round.reached(*this, o, o.price) && ready(o);
    };
    // Trails look behind the fills of a price. One that has come to its start and whose stop this
    // price meets, too, starts behind the limits here. A child begins with its opening.
    const auto starts_last = [&](const Order& o) {
        return market_.trail_meets_at_best && !o.terms.as_sent && !sees_opening(o.terms)
            && started(o, round.chart).working_price().reached(o.side, round.price, market_.tick);
    };
    bool last = false; // such a trail stands here
    const auto arm = [&] {
        for (auto slot = first_due(round.price); slot < orders().size(); slot = due_from(slot + 1, round.price)) {
            count_work(&order_action::TradeWork::queue_rows);
            auto& o = state_.orders[slot];
            if (to_start(o) && o.terms.batch == batch && is_due(o)) {
                if (starts_last(o)) last = true;
                else begin_trail(slot, round.chart);
            }
            if (!meets_stop(o)) continue;
            // All whose stops are reached here become limits at the back of the queue together, the
            // harder stop first. That counts only between equal limits: the harder limit leads.
            std::vector<Order*, detail::Live<Order*>> met;
            for (auto next = slot; next < orders().size(); next = due_from(next + 1, round.price))
                if (meets_stop(orders()[next])) met.push_back(&state_.orders[next]);
            std::sort(met.begin(), met.end(),
                      [&](const Order* a, const Order* b) { return turn_of(*a) < turn_of(*b); });
            for (auto* next : met) {
                const auto old = next->place;
                arm_limit(*next, round.price);
                round.moved(old, next->place);
                const double here = next->terms.as_sent ? round.chart : round.price;
                if (money_)
                    money_->activated(next->terms, next->place, {next->price}, here, next->side,
                                      next->steps, 0);
            }
        }
    };
    const auto start_last = [&] {
        for (auto slot = first_due(round.price); slot < orders().size(); slot = due_from(slot + 1, round.price)) {
            count_work(&order_action::TradeWork::queue_rows);
            const auto& o = orders()[slot];
            if (to_start(o) && o.terms.batch == batch && is_due(o)) begin_trail(slot, round.chart);
        }
        collect_orders(false);
    };
    struct Next {
        std::uint64_t batch;
        bool priced; // none of its market orders is due
        std::uint64_t rank; // the lowest of those that are
        Ticket place; // of the order that is due, zero for an exit
        std::size_t slot = 0; // its row in the queue
    };
    // The batch sent first of all that have something due here, none of it ahead of the
    // slot. Among the market orders alone it is the one with the lowest rank. The numbers
    // come first: an order that can't be the next is asked nothing else. As long as no
    // batch lies behind a later one, none behind the first that is due can come before it.
    const auto search = [&](bool markets, std::size_t slot) {
        std::optional<Next> best;
        const auto key = [markets](const Next& next) {
            return markets ? std::make_tuple(next.rank, next.batch, std::uint64_t{0})
                           : std::make_tuple(next.batch, std::uint64_t{next.priced}, next.rank);
        };
        auto& in_order = standing_.ascending;
        const bool sorted = in_order;
        // Else go through all of them, which says whether they are in order now.
        if (!sorted && slot < orders().size()) {
            slot = 0;
            in_order = true;
        }
        for (; slot < orders().size(); slot = sorted ? due_from(slot + 1, round.price) : slot + 1) {
            count_work(&order_action::TradeWork::queue_rows);
            const auto& o = orders()[slot];
            const auto own = o.terms.batch;
            in_order &= !slot || orders()[slot - 1].terms.batch <= own;
            const bool priced = o.price.kind != Price::Market;
            if (!markets && best && own > best->batch) {
                if (sorted) break;
                continue;
            }
            if (markets && priced) continue;
            const Next next{own, priced, round.number(o), o.place, slot};
            if ((!best || key(next) < key(*best)) && is_due(o)) best = next;
        }
        if (markets || !exits_) return best;
        for (const auto& lot : lots()) {
            for (const auto& x : lot.exits) {
                if (best && x.terms.batch >= best->batch) continue;
                due_prices(lot, x, round, std::nullopt, eligible, [&](const Working&, const Order&) {
                    best = Next{x.terms.batch, true, 0, 0};
                });
            }
        }
        return best;
    };
    // Has nobody else anything of its batch, and this order nothing to arm or start? As
    // long as no batch lies behind a later one, its neighbours in the queue tell.
    const auto alone = [&](std::size_t slot) {
        if (exits_ || !standing_.ascending) return false;
        const auto& o = orders()[slot];
        const auto beside = [&](std::size_t other) {
            return other < orders().size() && orders()[other].terms.batch == o.terms.batch;
        };
        const auto kind = o.working_price().kind;
        return !beside(slot - 1) && !beside(slot + 1) && kind != Price::StopLimit && kind != Price::Trail;
    };
    // The batch sent first has the turn. If a market order of it is due, the market
    // orders go by their ranks.
    const auto next_batch = [&]() -> std::optional<std::uint64_t> {
        index_orders();
        auto slot = first_due(round.price);
        assert(!standing_.ascending
               || std::is_sorted(orders().begin(), orders().end(), [](const Order& a, const Order& b) {
                      return a.terms.batch < b.terms.batch;
                  }));
        // If the first that is due stands alone and has no number, it comes before all
        // others, and none of them has to be asked.
        for (; slot < orders().size() && alone(slot) && !round.number(orders()[slot]);
             slot = due_from(slot + 1, round.price)) {
            count_work(&order_action::TradeWork::queue_rows);
            const auto& o = orders()[slot];
            if (!is_due(o)) continue;
            found = {o.place, book_revision_, slot, true};
            return o.terms.batch;
        }
        auto next = search(false, slot);
        if (next && !next->priced && next->rank) next = search(true, slot);
        if (!next) return {};
        found = {next->place, book_revision_, next->slot, alone(next->slot)};
        return next->batch;
    };
    const auto next_turn = [&]() -> std::optional<std::uint64_t> {
        auto& calls = round.calls;
        // Beside an order of the account every order needs a whole row.
        if (!calls.empty() && !state_.at_market.empty()) write_out();
        const auto next = next_batch();
        if (calls.empty()) return next;
        // They have no numbers, so they come before the market orders that have one.
        const auto own = calls.front().order.terms.batch;
        if (next && *next < own && !(found.place && round.number(orders()[found.slot]))) return next;
        // The others of their batch are collected beside them.
        found = {};
        const auto end = std::find_if(calls.begin(), calls.end(),
                                      [&](const Queued& row) { return row.order.terms.batch != own; });
        later.insert(later.end(), std::make_move_iterator(calls.begin()), std::make_move_iterator(end));
        calls.erase(calls.begin(), end);
        return own;
    };
    // Remember the working places at this crossing and at the final
    // tick, before arming or opening can put new prices on that tick.
    if (round.inside()) {
        const auto meet = [&](Ticket place, Price price, Side side, const Instruction& terms) {
            const double level = trigger(price, side, terms).level;
            if (level == round.price || level == round.leg->to) round.met.insert(place);
        };
        for (const auto& o : orders())
            if (o.has_side() && ready(o)) meet(o.place, o.working_price(), o.side, o.terms);
        if (!exits_) return lots().size();
        for (const auto& lot : lots()) {
            for (const auto& x : lot.exits) {
                if (x.asleep) continue;
                for (const auto& p : x.work)
                    if (working(p) && !rides_best(x.legs, p.leg, x.trail.best, *p.level))
                        meet(p.place, {p.kind, *p.level}, exit_side(lot), x.terms);
            }
        }
        return 0;
    }
    if (traded) {
        batch = *traded;
        bind_closes(round, batch);
        arm();
        if (closes_) collect_orders(true);
    } else {
        bind_closes(round);
        // The account's orders have left the queue already, and each goes with its batch: that of an
        // older one comes first. Batch 0 also begins where no order names a batch or a number.
        if (!later.empty()) {
            const auto named = std::find_if(later.begin(), later.end(),
                                            [](const Queued& row) { return row.order.terms.batch != 0; });
            round.calls.assign(std::make_move_iterator(named), std::make_move_iterator(later.end()));
            later.erase(named, later.end());
        }
        const auto named = [&](const Order& o) { return o.terms.batch || round.number(o); };
        if (later.empty() && (!round.calls.empty() || (may_reach(round.price)
                && std::any_of(orders().begin(), orders().end(), named))))
            batch = next_turn().value_or(0);
    }

    // Finish one pass before collecting again. A withdrawn exit keeps
    // its turn until then, even when a cut has given it new units.
    bool fresh = !traded; // the batch has just got its turn
    bool told = !traded; // whoever listens has heard of all it did
    // The batch has traded. Whoever listens hears of it, and can send, move and
    // cancel orders before the next one is asked for. Is there a next one?
    const auto goes_on = [&] {
        if (!std::exchange(told, true)) {
            const auto book = book_revision_;
            batch_ended(batch);
            bind_closes(round);
            others |= book_revision_ != book;
        }
        const auto next = others || !round.calls.empty() ? next_turn() : std::nullopt;
        if (next) batch = *next;
        return fresh = next.has_value();
    };
    for (;;) {
        if (std::exchange(found.alone, false)) {
            // Nobody else has to be armed, collected or compared with it. So it goes from
            // the queue straight to its turn, without a row in the lists.
            assert(turn.empty() && later.empty());
            fresh = false;
            const auto tail = state_.tail;
            assert(orders()[found.slot].place == found.place && seen(orders()[found.slot]));
            Turn due{leave_for_turn(found.slot), 0, 0};
            offer(due, round, fills, receive, 0);
            told = false;
            bind_closes(round, batch);
            // Without an exit or a new ticket its batch can only have this one order again,
            // back at the end of the queue with what it still waits for. Whoever joins a batch
            // has a whole row, so where there is none nobody has.
            if (!exits_ && (orders().empty()
                    || (state_.tail == tail && orders().back().terms.batch != batch))) {
                assert(std::none_of(orders().begin(), orders().end(),
                                    [&](const Order& o) { return o.terms.batch == batch; }));
                others = !orders().empty();
                if (goes_on()) continue;
                assert(sides_follow(&round));
                return exits_ ? 0 : lots().size();
            }
            arm();
            if (closes_) collect_orders(true);
        }
        // Move reached markets and stops out of the working queue just once.
        if (std::exchange(fresh, false)) {
            arm();
            collect_orders(false);
        }
        // A fill can change the first lot with exits. Only the final
        // collection also supplies the starting point for trails.
        std::size_t first_exit = exits_ ? 0 : lots().size();
        while (first_exit < lots().size() && lots()[first_exit].exits.empty()) ++first_exit;
        const auto revision = book_revision_, gained = gains();
        // The last walk has seen every exit that can have a turn now, but for the newer lots.
        bool known = exits_ && limits.walked == std::pair{batch, gained};
        collect_exits(known ? newer_lots() : first_exit);
        assert(!known || walk_finds({}, false));
        if (later.size() > 1) std::stable_sort(later.begin(), later.end(), earlier);
        if (turn.empty()) turn.swap(later);
        else {
            turn.insert(turn.end(), std::make_move_iterator(later.begin()),
                        std::make_move_iterator(later.end()));
            later.clear();
        }
        if (turn.empty()) {
            others = false;
            // Limits go one at a time. The orders among them keep their places
            // until it is known which one is the first.
            auto& queue = state_.orders;
            auto least = queue.size();
            for (auto i = first_due(round.price); i < queue.size(); i = due_from(i + 1, round.price)) {
                count_work(&order_action::TradeWork::queue_rows);
                if (queue[i].terms.batch != batch) others = true;
                else if (!to_start(queue[i]) && is_due(queue[i])
                         && (least == queue.size() || turn_of(queue[i]) < turn_of(queue[least]))) least = i;
            }
            if (book_revision_ != revision) {
                first_exit = 0;
                known = false;
            }
            if (exits_) {
                find_limits(known ? newer_lots() : first_exit, known);
                limits.walked = std::pair{batch, gained};
                collect_limit();
                others |= limits.others;
                assert(!known || walk_finds(limits.next, true));
            }
            if (later.empty() && least == queue.size()) {
                if (std::exchange(last, false)) {
                    start_last();
                    continue;
                }
                if (goes_on()) continue;
                assert(sides_follow(&round));
                return book_revision_ == revision ? first_exit : 0;
            }
            if (!later.empty() && (least == queue.size()
                    || turn_of(later.front().order) < turn_of(queue[least]))) {
                round.collected.insert(later.front().exit, true);
                limits.next.reset();
            } else {
                later.clear();
                collect_one(least);
            }
            turn.swap(later);
        }
        const bool first = std::any_of(turn.begin(), turn.end(), [](const auto& row) { return row.first; });
        round.pending = turn.size();
        for (auto& row : turn) {
            if (row.first != first || !row.waits()) continue;
            row.taken = true; // no longer pending when its fill frees the name
            count_work(&order_action::TradeWork::round_rows);
            if (!row.exit) members_.erase(std::pair{row.order.team, row.order.joined});
            offer(row, round, fills, receive, --round.pending);
        }
        // A fill may have withdrawn a later turn. Compact only after the
        // entire pass, when each survivor has its final quantity.
        erase_if(turn, [first](const Queued& row) {
            return !first || row.first || !row.waits();
        });
        told = false;
        bind_closes(round, batch); // an order before them can end its turn without a fill
        arm(); // a reduction can put a limit back at its stop
        // A close that has only now met its lots can be due in this round.
        if (closes_) collect_orders(true);
    }
}

// A stopped call takes only what the closes before it have left on each lot. Without this test a
// shortage that lasts would add an exit at every look. Its place is in front of the first exit that
// is no close (attach). A close that came with the lot can stand behind such an exit.
bool Machine::keeps_nothing(const Order& call) const {
    if (call.terms.highest || !refuses(call.terms)) return false;
    const auto number = call.terms.call;
    return std::all_of(lots().begin(), lots().end(), [number](const Lot& lot) {
        LotClaims claims{lot};
        for (const auto& x : lot.exits) {
            if (!is_close(x.legs)) break;
            if (x.terms.call == number && !lot.spent_exit(x.number)) claims.take(x);
        }
        return !claims.take(number, 1);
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
    for (const auto& other : state_.at_market)
        if (turn(other.side, other.place) < own) position += along(other.side, other.steps);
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

void Machine::move_rows(const storage::Shared& pool) {
    storage::move_to(state_.book, pool);
    storage::move_to(state_.run_past, pool);
    storage::move_to(state_.groups, pool);
    storage::move_to(state_.spent_keys, pool);
    storage::move_to(state_.takers, pool, [](const storage::Pool& from, storage::Pool& to, storage::Text key) {
        return to.save(from.load(key));
    });
}

} // namespace pineforge::order_machine
