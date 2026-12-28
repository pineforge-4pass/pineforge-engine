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
// cut can empty a lot, but cannot change its side or move another lot. Both
// counts come back at the other end of their 64 bits.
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
        steps = wrapped_difference(steps, used);
        record(lot, used, i, along(against, wrapped_difference(held, used)));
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

// The sum below over the UTF-16 units of a UTF-8 text. A letter up to U+FFFF is one unit, a higher one
// is two.
[[gnu::noinline]] std::uint32_t hash_of_units(std::string_view id) {
    std::uint32_t hash = 0;
    const auto add = [&hash](std::uint32_t unit) { hash = 31U * hash + unit; };
    for (std::size_t i = 0; i < id.size();) {
        std::uint32_t letter = static_cast<unsigned char>(id[i++]);
        // The first byte of a letter says how many more it has. A text can end short of them.
        int more = letter < 0xC0 ? 0 : letter < 0xE0 ? 1 : letter < 0xF0 ? 2 : 3;
        if (more) letter &= 0x3FU >> more;
        for (; more && i < id.size() && (id[i] & 0xC0) == 0x80; --more)
            letter = letter << 6 | (id[i++] & 0x3FU);
        if (letter > 0xFFFF) {
            add(0xD7C0 + (letter >> 10));
            letter = 0xDC00 + (letter & 0x3FF);
        }
        add(letter);
    }
    return hash;
}

// TradingView's table of ids hashes them as Java does, by their UTF-16 units. In an ASCII text each
// byte is one.
std::uint32_t name_hash(std::string_view id) {
    std::uint32_t hash = 0, bits = 0;
    for (unsigned char c : id) {
        hash = 31U * hash + c;
        bits |= c;
    }
    if (bits >= 0x80) hash = hash_of_units(id);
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
        bool zero = false; // does that price of a trail wrap to zero?
        const auto project_level = [&](double value) {
            // An infinite price counts like the largest number of its sign: that count
            // stops at the end of its range, or wraps past it on the rising side.
            if (std::isinf(value)) value = std::copysign(std::numeric_limits<double>::max(), value);
            if (kind != Price::Trail) return prices.exit_level(value, d > 0);
            const double counted = prices.directional(value, d > 0);
            // The price steps can wrap a huge start to zero, or to the tick below it where the count takes
            // one tick more. No start nearer than two ticks is a huge one.
            zero = (counted == 0 || counted == -tick) && std::abs(value) > 2 * tick;
            // Only a start of zero ticks runs from the call, so a wrapped zero stays at the smallest count.
            return zero && counted == 0 ? -0x1p63 * tick : counted;
        };
        Working p{kind, {}, legs.size()};
        for (const auto& leg : legs) {
            if (leg.kind != kind) continue;
            if (std::isnan(leg.level)) {
                // No number counts to zero as well: a distance without an end, which gives no start.
                if (kind == Price::Trail && !p.level) next.zero = wanted != 0;
                continue;
            }
            const std::size_t i = &leg - legs.begin();
            if (kind == Price::Trail) {
                (leg.from_opening ? next.distance : next.price) = leg.level;
                next.offset = leg.offset;
            }
            const double value = leg.from_opening ? lot.opened_at + d * leg.level : leg.level;
            if (kind == Price::Stop) fixed = d > 0 ? std::fmin(fixed, value) : std::fmax(fixed, value);
            const double candidate = project_level(value);
            // Compare working levels: a wrapped product can reverse their order.
            if (!p.level || d * (candidate - *p.level) < 0) {
                p = {kind, candidate, i};
                if (kind == Price::Trail) next.zero = zero && wanted;
            }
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
            next.zero = trail.zero;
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
                stop = {Price::Stop, p, now && leaves_name(next, stop, side, *now) ? stop.leg : start.leg};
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

void State::Names::tree(Place& place) {
    place.root = place.first;
    auto previous = none;
    for (auto i = place.first; i != none;) {
        auto node = nodes[i];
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

// The bucket for this hash. As long as there is one leaf, nobody has to ask which.
std::size_t State::Names::bucket(std::uint32_t hash) const {
    const auto end = hash % leaf_buckets;
    if (leaves.size() == 1) return end;
    return leaves[(hash / leaf_buckets) & (leaves.size() - 1)] / leaf_unit * leaf_buckets + end;
}

void State::Names::put(std::uint32_t hash, std::uint32_t entry) {
    for (;;) {
        const auto at = bucket(hash);
        auto names = buckets[at];
        if (names.add(hash, entry)) return buckets.set(at, names);
        part(hash);
    }
}

// Parts the leaf of this hash. No leaf goes by more bits than the table has places for: with so many
// a bucket has the names of one place, and they become a tree before it is full.
void State::Names::part(std::uint32_t hash) {
    const auto row = leaves[(hash / leaf_buckets) & (leaves.size() - 1)];
    const std::size_t leaf = row / leaf_unit, bits = row % leaf_unit;
    const auto step = std::size_t{1} << bits; // the rows of this leaf are so far apart
    const auto bit = leaf_buckets << bits;
    // Its other half is there before anything moves.
    const auto fresh = buckets.size() / leaf_buckets;
    while (buckets.size() < (fresh + 1) * leaf_buckets) buckets.push_back({});
    if (step == leaves.size())
        for (std::size_t i = 0; i < step; ++i) leaves.push_back(leaves[i]);
    // The names of such a tree can belong to both halves.
    const auto both = [&](std::uint32_t entry) {
        return (entry & Bucket::tree) && trees[entry ^ Bucket::tree].places <= bit;
    };
    for (std::size_t end = 0; end < leaf_buckets; ++end) {
        const auto names = buckets[leaf * leaf_buckets + end];
        Bucket half[2];
        for (std::size_t i = 0; i < Bucket::room; ++i)
            if (const auto entry = names.entry[i])
                half[(names.hash[i] & bit) && !both(entry)].add(names.hash[i], entry);
        buckets.set(leaf * leaf_buckets + end, half[0]);
        buckets.set(fresh * leaf_buckets + end, half[1]);
    }
    for (auto i = (hash / leaf_buckets) & (step - 1); i < leaves.size(); i += step)
        leaves.set(i, static_cast<std::uint32_t>(((i & step) ? fresh : leaf) * leaf_unit + bits + 1));
    // Until now such a tree has stood in the lower half. It is alone in its bucket, where all names are
    // its own.
    for (std::size_t end = 0; end < leaf_buckets && !trees.empty(); ++end) {
        const auto at = leaf * leaf_buckets + end;
        const auto entry = buckets[at].entry[0];
        if (!both(entry)) continue;
        buckets.set(at, {});
        split(entry ^ Bucket::tree, 2 * bit);
    }
}

// Splits a tree for so many places. Its entry has left its bucket, and those of its parts come there.
// It goes bit by bit: a tree rebuilt at an intermediate width determines the next split.
void State::Names::split(std::uint32_t number, std::size_t places) {
    auto place = trees[number];
    for (; place.places < places; place.places *= 2) {
        const auto bit = place.places;
        if (!((place.any ^ place.all) & bit)) continue; // even a large collision tree moves intact in constant work
        Place half[2];
        std::size_t tail[2] = {none, none};
        for (auto i = place.first; i != none;) {
            const auto node = nodes[i];
            const bool upper = (node.hash & bit) != 0;
            if (tail[upper] == none) half[upper].first = i;
            else change(tail[upper], [&](Node& row) { row.next = i; });
            tail[upper] = i;
            half[upper].include(node.hash);
            i = node.next;
        }
        for (const auto last : tail) change(last, [](Node& row) { row.next = none; });
        for (auto& one : half) {
            one.places = 2 * bit;
            if (one.size > list_size) {
                tree(one);
                auto own = number; // the lower half keeps it
                if (&one == half) {
                    trees.set(own, one);
                } else {
                    own = static_cast<std::uint32_t>(trees.size());
                    trees.push_back(one);
                }
                split(own, places);
                continue;
            }
            // Preserve visit order; subsequent list insertions precede these.
            auto order = nodes.size();
            for (auto i = one.first; i != none;) {
                auto node = nodes[i];
                node.visit = none;
                node.order = --order;
                nodes.set(i, node);
                put(node.hash, static_cast<std::uint32_t>(i + 1));
                i = node.next;
            }
        }
        return;
    }
    trees.set(number, place);
    put(place.all, Bucket::tree | number);
}

// The tree that has this hash, if there is one. Nobody splits a tree before it is asked for: only then
// does it follow the table that has grown since.
std::optional<std::uint32_t> State::Names::tree_at(std::uint32_t hash, std::size_t places) {
    if (trees.empty()) return {};
    const auto at = bucket(hash);
    auto names = buckets[at];
    for (auto& entry : names.entry) {
        if (!(entry & Bucket::tree)) continue;
        const auto number = entry ^ Bucket::tree;
        const auto place = trees[number];
        if (!place.holds(hash)) continue;
        if (place.places == places) return number;
        entry = 0;
        buckets.set(at, names);
        split(number, places);
        return tree_at(hash, places); // one of its parts can have it
    }
    return {};
}

// The ids already placed decide whether the table doubles before the next.
void State::Names::lookup(State& state) {
    if (leaves.empty()) {
        // The rows that every look needs lie in memory before all others.
        buckets.prefer(32 * 1024);
        leaves.prefer(8 * 1024);
        while (buckets.size() < leaf_buckets) buckets.push_back({});
        leaves.push_back(0);
    }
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
    const auto names = buckets[bucket(hash)];
    for (std::size_t at = 0; at < Bucket::room; ++at) {
        const auto entry = names.entry[at];
        if (!(entry & Bucket::tree)) {
            if (entry && names.hash[at] == hash && nodes.pool()->equal(nodes[entry - 1].key, name)) return entry - 1;
            continue;
        }
        const auto place = trees[entry ^ Bucket::tree];
        if (!place.holds(hash)) continue;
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
        return {};
    }
    return {};
}

void State::Names::add(State& state, std::uint32_t hash, storage::Text key, std::string_view name) {
    const auto id = nodes.size();
    if (id + 1 >= Bucket::tree) throw std::length_error("order name capacity exhausted");
    if (const auto number = tree_at(hash, state.name_places)) {
        auto place = trees[*number];
        place.include(hash);
        hang(place, id, {{}, hash, key, id}, name);
        lift(place);
        trees.set(*number, place);
        return;
    }
    nodes.push_back({{}, hash, key, id});

    // How many names has its place with this one? With fewer than 64 places they stand in several
    // buckets of the first leaf.
    const auto own = bucket(hash), leaf = own - hash % leaf_buckets;
    const auto step = std::min(state.name_places, leaf_buckets);
    const auto beside = [&](const Bucket& names, std::size_t at) {
        return names.entry[at] && !(names.entry[at] & Bucket::tree)
            && !((names.hash[at] ^ hash) & (state.name_places - 1));
    };
    std::size_t size = 1;
    for (auto at = leaf + hash % step; at < leaf + leaf_buckets; at += step) {
        const auto names = buckets[at];
        for (std::size_t i = 0; i < Bucket::room; ++i) size += beside(names, i);
    }
    if (size < tree_size || state.name_places < tree_places) {
        put(hash, static_cast<std::uint32_t>(id + 1));
        if (size >= tree_size) state.name_places *= 2;
        return;
    }
    // Too many for a list. The tree takes them in the order of the list, the youngest first.
    auto names = buckets[own];
    std::array<std::pair<std::size_t, std::size_t>, Bucket::room + 1> list; // the order and number of each
    list[0] = {id, id};
    size = 1;
    for (std::size_t i = 0; i < Bucket::room; ++i) {
        if (!beside(names, i)) continue;
        const std::size_t number = std::exchange(names.entry[i], 0) - 1;
        const auto order = nodes[number].order; // less than that of the new name
        auto at = size++;
        for (; list[at - 1].first < order; --at) list[at] = list[at - 1];
        list[at] = {order, number};
    }
    Place place;
    place.first = id;
    place.places = state.name_places;
    for (std::size_t i = 0; i < size; ++i)
        change(list[i].second, [&](Node& row) {
            row.next = i + 1 < size ? list[i + 1].second : none;
            place.include(row.hash);
        });
    tree(place);
    names.add(place.all, Bucket::tree | static_cast<std::uint32_t>(trees.size()));
    trees.push_back(place);
    buckets.set(own, names);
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
        // Its bucket gets the name last, so nothing of it is left. A leaf that was just parting stays as it
        // is: the run is over.
        state_.seen.pop_back();
        if (names.size() > at) names.nodes.pop_back();
        throw;
    }
}

// The same grid as Market::levels.
static native_matching::GridThreshold ticks_of(const Market& market) noexcept {
    return {market.levels.tick, market.levels.nearest};
}

inline std::optional<double> Machine::unseen_level(bool falls) const {
    if (!market_.unseen) return {};
    return native_matching::grid_region_threshold(*market_.unseen, /*le=*/falls, ticks_of(market_));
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
        bool empty() const { return !rows_ || rows_->empty(); }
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
    bool on_bar = false; // a price of a made bar: a lot that comes here counts the next one (held_lots_see())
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
    // Another one sends beside the calculations on this account (sends_in). Then these are the batches of its
    // orders that can trade here, as the last question for the next turn has found them.
    bool two_send = false;
    std::vector<std::uint64_t, detail::Live<std::uint64_t>> others_due;
    // The batch in which an order has its turn here. Two batches of the calculations are one as long as none of
    // these stands between them. It counts one more than the last of these ahead of it. The account's own order
    // can stand in one of these.
    std::uint64_t batch_of(const Instruction& terms) const {
        if (!two_send) return terms.batch;
        const auto next = std::lower_bound(others_due.begin(), others_due.end(), terms.batch);
        if (terms.key.number() || (next != others_due.end() && *next == terms.batch)) return other_batch(terms.batch);
        return next == others_due.begin() ? 0 : other_batch(*std::prev(next)) + 1;
    }
    // A batch of the other one, in the same count.
    std::uint64_t other_batch(std::uint64_t batch) const { return two_send ? 2 * batch : batch; }
    bool closes = false; // a close that can end with its lots has been collected
    bool held = false;   // one of its turns has found a lot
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
    // The closes of the queue, each under the opening whose lot it names. A fill that takes lots
    // goes over all orders for the closes that end with them. Two such walks cost as much as this
    // list, so the third fill here makes it and asks, as those behind it do, only the closes that
    // it names for their lots. It holds nothing of a close but its ticket, so nobody keeps it in
    // step: one that has left isn't found any more, one that came later stands behind the last
    // ticket, and each says for itself whether it ends.
    struct Named {
        Ticket opening; // 0: it says in another way which lots it takes, so every fill asks it
        Ticket place;
    };
    std::optional<storage::Rows<Named>> named;
    Ticket last_named = 0;
    std::size_t walks = 0; // those over all orders
    enum class Names { None, Listed, InVain } names = Names::None;
    // A ticket no longer says where its order stands, or the order has other words in its row. Whoever goes by a list
    // of turns makes that anew.
    bool astray = false;
    void tickets_moved() { astray = true; names = names == Names::Listed ? Names::InVain : names; }
    const PriceLeg* leg = nullptr;
    std::optional<double> paused; // the last tick where a start halted the walk
    std::optional<double> halted; // where the way has halted last on this leg, or where the leg begins
    Table<> met; // working prices crossed before the round: true for one that was run past unseen
    // The prices whose turn comes behind this round (State::run_past). Without any, no order
    // is asked about it.
    const storage::Index<>* behind = nullptr;
    std::optional<double> onward; // the way goes on from here to the tick of this price
    double toward = 0; // and to this price itself
    void goes_on(const Machine& machine, double to) {
        onward = machine.mark(to);
        toward = to;
    }
    bool departs = false; // only the stops of trails are asked, the others have had their turn here
    bool called = false; // something was called in the middle of it, and has its turn in the next one
    // Called there as well, before another took their place. A cancel gives back what they have played.
    std::vector<Order, detail::Live<Order>> replaced;
    std::vector<Ticket, detail::Live<Ticket>> corrected; // the orders there whose call has corrected an earlier one
    // The lots whose exits still wait for the look that a call there has brought them (late_look()): those of the
    // exits that were called, or all of them behind a cancel and where an order at market was taken away.
    enum class Owed { None, Called, All } owed = Owed::None;
    void owe(Owed look) { owed = std::max(owed, look); }
    // A look behind the turns of such a round. It leaves the closes alone that were called later than this ticket.
    Ticket look_at = 0;
    // The look behind an order that goes by a number, which has traded as if it had come before the calls that wait. An
    // exit at a price has the turn of its call there, also with fewer units.
    bool keeps_turns = false;
    // The trails that are orders look behind the orders of this price, as those of the exits do: at a
    // print that the walk leaves again, and on a way that halts at starts. This is the last lot that
    // stood when the price came (Lot::arrival).
    std::optional<std::uint64_t> stood;
    bool starts = false; // and one of them starts in that look
    bool at_start = false; // the way has run past something unseen, and here one of them waited for its start
    // The last ticket given before the way came to this price. The way of a younger order begins here.
    Ticket came = std::numeric_limits<Ticket>::max();
    bool takes_call = false; // the account's order joins the first round where the leg ends
    bool counted = false; // the print is short of this tick, so no order is asked here whose prices stay what they are

    bool inside() const { return leg && price != leg->to; }
    // It is a single trade, and the leg comes from the one before.
    bool jumps() const { return leg && leg->passage == Passage::Jump && !at_print(); }
    // Has that way come past the start of a trail that is still to start? A trade on the tick of the start has come
    // no farther.
    bool over_start(const Machine& machine, const Order& order) const {
        const double tick = machine.market_.tick;
        return order.price.reached(order.side, price, tick) && !order.price.reached(order.side, leg->from, tick)
            && !machine.on_tick_of(order.price, order.side, leg->to);
    }
    // No way leads up to this price, and the trails that are orders look at it behind the orders. A lot that goes
    // in this round has gone before that look.
    bool looks_later() const { return stood && (visit == Visit::Opening || jumps()); }

    // The way of every order begins at this price.
    void begins_here() { came = 0; }
    // The way has come here from that price. The way of a limit whose stop is met here, or that a fill
    // makes here, begins at this one.
    void comes_from(const Machine& machine, double origin) {
        if (chart == origin) begins_here();
        else came = machine.state_.tail;
    }
    // Does it begin here for this order? With limit_level_at_start a limit has its own level where its way
    // begins as well, and so has one that was run past unseen.
    bool begins_for(const Machine& machine, const Order& order) const {
        return order.place > came
            && (order.working_price().kind != Price::Limit
                || !(machine.market_.limit_level_at_start || met.count(order.place)));
    }
    // Has the way come to the raw price from which the level of this order counts on Market::levels? Then the
    // order crosses here. One whose way begins here only stands at this price, and so does each at a print.
    bool crosses(const Machine& machine, const Order& order) const {
        return machine.market_.levels.tick != 0 && price == order.price.level && order.place <= came
            && machine.way.falls == !order.price.reached_above(order.side);
    }
    bool at_stops = false; // a limit counts from the raw price of its stop while this round lasts
    // On a way that halts at starts the trails that are orders look behind the orders. Those that another
    // one sends beside the calculations (sends_in) start at their turns: they don't go by that word.
    void halts(const Machine& machine) {
        if (machine.halts_at_starts && machine.market_.trail_meets_at_best && !machine.sends_in())
            stood = machine.arrivals_;
    }

    // Behind a closing calculation its price is looked at once more. Where that price doesn't
    // count for what it has sent, no trail starts there that a fill hasn't started.
    bool starts_none(const Machine& machine) const {
        return visit == Visit::AfterClose && !machine.market_.trail_counts_call;
    }

    // Past its own tick, the way the price came, an extreme is as new to the trails as any point.
    void arrived_from(double origin) {
        if (visit == Visit::Extreme && (chart - origin) * (chart - price) > 0) visit = Visit::Point;
    }

    // The price that this order is asked with in ticks. One whose prices stay what they are is asked with the print
    // itself: that counts as its level does, so a print at the level always reaches it (index_tick()).
    double here(const Instruction& terms) const { return terms.as_sent ? chart : price; }
    // `beyond`: a price at the level leaves it alone. The way that leaves the level there reaches it.
    bool reached(Price due, Side side, double tick, bool beyond = false) const {
        return due.reached(side, price, tick, beyond)
            || (onward && beyond && due.reached(side, price, tick) && due.reached(side, *onward, tick, true));
    }
    // The same for a price of this order. One that goes on no tick meets the print itself. Only where both name
    // a tick, that is what counts. Any other one at Market::unseen isn't seen by the way that leaves there.
    bool reached(const Machine& machine, const Order& order, const Price& own, bool beyond = false) const {
        const auto due = machine.trigger(own, order.side, order.terms);
        const bool in_ticks = !order.terms.as_sent || (machine.on_a_tick(due.level) && machine.on_a_tick(chart));
        const double here = in_ticks ? price : chart, tick = in_ticks ? machine.market_.tick : 0;
        const auto leaves = [&] {
            const bool raw = order.terms.as_sent && !machine.on_a_tick(toward);
            return due.reached(order.side, raw ? toward : *onward, raw ? 0 : tick, true)
                && (order.terms.as_sent || due.level != machine.unseen_level(/*falls=*/*onward < here));
        };
        return due.reached(order.side, here, tick, beyond)
            || (onward && beyond && due.reached(order.side, here, tick) && leaves());
    }

    // The queue bounds cover plain orders only. A call can trade without a
    // crossing, and even a sleeping exit can have a pending trail start.
    static bool needed(const Machine& machine, double tick) {
        return machine.may_have_margin() || machine.exit_count() || machine.closes_ || machine.may_reach(tick)
            || machine.closes_idle();
    }

    // Without a working price there is no tick to find. Otherwise use
    // the same marked destination for the bounds and for the round.
    static std::optional<double> reachable_tick(const Machine& machine, double print) {
        if (machine.orders().empty() && machine.state_.at_market.empty()) {
            if (!machine.exit_count() && !machine.closes_ && !machine.closes_idle()) return {};
            return machine.mark(print);
        }
        const double tick = machine.mark(print);
        if (!needed(machine, tick)) return {};
        return tick;
    }

    void begin_move(Machine& machine, double print) {
        const double origin = leg ? leg->from : machine.state_.here;
        // From a halt on the tick of its end the way comes to nothing new.
        machine.begin_tick(print, !machine.state_.run_past.empty() && machine.on_one_tick(origin, print));
        // A step across the unseen level can run past prices without visiting them. Their turn
        // comes behind the first round here, but for a price at this very tick.
        // Remember only prices working before the first fill at this point.
        if (inside()) return;
        const auto across = [&](double from, double to) {
            const auto unseen = machine.unseen_level(/*falls=*/to < from);
            return unseen && std::min(from, to) < *unseen && std::max(from, to) > *unseen;
        };
        // An order whose prices stay what they are is seen at every level, and goes from the last price itself to
        // this print. No halt has shown that a single trade jumps over such a limit where its level counts for the
        // tick of the trade.
        const double last = halted.value_or(origin); // the others have had no turn at a halt between two ticks
        const bool ticks = across(origin, price);
        const bool jumped = jumps() && (chart != price || machine.mark(origin) == price) && machine.sends_in();
        if (!ticks && !jumped) return;
        // On the tick of that level the step has run past nothing.
        const bool falls = price < origin;
        const bool beyond = !ticks
            || !machine.on_tick_of({Price::Limit, *machine.unseen_level(falls)}, falls ? Side::Buy : Side::Sell, price);
        const double tick = machine.market_.tick, before = machine.mark(origin);
        at_start = machine.start_waits(price);
        const auto meet = [&](Ticket place, Price order, Side side, const Instruction& terms) {
            if (order.kind == Price::Market || order.kind == Price::Trail) return;
            const bool own = terms.as_sent;
            if (own ? !jumped : !ticks) return;
            const double from = own ? last : before, to = here(terms), size = own ? 0 : tick;
            const auto due = machine.trigger(order, side, terms);
            if (due.reached(side, from, size) || !due.reached(side, to, size)) return;
            if (!own && beyond && due.reached(side, to, size, true) && !machine.on_tick_of(due, side, to))
                machine.state_.run_past.insert(place);
            else if (order.kind == Price::Limit) met.insert(place);
        };
        // A close that this very price has woken slept on the way here, so the way has run past nothing of it.
        for (const auto& order : machine.orders())
            if (order.has_side() && !order.asleep() && !machine.trails_.has_moved(order.place))
                meet(order.place, order.working_price(), order.side, order.terms);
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
        if (std::exchange(starts, false) && machine.start_behind(*this)) machine.stops_to_back();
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
        // What was sent since the last print has not waited through it, nor has a child that doesn't see
        // the fill that armed it there. Any other child has met the price of that fill, and the limit
        // behind a stop the price of that stop.
        const bool newer = leg && order.place > leg->before && !order.armed
            && (!order.terms.opened || order.terms.from == From::Unseen);
        const bool jumped = leg && leg->passage == Passage::Jump
            && (newer || order.first_leg == Passage::Jump);
        if (own.kind != Price::Limit || at_print() || jumped) return chart;
        return met.count(order.place) || here == due.level ? own.level : chart;
    }

    double booking(const Machine& machine, const Order& order, Price due) const {
        if (order.terms.as_sent) return booking_as_sent(machine, order, due);
        if (due.kind != Price::Limit || at_print()) return price;
        // The way of a child that sees the trade of its entry begins there, as that of a script's exit does.
        const bool begins = machine.market_.limit_level_at_start && machine.sees_opening(order.terms).value_or(false);
        if (leg && leg->passage == Passage::Jump && order.first_leg == Passage::Jump && !begins) return leg->to;
        // A limit pays its own level if the leg crossed it or came exactly to its
        // required depth, regardless of other orders. With limit_level_at_start the tick
        // of that depth is enough: the way of an order begins at a print or at another
        // level, and these can lie anywhere in the tick. Without it an order whose way
        // begins there has crossed nothing and pays the price there. A way halts at the
        // raw price from which a level counts.
        const bool crossed = met.count(order.place) != 0
            || (machine.market_.limit_level_at_start ? machine.on_tick_of(due, order.side, price)
                                                     : order.place <= came && price == due.level);
        return crossed ? order.working_price().level : price;
    }

    // Test the working leg, not its cover: siblings can have different
    // births. Ask before arming or removing anything from the queue.
    bool eligible(const Order& order, const Eligible& born, std::optional<Ticket> cover = {}) const {
        if (order.asleep() || (behind && behind->count(order.place)) || (counted && order.terms.as_sent)) return false;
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

Ticket Machine::first_place(Ticket place) const { return round_ ? round_->first_ticket(place) : place; }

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
    // for at the end too, row by row in turn. Mostly the tickets ascend, `earlier` compares them.
    // So if it stands at neither of these two places, halving the rows ahead comes first.
    const auto search = [&](const auto& rows, bool behind, const auto& found, const auto& earlier) {
        const auto here = [&](std::size_t row, const auto& asks) {
            if (work) ++work->member_rows;
            return asks(rows[row]);
        };
        const auto last = std::min(member.row + 1, rows.size()); // 0: it has left the queue
        auto front = last, back = behind && last ? rows.size() : last;
        while (front || back > last) {
            if (front && here(--front, found)) return member.row = front;
            if (back > last && here(--back, found)) return member.row = back;
            if (front + 1 != last) continue;
            std::size_t first = 0;
            for (auto end = front; first < end;) {
                const auto middle = first + (end - first) / 2;
                if (here(middle, earlier)) first = middle + 1;
                else end = middle;
            }
            if (first < front && here(first, found)) return member.row = first;
        }
        return member.row = std::string::npos;
    };
    if (member.kind == Member::Kind::Order)
        return search(orders(), true, [&](const Order& order) { return order.joined == number; },
                      [&](const Order& order) { return order.place < number; });
    return search(lots(), false, [&](const Lot& lot) { return lot.number == member.lot; },
                  [&](const Lot& lot) { return lot.number < member.lot; });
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
void Machine::sleep_exits(Lot& lot, Ticket before, bool closes) {
    ++book_revision_;
    if (!lot.exits.empty()) ask_again(lot);
    for (auto& x : lot.exits) {
        if (x.cover >= before && (!closes || is_close(x.legs))) continue;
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

void Machine::index_names(State& state, std::size_t places) {
    // Replaying first appearances puts each split before the same new id.
    // Only a repeat after the last insertion can have split the table again.
    state.seen_at = State::Names(state.seen.pool());
    state.name_places = State::first_places;
    for (std::size_t i = 0; i < state.seen.size(); ++i) {
        state.seen_at.lookup(state);
        const auto name = state.seen[i];
        state.seen_at.add(state, name_hash(name), state.seen.rows_[i], name);
    }
    state.name_places = std::max(state.name_places, places);
}

void Machine::restore(State state) {
    index_names(state, state.name_places);
    changed_orders();
    state_ = std::move(state);
    told_ = state_.tail;
    lots_by_name_.clear();
    calls_by_name_.clear();
    holdings_ = {};
    common_ = {};
    awaited_ = 0;
    exits_ = closes_ = 0;
    arrivals_ = indexed_ = 0;
    named_ = {};
    // The next print shows its price to every running trail and counts every lot, so none of them is
    // left as new here.
    shown_ = every_lot;
    due_looks_.clear();
    trails_.clear();
    members_.clear();
    for (std::size_t i = 0; i < orders().size(); ++i) {
        const auto& order = orders()[i];
        closes_ += order.ends_with_lots();
        sleeps_ |= order.terms.from == From::Asleep;
        if (!order.close && !order.margin) awaited_ += book_units(std::abs(order.steps), market_.step);
        // Its group goes on under the number that it knows the order by.
        if (!order.joined) {
            enter(state_.orders[i], i);
            continue;
        }
        if (order.trailing()) trails_.add(order.place, i);
        if (order.team) members_[{order.team, order.joined}] = {Member::Kind::Order, 0, i};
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

// The counts of a call, an exit and an order. Of a const one they are only read.
// Of the calls only one of the account's keeps one, for the lots that open later.
template<class Wish, class Use>
static void counts_of_wish(Wish& wish, const Use& use) {
    auto steps = wish.steps();
    if (!steps) return;
    use(*steps);
    if constexpr (!std::is_const_v<Wish>) wish = QuantityIntent::counted(*steps, wish.units());
}

template<class Exit, class Use>
static void counts_of_exit(Exit& x, const Use& use) {
    const auto each_price = [&](auto& prices) {
        for (auto& price : prices) {
            use(price.steps);
            if (price.reservation) use(price.reservation->units);
            if (price.last_call) use(price.last_call->units);
        }
    };
    counts_of_wish(x.wish, use);
    use(x.plan);
    use(x.made);
    if constexpr (std::is_const_v<Exit>) {
        each_price(x.work);
    } else {
        const auto own = x.work.edit();
        each_price(own);
    }
}

template<bool reads, class Order, class Use>
static void counts_of_order(Order& order, const Use& use) {
    use(order.steps);
    use(order.lowered);
    if constexpr (!reads) use(order.spare); // what a limit has left over has no say in the unit
}

template<class Self, class Use>
void Machine::each_count(Self& self, Use use) {
    constexpr bool reads = std::is_const_v<Self>;
    auto& state = self.state_;
    for (auto& call : state.cover) counts_of_wish(call.wish, use);
    for (auto& lot : state.lots) {
        use(lot.steps);
        use(lot.size);
        for (auto& x : lot.exits) counts_of_exit(x, use);
    }
    const auto both = [&](auto& order) { counts_of_order<reads>(order, use); };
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
    // In a script alone nobody reads these, so they have no say there in the unit.
    if (!reads || self.sends_in())
        for (auto& call : self.earlier_) both(call.order);
}

void Machine::count_in(const order_action::SizeStep& unit) {
    changes_more();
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

double Market::fill_price(double start, Side side, bool limit,
                          const std::optional<double>& level) const noexcept {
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

Price Machine::counts_on_grid(Price sent, Side side) const {
    const auto grid = ticks_of(market_);
    if (!grid.tick) return on_tick(sent, side, market_.tick, grid_);
    if (sent.kind == Price::Market) return sent;
    const bool above = sent.reached_above(side);
    sent.level = level_counts().wrapped(sent.level, above);
    sent.level = native_matching::grid_region_threshold(sent.level, /*le=*/!above, grid);
    if (sent.kind != Price::StopLimit) return sent;
    sent.limit = level_counts().wrapped(sent.limit, !above);
    sent.limit = native_matching::grid_region_threshold(sent.limit, /*le=*/above, grid);
    return sent;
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

bool Machine::on_one_tick(double price, double other) const {
    const auto grid = ticks_of(market_);
    if (!native_matching::grid_active(grid.tick)) return false;
    const auto counted = [&](double raw) {
        constexpr double no_level = std::numeric_limits<double>::quiet_NaN();
        return native_matching::grid_reached_print(raw, no_level, /*le=*/way.falls == true, grid);
    };
    return counted(price) == counted(other);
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

Steps Machine::left_to_exits() const {
    return limits_ ? limits_->left_to_call(false) : std::numeric_limits<Steps>::max();
}

bool Machine::binds_exit(bool of_fill) const {
    return limits_ && limits_->binds_exit(of_fill) && limits_bind_orders();
}

bool Machine::limit_closes() const { return limits_ && limits_->closes() && binds_exit(/*of_fill=*/false); }

void Machine::wake(Order& close) {
    close.terms.from = From::NextPoint;
    close.team = join(close.terms.group, close.place);
    enter(close, orders().size() - 1);
}

bool Machine::wake_sleepers(const Scope& at, Passage first_leg, Ticket look) {
    if (binds_exit(/*of_fill=*/false)) return false;
    sleeps_ = false;
    bool woken = false;
    for (auto& order : state_.orders) {
        if (order.terms.from != From::Asleep) continue;
        sleeps_ = true;
        each_lot(at, [&](std::size_t, const Lot& lot) {
            if (!order.close->takes(lot)) return true;
            wake(order);
            order.first_leg = first_leg;
            trails_.goes_back(look, order);
            woken = true;
            return false;
        });
    }
    if (woken) way.woken = way.to;
    return woken;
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

void Machine::update(const Due& due, Steps direction, const Order* trades) {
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
    // It goes with what the calculations on its account send, and behind what another has sent before.
    call->terms.batch = std::max(newest_batch(trades), sends_in());
    // A fill records one shortage, without spending or splitting it.
    call->place = ++state_.tail;
    orders.emplace_back(std::move(*call));
}

// An order of the account has its turn with the newest batch that waits when it is made, as one of its orders. Is that
// batch one order by itself, with the number of its call, then so is the account's order, behind it. The driver gives
// that number to no later order (NativeExecutionConsumer::number_next). If nothing waits, it goes ahead of all others.
std::uint64_t Machine::newest_batch(const Order* trades) const {
    std::uint64_t batch = newest_alone(trades ? trades->terms.key.number() : 0);
    bool alone = batch != 0;
    for (const auto& order : orders()) {
        const auto& terms = order.terms;
        if (terms.batch < batch) continue;
        alone = terms.batch && terms.batch == terms.call && (alone || terms.batch > batch);
        batch = terms.batch;
    }
    return batch + alone;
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

// Is money missing at this look, or does a call still wait that was found after a lot?
bool Machine::finds_call(const Due& due, Steps position) const {
    if (!position || !due.steps) return false;
    if (due.sent) return call_for(due, position).has_value();
    return std::any_of(first_possible_call(), orders().end(),
                       [](const Order& order) { return order.margin && awaiting_number(order); });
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

void Machine::booked(const Booked& lot, const Order& trades) {
    // A fill can take the last lot before opening another. In between
    // there is no book to cap a new order against. A covered fill also
    // leaves the quantity of an earlier order alone.
    const auto due = money_->booked(lot, waiting());
    update(due, lot.steps, &trades);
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
    // A stopped call takes its number even with no unit left to keep (recorded).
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
    // Under ANY a call that a limit stops keeps its units of each lot, also beside the close of that limit.
    const bool keeps = !due.highest && limits_ && !limits_->left_to_call(/*of_account=*/true);
    // Otherwise none is made where a limit leaves it no units, and none beside the close of a limit. A count that is
    // due has been found by this look, whether the program has heard of it or not.
    const bool stopped = !keeps && (due.close
        || (due.highest && limits_ && !limits_->left_to_call(limits_->due().empty())));
    // Every look at which money is missing, or at which a call found after a lot still waits, takes
    // the next number, made or not. A call that is made takes its number with its name, and that also
    // happens at its own turn, where nobody looks. A call that a limit holds back is never made, so
    // the look has to spend its number.
    if (stopped && finds_call(due, position)) ++state_.margin_calls;
    check_due(due);
    // Nothing held, or a new shortage, takes the waiting call away: a later one is a new call, with
    // a new place and the next number. It is made at every halt's look, also after a recovery.
    if (!position || due.sent || stopped) withdraw_call();
    if (position && !stopped && due.steps) update(due, position);
    if (position && !stopped) issue_waiting_call();
    if (due.close) replace_call(*due.close);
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
    if (!binds_exit(/*of_fill=*/false)) return;
    for (auto& own : state_.orders)
        if (own.closes_at_price() && own.has_side()) put_to_sleep(own);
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
        const bool closes = call.close.has_value();
        if (closes) {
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
        round.later.back().account = closes;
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
    own.edge(due.reached_above(order.side), index_tick(due, order.side, order.terms.as_sent));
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
    const double tick = index_tick(due, order.side, order.terms.as_sent);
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
        if (!standing_.ticks.holds(tick, tick)) {
            const auto slot = standing_.first_due(tick);
            assert(slot == due_from(0, price));
            return slot;
        }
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

// Closes that have yet to meet their lots do so on a quiet way as they stand in the queue. Have
// their batches their turns in that order? A number that names a batch can be lower than one ahead.
template<class Closes, class Orders>
static bool meet_in_turn(const Closes& met, const Orders& orders) {
    for (std::size_t i = 1; i < met.size(); ++i)
        if (orders[met[i].slot].terms.batch < orders[met[i - 1].slot].terms.batch) return false;
    return true;
}

bool Machine::quiet(double low, double high, bool meet) {
    // Mostly no batch stands behind a later one, and then nobody has to ask the closes.
    const auto met = [&] {
        return !unmet() || (meet && (standing_.ascending || meet_in_turn(standing_.met, orders())));
    };
    auto& band = standing_.band;
    if (!state_.at_market.empty() || closes_idle()) { // each has its turn at the next price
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
            return met();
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
    return met();
}

// Without a tick a price is what it is.
void Machine::cut_band(bool up, double ticks) {
    const double tick = market_.tick;
    const double price = tick == 0 ? ticks : (ticks + (up ? -band_gap_ : band_gap_)) * tick;
    standing_.band->edge(up, price);
    standing_.band->turns.edge(up, price);
}

std::optional<Band> Machine::cut_band(const Price& due, Side side, bool as_sent) {
    if (!has_level(due)) return {};
    const bool up = due.reached_above(side);
    const double tick = index_tick(due, side, as_sent);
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
        if (!order.has_side()) return;
        const double best = order.price.level;
        const bool beyond = order.price.reached_above(order.side);
        // One that starts at its very level has that number for its best price as it was sent. A look at the same price
        // can count this tick as another number, better in the last bit. So until then that price isn't quiet.
        if (best_after(best, best, order.side) != best) band.edge(beyond, best);
        else moves_beyond(best, beyond);
        if (!order.start_ahead) return;
        // The way has to be seen at that start, from either side.
        const bool up = start_of(order, /*falls=*/false) >= price;
        cut_band(up, index(start_of(order, !up)));
        band.sided = true;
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
            // One that a limit binds falls asleep as it meets them (take_side()).
            if (!side || order.price.kind == Price::Trail || binds_exit(/*of_fill=*/true)) return shut();
            const auto met = counts_from(order.sent, *side, order.terms, true);
            const auto at = cut_band(order.armed ? met.behind_stop() : met, *side, order.terms.as_sent);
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
            if (trail.shows_zero()) return shut();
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
    if (calculates) earlier_.clear();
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
    bool seen = false;
    each_named(scope.id, [&](std::size_t place, const Lot& lot) {
        if (!round_) { // in one they have their turns before it
            // The order itself comes only behind this, and what is taken back then stands as it did before the call.
            if (!lot.exits.empty()) changes_more();
            sleep_exits(state_.lots[place]);
        }
        held = wrapped_sum(held, lot.steps);
        seen |= lot.seen;
        ++count;
    });
    // An accepted close that names an id looks it up at the call.
    if (count && !scope.id.empty()) remember_held(scope.id, seen);
    return {held, count};
}

Machine::Quote Machine::closing(Instruction terms, Scope scope, QuantityIntent wish) {
    check_reduction(terms, wish);
    terms.group.kind = Group::None;
    const auto [held, count] = prepare_close(scope);
    const auto side = held > 0 ? Side::Sell : Side::Buy;
    // In a round it isn't known yet which lots the orders before it will leave.
    if (!held || (!round_ && book().size() < count))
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

    // Has it ended, so that no lot behind has a say any more?
    bool ended() const { return change && !goes_on; }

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
    // An opening only asks whether there is a lot that it may take.
    const auto decided = [&] { return end ? end->ended() : flow && available != 0; };
    for (std::size_t i = 0; i < lots.size() && !decided(); ++i) {
        const auto& lot = lots[i];
        if (!includes(lot)) continue;
        const double units = quantity(i);
        if (!(units > 0) || !std::isfinite(units)) return Status::InvalidBook;
        const auto size = std::abs(lot.steps);
        if (size > std::numeric_limits<Steps>::max() - available)
            throw StepCountOverflow(book_units(available, unit));
        available += size;
        if (end) end->meet(size, asked.lot(i), units, unit);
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
        other_side(closing_side().value_or(Side::Sell)),
        [&](const Lot& lot) { return !first || first(lot); }, quantity, market_.step, step, tolerance, asked);
    if (status == Status::Applied) size_up(quote, signed_change);
    return status;
}

void Machine::play(const Order& order, Side side, Steps steps, Ticket owner, Ticket sleeps) {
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
        if (found != state_.lots.end() && found->arrival) sleep_exits(*found, sleeps, order.close ? true : false);
    });
    if (clean < book.size())
        common_.row -= book.close_up(common_.row, common_.row + common_.count);
    if (rest) book.push_back({order.terms.lot_id, sign(side) * rest, 0, rest < 0});
}

// The orders that wait, and those whose place a later call has taken while what they have played stays in the book. One
// that goes by a number is none of them.
std::vector<Machine::CallRow, detail::Live<Machine::CallRow>> Machine::orders_called() {
    std::vector<CallRow, detail::Live<CallRow>> rows;
    // `many`: so many of earlier_ came before it. The last of its id among them is the one whose place it has taken.
    const auto add = [&](Order& order, std::size_t many, bool gone = false) {
        if (order.margin || order.terms.key.number()) return;
        if (!sends_in() || called_here(order.place)) many = 0;
        while (many && earlier_[many - 1].order.terms.key != order.terms.key) --many;
        const auto* const before = many ? &earlier_[many - 1] : nullptr;
        rows.push_back({before ? CallTime{before->until, many} : CallTime{called_at(order)}, &order,
                        before && before->corrected ? &before->order : nullptr, gone});
    };
    for (auto& order : state_.orders) add(order, earlier_.size());
    for (auto* round = round_; round; round = round->outer) {
        for (auto* list : {&round->turn, &round->later})
            for (auto& due : *list)
                if (due.waits() && !due.exit) add(due.order, earlier_.size());
        for (auto& order : round->replaced) add(order, 0, true);
    }
    // One that was corrected counts as long as the order waits that has corrected it.
    for (auto i = sends_in() ? earlier_.size() : 0; i--;) {
        auto& call = earlier_[i];
        const auto corrects = [&](const CallRow& row) { return row.first == &call.order; };
        if (!call.corrected || std::any_of(rows.begin(), rows.end(), corrects)) add(call.order, i, true);
    }
    return rows;
}

// These, and each market exit that waits, in the order of the calls. `spent`: also each close of this calculation that
// a later call has left without units, for all that it asked for. What it has taken of its lot stays in the book.
template<class Each>
void Machine::each_called(const Each& each, bool spent) {
    auto rows = orders_called();
    if (exits_)
        for (const auto& lot : lots())
            for (const auto& x : lot.exits) {
                if (is_account_call(x.terms)) continue;
                const auto add = [&](Steps steps) {
                    rows.push_back({{x.cover}, nullptr, nullptr, false, &lot, &x, steps});
                };
                if (spent && is_close(x.legs) && x.cover > before_calculation_ && (x.asleep || !x.made)) add(x.plan);
                if (x.asleep) continue;
                // It stands where its call does, also one that was made anew or for a new lot.
                for (const auto& price : x.work)
                    if (price.kind == Price::Market && price.steps) add(price.steps);
            }
    std::sort(rows.begin(), rows.end(), [](const CallRow& a, const CallRow& b) { return a.at < b.at; });
    for (const auto& row : rows) each(row);
}

std::pair<Side, Steps> Machine::as_played(const CallRow& call) {
    const auto& order = *call.order;
    return call.first ? as_trade(difference(order.steps, call.first->steps)) : std::pair(order.side, order.steps);
}

Ticket Machine::first_called(const Order& order) const {
    const auto same = [&](const Earlier& call) { return call.order.terms.key == order.terms.key; };
    const auto first = std::find_if(earlier_.begin(), earlier_.end(), same);
    return called_at(first == earlier_.end() || called_here(order.place) ? order : first->order);
}

bool Machine::takes_turn(const CallRow& call) {
    if (!call.first) return false;
    auto& order = *call.order;
    const bool same = order.steps == call.first->steps;
    if (same ? called_at(order) == called_at(*call.first) : called_at(order) >= call.at.ticket) return false;
    order.began = same ? called_at(*call.first) : call.at.ticket;
    return !call.gone;
}

// A stop-limit or a trail that has a new ticket there is still the order that it was.
bool Machine::called_here(Ticket place) const {
    if (!round_ || place <= round_->through) return false;
    const auto first = round_->first_ticket(place);
    return !first || first > round_->through;
}

bool Machine::called_here() const {
    if (!round_ || !round_->called) return false;
    const auto waits = [&](const Order& order) { return !order.terms.key.number() && called_here(order.place); };
    // Those at the back of the queue came last.
    for (auto slot = orders().size(); slot--;) {
        const auto& order = orders()[slot];
        if (waits(order)) return true;
        if (!order.terms.key.number() && order.place <= round_->through) break;
    }
    for (const auto* list : {&round_->turn, &round_->later})
        for (const auto& due : *list)
            if (due.waits() && !due.exit && waits(due.order)) return true;
    return false;
}

bool Machine::follows(const Order& order) const {
    if (!called_here()) return false;
    // A market order that was called there itself: whatever was called behind it has counted on it. An exit can have
    // its ticket from there although its call is an older one, and the account's order has it without a call.
    if (order.margin || order.price.kind != Price::Market || !called_here(order.place)) return true;
    return std::any_of(round_->turn.begin(), round_->turn.end(),
                       [&](const Queued& row) { return &row.order == &order && row.exit; });
}

void Machine::count_here(const std::string& close) {
    reset_book();
    play_waiting([&](const Instruction& call) { return !close.empty() && call.key == close; });
}

void Machine::goes_behind(Order& order) {
    const auto old = order.place;
    if (!order.began) order.began = old;
    changed_orders();
    order.place = ++state_.tail;
    for (auto* round = round_; round; round = round->outer) round->moved(old, order.place);
    tickets_moved();
    requeued(old, order.place);
}

void Machine::play_calls(const detail::Borrowed<bool(const Order&)>& stays) {
    struct Row {
        Ticket place;
        Order* order;
        const Cover* exit = nullptr;
        bool gone = false; // the order was replaced, only its play is left
    };
    std::vector<Row, detail::Live<Row>> rows;
    for (auto& order : state_.orders)
        if (!order.margin && !order.terms.key.number() && called_here(order.place))
            rows.push_back({called_at(order), &order});
    for (auto& order : round_->replaced) rows.push_back({called_at(order), &order, nullptr, true});
    for (const auto& call : cover())
        if (!is_account_call(call.terms) && called_here(call.number)) rows.push_back({call.number, nullptr, &call});
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.place < b.place; });
    reset_book();
    Round round{match_, mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    Ticket last = 0; // the turn of a close that was called before
    for (const auto& row : rows) {
        if (auto* const order = row.order) {
            // On a lot that has opened behind the call the close has a younger ticket. What was called later has its
            // turn behind that one, too.
            const bool market = order->price.kind == Price::Market;
            if (!row.gone && market && order->place < last) goes_behind(*order);
            if ((row.gone || stays(*order)) && market && order->steps)
                play(*order, order->side, order->steps, 0, row.place);
            continue;
        }
        // It gets the units that a call would get now, and keeps its turn if they are the same. Only one at a price
        // that a close before it has put to sleep waits for the fill of that close.
        const bool closes = is_close(row.exit->legs);
        round.look_at = closes ? row.place : 0;
        for (const auto next : ranked(row.exit->scope)) {
            auto& lot = state_.lots[next.index];
            for (const auto& x : lot.exits) {
                if (x.cover != row.place) continue;
                if (closes || !x.asleep) review(lot, round, round.price, x.number);
                break;
            }
            for (const auto& x : lot.exits)
                if (closes && x.cover == row.place && !x.work.empty()) last = std::max(last, x.work.front().place);
        }
    }
}

// What is gone of the limit on the position at a call that finds so many units on its side: how far they and the older
// order are apart, which is the one that this call corrects.
static Steps spent_of_limit(Steps on_side, Steps older) {
    return on_side < 0 ? 0 : std::abs(difference(on_side, older));
}

void Machine::trade_first(const detail::Borrowed<bool()>& trade,
                          const detail::Borrowed<bool(const Order&)>& for_all, const Order* here,
                          const detail::Borrowed<Steps(const Order&)>& own) {
    const auto against = [](Side side, Steps position) { return std::max<Steps>(0, -along(side, position)); };
    // An entry that was called twice in the middle of a round has its own units alone: the first call has closed what
    // stands against it.
    const auto corrected = [&](const CallRow& call) {
        for (const auto* round = round_; round; round = round->outer)
            if (std::count(round->corrected.begin(), round->corrected.end(), called_at(*call.order))) return true;
        return false;
    };
    struct Seen {
        CallTime at;
        Steps units; // that stood against the order
        Steps spent; // of the limit on the position, see quote()
    };
    const auto look_at = [&](const CallRow& call, Steps position) -> Seen {
        const Steps on_side = along(call.order->side, position);
        if (corrected(call)) return {call.at, 0, std::abs(on_side)};
        return {call.at, std::max<Steps>(0, -on_side), spent_of_limit(on_side, call.first ? call.first->called() : 0)};
    };
    std::vector<Ticket, detail::Live<Ticket>> twice; // the closes that their calculation has called twice
    // Each order that waits, with the position as the calls ahead of it leave it. `look` can give
    // the order another size.
    const auto each = [&](const auto& look, bool spent = false) {
        Steps position = held();
        bool older = true;
        each_called([&](const CallRow& call) {
            const auto place = call.at.ticket;
            const bool called = called_here(place);
            if (here && !called) return;
            // What was called in the middle of the round hasn't counted on the older calls.
            if (called && std::exchange(older, false)) position = held();
            const auto* const order = call.order;
            if (order) look(call, position);
            if (order && order->price.kind != Price::Market) return;
            auto [side, steps] = order ? as_played(call) : std::pair(exit_side(*call.lot), call.steps);
            // A close takes at most what is there.
            if (!order || (order->close && !call.first)) steps = std::min(steps, against(side, position));
            if (spent && !order && steps > 0 && called_twice(*call.lot, place)) twice.push_back(place);
            position += along(side, steps);
        }, spent);
    };
    std::vector<Seen, detail::Live<Seen>> seen;
    each([&](const CallRow& call, Steps position) { seen.push_back(look_at(call, position)); }, /*spent=*/!here);
    // An exit of an entry can close units for which a close of the same entry was called.
    const Name entry = here && here->close && here->price.kind != Price::Market ? here->close->id : Name{};
    const Steps before = held();
    if (!trade()) return;
    const Steps taken = std::abs(held() - before);
    // The part of an entry that closes follows what stands against it, and what the limit leaves for its own units
    // follows what is there of it. One whose place is taken has just been called, so what stood there is what it
    // closes.
    const auto follow = [&](const CallRow& call, const Seen& stood, Steps position) {
        auto& entry = *call.order;
        const auto stands = look_at(call, position);
        const auto lacks = [&] { return std::min<Steps>(0, entry.spare); };
        const Steps lacked = lacks(), change = stands.units - stood.units;
        const Steps opens = own && !call.gone ? own(entry) + lacked : 0;
        entry.steps += own ? std::max(change, std::min<Steps>(0, difference(opens, entry.steps))) : change;
        if (entry.spare != all_there_is) entry.spare = difference(entry.spare, stands.spent - stood.spent);
        entry.steps += lacks() - lacked;
    };
    if (!here && taken && closes_wait()) {
        return call_again([&](const CallRow& call, Steps position) {
            const auto found = std::lower_bound(seen.begin(), seen.end(), call.at,
                                                [](const Seen& one, const CallTime& at) { return one.at < at; });
            if (found != seen.end() && found->at == call.at) follow(call, *found, position);
        }, [&](Ticket close) { return std::count(twice.begin(), twice.end(), close) != 0; });
    }
    auto row = seen.cbegin();
    bool waits = false; // one of them at market, for which the exits of its lots sleep
    bool moved = false; // one of them has another turn
    each([&](const CallRow& call, Steps position) {
        auto& order = *call.order;
        waits |= order.price.kind == Price::Market;
        while (row != seen.cend() && row->at < call.at) ++row;
        if (row == seen.cend() || !(row->at == call.at)) return;
        if (order.close.enters()) {
            follow(call, *row, position);
        } else if (order.close && order.price.kind == Price::Market) {
            // One that names no entry takes the lots on the side that they have now.
            const bool any = order.close->id.empty();
            if (any) order.side = closing_side().value_or(order.side);
            // What is held now, as far as the calls ahead of it leave it.
            const Steps there = std::min(against(order.side, held()), against(order.side, position));
            order.steps = any && for_all(order) ? there : std::min(order.steps, there);
            // The exit's units are no longer the close's, as far as the entry has no others.
            if (!entry.empty() && order.close->id == entry)
                order.steps -= std::min(taken, std::max<Steps>(0, order.steps - held_by(order)));
            // A call that finds nothing leaves the earlier one as it was.
            if (!order.steps && call.first) order.steps = call.first->steps;
        }
        moved |= takes_turn(call);
    });
    if (!here && taken && (moved || (waits && exits_)) && !account_waits()) call_again();
}

void Machine::note(Stood& stood) const {
    stood.orders.clear();
    stood.calls.clear();
    stood.lots.clear();
    stood.groups.clear();
    // Only the group that has the name now. An older one under it can still have members.
    const auto name = [&](const Instruction& terms, Ticket team) {
        if (team && state_.groups.find(group_key(terms.group)) == std::optional{team})
            stood.groups.push_back({terms.group, team});
    };
    for (const auto& order : orders()) {
        if (order.terms.key.number()) continue;
        stood.orders.push_back(order);
        name(order.terms, order.team);
    }
    for (const auto& call : cover()) stood.calls.push_back(call);
    for (const auto& lot : lots()) {
        if (lot.exits.empty()) continue;
        stood.lots.push_back({lot.number, lot.exits, lot.spent});
        for (const auto& x : lot.exits) name(x.terms, x.team);
    }
    stood.step = market_.step;
}

// The orders of the account and then its calls, as they stand in their lists.
template<class Visit>
static void each_of_account(const Machine& machine, OrderQueue::const_iterator first, Visit visit) {
    for (; first != machine.orders().end(); ++first)
        if (first->margin) visit(first->place);
    for (const auto& call : machine.cover())
        if (is_account_call(call.terms)) visit(call.number);
}

void Machine::begin_changes(Changes& changes) const {
    changes.steps.clear();
    changes.levels.clear();
    changes.prices.clear();
    changes.orders.clear();
    changes.added.clear();
    changes.unit = market_.step;
    changes.whole = false;
    changes.account.clear();
    each_of_account(*this, first_possible_call(), [&](Ticket own) { changes.account.push_back(own); });
    changes.names = state_.seen.size();
    changes.places = state_.name_places;
    changes.margin_calls = state_.margin_calls;
}

bool Machine::account_as(const Changes& changes) const {
    std::size_t count = 0;
    bool same = true;
    each_of_account(*this, first_possible_call(), [&](Ticket own) {
        same = same && count < changes.account.size() && changes.account[count] == own;
        ++count;
    });
    return same && count == changes.account.size();
}

bool Machine::account_close_waits() const {
    if (std::any_of(first_possible_call(), orders().end(), [](const Order& o) { return o.margin && o.close; })) return true;
    for (const auto* round = round_; round; round = round->outer)
        for (const auto* rows : {&round->turn, &round->later, &round->calls})
            if (std::any_of(rows->begin(), rows->end(), [](const Queued& row) { return row.account && row.waits(); }))
                return true;
    return false;
}

Machine::Changes::Renewal::Renewal(const Order& order, bool moves) noexcept
    : steps(order.steps), lowered(order.lowered), spare(order.spare), sent(order.sent),
      batch(order.terms.batch), call(order.terms.call), opened(order.terms.opened), rank(order.terms.rank),
      highest(order.terms.highest), subgroup(order.terms.group.subgroup), ticks_through(order.terms.ticks_through),
      from(order.terms.from), side(order.side), funding(order.terms.funding), once_per_lot(order.terms.once_per_lot),
      account_call(order.terms.account_call), as_sent(order.terms.as_sent) {
    if (moves) moved = Moved{order.price, order.first_leg, order.armed, order.start_ahead, order.no_side};
}

void Machine::Changes::Renewal::restore(Order& order, Ticket before) const noexcept {
    auto& terms = order.terms;
    terms.batch = batch;
    terms.call = call;
    terms.opened = opened;
    terms.rank = rank;
    terms.highest = highest;
    terms.group.subgroup = subgroup;
    terms.ticks_through = ticks_through;
    terms.from = from;
    terms.funding = funding;
    terms.once_per_lot = once_per_lot;
    terms.account_call = account_call;
    terms.as_sent = as_sent;
    order.side = side;
    order.steps = steps;
    order.lowered = lowered;
    order.spare = spare;
    order.sent = sent;
    // One that kept its place goes on as prices have left it since then.
    if (!moved) return;
    order.place = before;
    order.price = moved->price;
    order.first_leg = moved->first_leg;
    order.armed = moved->armed;
    order.start_ahead = moved->start_ahead;
    order.no_side = moved->no_side;
}

void Machine::take_back(const Changes& changes, std::size_t index) {
    const auto& step = changes.steps[index];
    if (step.order) {
        const auto slot = std::find_if(state_.orders.begin(), state_.orders.end(),
                                       [&](const Order& order) { return order.place == step.now; });
        assert(slot != state_.orders.end());
        auto& order = *slot;
        auto old = changes.orders[step.levels];
        // An order that has come since then can have given the book another unit.
        if (changes.unit != market_.step)
            counts_of_order</*reads=*/false>(old, [&](Steps& steps) { steps = recount(steps, changes.unit, market_.step); });
        assert(step.moved == old.moved.has_value());
        old.restore(order, step.before);
        return;
    }
    const auto standing = std::find_if(state_.cover.begin(), state_.cover.end(),
                                       [&](const Cover& call) { return call.number == step.now; });
    assert(standing != state_.cover.end());
    auto& call = *standing;
    call.number = step.before;
    if (step.moved) {
        auto level = changes.levels.begin() + static_cast<std::ptrdiff_t>(step.levels);
        for (auto& leg : call.legs.edit()) leg.level = *level++;
    }
    auto price = changes.prices.begin() + static_cast<std::ptrdiff_t>(step.prices);
    each_named(call.scope.id, [&](std::size_t place, const Lot&) {
        for (auto& x : state_.lots[place].exits) {
            if (x.cover != step.now) continue;
            x.cover = step.before;
            if (!step.moved) continue;
            x.legs = call.legs;
            for (auto& order : x.work.edit()) {
                order.place = price->place;
                order.level = price->level;
                order.leg = price->leg;
                order.first_leg = price->first_leg;
                ++price;
                order.client_terms = x.legs[order.leg].client_terms;
                // As the call had left them (as_called()).
                if (order.reservation) order.reservation = order.last_call = Grant{order.level, order.steps, order.client_terms};
            }
        }
    });
    assert(!step.moved || price == (index + 1 < changes.steps.size()
        ? changes.prices.begin() + static_cast<std::ptrdiff_t>(changes.steps[index + 1].prices) : changes.prices.end()));
}

void Machine::put_back(const Stood& stood) {
    if (!state_.at_market.empty()) write_out();
    // An order that has come since then can have given the book another unit.
    const bool recounts = stood.step != market_.step;
    const auto in_its_unit = [&](Steps& steps) { steps = recount(steps, stood.step, market_.step); };
    const auto leaves = [&](const Instruction& terms, Ticket team, Ticket number) {
        if (!team) return;
        members_.erase(std::pair{team, number});
        state_.groups.erase(group_key(terms.group));
    };
    for (const auto& order : orders())
        if (!order.terms.key.number()) leaves(order.terms, order.team, order.joined);
    state_.orders.erase_if(0, [](const Order& order, std::size_t) { return !order.terms.key.number(); });
    for (auto order : stood.orders) {
        if (recounts) counts_of_order</*reads=*/false>(order, in_its_unit);
        if (!order.close && !order.margin) awaited_ += book_units(std::abs(order.steps), market_.step);
        state_.orders.emplace_back(std::move(order));
    }
    state_.orders.sort_by_place();
    state_.cover.clear();
    for (auto call : stood.calls) {
        if (recounts) counts_of_wish(call.wish, in_its_unit);
        state_.cover.push_back(std::move(call));
    }
    calls_by_name_.clear();
    new_exit_key();
    exits_ = 0;
    auto next = stood.lots.begin();
    for (auto& lot : state_.lots) {
        for (const auto& x : lot.exits) leaves(x.terms, x.team, x.number);
        if (next == stood.lots.end() || next->lot != lot.number) {
            lot.exits.clear();
            lot.spent = {};
            continue;
        }
        lot.exits = next->exits;
        if (recounts)
            for (auto& x : lot.exits) counts_of_exit(x, in_its_unit);
        lot.spent = next->spent;
        exits_ += lot.exits.size();
        ++next;
    }
    assert(next == stood.lots.end());
    // Each group has its name again, and then its members.
    for (const auto& [group, team] : stood.groups) state_.groups.claim(group_key(group), team);
    ++names_;
}

void Machine::gone_back(const Changes& changes) {
    if (!state_.at_market.empty()) write_out();
    if (!changes.added.empty()) {
        state_.orders.erase_if(0, [&](const Order& order, std::size_t) {
            return std::binary_search(changes.added.begin(), changes.added.end(), order.place);
        });
    }
    if (!changes.orders.empty()) state_.orders.sort_by_place();
    closes_ = 0;
    for (std::size_t slot = 0; slot < orders().size(); ++slot) {
        const auto& order = orders()[slot];
        closes_ += order.ends_with_lots();
        if (order.trailing()) trails_.add(order.place, slot);
        if (order.team) members_[{order.team, order.joined}] = {Member::Kind::Order, 0, slot};
    }
    for (auto& lot : state_.lots) {
        for (const auto& x : lot.exits) enter(lot, x);
        if (!lot.exits.empty()) ask_again(lot);
    }
    if (state_.seen.size() != changes.names || state_.name_places != changes.places) {
        while (state_.seen.size() > changes.names) state_.seen.pop_back();
        index_names(state_, changes.places);
    }
    named_ = {};
    known_ = {};
    state_.margin_calls = changes.margin_calls;
    earlier_.clear();
    ++legs_left_;
    ++book_revision_; // an exit can have more units than it had, so this is no loss
    changed_orders();
    tickets_moved();
    reset_book();
}

void Machine::call_anew(double price, bool looked, const detail::Borrowed<void()>& calls) {
    const Ticket before = state_.tail;
    {
        // They are calls of a calculation, whatever is on here.
        struct Beside {
            Machine& machine;
            Round* const round;
            const double here;
            ~Beside() {
                machine.round_ = round;
                machine.state_.here = here;
            }
        } beside{*this, std::exchange(round_, nullptr), std::exchange(state_.here, price)};
        if (beside.round && !closes_wait()) {
            // A fill in a round leaves the projected book as the calculation has left it. Closes that wait have
            // played into it anew behind this one (trade_first).
            reset_book();
            play_waiting();
        }
        calls();
        if (looked && exits_) {
            // As closing_look(), for the exits that have come with these calls. All others have seen this price.
            stands(mark(price), 0, !market_.trail_counts_call);
            Round round{match_, mark(price), price, From::NextPoint, Visit::AfterClose};
            for (auto& lot : state_.lots)
                for (std::size_t i = 0; i < lot.exits.size(); ++i) {
                    auto& x = lot.exits[i];
                    if (x.trail.place > before && (x.trail.best || market_.trail_counts_call))
                        advance(lot, x, round, price);
                }
        }
    }
    if (!round_) return;
    // Whoever has the turn here asks for what has waited since before its round.
    const auto waits = [&](Ticket place) {
        for (auto* round = round_; place > before && round; round = round->outer)
            if (place > round->through) round->tickets.set(place, round->through);
    };
    for (const auto& order : orders())
        if (!order.terms.key.number()) waits(order.place);
    for (const auto& call : cover()) waits(call.number);
    for (const auto& lot : lots())
        for (const auto& x : lot.exits) {
            waits(x.cover);
            for (const auto& own : x.work) waits(own.place);
        }
    tickets_moved();
}

bool Machine::account_waits() const {
    return std::any_of(cover().begin(), cover().end(), [](const Cover& call) { return is_account_call(call.terms); })
        || std::any_of(orders().begin(), orders().end(), [](const Order& order) { return order.margin; });
}

bool Machine::closes_wait() const {
    return exits_ && !account_waits() && std::any_of(lots().begin(), lots().end(), [](const Lot& lot) {
        return std::any_of(lot.exits.begin(), lot.exits.end(), [](const Exit& x) { return is_close(x.legs); });
    });
}

bool Machine::called_twice(const Lot& lot, Ticket close) {
    const auto closes = [&](const Exit& x) { return is_close(x.legs) && x.cover >= close; };
    return std::count_if(lot.exits.begin(), lot.exits.end(), closes) == 1
        && !std::find_if(lot.exits.begin(), lot.exits.end(), closes)->made;
}

void Machine::call_again(const detail::Borrowed<void(const CallRow&, Steps)>& follow,
                         const detail::Borrowed<bool(Ticket)>& twice) {
    struct Row {
        CallRow call;        // its order, or the exit of a call on one lot:
        std::size_t lot = 0;
        Ticket exit = 0;
        bool again = false; // the second call of this close
        bool turn = false;  // only the turn, which this order has from an earlier call
    };
    std::vector<Row, detail::Live<Row>> rows;
    for (const auto& call : orders_called()) {
        rows.push_back({call});
        const auto turn = called_at(*call.order);
        if (!call.gone && turn < call.at.ticket) rows.push_back({{{turn}, call.order}, 0, 0, false, true});
    }
    // A call goes from lot to lot as it did, and then to those that have come since. The numbers of its exits tell
    // that. An exit at a price that sleeps isn't called again, and neither is a close that a later calculation has put
    // to sleep: the look of the call that did it asks for it, too.
    for (std::size_t i = 0; i < lots().size(); ++i)
        for (const auto& x : lots()[i].exits) {
            if (x.asleep && !(is_close(x.legs) && x.cover > before_calculation_)) continue;
            rows.push_back({{{x.cover}}, i, x.number});
            if (twice && twice(x.cover)) rows.push_back({{{x.cover}}, i, x.number, true});
        }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return std::tie(a.call.at, a.again, a.exit) < std::tie(b.call.at, b.again, b.exit);
    });
    reset_book();
    Round round{match_, mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    round.keeps_turns = true;
    int since = 0; // the calculation that began last, or the middle of the round
    Ticket last = 0; // the youngest turn of the calls so far
    const auto against = [&](Side side) { return std::max<Steps>(0, -along(side, projected())); };
    bool moved = false; // one of them has another turn
    for (const auto& row : rows) {
        const auto& call = row.call;
        const Ticket place = call.at.next();
        // What was called there hasn't counted on the older calls.
        const int now = called_here(call.at.ticket) ? 2 : place > before_calculation_;
        if (std::exchange(since, now) != now) reset_book();
        if (auto* const order = call.order) {
            if (follow && !row.turn && order->close.enters()) follow(call, projected());
            moved |= !row.turn && takes_turn(call);
            if (order->price.kind != Price::Market) continue;
            if (!call.gone && called_at(*order) >= call.at.ticket) {
                if (order->place < last) goes_behind(*order);
                last = order->place;
            }
            if (row.turn) continue;
            const auto [side, steps] = as_played(call);
            if (steps) play(*order, side, steps, 0, place);
            continue;
        }
        auto& lot = state_.lots[row.lot];
        const auto called = std::find_if(lot.exits.begin(), lot.exits.end(),
                                         [&](const Exit& x) { return x.number == row.exit; });
        if (called != lot.exits.end() && !is_close(called->legs)) {
            // The look of a call for an exit at a price: it gets what the calls ahead of it leave, and those of the lot
            // that sleep or have less than they ask for are asked, too. In the middle of a round it leaves the others
            // as they are. Where nothing changes there is no look, since a trail could see this price in it.
            const bool amid = now == 2;
            LotClaims claims{lot};
            Steps wanted = 0;
            bool asks = false;
            for (const auto& x : lot.exits) {
                const Steps claim = claims.take(x);
                if (x.number == row.exit) wanted = claim;
                asks |= x.number == row.exit ? x.asleep : !amid && !stays(x, claim);
            }
            const Steps there = against(exit_side(lot));
            round.look_at = amid ? 0 : place;
            if (asks || called->made != (there ? std::min(wanted, there) : 0))
                review(lot, round, round.price, row.exit);
            continue;
        }
        // The look of a call: this close gets the units that are left for it, and the exits at a price of its lot what
        // is left behind it. It keeps its turn if its units are as they were and no older call has a younger one. An
        // older close of the lot sleeps, as at that call, so it asks anew as well.
        round.look_at = place;
        for (auto& x : lot.exits)
            if (is_close(x.legs) && x.cover < place) x.asleep = true;
            else if (x.number == row.exit && !x.work.empty() && x.work.front().place < last) x.asleep = true;
        review(lot, round, round.price, row.exit);
        for (const auto& x : lot.exits)
            if (x.number == row.exit && !x.work.empty()) last = std::max(last, x.work.front().place);
    }
    // The sizes stay, but the turns go by them.
    if (moved) call_again({}, twice);
}

// Any other call without a lot waits for one.
bool Machine::calls_idle() const {
    return lots().empty()
        && std::any_of(cover().begin(), cover().end(), [](const Cover& call) { return !call.waiting; }) && sends_in();
}

void Machine::end_idle_closes(const Order* turn) {
    round_->held |= !lots().empty();
    if (!closes_idle() || round_->outer) return;
    erase_calls([&](const Cover& call) {
        if (call.waiting) return false;
        const Order close{call.terms, Side::Buy, 1, {}, {}, call.number, false};
        if (!round_->eligible(close, *round_->admitted, call.number) || sent_since(close, *round_)) return false;
        if (!turn || !turn->terms.key.number()) return true;
        // An exit has no turn here. It stands for what a host opens in the round that has taken its last lot, and one
        // that comes into the round without a lot ends.
        return is_close(call.legs) ? round_->batch_of(call.terms) < round_->batch_of(turn->terms) : !round_->held;
    });
}

void Machine::play_waiting(const detail::Borrowed<bool(const Instruction&)>& but) {
    if (!round_ && closes_wait()) return; // the book has them, see trade_at_once()
    each_called([&](const CallRow& call) {
        const auto place = call.at.ticket;
        if ((round_ && !called_here(place)) || (but && but(call.terms()))) return;
        if (!call.order) {
            const auto side = exit_side(*call.lot);
            return play({{}, side, call.steps, {}, {}, place}, side, call.steps, call.lot->number, 0);
        }
        if (call.order->price.kind != Price::Market) return;
        const auto [side, steps] = as_played(call);
        if (steps) play(*call.order, side, steps, 0, 0);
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
        const Steps older = same_member && in_book(*old) ? old->called() : 0;
        const Steps apart = spent_of_limit(on_side, older);
        std::optional<Steps> room;
        if (limit->steps) {
            room = difference(*limit->steps, apart);
        } else {
            // A fine grid can count the order but not the whole limit. That
            // limit is more than the book can hold, so left is never below 0.
            // Its count is asked for only where the order doesn't fit.
            const double left = limit->units - book_units(apart, market_.step);
            if (size.units > left) room = whole_step_size(left, market_.step).steps;
        }
        if (room) {
            next.spare = difference(*room, own);
            own = std::min(own, *room);
        }
    }
    const auto total = trade_steps(own, to_close);
    if (!total) return answered;
    next.steps = *total;
    why = Why::DirectionChange;
    // One that still has its turn in this round gives way, like those that the round has collected.
    if (old != state_.orders.end() && !old->close && old->side != next.side
        && (in_book(*old) || !round_->reached(*this, *old, old->working_price()))) return answered;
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
    // What the funds don't pay for the entry no longer asks for, also where the limit leaves more later.
    if (next.steps < *total) next.spare = difference(std::max<Steps>(0, next.spare), next.steps - *total);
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
    return submit_at(std::move(next), {replace, 0}, 0, previous(replace), false);
}

Outcomes Machine::amend(Address target, Quote&& next) {
    const auto old = previous(target.place);
    check(old != state_.orders.end(), "ticket", "a working order", target.place);
    // Only the same order can stay when this call gets no units. A call of
    // another kind of price or another group takes the older one away.
    const bool same = member(target, *old, next.order);
    if (!same) target.owner = 0;
    const Ticket continuing = same && next.order.steps ? target.place : 0;
    return submit_at(std::move(next), target, continuing, old, same);
}

Outcomes Machine::submit(Quote&& quote, Address target, Ticket continuing) {
    const auto old = previous(target.place);
    const bool same = old != state_.orders.end() && member(target, *old, quote.order);
    return submit_at(std::move(quote), target, continuing, old, same);
}

Outcomes Machine::submit_at(Quote&& quote, Address target, Ticket continuing, OrderQueue::iterator old,
                            bool same_member) {
    auto& orders = state_.orders;
    auto& next = quote.order;
    const auto why = quote.why;
    const Ticket before = target.place;
    const bool found = old != orders.end();
    check(found == (before != 0), "ticket", "a working order or zero", before);
    const bool amend = found && target.owns(*old, next);
    // In a round a close of everything waits for what the orders before it leave, also if there is nothing for it yet.
    const bool waits = round_ && next.close && next.close->id.empty() && !next.steps && why == Why::None;
    if (next.close && !next.steps && !waits)
        return {{why == Why::None ? What::Nothing : What::Refused,
                 next.terms.key, before, before, why, state_.here}};
    if (why == Why::UnrepresentableQuantity || why == Why::DirectionChange || (amend && why == Why::Money))
        return {{What::Refused, next.terms.key, before, before, why, state_.here}};
    // An older order that still has its turn in this round stays if the call makes none.
    if (found && !next.steps && !waits && !in_book(*old) && round_->reached(*this, *old, old->working_price()))
        return {{What::Refused, next.terms.key, before, before, why, state_.here}};
    // If the book is without the older order, the new one plays as a whole.
    const bool correction = amend && next.price.kind == Price::Market && in_book(*old);
    // The same order called again keeps its turn. Compare the working ticks,
    // not the raw call prices. Another size, tick, function or group takes a
    // new turn, also in the calculation that sent the first one.
    const bool keep_place = same_member && next.steps
        && old->price.level == next.price.level && old->price.limit == next.price.limit
        && old->steps == next.steps;
    const auto keep_earlier = [&](bool corrected) {
        if (round_ || old->price.kind != Price::Market || old->terms.key.number()) return;
        // Has nothing else been called between the order at `place`, which has corrected that one, and the next call?
        const auto straight = [&](const Earlier& call, Ticket place, Ticket next) {
            return call.corrected && call.order.terms.key == old->terms.key
                && (next == call.until || (next == place && next == call.until + 1));
        };
        // A loop can call one id any number of times. Of three corrections in a row the last one plays what it would
        // play without the other two, so no more than two orders of such a loop stay here.
        const auto many = earlier_.size();
        if (corrected && many > 1 && straight(earlier_[many - 1], before, state_.tail)
            && straight(earlier_[many - 2], earlier_[many - 1].order.place, earlier_[many - 1].until)) {
            earlier_.pop_back();
            earlier_.back().until = state_.tail;
        } else {
            earlier_.push_back({*old, state_.tail, corrected});
        }
    };
    // The undo record and the move itself must agree on whether the slot stays.
    const bool moves = !keep_place && continuing && next.steps && next.price.kind != Price::Market
        && !next.close && !round_ && same_member && may_move(*old);
    Changes* renewal = nullptr;
    bool added = false;
    if (changes_ && !changes_->whole && (found || next.steps || waits)) {
        // Arming a stop-limit assigns a new ticket before a program order
        // can trade. As for a new stop-limit, restore the whole snapshot:
        // a renewal step alone cannot undo against a ticket that has moved.
        const bool again = found && !round_
            && (old->price.kind == Price::Limit || old->price.kind == Price::Stop)
            && (keep_place || (moves && (old->terms.group.kind == Group::None || stays_member(*old))));
        // member() establishes the target and group, but neither of the other names.
        if (again && !old->close && !old->margin && !next.margin && !old->terms.key.number()
            && old->terms.key == next.terms.key && old->terms.lot_id == next.terms.lot_id) {
            // Grow both tables before publishing either row or announcing a departure.
            const auto room = [](auto& rows) {
                const auto size = rows.size();
                if (size < rows.capacity()) return;
                if (size == rows.max_size()) throw std::length_error("too many order renewals");
                rows.reserve(size ? size + std::min(size, rows.max_size() - size) : 1);
            };
            room(changes_->steps);
            room(changes_->orders);
            renewal = changes_;
        } else if (!found && !round_ && next.steps && !next.close && !next.margin
                   && !next.terms.key.number() && next.terms.group.kind == Group::None
                   && (next.price.kind == Price::Limit || next.price.kind == Price::Stop)) {
            // This only appends a row. Neither the existing orders nor their
            // groups change. A stop-limit, in contrast, can get a new place.
            added = true;
        } else {
            changes_more();
        }
    }
    const auto remember = [&] {
        renewal->steps.push_back({before, before, sends_in(), renewal->orders.size(),
                                  renewal->prices.size(), !keep_place, true});
        renewal->orders.emplace_back(*old, !keep_place);
    };
    if (keep_place) {
        keep_earlier(correction);
        if (renewal) remember();
        if (!renewal && old->terms.key != next.terms.key) changed_orders();
        else if (old->side != next.side) changed_prices();
        else changed_queue();
        if (!renewal && old->terms.lot_id != next.terms.lot_id) orders_by_name_.clear();
        next.terms.batch = old->terms.batch; // its turn among the batches too
        old->terms = std::move(next.terms);
        standing_.last_call = std::max(standing_.last_call, old->terms.call);
        standing_.ascending = false; // its batch can be a later one than those behind it have
        old->side = next.side;
        old->steps = next.steps;
        old->lowered = 0;
        old->spare = next.spare;
        old->sent = next.sent;
        tickets_moved(); // its own says no more which turn it has
        if (round_ && correction) round_->corrected.push_back(before);
        return {{correction ? What::Corrected : What::Kept, old->terms.key, before, before, Why::None, state_.here}};
    }
    if (next.steps && next.price.kind == Price::Market) {
        // A correction changes the magnitude already played, irrespective
        // of side. Replacing an order never undoes its earlier play.
        const Steps change = correction ? difference(next.steps, old->steps) : next.change();
        if (!book().balance().counts(change))
            return {{What::Refused, next.terms.key, before, before, Why::UnrepresentableQuantity, state_.here}};
        const auto [way, units] = correction ? as_trade(change) : std::pair(next.side, next.steps);
        // In a round the exits have their turns before it, so they stay awake.
        play(next, way, units, 0, /*sleeps=*/round_ ? 0 : any_call);
        if (correction) next.close = old->close; // the fill still starts in the first scope
    }
    Outcomes result(output_);
    if (next.steps || waits) {
        const auto what = correction ? What::Corrected : found ? What::Replaced : What::Placed;
        result.push_back({what, next.terms.key, 0, before, Why::None, state_.here});
    } else {
        const auto what = found && why == Why::NoUnits ? What::Cancelled : What::Refused;
        result.push_back({what, next.terms.key, 0, 0, why, state_.here});
    }
    // The same order at another price or with other units. Only its row goes behind the
    // others, but the client hears first that the old place is given up. In a round that would
    // still be the older order, see called_here().
    if (moves) {
        auto& order = *old;
        const std::size_t slot = old - orders.begin();
        removing_order(order);
        if (renewal) remember();
        order.terms = std::move(next.terms);
        order.spare = next.spare;
        [[maybe_unused]] const bool moved = move_order(slot, 0, order.terms.call, order.terms.batch,
                                                       next.side, next.sent, next.steps);
        assert(moved);
        if (renewal) renewal->steps.back().now = order.place;
        join_round(order.terms.from, order.place);
    } else {
        // What it has played stays in the book, also when the fills of this round are counted anew (trade_first()).
        if (found && round_ && !correction && called_here(before) && old->price.kind == Price::Market)
            round_->replaced.push_back(*old);
        if (found) keep_earlier(correction && next.steps);
        // It can have put exits to sleep, and its fill would have brought them a look.
        if (found && !in_book(*old) && was_played(*old)) round_->owe(Round::Owed::All);
        if (found) displace(old, continuing, result);
        if (!next.steps && !waits) return result;
        put_last(std::move(next));
        if (added) changes_->added.push_back(state_.tail);
        if (round_) round_->called = true;
        if (round_ && correction) round_->corrected.push_back(state_.tail);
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
                          const std::optional<double>& seed, Ticket began) {
    if (seed) check_finite("Order::seed", *seed);
    const bool priced = price.kind != Price::Market;
    const bool closes = target && priced; // only a close at a price can have no side
    no_side = no_side && closes;
    const bool wakes = closes && wake_closes(*target);
    enqueue(from, group, price.kind, [&](Ticket place, Ticket team) {
        // Variables, all of them: for a constant between the braces, or a field left out, the
        // compiler clears the whole row first.
        bool margin = false, start_ahead = false;
        auto first_leg = Passage::Jump;
        Ticket joined = 0;
        std::uint64_t looked = 0;
        Steps spare = all_there_is;
        Order next{terms(), side, units, price, std::move(target), place, armed, margin, start_ahead, team,
                   first_leg, no_side, lowered, price, seed, joined, looked, began, spare};
        name_distance(next, market_);
        // It begins here. Where trails go by that, a close without a lot waits for the first (take_side()).
        if (priced && !began && !(market_.trail_meets_at_best && no_side && !closing_side(next))) next.began = place;
        // Without a side it has no ticks. An order at market has no level.
        if (closes) {
            if (binds_exit(/*of_fill=*/next.terms.opened != 0) && closing_side(next)) put_to_sleep(next);
            if (!no_side) take_side(next, side);
        } else if (priced) {
            next.price = counts_from(price, side, next.terms, false);
        }
        return next;
    });
    if (wakes) among_woken(orders().back());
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
                old.has_value(), seed, call.began);
}

bool Machine::wait_at_market(Ticket number, std::uint64_t call, Side side, Steps units,
                             State::AtMarket::Target target, Funding funding) {
    auto& rows = state_.at_market;
    // In the order of the calls the first of them is the batch sent first.
    if (!orders().empty() || !cover().empty() || exits_ || call <= (rows.empty() ? 0 : rows.back().call))
        return false;
    check(units >= 0, "steps", "at least 0", units);
    if (rows.size() >= max_unfilled_orders_) count_working_orders(false);
    // The row is made where it stays: a copy would wait for the words that have just been written.
    struct Made {
        Ticket number, place;
        std::uint64_t call;
        Steps units;
        Side side;
        State::AtMarket::Target target;
        Funding funding;
        operator State::AtMarket() const {
            return {number, place, call, units, side, target, Passage::Jump, funding};
        }
    };
    rows.emplace_back(Made{number, ++state_.tail, call, units, side, target, funding});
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
    const bool wakes = close && wake_closes(*old.close);
    const Steps lowered = anew ? 0 : old.lowered;
    const Side met = old.side;
    const bool same = same_price(sent, old.sent);
    bool stays = band && !wakes && band->revision == book_revision_ && old.has_side() && !old.armed
        && (close ? side_against(*old.close) : side) == met;
    // Where it counts from now on: a close once it has met its lots again.
    Price next = old.price;
    if (!stays || !same) {
        if (!close) next = counts_from(sent, side, old.terms, false);
        else if (stays || !no_side) next = counts_from(sent, met, old.terms, true);
    }
    // The band and the index have its own level already, so that one moves none of their edges.
    // Another level cuts both. The old one stays with them until a price comes that far. Whether
    // it may have set the bound, its ticks in the index say.
    if (stays && !same) stays = has_level(next);
    bool narrow = false;
    Band own; // the ticks that leave it alone where it counts from now on
    if (stays && same) {
        own = standing_.levels[slot];
    } else if (stays) {
        const auto& was = standing_.levels[slot];
        assert(same_edges(was, leaves_alone(old)));
        narrow = old.price.reached_above(met) ? !(was.above > standing_.ticks.above)
                                              : !(was.below < standing_.ticks.below);
        count_work(&order_action::TradeWork::indexed);
        const bool up = next.reached_above(met);
        const double tick = index_tick(next, met, old.terms.as_sent);
        own.edge(up, tick);
        // Without a tick these are the prices themselves.
        if (market_.tick != 0) {
            cut_band(up, tick);
        } else {
            band->edge(own);
            band->turns.edge(own);
        }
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
    order.place = ++state_.tail;
    if (number) {
        // It is another one now, and begins where place_order() lets it: without a lot not before the first.
        if (order.terms.key.number() != number)
            order.began = market_.trail_meets_at_best && !closing_side(order) ? 0 : order.place;
        order.terms.key.renumber(number);
        order.terms.lot_id.renumber(number);
    }
    order.terms.call = call;
    order.terms.batch = batch;
    order.terms.opened = 0;
    order.side = side;
    order.steps = units;
    // The price as it was sent is read from here: a copy of what the caller has just written
    // would wait for each part of it.
    if (!same) order.sent = sent;
    order.price = no_side ? order.sent : next;
    order.armed = order.start_ahead = false;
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
        if (wakes) among_woken(order);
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

std::size_t Machine::search_slot(std::uint64_t number, std::size_t likely) const {
    const auto rows = orders().size();
    likely = std::min(likely, rows - 1);
    for (std::size_t asked = 0; asked < rows; ++asked) {
        const auto at = asked <= likely ? likely - asked : rows + likely - asked;
        ++rows_touched_;
        if (orders()[at].terms.key.number() == number) return at;
    }
    return std::string::npos;
}

void Machine::take_out(std::size_t slot, bool looks) {
    const auto old = state_.orders.begin() + slot;
    // What another one sends beside the calculations (sends_in) goes by a number. It was never played, so nothing in
    // the projected book comes back with it.
    const bool played = !sends_in() || !old->terms.key.number();
    leave(old->terms.group, std::exchange(old->team, 0), old->joined);
    erase_order(old);
    if (!looks || !played) return;
    look_at_lots();
    if (!shows_lots()) reset_book();
}

double Machine::first_best(const Order& order, double reached, bool at_call) const {
    const bool buy = order.side == Side::Buy;
    auto grid = ticks_of(market_);
    native_order::Trail trail{order.sent.limit, {}, {}, order.seed};
    if (!std::isnan(order.sent.level))
        trail.arm_price = market_.tick == 0 ? level_counts().wrapped(order.sent.level, /*above=*/!buy)
                                            : order.price.level;
    // Where the way has halted at a level, that level is the price. A start that this price
    // has not reached, one at which the way itself has halted, and one to which the way had
    // to come is met at its own level.
    if (reached == way.crossed) reached = way.level;
    if (trail.arm_price && ((way.falls && came_late(order.terms)) || reached == order.price.level
                            || !native_matching::in_region(reached, order.price.level, /*le=*/buy))) {
        reached = *trail.arm_price;
    } else if (market_.trail_meets_at_best && !at_call) {
        // A print is the price itself. One that only counts as the start stands at the start.
        if (trail.arm_price) {
            const double start = native_matching::grid_level_tick(*trail.arm_price, grid.tick, /*up=*/!buy);
            reached = buy ? std::min(start, reached) : std::max(start, reached);
        }
        grid.tick = 0;
    }
    return native_matching::first_trail_best(
        trail, native_matching::trail_start_print(trail, reached, buy, grid), buy, grid);
}

double Machine::trail_tick(double price, Side side) const {
    // Where the way has halted, the trails of both sides see the same tick: the next one ahead.
    const bool buy = way.halted && price == state_.here ? way.falls == true : side == Side::Buy;
    return native_matching::grid_best_print(price, buy, ticks_of(market_));
}

double Machine::trail_print(double price, Side side) const {
    return market_.trail_meets_at_best ? price : trail_tick(price, side);
}

double Machine::start_tick(const Order& order) const {
    const bool above = order.side == Side::Sell;
    // Only a start of 0 that is none leaves no number (take_side()).
    const double start = std::isnan(order.sent.level) ? 0 : level_counts().wrapped(order.sent.level, above);
    return native_matching::grid_level_tick(start, ticks_of(market_).tick, above);
}

double Machine::start_of(const Order& order, bool falls) const {
    return native_matching::grid_region_threshold(start_tick(order), /*le=*/falls, ticks_of(market_));
}

// A tick has two spellings, as a count times its size and as a decimal number. The count is the same.
double Machine::tick_count(double tick) const {
    const double size = ticks_of(market_).tick;
    return size ? std::round(tick / size) : tick;
}

bool Machine::at_its_start(const Order& order) const {
    return tick_count(trail_tick(state_.here, order.side)) == tick_count(start_tick(order));
}

std::optional<double> Machine::next_start(double price) {
    std::optional<double> nearest;
    if (!halts_at_starts) return nearest;
    const auto comes_to = [&](const Order& order) {
        const double start = start_tick(order), at = tick_count(start);
        const double from = tick_count(trail_tick(state_.here, order.side));
        const double to = tick_count(nearest ? *nearest : trail_tick(price, order.side));
        if (from < to ? from < at && at < to : to < at && at < from) nearest = start;
    };
    each_trail([&](const Order& order) {
        if (order.start_ahead && order.has_side()) comes_to(order);
    });
    // One that is still to start does so at this price.
    const double tick = mark(price);
    for (auto slot = first_due(tick); slot < orders().size(); slot = due_from(slot + 1, tick)) {
        count_work(&order_action::TradeWork::queue_rows);
        const auto& order = orders()[slot];
        if (order.price.kind == Price::Trail && !order.armed && order.has_side() && std::isfinite(order.sent.level)
            && order.price.reached(order.side, tick, market_.tick)) comes_to(order);
    }
    return nearest;
}

bool Machine::start_waits(double price) const {
    return halts_at_starts && std::any_of(orders().begin(), orders().end(), [&](const Order& order) {
        const auto own = order.working_price();
        return own.kind == Price::Trail && order.has_side() && own.reached(order.side, price, market_.tick)
            && on_tick_of(own, order.side, price);
    });
}

std::optional<double> Machine::start_here(bool meets) {
    std::optional<double> start;
    trails_.each(state_.orders, [&](Order& order) {
        if (!order.start_ahead || !order.has_side() || !at_its_start(order)) return;
        order.start_ahead = !meets;
        start = start_tick(order);
    });
    return start;
}

std::optional<double> Machine::meet_start() {
    const auto start = start_here(/*meets=*/true);
    if (!start) return start;
    changed_prices();
    way.start = true;
    // Whoever trades where the way has halted here gets the price of that start.
    if (way.halted && way.falls && way.crossed != state_.here) {
        way.crossed = state_.here;
        way.level = *start;
    }
    return start;
}

void Machine::keep_start_ahead(double start) {
    auto& order = state_.orders.back();
    assert(order.trailing());
    order.start_ahead = true;
    order.sent.level = start;
    changed_prices();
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

bool Machine::follow(Order& order, double print) {
    count_work(&order_action::TradeWork::trail_looks);
    const double best = best_after(order.price.level, print, order.side);
    if (best == order.price.level) return false;
    const double stop = order.price.limit;
    trail_from(order, best);
    if (order.price.limit != stop) stop_moves(order);
    return true;
}

void Machine::give_places(bool in_round) {
    if (round_ && !in_round) return; // the look of the round around this one is still on
    trails_.each_better([&](Ticket place) {
        const auto trail = previous(place); // it can have left in the turns behind that look
        if (trail != state_.orders.end()) wake_closes(*trail->close, Passage::Continuous, trail->began);
    });
    changed_orders();
    trails_.each_moved([&](Ticket old) {
        const auto order = previous(old);
        if (order == state_.orders.end()) return;
        order->place = ++state_.tail;
        if (order->trailing()) trails_.move(old, order->place, order - state_.orders.begin());
        for (auto* round = round_; round; round = round->outer) round->moved(old, order->place);
        requeued(old, order->place);
    });
    tickets_moved();
}

// A price counts for the lots that are held when it is shown. The lots held now see the one of this round. On a made bar
// a lot that comes in the round counts the price with which the next stretch begins, if it is still held there: an
// opening or a corner once more, behind the close the next opening. That takes a driver that shows the trails where a
// stretch begins (show_new()). At a single trade every lot counts the price of the round (counts_every_lot()).
void Machine::held_lots_see(Round& round, bool made) {
    trails_.each_new([&](Ticket place) { return !sent_since(*previous(place), round); });
    round.on_bar = made || shown_ != every_lot;
    if (round.on_bar) shown_ = arrivals_;
}

bool Machine::follow(const Round* round, double print) {
    if (round && round->only_markets) return false;
    const bool on_bar = round && round->on_bar;
    const auto sees = [&](const Order& order) {
        return !round || (!sent_since(order, *round) && !(on_bar && trails_.is_new(order.place)));
    };
    bool moved = false;
    trails_.each(state_.orders, [&](Order& order) {
        if (!order.has_side() || !sees(order) || !follow(order, print)) return;
        moved = true;
        if (!order.close || !sleeps_) return;
        // With Market::trail_meets_at_best a look wakes them behind the orders, also where it comes ahead of them.
        if (!round && market_.trail_meets_at_best) trails_.sees_better(order);
        else wake_closes(*order.close, round ? round->passage() : Passage::Continuous, order.began);
    });
    if (!on_bar) { // else held_lots_see() has said who counts which price
        trails_.each_new([&](Ticket place) { return sees(*previous(place)); });
        shown_ = round ? every_lot : arrivals_;
    }
    if (moved) changed_prices();
    return moved;
}

void Machine::bind_trails(const Eligible& eligible) {
    bool met = false;
    trails_.each(state_.orders, [&](Order& order) {
        // Every other close waits for its turn, and whoever keeps the orders hears of it.
        if (order.has_side() || order.close->complete || (eligible && !eligible(order))) return;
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
    // Only a start within a tick can count as 0, and none that stays as it was sent. A missing one is no number.
    if (close.terms.as_sent || !market_.zero_start_is_none || sent.kind != Price::Trail
        || !(std::abs(sent.level) <= tick)) return false;
    return closing_price(sent, close.side).level == closing_price({sent.kind, 0, sent.limit}, close.side).level;
}

void Machine::take_side(Order& close, Side side) {
    // A limit can leave it no units of these lots. One that a fill of this round has armed was asked right there: the
    // fills behind that one don't count for it.
    if (binds_exit(/*of_fill=*/true) && first_place(close.place)) put_to_sleep(close);
    close.side = side;
    close.no_side = false;
    if (!close.began) close.began = state_.tail;
    // What has started goes on from its best price. On a made bar the price of the round counts for it if one of its lots
    // was held when that was shown (held_lots_see()).
    if (close.trailing()) {
        if (!round_ || !round_->on_bar || sent_since(close, *round_) || !had_lots(close, shown_))
            trails_.meets(close.place);
        return trail_from(close, close.price.level);
    }
    // A start of 0 can be none. The trail has seen that price then.
    if (runs_from_call(close)) {
        close.sent.level = std::numeric_limits<double>::quiet_NaN();
        close.start_ahead = halts_at_starts; // the way halts at 0 all the same
        const double seen = close.seed.value_or(0);
        close.seed = side == Side::Buy ? std::min(seen, 0.0) : std::max(seen, 0.0);
    }
    // Every price has reached the start of a trail that has none.
    constexpr double endless = std::numeric_limits<double>::infinity();
    if (std::isnan(close.sent.level)) close.price.level = side == Side::Buy ? endless : -endless;
    else close.price = counts_from(close.sent, side, close.terms, true);
}

// A close that has met no lots yet would trade against the first in its scope. Where a roster has nothing to close
// it gets no side and waits. With one it would be due again each time it goes back from its price (offer()).
std::optional<Side> Machine::closing_side(const Order& close) const {
    if (close.has_side()) return close.side;
    if (close.close->empty()) return {};
    return side_to_close(*close.close);
}

std::optional<Side> Machine::side_against_named(const Scope& scope) const {
    std::optional<Side> side;
    const auto first = [&](std::size_t, const Lot& lot) {
        side = exit_side(lot);
        return false; // one is enough
    };
    // Mostly it is the oldest lot of all.
    if (!lots().empty() && scope.takes(lots().front())) first(0, lots().front());
    else each_lot(scope, first);
    // Lots below zero can have turned the position. Then there is nothing to close on their side.
    return side == closing_side() ? side : std::nullopt;
}

bool Machine::can_trade(const Order& order, const Eligible& due) const {
    if (order.has_side()) return due(order);
    if (order.price.kind == Price::Market) return true;
    if (order.price.kind == Price::Trail) return false;
    const auto side = closing_side(order);
    if (!side) return false;
    auto met = order;
    met.side = *side;
    met.no_side = false;
    met.price = counts_from(order.sent, *side, order.terms, true);
    return due(met);
}

Price Machine::close_on_grid(Price sent, Side side) const {
    if (market_.tick == 0) return counts_on_grid(sent, side);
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

// A lot below zero counts with its sign, so all that is held is the position. Nothing where that
// is on the side of the close.
Steps Machine::held_by(const Scope& scope, Side side) const {
    Steps units = scope.takes_all() ? held() : 0;
    if (!scope.takes_all()) each_lot(scope, [&](std::size_t, const Lot& lot) {
        units = wrapped_sum(units, lot.steps);
        return true;
    });
    return std::max<Steps>(0, along(other_side(side), units));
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
        return !order.margin && order.has_side() && !machine.starts_behind(order, round)
            && reached(order.working_price())
            && (order.armed || order.price.kind != Price::StopLimit
                || reached({Price::Limit, machine.limit_at_stop(order, round)}))
            && round.eligible(order, *round.admitted) && !machine.sent_since(order, round)
            && (order.armed || order.price.kind != Price::Trail || machine.met_at_start(order, round)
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
    // Has every order of the queue its side? Then none has a lot to meet, and none ends for want of one.
    if (standing_.counted() == orders().size() && !standing_.unmet) {
        assert(closes_ == static_cast<std::size_t>(std::count_if(orders().begin(), orders().end(),
            [](const Order& order) { return order.ends_with_lots(); })));
        assert(std::none_of(orders().begin(), orders().end(),
            [](const Order& order) { return order.closes_at_price() && !order.has_side(); }));
        return;
    }
    Ahead ahead{*this, round};
    if (lots().empty()) {
        // A batch that has the turn can still open a lot for its own closes.
        if (!batch) end_unmet(round, ahead);
        return;
    }
    closes_ = 0;
    bool unmet = false; // one that waits for no lot takes none of those held
    count_work(&order_action::TradeWork::closes_sought, orders().size());
    for (auto& order : state_.orders) {
        closes_ += order.ends_with_lots();
        if (order.has_side() || order.place <= round.after || (batch && round.batch_of(order.terms) != *batch)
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
// from the call, whatever is held. Beside lots below zero the position can turn while its lots stay.
// Only orders that keep their prices close at one there, and each learns of it at its own turn
// (held_by()). The look goes over all orders, so it leaves out a long queue.
bool Machine::sides_follow(const Round* round) const {
    if (!closes_ || orders().size() > 256) return true;
    return std::all_of(orders().begin(), orders().end(), [&](const Order& order) {
        if (!order.closes_at_price() || order.close->closed_by) return true;
        if (!order.no_side) return side_against(*order.close) == order.side || order.terms.as_sent;
        return !closing_side(order) || !round || round->departs || order.place <= round->after
            || !round->eligible(order, *round->admitted) || Ahead{*this, *round}.of(order);
    });
}

void Machine::take_sides(const Eligible& eligible, std::optional<double> onward) {
    if (!closes_) return;
    Round round{match_, mark(state_.here), state_.here, From::NextPoint,
                onward ? Visit::OnTheWay : Visit::Calculation};
    if (onward) round.goes_on(*this, *onward);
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
        if (!order.began) order.began = state_.tail; // as in take_side()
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
// market orders have a turn there, no price of the way has been shown since its lots
// came, or the trails have yet to look at it (Round::looks_later). In a calculation outside
// of a visit it has seen all that there was: a chart can close at a price that is none for it.
bool Machine::unbind(Order& close) {
    if (!close.close->waits_on(close.no_side)) return false;
    const bool visited = round_ ? trails_saw() : newest_call != std::numeric_limits<std::uint64_t>::max();
    const bool unseen = shown_ != every_lot && trails_.is_new(close.place);
    if (!close.trailing()) close.price = close.sent;
    else if (visited && !unseen && close.terms.call <= newest_call) follow(close, state_.here);
    trails_.seen(close.place);
    if (close.terms.from == From::Asleep) wake(close); // the next lot says anew
    close.no_side = true;
    close.began = 0;
    changed_prices();
    return true;
}

// Back in the queue, with the ticket and the group it has.
void Machine::queue_again(Order order) {
    if (!state_.at_market.empty()) write_out();
    closes_ += order.ends_with_lots();
    enter(order, orders().size());
    state_.orders.emplace_back(std::move(order));
    tickets_moved();
}

void Machine::tickets_moved() noexcept {
    for (auto* round = round_; round; round = round->outer) round->tickets_moved();
}

void Machine::name_closes(Round& round) const {
    round.names = Round::Names::InVain;
    if (round_ != &round) return; // nobody would tell it of a ticket that moves
    // Each fill searches for its own lot, for the orders that came later and for every close that it
    // has to ask anyway, and a search halves the rows with every step. The walk over all of them
    // has to be longer than that.
    std::size_t steps = 0;
    for (auto rows = orders().size(); rows; rows /= 2) ++steps;
    const auto pays = [&](std::size_t searches) { return searches * steps < orders().size(); };
    if (!pays(2)) return;
    auto& named = round.named.emplace(match_);
    Ticket last = 0;
    std::size_t others = 0; // that every fill has to ask
    bool sorted = true;
    for (const auto& order : orders()) {
        count_work(&order_action::TradeWork::closes_sought);
        if (order.place <= last) return;
        last = order.place;
        if (!order.close) continue;
        const auto& own = *order.close;
        const auto opening = own.set || own.closed_by || own.id.empty()
            ? std::nullopt : Openings::number_of(own.id);
        others += !opening;
        const Round::Named next{opening.value_or(0), order.place};
        sorted = sorted && (named.empty() || named.back().opening <= next.opening);
        named.push_back(next);
    }
    if (!pays(others + 2)) return;
    if (!sorted)
        named.stable_sort([](const Round::Named& a, const Round::Named& b) { return a.opening < b.opening; });
    round.last_named = state_.tail;
    round.names = Round::Names::Listed;
}

Machine::Places Machine::named_closes(const Round& round, const Deal& deal) {
    const auto& named = *round.named;
    const auto& queue = orders();
    Places rows;
    rows.swap(close_storage_);
    // The first of so many that isn't before what is looked for.
    const auto search = [](std::size_t size, auto before) {
        std::size_t first = 0;
        while (first < size) {
            count_work(&order_action::TradeWork::queued);
            const auto middle = first + (size - first) / 2;
            if (before(middle)) first = middle + 1;
            else size = middle;
        }
        return first;
    };
    const auto row_from = [&](Ticket place) {
        return search(queue.size(), [&](std::size_t row) { return queue[row].place < place; });
    };
    const auto find = [&](Ticket opening) {
        auto next = search(named.size(), [&](std::size_t i) { return named[i].opening < opening; });
        for (; next < named.size(); ++next) {
            const auto close = named[next];
            if (close.opening != opening) return;
            const auto row = row_from(close.place);
            if (row < queue.size() && queue[row].place == close.place) rows.push_back(row);
        }
    };
    find(0);
    for (const auto& cut : deal.taken)
        if (!cut.remaining)
            if (const auto opening = Openings::number_of(lots()[cut.index].id)) find(*opening);
    for (auto row = row_from(round.last_named + 1); row < queue.size(); ++row) rows.push_back(row);
    std::sort(rows.begin(), rows.end());
    return rows;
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
    const auto holds = [&](const Scope& own) {
        bool found = false;
        each_named(own.id, [&](std::size_t, const Lot& lot) {
            found = lot.steps && own.names(lot.id);
            return !found;
        });
        return found;
    };
    const auto ends = [&](const Order& order) {
        if (!order.ends_with_lots()) return false;
        const auto& own = *order.close;
        if (!own.bound && (order.no_side || own.closed_by)) return false;
        if (empty || own.empty()) return true;
        return std::any_of(deal.taken.begin(), deal.taken.end(), [&](const Taken& cut) {
            return !cut.remaining && own.names(lots()[cut.index].id);
        }) && !holds(own);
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
    std::size_t ended = 0, first = 0; // so many, and the row of the first of them
    const auto ask = [&](std::size_t slot) {
        count_work(&order_action::TradeWork::closes_sought);
        auto& order = state_.orders[slot];
        if (!ends(order) || unbind(order)) return;
        if (!ended++) first = slot;
        unmet |= order.no_side || order.close->closed_by || !order.closes_at_price();
        if (money_) money_->lost_lots(order.terms);
        leave(order.terms.group, std::exchange(order.team, 0), order.joined);
    };
    // Behind the last lot of all no close has one any more.
    using Names = Round::Names;
    if (round.names == Names::None && round.walks >= 2 && !empty) name_closes(round);
    if (round.names == Names::Listed && !empty) {
        auto rows = named_closes(round, deal);
#ifndef NDEBUG
        std::size_t next = 0;
        for (std::size_t slot = 0; slot < orders().size(); ++slot) {
            if (next < rows.size() && rows[next] == slot) ++next;
            else assert(!ends(orders()[slot]) && "a close that ends is not in the list");
        }
        assert(next == rows.size());
#endif
        for (const auto slot : rows) ask(slot);
        rows.clear();
        close_storage_.swap(rows);
    } else {
        ++round.walks;
        for (std::size_t slot = 0; slot < orders().size(); ++slot) ask(slot);
    }
    if (!ended) return;
    if (ended == 1) {
        removing(orders()[first]);
        erase_row(first);
    } else {
        erase_orders(first, [&](const Order& order, std::size_t) {
            if (!ended || !ends(order)) return false;
            --ended;
            removing(order);
            return true;
        });
    }
    if (unmet) reset_book(); // the next call counts the lots that are left
}

// No fill has seen to the closes of a roster that lost its last lot in another way.
void Machine::rest_closes() {
    if (!closes_) return;
    for (auto& order : state_.orders)
        if (order.closes_at_price() && !order.no_side && order.close->empty()) unbind(order);
    stops_to_back();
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
    decltype(found_storage_) members;
    members.swap(found_storage_);
    bool at_turn = false;
    for (auto next = members_.lower_bound({team, 0});
         next != members_.end() && next->first.first == team; ++next) {
        const auto row = locate(next->first.second, next->second);
        if (row == std::string::npos) at_turn = true;
        else members.push_back({next->second.kind, row});
    }
    std::sort(members.begin(), members.end(), [](const Found& a, const Found& b) {
        return std::tie(a.kind, a.row) < std::tie(b.kind, b.row);
    });
    if (at_turn) act_on_turns(0);
    decltype(survivor_storage_) queue;
    queue.swap(survivor_storage_);
    // A close that waits with nothing held is there for what this fill opens.
    const auto side_of = [&](const Order& order) {
        if (order.has_side() || !filled) return order.side;
        return closing_side(order).value_or(other_side(filled->order.side));
    };
    std::size_t removed = 0, first_row = 0; // orders that leave the queue, and the first of their rows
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
            if (!removed++) first_row = found.row;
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
    std::sort(queue.begin(), queue.end(), [](const Survivor& a, const Survivor& b) {
        return std::tie(a.own, a.first, a.index, a.exit, a.leg) < std::tie(b.own, b.first, b.index, b.exit, b.leg);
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
            tickets_moved();
        } else {
            auto& work = state_.lots[member.index].exits[member.exit].work;
            old = std::exchange(work.edit()[member.leg].place, place);
            if (old <= told_) told_ = place;
        }
        // A reduction changes the turn, not where the price was met.
        if (const auto met = round->met.find(old)) {
            round->met.erase(old);
            round->met.insert(place, *met);
        }
        requeued(old, place);
    }
    members.clear();
    queue.clear();
    found_storage_.swap(members);
    survivor_storage_.swap(queue);
    const bool any = removed != 0;
    if (removed == 1) erase_row(first_row);
    else if (any) erase_orders(first_row, [&](const Order& order, std::size_t) {
        if (!removed || order.place) return false;
        --removed;
        return true;
    });
    if (!filled) lose_name(group);
    else if (!filled->rest) free_name(group, team); // an order that goes on is still a member
    return any;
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
    changes_more();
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
    // Is one among them that can have been played? What another one sends beside the calculations (sends_in) goes by
    // a number and never is.
    const bool two_send = sends_in() != 0;
    bool played = false;
    bool removed = erase_orders(0, [&](const Order& o, std::size_t) {
        if (o.margin || !matches(o, o.joined, listed(o.place))) return false;
        played |= !two_send || !o.terms.key.number();
        withdrawals.order(o);
        removing(o);
        return true;
    });
    removed |= erase_calls([&](const Cover& c) {
        if (!listed(c.number) || queued(c)) return false;
        withdrawn(c, result);
        return played = true;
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
            played |= take;
            return take;
        });
    }
    for (const auto& [kind, name, team] : groups) {
        const Group group{kind, name.read(*match_)};
        if (ends_group && group.kind == Group::Cancel)
            removed |= act(group, team, nullptr, nullptr, &withdrawals);
        else free_name(group, team);
    }
    // Those that never were leave the lots and the projected book as they are.
    if (removed && !played) return result;
    look_at_lots();
    if (removed && ends_group)
        for (auto* round = round_; round; round = round->outer) round->replaced.clear();
    if (removed) {
        if (!round_) earlier_.clear();
        reset_book();
    }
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
void Machine::look_at_lots(Ticket through) {
    // While no lot has an exit there is no lot to ask.
    if (!exits_) {
        settled_ = book_revision_;
        return;
    }
    if (round_ && !through) return round_->owe(Round::Owed::All);
    assert(std::all_of(lots().begin(), lots().end(), [](const Lot& lot) { return lot.due || stays(lot); }));
    const bool settled = settled_ == book_revision_;
#ifdef NDEBUG
    if (settled) return;
#endif
    if (!settled) changes_more();
    const auto before = book_revision_;
    Round round{match_, mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    round.look_at = through;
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
    if (book_revision_ == before && !limited && !round_) settled_ = before; // in a round it passes over some
}

// All that had its turn in this round has traded. Now the exits that a call or a cancel in the middle of it would have
// made anew in a calculation get their look. One that trades at this price has its turn here, ahead of the calls.
bool Machine::late_look() {
    auto& round = *round_;
    const auto owed = std::exchange(round.owed, Round::Owed::None);
    if (!exits_) return false;
    assert(round.through); // an order has traded in it
    // An older order can still wait for a later price. They get what it leaves.
    reset_book();
    each_called([&](const CallRow& call) {
        const auto* const order = call.order;
        if (order && !call.gone && !called_here(call.at.ticket) && order->price.kind == Price::Market && order->steps)
            play(*order, order->side, order->steps, 0, 0);
    });
    if (owed == Round::Owed::All) {
        look_at_lots(round.through);
        return true;
    }
    Round look{match_, mark(state_.here), state_.here, From::NextPoint, Visit::Calculation};
    look.look_at = round.through;
    for (const auto& call : cover()) {
        if (is_account_call(call.terms) || !called_here(call.number)) continue;
        const auto own = [&](const Exit& x) { return x.cover == call.number; };
        for (const auto row : ranked(call.scope)) {
            auto& lot = state_.lots[row.index];
            if (std::any_of(lot.exits.begin(), lot.exits.end(), own)) review(lot, look, look.price);
        }
    }
    return true;
}

Outcomes Machine::cancel_all(const Stays& stays) {
    Outcomes result(output_);
    Withdrawals withdrawals{result, state_.here};
    if (!state_.at_market.empty()) write_out();
    if (!orders().empty() || !cover().empty() || exits_) changes_more();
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
    for (auto* round = round_; round; round = round->outer) {
        round->drop_calls();
        round->replaced.clear();
    }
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
    if (!round_) earlier_.clear();
    reset_book();
    return result;
}

// In a round within another one, what that one has collected has its turn there all the same.
void Machine::each_collected(const detail::Borrowed<void(const Order&)>& visit) const {
    for (const auto* round = round_; round; round = round->outer)
        for (const auto* list : {&round->turn, &round->later, &round->calls})
            for (const auto& due : *list)
                if (due.waits() && !due.exit && !due.order.margin) visit(due.order);
}

void Machine::end_collected(const detail::Borrowed<bool(const Order&, Ticket)>& goes, Outcomes& result) {
    Withdrawals withdrawals{result, state_.here};
    for (auto* round = round_; round; round = round->outer) {
        for (auto* list : {&round->turn, &round->later}) {
            for (auto& due : *list) {
                auto& order = due.order;
                if (order.margin || due.account || !due.waits() || !goes(order, due.exit)) continue;
                if (list == &round->turn) --round->pending;
                if (due.exit) {
                    round->collected.erase(due.exit);
                } else {
                    if (was_played(order)) round->owe(Round::Owed::All); // as in submit()
                    withdrawals.order(order);
                    leave(order.terms.group, order.team, order.joined);
                }
                order.place = 0;
            }
        }
    }
}

void Machine::end_moved_exits() {
    Outcomes result(output_);
    end_collected([&](const Order& order, Ticket exit) {
        const auto stands = [&](const Working& own) {
            return own.steps && own.kind == order.price.kind && own.level == order.price.level;
        };
        for (const auto& lot : lots())
            for (const auto& x : lot.exits)
                if (exit && x.number == exit)
                    return x.made == order.steps && x.scope.id == order.close->id
                        && std::none_of(x.work.begin(), x.work.end(), stands);
        return false;
    }, result);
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
        names.tree_at(node.hash, state_.name_places); // it can have grown since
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
    if (!left_to_exits()) count = 0; // the trail goes on, but there is no order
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
    // A better price of its trail works like the exit called again, without new terms. What it
    // asks for is noted as the last call, so the script's call in the same words changes nothing.
    const bool called = target == x.number;
    // The calls in a notice are made once more behind the older orders there (play_calls()). That
    // is a call and no better price, so it can also lose its units.
    const bool better = called && !terms && round.visit != Visit::Calculation;
    // A better price that finds nothing left for the exit and moves none of its orders changes
    // nothing: not their units, not the record and not the last call.
    if (better && !units && continuing && kept && count
        && std::equal(work.begin(), work.begin() + count, x.work.begin(), [](const Working& p, const Working& prev) {
               return p.kind == prev.kind && p.level == prev.level;
           })) {
        if (round.visit == Visit::OnTheWay) round.made.insert(x.number);
        return What::Kept;
    }
    // A trail that waits for its start has no order, whatever units it will get.
    const bool empty = std::none_of(x.work.begin(), x.work.end(), working);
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
        // A cut has already assigned this price its size and turn.
        const bool just_cut = !called && !x.asleep && prev
            && round.reduced.count({x.number, p.kind}) && !prev->steps;
        // A look that finds nothing left for the exit ends the memory of the last call.
        if (called) p.last_call = p.reservation;
        else if (same && units && !(prev->last_call == came_back)) p.last_call = prev->last_call;
        // Each price is compared for itself. A call leaves the order as its group left it, also at
        // zero, if these terms are on record or were those of the last call. A better price asks
        // only what is on record. Any other look leaves the order if the exit claims and gets just
        // that.
        if (same && p.reservation && (prev->reservation == p.reservation
                ? called || units == wanted
                : called && !better && prev->last_call == p.reservation)) {
            const Grant asked = *p.reservation;
            // A call that repeats the last one leaves what is on record as it was. So the next
            // look makes an order anew that stands beside it.
            if (!better && prev->reservation) p.reservation = prev->reservation;
            p.place = prev->place;
            p.first_leg = prev->first_leg;
            p.steps = prev->steps;
            if (Grant{prev->level, prev->steps, prev->client_terms} == asked) {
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
        if (just_cut) {
            p.place = prev->place;
            p.first_leg = prev->first_leg;
            p.steps = prev->steps;
        } else {
            const bool cut = round.keeps_turns && p.kind != Price::Market && units && prev && prev->steps;
            const bool retain = same && Grant{prev->level, cut ? units : prev->steps} == Grant{p.level, units};
            p.place = retain ? prev->place : ++state_.tail;
            if (p.kind == Price::Limit) p.first_leg = retain ? prev->first_leg : round.passage();
            // An emptied exit that has units again stands beside its old record, also where its
            // trail has moved the stop since.
            if (same && empty && prev->reservation && p.reservation) p.reservation = prev->reservation;
            kept &= retain;
        }
        priced(x.number, p);
    }
    // A look that has made an order anew ends the memory of the last call.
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
        return was.place <= told_
            && std::none_of(work.begin(), end, [&](const Working& p) { return p.place == was.place; });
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
    // A call in the middle of a round leaves every other exit as it is: what has put one to sleep or left it no units
    // still has its turn there. It puts none to sleep either, as they have theirs before it. All that comes when these
    // have traded: the older ones get their look (late_look()), and then each close that was called there its own, like
    // the call of a calculation (play_calls()).
    const bool amid = round_ && round.visit == Visit::Calculation && !round.look_at;
    const auto left_alone = [&](const Exit& x) {
        return amid || (round.look_at && is_close(x.legs) && x.cover > round.look_at);
    };
    LotClaims claims{lot};
    for (auto& x : lot.exits) {
        const bool selected = target && x.number == target;
        const auto* next = selected ? terms : nullptr;
        const Steps wanted = claims.take((next ? next->terms : x.terms).call, x.plan, &x);
        if (!selected && (birth || stays(x, wanted))) continue;
        ask_again(lot); // until a look leaves all of them as they are
        if (!selected && left_alone(x)) continue;
        const bool market = at_market(next ? next->legs : x.legs);
        const Steps old = x.work.empty() ? 0 : x.work.front().steps;
        const bool fresh = x.asleep || (market && (selected || !old));
        // While a risk limit gives calls no order, one that stands stays as it was
        // made, also when its lot is cut. A round that has taken it trades it whole.
        const Steps left = left_to_exits();
        if (!fresh && !selected && x.made && !left) continue;
        if (fresh && round.collected.count(x.number)) round.collected.set(x.number, false);
        // The position on the lot's side cuts the claim. Without one there is no grant. For a
        // market exit that is played already and still has its turn, that is what is held. Only
        // an order of another batch leaves it its turn, or one that is older than a call in the
        // middle of a round: with neither this never asks.
        const bool played = market && !fresh && ahead
            && (round.batch_of(x.terms) != round.batch_of(ahead->terms) || called_here(x.cover));
        const Steps on_side = -sign(side) * std::clamp(played ? held() : projected(), -left, left);
        const Steps units = on_side > 0 ? std::min(wanted, on_side) : 0;
        const auto made = make(lot, x, round, at, wanted, units, target, next);
        if (selected) result = made;
        if (market && units) {
            const auto [way, more] = fresh ? std::pair(side, units) : as_trade(units - old);
            const auto place = x.work.front().place;
            // Behind an order that goes by a number all calls are made once more, and that says which exits sleep.
            const bool sleeps = !amid && !(ahead && round.keeps_turns);
            play({x.terms, side, units, {}, {}, place, false}, way, more, lot.number, sleeps ? any_call : 0);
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
    // On a lot of an order that goes by a number beside them it has its turn among the script's calls (call_again).
    if (!lot.id.number() || !sends_in() || account_waits()) collect(lot, *it, round, false);
    return What::Placed;
}

bool Machine::has_exit_target(const Scope& scope) const {
    assert(state_.at_market.empty()); // an order in a short row can carry the exit, too
    // With no lot in scope, only a working opening can carry the exit, or a
    // close at a price that waits for the same opening.
    return has_named(scope.id) || carried(scope, any_call);
}

bool Machine::carried(const Scope& scope, Ticket before) const {
    const auto carries = [&](const Order& order) {
        // An exit without a name doesn't count on an order that goes by a number before that has traded.
        return !order.margin && !(scope.id.empty() && order.terms.key.number())
            && (!order.close || order.closes_at_price()) && first_called(order) < before;
    };
    // Most scripts send an exit right behind its entry.
    if (!orders().empty() && carries(orders().back()) && scope.includes(orders().back().terms.lot_id)) return true;
    bool found = false;
    each_order(scope.id, [&](std::size_t, const Order& order) { return !(found = carries(order)); });
    // One that a round has collected has left the queue, but still has its turn.
    each_collected([&](const Order& order) {
        found = found || (carries(order) && scope.includes(order.terms.lot_id));
    });
    return found;
}

void State::spend(Lot& lot, const Instruction& terms) {
    terms.key.spell([&](std::string_view text) {
        takers.set({lot.number, lot.takers++}, takers.pool()->save(text));
        if (!is_account_call(terms)) spent_keys.insert({lot.number, text});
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
        if (leg.kind == Price::Trail && !std::isnan(leg.offset)) check_finite("Leg::offset", leg.offset);
    }
    const auto mine = ranked(next.scope);
    auto old = state_.cover.end();
    if (replace) {
        const auto wanted = [replace](const Cover& c) { return c.number == replace; };
        old = state_.cover.begin() + static_cast<std::ptrdiff_t>(find_call(next.scope, wanted));
        // It can have been a call for other lots.
        if (old == state_.cover.end()) old = std::find_if(state_.cover.begin(), state_.cover.end(), wanted);
    }
    changes_more();
    if (old == state_.cover.end()) admit_working_order(true);
    const bool at_once = at_market(next.legs);
    if (at_once) {
        next.terms.group = {};
        if (!round_) for (auto row : mine) sleep_exits(state_.lots[row.index]); // else see review()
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
    if (round_) {
        round_->called = true;
        round_->owe(Round::Owed::Called);
    }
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
            return exit.cover == cover.number || exit.terms.has_key_of(cover.terms);
        });
        const bool own = x != lot.exits.end() && x->cover == cover.number;
        same = own ? as_called(lot, *x, cover, room) : !own_exit(cover, lot, cover.number);
        assert(!same || !own || own_exit(cover, lot, cover.number) == std::optional{x->number});
        return same;
    });
    return same && waiting == cover.waiting && (!waiting || has_exit_target(cover.scope));
}

Ticket Machine::ranked_since() {
    if (named_.names != state_.seen.size() || named_.places != state_.name_places)
        named_ = {state_.seen.size(), state_.name_places, state_.tail};
    return named_.since;
}

// Made anew, such an exit would differ in its levels alone. An order that has got another one would
// stand behind all others, and its first way would begin at this price.
What Machine::move_exits(const Cover& call, Ticket before) {
    // Does a call go through the lots as the last one did?
    const bool ranked_alike = !call.scope.id.empty() || ranked_since() <= before;
    const auto& legs = call.legs;
    const bool by_lot = std::any_of(legs.begin(), legs.end(), [](const Leg& leg) { return leg.from_opening; });
    auto& band = standing_.band;
    bool bounded = band && band->revision == book_revision_;
    auto* const noted = changes_ && !changes_->whole ? &changes_->prices : nullptr;
    std::optional<Side> side;
    std::array<Working, 2> made{};
    std::size_t count = 0, exits = 0, moved = 0;
    Ticket orders = 0, first = std::numeric_limits<Ticket>::max(), last = 0;
    each_named(call.scope.id, [&](std::size_t place, const Lot&) {
        auto& lot = state_.lots[place];
        for (auto& x : lot.exits) {
            if (x.cover != before) continue;
            x.cover = call.number;
            x.legs = legs;
            // Without a distance from the opening all lots of a side have the same levels.
            if (by_lot || side != exit_side(lot)) {
                side = exit_side(lot);
                TrailState trail;
                double reached = 0;
                Ticket tail = 0;
                count = resolve(lot, legs, market_, state_.here, grid_, trail, reached, 0, tail, {}, made);
                for (std::size_t i = 0; i < count && bounded; ++i)
                    bounded = cut_band({made[i].kind, *made[i].level}, *side).has_value();
            }
            assert(count == x.work.size());
            const auto work = x.work.edit();
            if (noted)
                for (const auto& order : work) noted->push_back({order.place, order.level, order.leg, order.first_leg});
            const auto orders_before = orders;
            bool told = false;
            for (std::size_t i = 0; i < count; ++i) {
                auto& order = work[i];
                const auto& next = made[i];
                assert(order.kind == next.kind);
                if (!(order.level == next.level)) {
                    ++orders;
                    told |= order.place <= told_;
                    // It keeps its turn among the orders of its call.
                    order.place = call.number + (order.place > before ? order.place - before : 0);
                    order.first_leg = Passage::Jump;
                    first = std::min(first, order.place);
                    last = std::max(last, order.place);
                }
                const auto text = legs[next.leg].client_terms;
                const bool same_text = order.client_terms == text;
                order.level = next.level;
                order.leg = next.leg;
                order.client_terms = text;
                if (order.reservation) order.reservation = order.last_call = Grant{next.level, order.steps, text};
                if (!same_text) priced(x.number, order);
            }
            ++exits;
            moved += orders != orders_before;
            legs_left_ += told;
        }
    });
    auto what = !exits ? What::Nothing : moved ? What::Replaced : What::Kept;
    state_.tail += orders;
    // If these are just the orders that the last call has sent, one behind the other, their places
    // are right. Else they get them lot by lot, as if the exits were made anew.
    if (orders && !(ranked_alike && moved == exits && first > call.number && last == state_.tail)) {
        state_.tail = call.number;
        for (const auto row : ranked(call.scope))
            for (auto& x : state_.lots[row.index].exits) {
                if (x.cover != call.number) continue;
                what = What::Kept;
                for (auto& order : x.work.edit()) {
                    if (order.place < call.number) continue;
                    order.place = ++state_.tail;
                    what = What::Replaced;
                }
            }
    }
    // The look at the lots finds as little to do as before. The old levels can still bound the band.
    settled_ += settled_ == book_revision_;
    known_.revision = ++book_revision_;
    if (bounded) {
        band->revision = book_revision_;
        standing_.narrow |= orders != 0;
    }
    assert(as_called(call, known_.room));
    return what;
}

std::optional<Outcome> Machine::repeated(Ticket ticket, const Cover& next, bool may_move, std::size_t standing) {
    if (standing >= state_.cover.size() || state_.cover[standing].number != ticket)
        standing = find_call(next.scope, [ticket](const Cover& c) { return c.number == ticket; });
    if (standing == state_.cover.size()) return {};
    auto* const cover = &state_.cover[standing];
    bool moves = false;
    // A trail follows the price of the call, not its words alone. A price that comes or goes is
    // another order.
    const auto same_leg = [&](const Leg& leg, const Leg& old) {
        if (leg.kind == Price::Trail || leg.kind != old.kind || leg.from_opening != old.from_opening
            || !same_number(leg.offset, old.offset) || leg.client_terms != old.client_terms) return false;
        const double level = leg_level(leg);
        if (same_number(level, old.level)) return true;
        moves = true;
        return may_move && !std::isnan(level) && !std::isnan(old.level);
    };
    // Most calls that say something else have other legs, so these come before the words.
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
    if (changes_ && !changes_->whole) {
        auto& levels = changes_->levels;
        changes_->steps.push_back({ticket, cover->number, sends_in(), levels.size(), changes_->prices.size(), moves});
        if (moves)
            for (const auto& leg : cover->legs) levels.push_back(leg.level);
    }
    auto what = What::Nothing;
    if (moves) {
        cover->legs = next.legs;
        for (auto& leg : cover->legs.edit()) leg.level = leg_level(leg);
        what = move_exits(*cover, ticket);
    } else {
        each_named(cover->scope.id, [&](std::size_t place, const Lot&) {
            for (auto& x : state_.lots[place].exits) {
                if (x.cover != ticket) continue;
                x.cover = cover->number;
                what = What::Kept;
            }
        });
    }
    reserved(ticket, cover->number);
    return Outcome{what, cover->terms.key, 0, 0, Why::None, state_.here};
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
    lot.seen = !lot.id.number();
    holdings_.add(steps, below);
    reset_book();
    // From here on only the new lot gets exits.
    const auto gained = gains();
    const Name everything;
    // A close of everything that was called in the middle of this round comes first of all.
    const bool called = round_ && round_->called;
    const auto comes_first = [&](const Cover& c) {
        return called && c.scope.id.empty() && is_close(c.legs) && !is_account_call(c.terms) && called_here(c.number);
    };
    for (std::size_t i = 0; called && i < cover().size(); ++i)
        if (comes_first(cover()[i])) attach(lot, cover()[i], round, true);
    for (bool general : {false, true}) {
        if (state_.cover.empty()) break;
        const auto& name = general ? everything : lot.id;
        if (name.empty() != general) continue;
        for (bool close : {true, false}) {
            calls_by_name_.each(cover(), name, [&](std::size_t place) {
                auto& c = state_.cover[place];
                if (is_close(c.legs) != close || comes_first(c)) return true;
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
    // Behind it the closes that wait have played into this book anew (call_again). What one has taken of its lot stays
    // there, also where a later call has left it no units.
    if (round_ || !closes_wait()) reset_book();
    stops_to_back();
    for (auto* other = round_; other; other = other->outer) collect_anew(*other);
    return fills;
}

// An order that isn't one of its batch has had its turn in the middle of this round. So what the round has
// collected finds its place anew, behind this pass. An exit stands on its lot, if that is still open, and is
// collected from there with the units it has now. An order has its new side and size already (trade_first).
void Machine::collect_anew(Round& round) {
    Queue made; // since this pass began
    made.swap(round.later);
    const auto again = [&](Queued& row) {
        if (!row.waits()) return false;
        if (row.exit) {
            round.collected.erase(row.exit);
            for (const auto& lot : lots())
                for (const auto& x : lot.exits)
                    if (x.number == row.exit) collect(lot, x, round, false);
        } else {
            round.enqueue(std::move(row.order));
            round.later.back().account = row.account;
        }
        row.order.place = 0;
        return true;
    };
    for (auto& row : made) again(row);
    for (auto& row : round.turn) round.pending -= again(row);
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

bool Machine::Take::begins() const { return offer_->round.begins_for(offer_->machine, offer_->due.order); }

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
        const auto side = market ? side_to_close(*order.close) : std::nullopt;
        const bool found = held > 0 || side;
        // Only an order without a side goes back from here, so no price reaches it before its next lot: one
        // with a price loses its side, and at market a close has none while its roster is empty. Beside lots
        // below zero a roster can hold lots and have nothing to close: the position is zero or on their other
        // side, or they add up to nothing. Its close at market would be due here again at once, for ever.
        if (!found && roster && (resting || order.close->empty())) {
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
    // An order that keeps its prices goes on no tick. Its slippage is a plain sum, and a limit has none.
    const double price = order.terms.as_sent
        ? (limit ? raw : raw + sign(order.side) * market_.slippage)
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

// A trade has taken all of this lot, so its exits leave and the calls for it alone end. `before`: see trade_turn().
void Machine::end_exits(Lot& lot, bool before) {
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
    if (!lot.id.empty() && !before) erase_calls(lot.id, [](const Cover&) { return true; });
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

void Machine::close_up(std::size_t gone, std::size_t emptied, std::size_t front, std::size_t back) {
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
        lot_leaves(lot);
        before += ahead;
        return true;
    }), to);
    common_.lot -= before;
}

// What only an exit, a refusal, a call for lots, a lot that leaves others behind or a receiver of
// whole fills needs stands in the functions above, out of the way of every other turn.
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
    if (!state_.cover.empty() && &round == round_) end_idle_closes(&order);
    const bool stands = due.exit && leave_lot(due, round, told);
    // The order is gone, also one that is refused.
    deal.refused = refusal(order, price, round.at_print());
    if (deal.refused) return refuse_turn(deal, due, round, affected);
    if (order.team) act(order.terms.group, order.team, &due, &round, nullptr, affected);
    // It waits again before the fill is told: whoever listens can move or cancel it.
    if (due.rest) leave_rest(due);
    std::uint64_t partial = 0; // Only the last cut can leave a lot to review. This is its arrival.
    std::size_t emptied = 0, front = lots().size(), back = 0; // lots, and the places of the first and the last of them
    // An order that goes by a number trades as if it had come before the calls that wait.
    const bool before = !state_.cover.empty() && order.terms.key.number() && sends_in();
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
            remember_held(lot.id, lot.seen);
            if (lot.exits.capacity() || !state_.cover.empty()) end_exits(lot, before);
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
        const Steps closed = along(order.side, wrapped_difference(rest, order.steps));
        booked({deal.taken.front().lot, closed, price, false, order.place, order.steps, deal.taken,
                rest, lot_side(closed, false) == order.side}, order);
    }
    // The booking callback can borrow the book before spent lots leave.
    lose();
    if (closes_ || round.closes) end_closes(round, deal);
    const std::size_t gone = lots().size() - holdings_.live();
    if (gone && gone == lots().size()) {
        // Mostly nothing is left. Then no lot has to move.
        lots_by_name_.first_leave(lots(), gone);
        for (const auto& lot : lots()) lot_leaves(lot);
        common_.lot -= std::min(common_.lot, gone);
        state_.lots.clear();
    } else if (gone && clean < lots().size()) {
        close_up(gone, emptied, front, back);
    }
    if (due.owner && order.terms.takes_once()) end_general_call(order);
    if (const auto i = partial ? find_lot(partial) : std::nullopt) {
        round.keeps_turns = before;
        review(state_.lots[*i], round, price, 0, nullptr, false, &order);
        round.keeps_turns = false;
        wake_at(state_.lots[*i], round.passage());
    }
    // An instruction for which an order can still open stands for the next lot. One that was called in the middle of
    // this round is there for what the older orders leave, so also for the lot that such an order opens here.
    if (!state_.cover.empty() && (before || lots().empty()) && !deal.taken.empty()) {
        const bool leaves = rest && !called_here(order.place);
        const auto stays = [&](const Cover& c) {
            if (leaves && called_here(c.number)) return true;
            if (!before) return false;
            // Behind an order that goes by a number a call stands on if it could be made now (rule 9): for a lot that
            // is held or that opens here, or for an order called before it that can still open one. A close waits for
            // none. One for all lots, a close or an exit, also stands for the next one that such an order opens: a
            // host can turn the position with two orders as well as with one. end_idle_closes() says up to when.
            return has_named(c.scope.id) || c.scope.id.empty()
                || (!is_close(c.legs) && carried(c.scope, c.number));
        };
        erase_calls([&](const Cover& c) {
            return !c.waiting && (is_account_call(c.terms) ? lots().empty() : !stays(c));
        });
        if (before)
            for (auto& c : state_.cover)
                c.waiting |= !is_close(c.legs) && !has_named(c.scope.id) && carried(c.scope, c.number);
    }
    if (rest) {
        deal.opened = rest;
        const auto found = open(order, deal, round);
        if (told) {
            tell_arms(*told);
            told_ = state_.tail;
        }
        // A margin call found by that look goes into the queue behind the exits.
        if (money_) update(found, along(order.side, rest), &order);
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
    const bool rises = to > from;
    from = mark(from);
    const auto unseen = unseen_level(/*falls=*/end < from);
    std::optional<double> stop, limit, other[2]; // the nearest of each kind, of the others on a tick and between two
    // Says whether the price is met at `from`. So is a stop that rides the unseen level there: the way that leaves
    // doesn't see it, and it hides no other one. An order whose prices stay what they are is seen at every level.
    const auto consider = [&](Price price, Side side, const Instruction& terms, bool beyond = false) {
        const auto due = trigger(price, side, terms);
        // Between two ticks a level is asked with the prices themselves, from where the way stands.
        const bool own = terms.as_sent, raw = own && !(on_a_tick(due.level) && on_a_tick(state_.here) && on_a_tick(to));
        const double begin = raw ? state_.here : from, tick = raw ? 0 : market_.tick;
        // A stop-limit that waits for its stop is one of the stops.
        auto& nearest = own ? other[raw] : due.kind == Price::Stop || due.kind == Price::StopLimit ? stop
                      : due.kind == Price::Limit ? limit : other[0];
        const bool met = due.reached(side, begin, tick, beyond && leaving && (own || due.level != unseen));
        if (!met && due.reached(side, nearest.value_or(raw ? to : end), tick, beyond)) nearest = due.level;
        return met;
    };
    const auto next_point = [&] {
        // Decide visibility only after the nearest of each kind has hidden the rest.
        const auto nearer = [&](const std::optional<double>& a, const std::optional<double>& b) {
            return !a || (b && (rises ? *b < *a : *b > *a)) ? b : a;
        };
        auto first = nearer(other[0], other[1]);
        for (const auto& at : {stop, limit})
            if (at != unseen) first = nearer(first, at);
        return first;
    };
    // An order that the way's end leaves alone has nothing on the way either. Where the way
    // begins it can only be the stop of a trail, and only for one that leaves from here.
    const auto start = leaving ? std::optional{from} : std::nullopt;
    if (reachable)
        for (auto slot = due_from(0, end, start); slot < orders().size(); slot = due_from(slot + 1, end, start)) {
            count_work(&order_action::TradeWork::queue_rows);
            const auto& order = orders()[slot];
            if (order.has_side() && !order.asleep()
                && consider(order.working_price(), order.side, order.terms, rides_best(order))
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

void Machine::begin_tick(double price, bool waits) {
    ++state_.tick;
    state_.here = price;
    if (!waits) state_.run_past.clear(); // one that had no turn at the last price is like any other now
}

Fills Machine::jump(double price, const AtTurn& receive) {
    return jump(price, receive, {});
}

Fills Machine::jump(double price, const AtTurn& receive, const Eligible& eligible,
                    std::optional<std::uint64_t> announced, bool opens, std::uint64_t unasked, bool leaves,
                    bool made) {
    check_finite("price", price);
    begin_tick(price);
    // A jump must reach the same distance as a move, but trades at the opening price.
    Round round{match_, mark(price), price, From::NextPoint, Visit::Opening};
    round.announced = announced;
    round.unasked = unasked;
    round.opens = opens;
    if (leaves && market_.trail_meets_at_best) round.stood = arrivals_;
    // It is shown ahead of every turn here, so the trails first meet the lots that a calculation has bought at once.
    if (!round.stood) bind_trails(eligible);
    if (made) held_lots_see(round, /*made=*/true);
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
                     std::optional<double> onward, bool turns_here) {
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
    if (onward) round.goes_on(*this, *onward);
    round.halts(*this);
    if (price == origin) {
        round.begins_here();
        ++state_.tick;
        state_.here = price;
        // Between two ticks an order whose prices stay what they are is asked with the price itself, on the way, too.
        if (!on_a_tick(price)) round.chart = price;
        // A host with a say knows whether the account's order may trade here.
        if (eligible) take_call(round, eligible);
        // What the way here has run past unseen has its turn in this round if the way goes on from
        // here, and still waits for it if not.
        if (onward && turns_here) round.meet_run_past(*this);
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
    round.goes_on(*this, to);
    round.departs = true;
    Fills fills;
    drain(round, fills, receive, eligible);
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
            legs_left_ += row.place <= told_;
            row.place = ++state_.tail;
            row.reservation = Grant{level, x.made, row.client_terms};
        }
        row.level = level;
        if (!pushed.nearest || sign(side) * (level - *pushed.nearest) < 0) pushed.nearest = level;
    }
    // What a better price asks for is noted as the last call, as in make().
    const auto asked = [&](const Working& price) {
        return price.level ? std::optional{Grant{price.level, x.made, price.client_terms}} : std::nullopt;
    };
    if (std::any_of(x.work.begin(), x.work.end(),
                    [&](const Working& price) { return !(price.last_call == asked(price)); }))
        for (auto& price : x.work.edit()) price.last_call = asked(price);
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
    if (tick && round.visit == Visit::OnTheWay) round.paused = tick;
    // A halt on the way here has shown the trails all of an extreme that goes no farther than the start.
    if (!tick && round.visit == Visit::Extreme && round.paused == round.price)
        return round.chart != round.price && follow(&round, round.chart); // one that is an order follows the print
    const bool none_starts = round.starts_none(*this);
    // A zero is shown behind the orders of the first price after the call: a lot that leaves there hasn't seen it
    // (recorded). The look behind a closing calculation still stands at the price of the call.
    const auto shows_zero = [&](const TrailState& trail) {
        return trail.shows_zero() && round.visit != Visit::AfterClose;
    };
    // Only a moving trail needs the original queue order preserved.
    const auto moves = [&](const Lot& lot) {
        return std::any_of(lot.exits.begin(), lot.exits.end(), [&](const Exit& exit) {
            return shows_zero(exit.trail)
                || ((exit.trail.best || !none_starts) && next_best(lot, exit.trail, print).has_value());
        });
    };
    // No trail starts or moves at a price at which nobody traded, or where the way only goes on.
    if (round.visit == Visit::Carried || round.departs) return false;
    // One that is an order of its own starts at its turn and moves here. A print moves it ahead of
    // the round, unless the walk leaves that print again. What such a print has jumped over starts here.
    bool moved = !round.counted && follow(&round, round.chart);
    if (std::exchange(round.starts, false)) moved |= start_behind(round);
    if (!exits_ || std::none_of(lots().begin() + first, lots().end(), moves)) return moved;
    TrailRows exits = std::move(trail_rows_); // A halt inside this one finds none and makes its own.
    exits.clear();
    // Mostly the lots stand in the order in which their trails were sent.
    bool in_order = true;
    Ticket last = 0;
    for (std::size_t i = first; i < lots().size(); ++i)
        for (std::size_t j = 0; j < lots()[i].exits.size(); ++j) {
            if (shows_zero(lots()[i].exits[j].trail)) {
                standing_.band.reset(); // it was shut for this look alone
                state_.lots[i].exits[j].trail.zero = false;
                if (money_) money_->sees_zero(lots()[i].number);
            }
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
        // Such a print moves the trails that are orders before the first turn at it, unless their stops
        // are orders of their own.
        if (!round.stood) {
            follow(&round, round.chart);
            stops_to_back();
        }
    }
    const auto first = rounds(round, fills, receive, eligible);
    if (round.at_start) pass_start(round, fills, receive, eligible);
    // If the walk leaves the price again, a stop that has moved to it has its turn there (depart(), and
    // behind a single trade leave_leg()). What runs has seen the prices of a way already.
    if (round.stood) {
        if (round.visit == Visit::Opening || round.leg) trails(round);
        else if (round.starts) start_behind(round);
    // Without an exit and an order of its own no trail stands.
    } else if (exits_ || closes_) {
        trade_trails(round, first, fills, receive, eligible);
    }
    stops_to_back();
}

void Machine::trade_trails(Round& round, std::size_t first, Fills& fills, const AtTurn& receive,
                           const Eligible& eligible) {
    const auto start = stands(round.price, first);
    if (round.visit == Visit::OnTheWay && !start) return;
    if (trails(round, first, start)) rounds(round, fills, receive, eligible);
    if (start && trails(round)) rounds(round, fills, receive, eligible);
}

// No trail looks at the price behind these rounds, but one that has lost its last lot in them has seen it.
void Machine::drain(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    rounds(round, fills, receive, eligible);
    stops_to_back();
}

// What the way here has run past unseen has its turn at once, unless a start stands here: that
// one brings a second round. So does a fill that has sent the way back. And on the tick where the
// way ends, its end comes first.
void Machine::take_run_past(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    if (state_.run_past.empty() || start_at(round.price)) return;
    if (round.onward && (state_.here != round.price || on_one_tick(round.price, *round.onward)
                         || (halts_at_starts && start_here(/*meets=*/false)))) return;
    round.meet_run_past(*this);
    drain(round, fills, receive, eligible);
}

// The way ends where a trail that is an order waited for its start, and the first round here has taken its lot. So no
// start is left that would bring a second round, and what was run past has its turn at once, as behind the start of an
// exit (Round::between).
void Machine::pass_start(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    round.at_start = false;
    if (state_.run_past.empty() || start_waits(round.price) || start_here(/*meets=*/false)) return;
    round.meet_run_past(*this);
    drain(round, fills, receive, eligible);
}

void Machine::second(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    // Collect once, before any fill can send a call for the next turn.
    take_call(round, eligible);
    round.meet_run_past(*this);
    drain(round, fills, receive, eligible);
}

// Orders can remove a start. Decide whether the price is a halt
// after they trade and before the account can put exits to sleep.
bool Machine::fills_and_trails(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    // An opening call already collected by take_call is no longer in the queue.
    if (round.later.empty() && !Round::needed(*this, round.price)) return false;
    const auto first = rounds(round, fills, receive, eligible);
    if (round.at_start) pass_start(round, fills, receive, eligible);
    const auto start = stands(round.price, first, round.starts_none(*this));
    trails(round, first, start);
    stops_to_back();
    return start.has_value();
}

bool Machine::steps(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    const bool start = fills_and_trails(round, fills, receive, eligible);
    if (state_.here == round.chart) look(round.chart); // else a fill has sent the way back, and it comes here again
    return start;
}

// A start made at this price gets both rounds but no calculation.
void Machine::made_here(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    while (start_at(round.price, round.starts_none(*this))) {
        round.on_bar = shown_ != every_lot;
        steps(round, fills, receive, eligible);
        second(round, fills, receive, eligible);
    }
}

void Machine::arrive(Round& round, double price, Visit visit, const PriceLeg& leg,
                     Fills& fills, const AtTurn& receive, const Eligible& eligible) {
    check_finite("price", price);
    round.price = round.chart = state_.here;
    round.leg = &leg;
    round.paused = leg.paused;
    round.takes_call = leg.takes_call;
    // Between two single trades the way of a script has no halts of its own (Run::prices), so the account looks here at
    // the starts of a host's trails. For a program by itself observed() has done it.
    const bool passes = halts_at_starts && sends_in() && shown_ == every_lot;
    if (passes) {
        state_.here = leg.from;
        pass_starts(round, price, round.price, eligible);
        state_.here = round.price;
    }
    if (round.inside()) {
        // Continue from the first crossing. A trail start still gets
        // its look and reply. Keep any call it sends for the end.
        do {
            round.between(*this, fills, receive);
            // A limit that wakes here can stand at this very price. It has met it then, like one that never slept.
            if ((sleeps_ || (closes_ && limit_closes())) && wake_at_starts(round)) drain(round, fills, receive, {});
            // Between two ticks the orders that count in ticks have been passed up to the last one.
            const double from = eligible && !on_a_tick(round.price)
                ? tick_beside(round.price, price < round.price) : state_.here;
            const double to = next_to_tick(from, price, leg.to).value_or(leg.to);
            if (passes) pass_starts(round, price, to, eligible);
            round.price = round.chart = to;
        } while (round.inside());
        // The first round here in which orders trade. Up to it they are only marked.
        round.counted = (price - leg.from) * (leg.to - price) > 0;
        if (start_at(leg.to)) round.between(*this, fills, receive, eligible);
        round.counted = false;
    }
    round.chart = price;
    round.visit = visit;
    round.arrived_from(leg.from);
    round.begin_move(*this, price);
}

void Machine::pass_starts(Round& round, double price, double to, const Eligible& eligible) {
    const bool falls = price < state_.here;
    const double end = tick_count(to);
    while (const auto start = next_start(price)) {
        const double at = tick_count(*start);
        if (falls ? at < end : at > end) return;
        state_.here = *start;
        comes_to_start(/*shows=*/false);
        if (at == end && start_at(to)) continue;
        look(*start);
        take_call(round, eligible);
    }
}

Fills Machine::observed(double price, const AtTurn& receive, const Eligible& eligible,
                        std::optional<std::uint64_t> announced, const AtStart& look_at_start) {
    Round round{match_, price, price, From::NextPoint, Visit::OnTheWay};
    // No order trades between two single trades, and a trail that runs learns nothing there: one of the two is better
    // for it. If the start is its own, it has been there now. Any other trail starts on this way (begin_trail()). What
    // the account sends at a start leaves the queue there, as behind the start of an exit (second()).
    const double from = state_.here;
    while (const auto start = look_at_start ? next_start(price) : std::nullopt) {
        state_.here = *start;
        comes_to_start(/*shows=*/false);
        look_at_start(*start);
        take_call(round, eligible);
    }
    state_.here = from;
    // Crossings belong to the orders already working on this leg. A stop
    // arms its limit only in the round at the print, after those crossings.
    const PriceLeg leg{state_.here, mark(price), Passage::Jump};
    state_.here = next_to_tick(leg.from, price, leg.to).value_or(leg.to);
    Fills fills;
    // A print is a price of its own: the trails see it even where a start has just halted.
    arrive(round, price, Visit::Point, leg, fills, receive, eligible);
    round.announced = announced;
    if (market_.trail_meets_at_best) round.stood = arrivals_;
    else bind_trails(eligible); // as in jump()
    trade(round, fills, receive, eligible);
    return fills;
}

void Machine::met_print(const Eligible& met) {
    rest_limits();
    if (!state_.at_market.empty()) write_out();
    // The orders of the last calculation have rested already, as start() left
    // them. Nobody has to say of an order that has rested whether it met this print.
    // One that the print has run past unseen meets it at its turn.
    for (auto it = state_.orders.begin() + standing_.rested; it != state_.orders.end(); ++it) {
        if (it->first_leg == Passage::Continuous || state_.run_past.count(it->place) || (met && !met(*it))) continue;
        it->first_leg = Passage::Continuous;
        changed_queue();
    }
}

Fills Machine::halt(double price, Visit visit, const PriceLeg& leg, const AtTurn& receive,
                    const Eligible& eligible, std::optional<std::uint64_t> announced, double first) {
    Fills fills;
    Round round{match_, price, price, From::NextPoint, Visit::OnTheWay};
    round.halted = std::exchange(state_.here, first);
    arrive(round, price, visit, leg, fills, receive, eligible);
    // A carried call joins the round of a live chart's state, or of an opening, at its place in
    // the queue. A closing jump leaves it available to the calculation.
    if (std::exchange(round.takes_call, false)) take_call(round);
    round.comes_from(*this, leg.from);
    round.halts(*this);
    round.opens = visit == Visit::Opening;
    if (round.opens) {
        round.announced = announced;
        take_call(round, eligible);
    }
    // The way has led up to this price with every lot that is held, so the trail of one that goes here counts it. An
    // opening and a single trade are prices by themselves: there the trails first meet the lots that a calculation has
    // bought at once.
    if (round.opens || shown_ == every_lot) bind_trails(eligible);
    held_lots_see(round);
    // As a print does, an opening moves the trails that are orders before the first turn at it. So does
    // the end of a way, where no stop of theirs is met at its best price.
    if (round.opens || !market_.trail_meets_at_best) follow(&round, round.chart);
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
        held_lots_see(round); // as in halt()
        trails(round);
        stops_to_back(); // ahead of what the calculation at this price sends
    } else if (visit == Visit::Opening || step_shows()) {
        saw_quiet(/*every=*/shown_ == every_lot); // as in halt()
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

Fills Machine::reply(const AtTurn& receive, const Eligible& eligible, std::optional<double> onward) {
    const auto tick = Round::reachable_tick(*this, state_.here);
    if (!tick) return {};
    Round round{match_, *tick, state_.here};
    if (onward) round.goes_on(*this, *onward);
    round.halts(*this);
    round.begins_here();
    Fills fills;
    // Repeating a halt cannot make an order from a later decision eligible.
    second(round, fills, receive, eligible);
    if (std::exchange(round.starts, false) && start_behind(round)) stops_to_back();
    made_here(round, fills, receive, eligible);
    // The trail of an exit that didn't count the price of its call begins with the one from which the
    // way goes on.
    if (exits_ && !market_.trail_counts_call && trails(round)) rounds(round, fills, receive, eligible);
    return fills;
}

Fills Machine::between(double price, PriceLeg* leg, const AtTurn& receive, const Eligible& eligible,
                       std::optional<double> onward, bool counted) {
    Round round{call_pool(), price, price, From::NextPoint, Visit::OnTheWay};
    round.leg = leg;
    round.takes_call = leg && leg->takes_call;
    round.counted = counted;
    round.halted = state_.here;
    if (onward) round.goes_on(*this, *onward);
    round.comes_from(*this, state_.here);
    round.halts(*this);
    Fills fills;
    round.between(*this, fills, receive, eligible);
    if (counted) state_.here = *round.halted; // where the orders have had their turn last that weren't asked here
    if (leg) { // for the round at the end of the leg
        leg->paused = round.paused;
        leg->takes_call = round.takes_call;
    }
    return fills;
}

bool Machine::trail_waits_here() {
    bool waits = false;
    if (market_.trail_meets_at_best)
        trails_.each(state_.orders, [&](Order& order) {
            waits |= order.has_side() && !order.terms.as_sent
                && order.working_price().reached(order.side, mark(state_.here), market_.tick);
        });
    return waits;
}

Fills Machine::leave_leg(const PriceLeg& leg, const AtTurn& receive, const Eligible& eligible) {
    Fills fills;
    if (state_.run_past.empty() && !exits_ && !trail_waits_here()) return fills;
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
    if (!round.later.empty()) {
        round.after = state_.tail; // Only the exits made by these fills may follow. A call waits.
        drain(round, fills, receive, eligible);
    }
    if (trail_waits_here()) {
        Round rest{match_, leg.to, state_.here};
        rest.leg = &leg;
        rest.departs = true;
        drain(rest, fills, receive, eligible);
    }
    return fills;
}

void Machine::closing_look() {
    const double chart = state_.here;
    const double tick = mark(chart);
    look(chart);
    if (!exits_) return;
    Round round{match_, tick, chart, From::NextPoint, Visit::AfterClose};
    round.on_bar = shown_ != every_lot; // as in after_close()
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
    // The final look moves stops for the next opening. On a made bar a lot that has come since the close was shown
    // counts that opening (held_lots_see()).
    round.on_bar = shown_ != every_lot;
    trails(round);
    stops_to_back();
    return fills;
}

bool Machine::trails_saw() const {
    if (round_ && round_->only_markets) return false;
    for (const auto* round = round_; round; round = round->outer)
        if (round->looks_later()) return false;
    return true;
}

bool Machine::call_follows(bool only_markets) const {
    const double tick = mark(state_.here);
    const auto call = std::find_if(first_possible_call(), orders().end(), [](const Order& o) { return o.margin; });
    return call != orders().end() && std::any_of(orders().begin(), call, [&](const Order& o) {
        return o.terms.key.number() && (!only_markets || o.price.kind == Price::Market) && o.has_side() && !o.asleep()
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
        // A limit is due by the price that trades, never by a halt that another order has made on the way there.
        if ((p.kind == Price::Limit || !round.met.count(p.place))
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
    Turn due{std::move(order), lot.number, x.number, named_leg(lot, x, p, round.price)};
    collected(x, p);
    if (x.legs[due.leg].kind == Price::Trail) due.trigger = x.trail.trigger();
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
    const bool raw = started.terms.as_sent && !(on_a_tick(started.price.level) && on_a_tick(price));
    if (!started.price.reached(*side, raw ? price : mark(price), raw ? 0 : market_.tick)) return false;
    *order = std::move(started);
    begin_trail(order - state_.orders.begin(), price, nullptr);
    return true;
}

// The price that a trail reaches where it starts: its start, or this one where it lies beyond.
static double reached_start(const Order& order, double price) {
    const double start = order.price.level;
    return order.side == Side::Buy ? std::min(start, price) : std::max(start, price);
}

Order Machine::started(Order order, double price) const {
    trail_from(order, first_best(order, reached_start(order, price), /*at_call=*/false));
    return order;
}

// It does if the walk leaves the print that has jumped over its start, or halts at starts, and one of
// its lots stood before. A lot that comes at this price starts it at once, and so does a fill of this round
// that has armed it, whatever was held before. Where the walk doesn't halt at starts, one at this very price
// is met like a level.
bool Machine::starts_behind(const Order& order, const Round& round) const {
    if (!round.stood || order.armed || order.price.kind != Price::Trail || !round.first_ticket(order.place))
        return false;
    if (!halts_at_starts
        && (sees_opening(order.terms) || on_tick_of(order.price, order.side, round.price))) return false;
    return had_lots(order, *round.stood) && !met_at_start(order, round);
}

// The way to a single trade has come past the start of a trail. The trail itself looks behind the orders of that trade,
// but the closes of its lots wake here, so they have their turn among these orders. Behind a limit that is reached
// nobody wakes, and the trail has no stop to trade there either.
bool Machine::wake_at_starts(const Round& round) {
    bool woken = false;
    for (auto slot = first_due(round.price); slot < orders().size(); slot = due_from(slot + 1, round.price)) {
        auto& o = state_.orders[slot];
        if (o.price.kind != Price::Trail || o.armed || !o.close || !o.has_side() || !round.over_start(*this, o))
            continue;
        if (limit_closes()) put_to_sleep(o);
        else woken |= wake_closes(*o.close, round.passage(), o.began);
    }
    stops_to_back();
    return woken;
}

bool Machine::had_lots(const Order& order, std::uint64_t stood) const {
    if (!order.close) return true; // it names units, and waits for no lot
    // Who keeps the lots of such a roster says since when there are any.
    if (order.close->set && order.close->set->elsewhere) return order.close->set->since <= stood;
    bool had = false;
    each_lot(*order.close, [&](std::size_t, const Lot& lot) {
        had = lot.arrival <= stood;
        return false; // the first one is the oldest
    });
    return had;
}

// The start of the trail lies between the last price and this one, and so does its stop there. A price
// on the tick of the start has come no farther, and one that sleeps has no stop.
bool Machine::met_at_start(const Order& order, const Round& round) const {
    if (!round.stood || !round.jumps() || order.armed || order.price.kind != Price::Trail
        || order.terms.from == From::Asleep || order.terms.as_sent || sees_opening(order.terms)) return false;
    return round.over_start(*this, order) && had_lots(order, *round.stood)
        && started(order, order.price.level).working_price().reached(order.side, start_tick(order), market_.tick);
}

bool Machine::start_behind(Round& round) {
    bool started = false;
    std::optional<double> start; // the one at which the price here stands
    for (auto slot = first_due(round.price); slot < orders().size(); slot = due_from(slot + 1, round.price)) {
        const auto& order = orders()[slot];
        if (!order.has_side() || !order.price.reached(order.side, round.here(order.terms), market_.tick)
            || !starts_behind(order, round) || order.place <= round.after
            || !round.eligible(order, *round.admitted) || sent_since(order, round)) continue;
        begin_trail(slot, round.chart, &round);
        started = true;
        if (order.start_ahead && at_its_start(order)) start = start_tick(order);
    }
    // Every running trail sees that tick in the same look (comes_to_start()).
    if (start) show(*start);
    return started;
}

// The report has the price that the trail has reached and its best one, which can be from before and
// gives it its first stop. That stop comes with its order at the call, and in the round that has
// brought the order. Later on it is one that has just come into being. Behind a limit that has been
// reached no close gets one any more. A trail that has started on the way here, or that a fill has armed
// here, had its order by then.
void Machine::begin_trail(std::size_t slot, double price, const Round* round) {
    auto& order = state_.orders[slot];
    const bool at_call = !round;
    const bool late = order.close && limit_closes() && !sees_opening(order.terms)
        && !(round_ && met_at_start(order, *round_));
    // The way to a single trade has been at the start already, and the account has looked there (observed()).
    // A trail that a fill has armed at this trade has yet to see its start.
    const bool passed = round && round->jumps() && round->over_start(*this, order) && !sees_opening(order.terms);
    if (round_) name_price(order, *round_);
    const double reached = reached_start(order, price);
    const double best = first_best(order, reached, at_call);
    if (money_)
        money_->activated(order.terms, order.place, {order.price, 0, best}, reached, order.side, order.steps, 0);
    trail_from(order, best);
    if (halts_at_starts && std::isfinite(order.sent.level)) order.start_ahead = !passed; // until comes_to_start()
    trails_.add(order.place, slot);
    if (!at_call && !(round_ && order.place > round_->through)) stop_moves(order);
    if (late) put_to_sleep(order);
    else if (order.close) wake_closes(*order.close, round_ ? round_->passage() : Passage::Jump, order.began);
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
    tickets_moved();
    requeued(old, order.place);
    return true;
}

// The first order that crosses in a place has reached its level as it was written, and that is the price there.
void Machine::name_price(const Order& order, const Round& round) {
    if (way.crossed == round.price || !round.crosses(*this, order)) return;
    way.crossed = round.price;
    way.level = level_counts().wrapped(order.sent.level, order.price.reached_above(order.side));
}

// Where the way crosses a stop, it stands at the raw price from which the stop counts. The limit behind it asks the
// price of that place: the level of the stop itself, or of an order that has crossed there before and has reached
// this stop, too. If the limit is good at that price, it has its turn here as well.
double Machine::limit_at_stop(const Order& order, const Round& round) const {
    const auto& due = order.price;
    if (!round.crosses(*this, order)) return due.limit;
    const bool above = due.reached_above(order.side);
    const bool shared = way.crossed == round.price
        && native_matching::in_region(way.level, due.level, /*le=*/!above);
    const double here = shared ? way.level : level_counts().wrapped(order.sent.level, above);
    if (!native_matching::in_region(here, due.limit, /*le=*/above)) return due.limit;
    return above ? std::max(due.limit, due.level) : std::min(due.limit, due.level);
}

void Machine::meet_stop(Order& order, Round& round) {
    const double limit = limit_at_stop(order, round);
    name_price(order, round);
    arm_limit(order, round.here(order.terms));
    round.at_stops |= std::exchange(order.price.limit, limit) != limit;
}

// A limit that has met its stop in this round and still waits behind it counts by itself from there on.
void Machine::limits_wait(const Round& round) {
    for (auto& order : state_.orders) {
        if (order.price.kind != Price::StopLimit || !order.has_side() || order.place <= round.through) continue;
        const double own = counts_from(order.sent, order.side, order.terms, order.close.has_value()).limit;
        if (std::exchange(order.price.limit, own) != own) changed_prices();
    }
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
    const auto over = [&](std::size_t first) {
        end_idle_closes(nullptr);
        // What was called in a round within another one waits for the orders of that one, too.
        if (auto* const outer = on.before) outer->owe(std::exchange(round.owed, Round::Owed::None));
        if (!std::exchange(round.called, false)) return first;
        if (auto* const outer = on.before) {
            outer->called = true;
            for (const auto& order : round.replaced) outer->replaced.push_back(order);
            for (const auto place : round.corrected) outer->corrected.push_back(place);
        } else {
            calls_come();
            round.owed = Round::Owed::None; // what the limit on entries takes away there has put no exit to sleep
        }
        round.replaced.clear();
        round.corrected.clear();
        return first;
    };
    for (;;) {
        std::optional<std::uint64_t> traded;
        if (!state_.at_market.empty() && !round.inside()) {
            // The turn of a short row has one place, and the round around this one may have it.
            // Beside the account's order every order needs a whole row.
            if (on.before || !round.later.empty()) write_out();
            else trade_rows(round, fills, receive, eligible, traded);
        }
        if (orders().empty() && !exits_ && round.later.empty()) return over(lots().size());
        const auto first = trade_batches(round, fills, receive, eligible, traded);
        if (std::exchange(round.at_stops, false)) limits_wait(round);
        if (!state_.at_market.empty() && !round.inside()) continue;
        if (on.before || round.owed == Round::Owed::None || !late_look()) return over(first);
    }
}

// An order in a short row stands alone in its batch, and as long as it waits nothing of another
// kind does. So the next to trade is the first row that is due, with no list, index or batch to
// look at. That goes on until none is due, or until something else stands.
void Machine::trade_rows(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible,
                         std::optional<std::uint64_t>& traded) {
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
        if (!alone()) {
            traded = batch;
            return;
        }
        batch_ended(batch);
        if (!alone()) return;
        slot = 0; // whoever has heard of it can have cancelled or replaced any of them
    }
}

std::size_t Machine::trade_batches(Round& round, Fills& fills, const AtTurn& receive, const Eligible& eligible,
                                   const std::optional<std::uint64_t>& traded) {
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
        if (!due.reached(order.side, round.here(order.terms), market_.tick)
            || !round.reached(*this, order, due, rides_best(order))) return false;
        const bool waits = starts_behind(order, round);
        round.starts |= waits;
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
    round.two_send = sends_in() != 0;
    std::uint64_t batch = 0; // The one that has the turn. The others wait for theirs.
    const auto has_turn = [&](const Instruction& terms) { return round.batch_of(terms) == batch; };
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
            const bool starts = to_start(o);
            if (!has_turn(o.terms) || (closes && !o.closes_at_price())
                || (starts ? !met_at_start(o, round) : o.working_price().kind == Price::Limit)
                || !(seen(o) || is_due(o))) return false;
            if (starts) begin_trail(slot, o.price.level, &round); // on the way here, where its stop was met
            removing(o);
            // A member still, but it waits for its turn elsewhere.
            if (o.team) members_[{o.team, o.joined}].row = std::string::npos;
            round.enqueue(std::move(o));
            return true;
        });
    };
    // The due markets and stops of the exits.
    const auto collect_exits = [&](std::size_t first) {
        for (std::size_t i = first; i < lots().size(); ++i) {
            for (const auto& x : lots()[i].exits) {
                count_work(&order_action::TradeWork::exit_rows);
                if (!has_turn(x.terms)) others = true;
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
    const auto behind = [](const auto& a, const auto& b) { return b < a; };
    // Where the lots begin that have come since the one with this arrival.
    const auto newer_lots = [&](std::uint64_t last) {
        auto place = lots().size();
        while (place && lots()[place - 1].arrival > last) --place;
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
                if (!has_turn(x.terms)) {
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
                if (has_turn(x.terms))
                    due_prices(lot, x, round, of_limits, eligible, [&](const Working&, const Order& order) {
                        const Due due{turn_of(order), nth++, lot.arrival, x.number};
                        if (!first || due < *first) first = due;
                    });
        return first ? expected && first->turn == expected->turn && first->exit == expected->exit
                     : !expected;
    };
    // The ticks that reach no exit of the lots. Mostly the price lies between them, and then no fill here has to ask
    // each exit anew. They leave out the price of every exit, also of one that sleeps or has no units left, for it
    // can come back while this price lasts. An exit that stood before gets another price only as the book gains
    // (gains()): a call, also one in the notice of a fill, a look and a trail that goes along all count there. Then
    // they are drawn anew. A lot that has come since joins them with its exits. Once this price reaches one, each is
    // asked as before, and the next price, however near, draws its own.
    struct {
        std::optional<std::uint64_t> gained; // what the book had gained when they were drawn
        std::uint64_t last = 0; // the arrival of the last lot in them
        Band ticks;
        bool reached = false;
    } apart;
    // Builds with assertions ask them all the same.
    [[maybe_unused]] const auto one_is_due = [&] {
        bool due = false;
        for (const auto& lot : lots())
            for (const auto& x : lot.exits)
                due_prices(lot, x, round, std::nullopt, eligible, [&](const Working&, const Order&) { due = true; });
        return due;
    };
    const auto none_in_reach = [&] {
        // A stop that the way has met before has its turn wherever the price is now. Where two send, an exit can stand
        // between two batches of the calculations (Round::batch_of). There each is asked.
        if (apart.reached || !round.met.empty() || round.two_send) return false;
        const bool drawn = apart.gained == gains();
        if (!drawn) apart.ticks = {};
        for (std::size_t i = drawn ? newer_lots(apart.last) : 0; i < lots().size(); ++i) {
            const auto side = exit_side(lots()[i]);
            for (const auto& x : lots()[i].exits) {
                count_work(&order_action::TradeWork::exit_rows);
                for (const auto& p : x.work) {
                    if (!p.level) continue;
                    const Price due{p.kind, *p.level};
                    if (!has_level(due)) apart.reached = true; // by every price
                    else apart.ticks.edge(due.reached_above(side), index_tick(due, side, x.terms.as_sent));
                }
            }
        }
        apart.gained = gains();
        apart.last = lots().back().arrival;
        const double tick = order_action::tick_index(round.price, market_.tick);
        apart.reached |= !apart.ticks.holds(tick, tick);
        assert(apart.reached || !one_is_due());
        return !apart.reached;
    };
    // The limits of the queue that this batch can still trade here, in a heap by their turns. Each fill asks for the
    // next one, and a walk over all that wait costs as much as this heap. So once a walk has found many of them due,
    // the next one makes it. A fill leaves the others as they stand. From there on only the one on top is asked, and
    // what has come to the back of the queue since. Where an order has changed in its row, the heap is made anew
    // (Round::astray). Nothing but limits may stand here for the batch then: a stop, a trail or a close comes to its
    // turn in other ways, and beside one of these every fill walks until the batch has ended. Builds with assertions
    // make it wherever two are due, and walk beside it.
#ifdef NDEBUG
    constexpr std::size_t many = 16;
#else
    constexpr std::size_t many = 2;
#endif
    enum class Heap { None, Wanted, Made, InVain };
    using Rank = decltype(Due::turn);
    struct {
        Heap state = Heap::None;
        std::vector<Rank, detail::Live<Rank>> rest;
        Ticket last = 0; // no order has come since that one
        std::optional<bool> ascend; // do the tickets, from the front of the queue on? Asked when one isn't found
    } crowd;
    // Asks the orders that stand here from this slot on. False: something else has or can get a turn.
    const auto join_crowd = [&](std::size_t slot) {
        if (closes_ || !trails_.empty()) return false;
        for (; slot < orders().size(); slot = due_from(slot + 1, round.price)) {
            count_work(&order_action::TradeWork::queue_rows);
            const auto& o = orders()[slot];
            if (!has_turn(o.terms) || o.margin) continue;
            if (o.close || o.price.kind == Price::Trail) return false;
            if (!reaches(o)) continue;
            if (o.working_price().kind != Price::Limit) return false;
            crowd.rest.push_back(turn_of(o));
            std::push_heap(crowd.rest.begin(), crowd.rest.end(), behind);
        }
        return true;
    };
    // Does the heap know all that can have a turn here? Then no order has a start or a stop to meet.
    const auto crowd_stands = [&] {
        if (crowd.state != Heap::Made) return false;
        if (round.astray) {
            crowd.state = Heap::Wanted;
            return false;
        }
        auto newer = orders().size();
        while (newer && orders()[newer - 1].place > crowd.last) --newer;
        if (newer < orders().size()) crowd.last = orders().back().place;
        if (!join_crowd(due_from(newer, round.price))) crowd.state = Heap::InVain;
        return crowd.state == Heap::Made;
    };
    // Where the order with this ticket stands. The number of orders: it has left.
    const auto slot_with = [&](Ticket place) {
        std::size_t first = 0;
        for (auto end = orders().size(); first < end;) {
            count_work(&order_action::TradeWork::queued);
            const auto middle = first + (end - first) / 2;
            if (orders()[middle].place < place) first = middle + 1;
            else end = middle;
        }
        if (first < orders().size() && orders()[first].place == place) return first;
        if (!crowd.ascend) {
            count_work(&order_action::TradeWork::queued, orders().size());
            crowd.ascend = std::is_sorted(orders().begin(), orders().end(),
                                          [](const Order& a, const Order& b) { return a.place < b.place; });
        }
        return *crowd.ascend ? orders().size() : row_of(place);
    };
    // The slot of the limit on top, which is asked again. The number of orders: the heap is empty, or it can't say.
    const auto next_of_crowd = [&]() -> std::size_t {
        if (!crowd_stands() && crowd.state == Heap::Wanted) {
            crowd.rest.clear();
            crowd.last = state_.tail;
            crowd.ascend.reset();
            round.astray = false;
            crowd.state = join_crowd(first_due(round.price)) ? Heap::Made : Heap::InVain;
        }
        for (; crowd.state == Heap::Made && !crowd.rest.empty(); crowd.rest.pop_back()) {
            const auto slot = slot_with(std::get<4>(crowd.rest.front())); // its ticket, the last word of priority()
            if (slot != orders().size()) {
                if (is_due(orders()[slot])) return slot;
                crowd.state = Heap::InVain; // it has no turn yet, and only a walk sees when that comes
            }
            std::pop_heap(crowd.rest.begin(), crowd.rest.end(), behind);
        }
        return orders().size();
    };
    // Builds with assertions ask every order all the same, and find none that comes before this one.
    [[maybe_unused]] const auto goes_first = [&](std::size_t slot) {
        return std::none_of(orders().begin(), orders().end(), [&](const Order& o) {
            return has_turn(o.terms) && !to_start(o) && is_due(o) && turn_of(o) < turn_of(orders()[slot]);
        });
    };
    // The price comes first: a stop beyond it is not asked for its birth.
    const auto meets_stop = [&](const Order& o) {
        return has_turn(o.terms) && o.price.kind == Price::StopLimit && !o.armed && o.has_side()
            && o.price.reached(o.side, round.here(o.terms), market_.tick) && round.reached(*this, o, o.price)
            && ready(o);
    };
    // Trails look behind the fills of a price. One that has come to its start and whose stop this
    // price meets, too, starts behind the limits here. A child begins with its opening.
    const auto starts_last = [&](const Order& o) {
        return market_.trail_meets_at_best && !o.terms.as_sent && !sees_opening(o.terms)
            && started(o, round.chart).working_price().reached(o.side, round.price, market_.tick);
    };
    bool last = false; // such a trail stands here
    const auto arm = [&] {
        if (crowd_stands()) {
            assert(std::none_of(orders().begin(), orders().end(), [&](const Order& o) {
                return has_turn(o.terms) && ((to_start(o) && is_due(o)) || meets_stop(o));
            }));
            return;
        }
        for (auto slot = first_due(round.price); slot < orders().size(); slot = due_from(slot + 1, round.price)) {
            count_work(&order_action::TradeWork::queue_rows);
            auto& o = state_.orders[slot];
            if (to_start(o) && has_turn(o.terms) && is_due(o) && !met_at_start(o, round)) {
                if (starts_last(o)) last = true;
                else begin_trail(slot, round.chart, &round);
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
                meet_stop(*next, round);
                round.moved(old, next->place);
                if (money_)
                    money_->activated(next->terms, next->place, {next->price}, round.here(next->terms), next->side,
                                      next->steps, 0);
            }
        }
    };
    const auto start_last = [&] {
        for (auto slot = first_due(round.price); slot < orders().size(); slot = due_from(slot + 1, round.price)) {
            count_work(&order_action::TradeWork::queue_rows);
            const auto& o = orders()[slot];
            if (to_start(o) && has_turn(o.terms) && is_due(o)) begin_trail(slot, round.chart, &round);
        }
        collect_orders(false);
    };
    // Which orders of another one stand between the batches of the calculations here (Round::batch_of)? A fill can
    // bring one or take one away, so each question for the next turn asks this again.
    const auto ask_others = [&] {
        if (!round.two_send) return;
        index_orders();
        round.others_due.clear();
        for (auto slot = first_due(round.price); slot < orders().size(); slot = due_from(slot + 1, round.price)) {
            count_work(&order_action::TradeWork::queue_rows);
            const auto& o = orders()[slot];
            if (o.terms.key.number() && can_trade(o, is_due)) round.others_due.push_back(o.terms.batch);
        }
        std::sort(round.others_due.begin(), round.others_due.end());
        limits.walked.reset(); // a batch of the same count can hold other exits now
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
        // Are they in order again? The one that stands behind a later batch is mostly among the
        // last that came, so a look from the back soon meets it.
        auto& in_order = standing_.ascending;
        if (!in_order && slot < orders().size()) {
            auto behind = orders().size() - 1;
            for (; behind && orders()[behind - 1].terms.batch <= orders()[behind].terms.batch; --behind)
                count_work(&order_action::TradeWork::queue_rows);
            in_order = !behind;
        }
        for (; slot < orders().size(); slot = due_from(slot + 1, round.price)) {
            count_work(&order_action::TradeWork::queue_rows);
            const auto& o = orders()[slot];
            const auto own = round.batch_of(o.terms);
            const bool priced = o.price.kind != Price::Market;
            if (!markets && best && own > best->batch) {
                if (in_order) break;
                continue;
            }
            if (markets && priced) continue;
            const Next next{own, priced, round.number(o), o.place, slot};
            if ((!best || key(next) < key(*best)) && is_due(o)) best = next;
        }
        if (markets || !exits_ || none_in_reach()) return best;
        for (const auto& lot : lots()) {
            for (const auto& x : lot.exits) {
                const auto own = round.batch_of(x.terms);
                if (best && own >= best->batch) continue;
                due_prices(lot, x, round, std::nullopt, eligible, [&](const Working&, const Order&) {
                    best = Next{own, true, 0, 0};
                });
            }
        }
        return best;
    };
    // Has nobody else anything of its batch, and this order nothing to arm or start? As
    // long as no batch lies behind a later one, its neighbours in the queue tell. Where two
    // send, others of its batch can stand farther away.
    const auto alone = [&](std::size_t slot) {
        if (exits_ || !standing_.ascending || round.two_send) return false;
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
        ask_others();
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
        const auto own = round.batch_of(calls.front().order.terms);
        if (next && *next < own && !(found.place && round.number(orders()[found.slot]))) return next;
        // The others of their batch are collected beside them.
        found = {};
        const auto end = std::find_if(calls.begin(), calls.end(),
                                      [&](const Queued& row) { return round.batch_of(row.order.terms) != own; });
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
        batch = round.other_batch(*traded);
        bind_closes(round, batch);
        arm();
        if (closes_) collect_orders(true);
    } else {
        bind_closes(round);
        ask_others();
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
        crowd.state = Heap::None; // it has nobody of the next one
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
        if (exits_ && !none_in_reach()) collect_exits(known ? newer_lots(limits.last) : first_exit);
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
            auto least = next_of_crowd();
            assert(least == queue.size() || goes_first(least));
            // That there is none for this batch, and whether another one waits, only a walk says.
            if (least == queue.size()) {
                std::size_t waiting = 0;
                for (auto i = first_due(round.price); i < queue.size(); i = due_from(i + 1, round.price)) {
                    count_work(&order_action::TradeWork::queue_rows);
                    if (!has_turn(queue[i].terms)) others = true;
                    else if (!to_start(queue[i]) && is_due(queue[i])) {
                        ++waiting;
                        if (least == queue.size() || turn_of(queue[i]) < turn_of(queue[least])) least = i;
                    }
                }
                if (waiting >= many && crowd.state == Heap::None) crowd.state = Heap::Wanted;
            }
            if (book_revision_ != revision) {
                first_exit = 0;
                known = false;
            }
            if (exits_ && !none_in_reach()) {
                find_limits(known ? newer_lots(limits.last) : first_exit, known);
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
                if (crowd.state == Heap::Made && !crowd.rest.empty()) { // it is the one on top
                    std::pop_heap(crowd.rest.begin(), crowd.rest.end(), behind);
                    crowd.rest.pop_back();
                }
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

// A stopped call takes only what the closes before it have left on each lot. Where the script's have left nothing it
// stays all the same, for they can still give units back (recorded). The account's own calls give none back, so behind
// those that have all of a lot a later one is forgotten: without this test a shortage that lasts would add an exit at
// every look. Its place is in front of the first exit that is no close (attach). A close that came with the lot can
// stand behind such an exit.
bool Machine::keeps_nothing(const Order& call) const {
    if (call.terms.highest || !refuses(call.terms)) return false;
    const auto number = call.terms.call;
    return std::all_of(lots().begin(), lots().end(), [number](const Lot& lot) {
        LotClaims claims{lot};
        for (const auto& x : lot.exits) {
            if (!is_close(x.legs)) break;
            if (is_account_call(x.terms) && x.terms.call == number && !lot.spent_exit(x.number)) claims.take(x);
        }
        return !claims.take(number, 1);
    });
}

// Ask the queue, not the book: a cancellation resets the book while a close
// still waits, and a close put to sleep stays played but does not trade.
Steps Machine::position_at_turn(const Order& order) const {
    Steps position = held();
    // An entry or a close that was called in the middle of a round follows the lots until its turn. So it has the
    // size for the lots as they are now, behind what was called there before it.
    const bool here = (order.close || order.close.enters()) && called_here(order.place);
    const auto counts = [&](Ticket place) { return !here || called_here(place); };
    if (round_) {
        // What a round has collected trades ahead of all that stands in the queue: the purchases first, and
        // behind the others of its side what has come since this pass began.
        const auto each = [&](const auto& use) {
            for (const auto* list : {&round_->turn, &round_->later})
                for (const auto& row : *list)
                    if (row.waits() && !row.order.margin && counts(row.order.place)) use(row, list == &round_->later);
        };
        const Queued* found = nullptr;
        bool since = false;
        each([&](const Queued& row, bool later) {
            if (&row.order != &order) return;
            found = &row;
            since = later;
        });
        const auto ahead = [&](const Queued& row, bool later) {
            if (row.first != found->first) return row.first;
            if (later != since) return since;
            return later ? priority(row.order, row.number, row.rank)
                               < priority(found->order, found->number, found->rank)
                         : &row < found;
        };
        each([&](const Queued& row, bool later) {
            if (&row != found && (!found || ahead(row, later))) position += row.order.change();
        });
        if (found) return position;
    }
    const auto turn = [](Side side, Ticket place) {
        return std::make_pair(point_rank(Price::Market, side), place);
    };
    const auto own = turn(order.side, order.place);
    const auto before = [&](Side side, Ticket place) { return turn(side, place) < own && counts(place); };
    for (const auto& other : orders())
        if (!other.margin && other.price.kind == Price::Market && before(other.side, other.place))
            position += other.change();
    for (const auto& other : state_.at_market)
        if (before(other.side, other.place)) position += along(other.side, other.steps);
    if (!exits_) return position;
    for (const auto& lot : lots()) {
        const auto side = exit_side(lot);
        for (const auto& x : lot.exits) {
            if (x.asleep || is_account_call(x.terms) || (round_ && round_->collected.count(x.number))) continue;
            for (const auto& p : x.work)
                if (p.kind == Price::Market && before(side, p.place)) position += sign(side) * p.steps;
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

// Whose stop trades here? The trail that has left its name to a fixed stop at the call has it back if this price
// doesn't reach that stop.
std::size_t Machine::named_leg(const Lot& lot, const Exit& x, const Working& p, double price) {
    if (!x.trail.best || !runs_from_call(x.trail) || x.legs[p.leg].kind != Price::Stop) return p.leg;
    const auto side = exit_side(lot);
    const auto& leg = x.legs[p.leg];
    const auto fixed = on_tick({Price::Stop, leg.from_opening ? lot.opened_at + sign(side) * leg.level : leg.level},
                               side, market_.tick, grid_);
    if (p.level == fixed.level || fixed.reached(side, price, market_.tick)) return p.leg;
    auto own = p;
    own.leg = std::find_if(x.legs.begin(), x.legs.end(), [](const Leg& other) { return other.kind == Price::Trail; })
        - x.legs.begin();
    own.client_terms = x.legs[own.leg].client_terms;
    priced(x.number, own);
    return own.leg;
}

} // namespace pineforge::order_machine
