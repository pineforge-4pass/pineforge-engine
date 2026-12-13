#include <pineforge/order_machine.hpp>
#include <pineforge/order_action.hpp>

#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>
#include <utility>

namespace pineforge::order_machine {
namespace {

Steps sign(Side side) { return side == Side::Buy ? 1 : -1; }

Price trigger(Price price, Side side, double through) {
    if (price.kind == Price::Limit) price.level -= sign(side) * through;
    return price;
}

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

bool corrects(const Order& old, const Order& next) {
    return old.current && old.call.function == next.call.function
        && old.price.kind == Price::Market && next.price.kind == Price::Market;
}

void sleep_exits(Lot& lot) {
    for (auto& exit : lot.exits) exit.asleep = true;
}

Side exit_side(const Lot& lot) {
    return lot.steps > 0 ? Side::Sell : Side::Buy;
}

bool at_market(const std::vector<Leg>& legs) {
    return legs.size() == 1 && legs.front().kind == Price::Market;
}

bool working(const Exit& exit) {
    return !exit.asleep && std::any_of(exit.work.begin(), exit.work.end(),
        [](const Working& work) { return work.steps > 0; });
}

Steps reserve(Steps& left, Steps plan) {
    const Steps wanted = std::min(left, plan);
    left -= wanted; // older plans reserve even what the book cannot give
    return wanted;
}

// When the working price changes, the order goes to the back of the queue.
void price_changed(Ticket& place, Ticket& tail) {
    place = ++tail;
}

bool improves(const TrailState& trail, const Leg& leg, Side side, double price, bool on_the_way) {
    if (on_the_way) return !trail.best && price == leg.level;
    const Price better{Price::Trail, trail.best.value_or(leg.level)};
    return trail.best != price && better.reached(side, price);
}

void advance_trail(Exit& exit, std::size_t leg, State& state) {
    exit.trail.best = state.here;
    price_changed(exit.work[leg].place, state.tail);
}

std::optional<Price> working_leg(const Leg& leg, const TrailState& trail, Side side, double tick) {
    if (leg.kind != Price::Trail) return Price{leg.kind, leg.level};
    if (!trail.best) return std::nullopt;
    return on_tick({Price::Stop, *trail.best + sign(side) * leg.offset}, side, tick);
}

std::vector<Leg> priced_legs(const Lot& lot, std::vector<Leg> legs, double tick,
                             TrailState& trail) {
    const auto side = exit_side(lot);
    TrailState next;
    for (auto& leg : legs) {
        Price price{leg.kind, leg.level};
        if (leg.from_opening)
            price.level = lot.opened_at + (price.reached_above(side) ? leg.level : -leg.level);
        if (leg.kind == Price::Trail) {
            next.activation = leg.level;
            next.from_opening = leg.from_opening;
            if (trail.activation == leg.level && trail.from_opening == leg.from_opening)
                next.best = trail.best;
        }
        leg.level = on_tick(price, side, tick).level;
        leg.from_opening = false;
    }
    trail = next;
    return legs;
}

struct Terms {
    const Call& call;
    Price price;
    std::size_t text;
    bool from_opening = false;
};

Terms terms(const Order& order) {
    return {order.call, order.price, order.call.text};
}

Terms terms(const Call& call, const Leg& leg, const TrailState& trail) {
    const double level = leg.kind == Price::Trail ? trail.activation : leg.level;
    return {call, {leg.kind, level}, leg.text, leg.kind == Price::Trail && trail.from_opening};
}

bool same_member(Terms before, Terms next) {
    return before.call.function == next.call.function && before.call.group == next.call.group
        && before.price.kind == next.price.kind;
}

bool same_price(Terms before, Terms next) {
    return same_member(before, next)
        && before.price.level == next.price.level && before.price.limit == next.price.limit
        && before.from_opening == next.from_opening;
}

// An exit leg keeps a reduction only for the same terms and available units.
Working renew(Ticket& last, Working old, Terms before, Terms next, Steps made) {
    const bool same = old.place && same_price(before, next);
    const bool repeat = same && old.made == made && before.text == next.text;
    const Steps steps = repeat ? old.steps : made;
    return {same && old.steps == steps ? old.place : ++last, made, steps};
}

auto priority(const Order& order) {
    const Price price = order.working_price();
    const bool limit = price.kind == Price::Limit;
    const bool buy = order.side == Side::Buy;
    const double harder = buy == limit ? price.level : -price.level;
    return std::make_tuple(limit, !buy, price.kind == Price::Stop, harder, order.place);
}

} // namespace

bool Price::reached(Side side, double price) const {
    if (kind == Market) return true;
    return reached_above(side) ? price >= level : price <= level;
}

Steps Machine::cut(double units) const {
    return static_cast<Steps>(order_action::asked_step_count(units, market_.step));
}

Steps Machine::amount(const QuantityIntent& wish, Steps basis) const {
    if (wish.kind() == QuantityIntent::Kind::Units) return cut(wish.units());
    if (wish.kind() == QuantityIntent::Kind::All) return basis;
    const auto share = static_cast<long double>(basis) * wish.numerator() / wish.denominator();
    return std::max<Steps>(1, static_cast<Steps>(share));
}

Steps Machine::held() const { return balance(lots()); }

Steps Machine::projected() const { return balance(book()); }

void Machine::reset_book() {
    state_.book.clear();
    for (const auto& lot : lots())
        if (lot.steps) state_.book.push_back({lot.id, lot.steps, lot.number});
}

std::vector<Order>::iterator Machine::waiting() {
    return std::find_if(state_.orders.begin(), state_.orders.end(),
                        [](const Order& order) { return order.margin; });
}

void Machine::update(std::vector<Order>::iterator old, Due due) {
    auto& orders = state_.orders;
    if (old != orders.end()) {
        if (due.steps && !due.sent) {
            old->call.highest = due.highest;
            return;
        }
        orders.erase(old);
    }
    if (!due.steps) return;
    Order call;
    call.margin = true;
    call.steps = due.steps;
    call.call.highest = due.highest;
    call.place = ++state_.tail;
    orders.push_back(std::move(call));
    reset_book();
}

void Machine::booked(const Booked& lot) {
    const auto old = waiting();
    update(old, money_->booked(lot, old == state_.orders.end() ? 0 : old->steps));
}

void Machine::look(double price) {
    if (!money_) return;
    const auto old = waiting();
    const auto due = money_->look(price, old == state_.orders.end() ? 0 : old->steps);
    update(old, due);
    if (due.sent)
        for (auto& lot : state_.lots) sleep_exits(lot);
}

std::optional<Order> Machine::take_call() {
    const auto old = waiting();
    if (old == state_.orders.end()) return {};
    Order call = std::move(*old);
    state_.orders.erase(old);
    if (lots().empty()) return {};
    call.steps = std::min(call.steps, std::abs(held()));
    call.side = exit_side(lots().front());
    return call;
}

void Machine::start() {
    for (auto& order : state_.orders) order.current = false;
    reset_book();
}

std::vector<Order>::iterator Machine::previous(const std::string& key) {
    return std::find_if(state_.orders.begin(), state_.orders.end(),
                        [&](const Order& old) { return !old.margin && old.call.key == key; });
}

void Machine::refuse(const std::string& key) {
    const auto old = previous(key);
    if (old != state_.orders.end()) state_.orders.erase(old);
}

// Replacing a member withdraws its cancel group even if the new
// order will have no units. A change of price or size alone does not.
std::vector<Order>::iterator Machine::replace(Order& next) {
    if (next.price.kind == Price::Market) next.call.group = {};
    const auto old = previous(next.call.key);
    if (old == state_.orders.end() || old->call.group.kind != Group::Cancel
        || same_member(terms(*old), terms(next))) return old;
    const auto group = old->call.group;
    act(group);
    return state_.orders.end();
}

bool Machine::ask(Order& next, bool entry, Steps own, std::vector<Order>::iterator old) {
    next.price = on_tick(next.price, next.side, market_.tick);
    if (!money_) return true;
    const auto answer = money_->asked({entry, next.side, own, next.steps, next.price, held(),
                                       state_.here});
    if (answer.refused) {
        if (old != state_.orders.end() && old->price.kind != next.price.kind)
            state_.orders.erase(old);
        return false;
    }
    next.steps = answer.units;
    next.call.highest = answer.highest;
    return true;
}

void Machine::entry(Call call, Side side, double units, std::size_t cap, Price price) {
    const Steps own = cut(units);
    Order next{std::move(call), side, own, price, {}, 0, true};
    const auto old = replace(next);
    const Steps on_side = projected() * sign(side);
    if (on_side < 0) next.steps -= on_side;
    if (!ask(next, true, own, old)) return;
    if (on_side > 0 && book().size() >= cap && !(old != state_.orders.end() && corrects(*old, next)))
        next.steps = 0;
    place(std::move(next), old);
}

void Machine::order(Call call, Side side, double units, Price price) {
    const Steps own = cut(units);
    Order next{std::move(call), side, own, price, {}, 0, true};
    const auto old = replace(next);
    if (ask(next, false, own, old)) place(std::move(next), old);
}

void Machine::close(Call call, Scope scope, QuantityIntent wish) {
    Steps held = 0;
    std::size_t count = 0;
    for (auto& lot : state_.lots) {
        if (!scope.includes(lot.id)) continue;
        sleep_exits(lot);
        held += lot.steps;
        ++count;
    }
    if (!held || book().size() < count) return;
    const auto side = held > 0 ? Side::Sell : Side::Buy;
    const Steps have = std::abs(held);
    const Steps steps = std::min({amount(wish, have), have, -sign(side) * projected()});
    if (steps <= 0) return;
    Order next{std::move(call), side, steps, {}, std::move(scope), 0, true};
    const auto old = replace(next);
    place(std::move(next), old);
}

void Machine::play(const Order& order, Steps change, Ticket owner) {
    const Steps rest = spend(state_.book, change, [&](const BookLot& lot) {
        if (owner) return lot.lot == owner;
        return !order.close || order.close->includes(lot.id);
    }, [&](const BookLot& spent, Steps) {
        if (!spent.lot) return;
        const auto found = std::find_if(state_.lots.begin(), state_.lots.end(),
            [&](const Lot& lot) { return lot.number == spent.lot; });
        if (found != state_.lots.end()) sleep_exits(*found);
    });
    erase_if(state_.book, [](const BookLot& lot) { return !lot.steps; });
    if (rest) {
        const auto& id = order.close ? order.close->id : order.call.lot_id;
        state_.book.push_back({id, rest, 0});
    }
}

void Machine::place(Order next, std::vector<Order>::iterator old) {
    auto& orders = state_.orders;
    const bool found = old != orders.end();
    if (!next.steps) {
        if (found) orders.erase(old);
        return;
    }
    if (next.price.kind == Price::Market) {
        // A correction changes the magnitude already played, irrespective
        // of side. Replacing an order never undoes its earlier play.
        if (found && corrects(*old, next)) {
            play(next, next.steps - old->steps);
            next.close = old->close; // the fill still starts in the first scope
        } else {
            play(next, sign(next.side) * next.steps);
        }
    }
    if (found) {
        if (same_price(terms(*old), terms(next)) && old->steps == next.steps) {
            next.place = old->place;
            next.armed = old->armed;
            *old = std::move(next);
            return;
        }
        orders.erase(old);
    }
    next.place = ++state_.tail;
    orders.push_back(std::move(next));
}

// The filling order has already left the queue. Only working members
// participate; a call that covers future lots is not itself an order.
Machine::GroupEffect Machine::act(const Group& group, const Turn* filled, Round* round) {
    GroupEffect effect;
    if (group.kind == Group::None || (!filled && group.kind == Group::Reduce)) return effect;
    const auto withdraw = [&](Side side) {
        return group.kind == Group::Cancel || side != filled->order.side;
    };
    if (round) {
        // Stops keep the quantity taken at collection, but a withdrawal
        // still reaches them, including orders born during this round.
        const auto gone = [&](const Turn& due) {
            return due.order.call.group == group && withdraw(due.order.side);
        };
        erase_if(round->turn, gone);
        erase_if(round->later, gone);
    }
    struct Survivor {
        bool own;
        Ticket first;
        Ticket* place;
    };
    std::vector<Survivor> queue;
    const auto lower = [&](Steps& steps, Side side) {
        steps -= withdraw(side) ? steps : std::min(steps, filled->order.steps);
    };
    for (auto& order : state_.orders) {
        if (!(order.call.group == group)) continue;
        lower(order.steps, order.side);
        if (order.steps) queue.push_back({false, order.place, &order.place});
    }
    for (auto& lot : state_.lots) {
        if (group.kind == Group::Cancel) {
            erase_if(lot.exits, [&](const Exit& x) { return x.call.group == group && working(x); });
            continue;
        }
        for (auto& x : lot.exits) {
            if (!(x.call.group == group) || !working(x)) continue;
            Ticket first = x.work.front().place;
            for (auto& work : x.work) {
                first = std::min(first, work.place);
                lower(work.steps, exit_side(lot));
            }
            if (!working(x)) {
                effect.zeroed.push_back(x.number);
                continue;
            }
            for (auto& work : x.work)
                queue.push_back({lot.number == filled->owner, first, &work.place});
        }
    }
    // An exit takes its turn by its oldest leg. Keep its legs together,
    // and put the neighbours of the filling exit last.
    std::stable_sort(queue.begin(), queue.end(), [](const Survivor& a, const Survivor& b) {
        return std::tie(a.own, a.first) < std::tie(b.own, b.first);
    });
    for (const auto& member : queue) *member.place = ++state_.tail;
    effect.removed = erase_if(state_.orders, [&](const Order& order) {
        return order.call.group == group && !order.steps;
    });
    return effect;
}

void Machine::cancel(const std::string& id) {
    std::vector<Group> groups;
    const auto matches = [&](const auto& item) {
        if (item.call.key != id) return false;
        if (item.call.group.kind == Group::Cancel) groups.push_back(item.call.group);
        return true;
    };
    bool removed = erase_if(state_.orders, [&](const Order& o) { return !o.margin && matches(o); });
    removed |= erase_if(state_.cover, [&](const Cover& c) { return c.call.key == id; });
    // A call can end while its orders on other lots keep working.
    // Withdrawing those alone does not undo earlier plays.
    for (auto& lot : state_.lots) {
        erase_if(lot.exits, [&](const Exit& x) {
            return working(x) ? matches(x) : x.call.key == id;
        });
    }
    for (const auto& group : groups) removed |= act(group).removed;
    for (auto* lot : ranked({})) review(*lot);
    if (removed) reset_book();
}

void Machine::cancel_all() {
    state_.orders.clear();
    state_.cover.clear();
    for (auto& lot : state_.lots) lot.exits.clear();
    reset_book();
}

std::vector<Lot*> Machine::ranked(const Scope& scope) {
    std::vector<Lot*> selected;
    for (auto& lot : state_.lots)
        if (scope.includes(lot.id)) selected.push_back(&lot);
    if (scope.id.empty() && selected.size() > 1) {
        std::stable_sort(selected.begin(), selected.end(), [&](const Lot* a, const Lot* b) {
            return rank_(a->id, state_.seen) < rank_(b->id, state_.seen);
        });
    }
    return selected;
}

Exit Machine::make_exit(const Lot& lot, const Cover& call) {
    TrailState trail;
    auto legs = priced_legs(lot, call.legs, market_.tick, trail);
    const auto number = ++state_.tail;
    return {number, number, call.call, amount(call.wish, lot.size), std::move(legs), {}, trail, false};
}

void Machine::set_work(Lot& lot, Exit& x, Steps wanted, const Cover* called) {
    const auto side = exit_side(lot);
    const Steps made = std::min(wanted, std::max<Steps>(0, -sign(side) * projected()));
    const bool first = x.work.empty();
    const Steps previous = !x.asleep && !first ? x.work.front().steps : 0;
    if (x.asleep) x.order = ++state_.tail;
    const auto prior_trail = x.trail;
    auto legs = called ? priced_legs(lot, called->legs, market_.tick, x.trail) : x.legs;
    const Call& next = called ? called->call : x.call;
    std::vector<Working> work;
    work.reserve(legs.size());
    for (std::size_t i = 0; i < legs.size(); ++i) {
        const auto& leg = legs[i];
        // Match in order within each kind, even when other legs come
        // and go between two of the same kind.
        const auto same_kind = [&](const Leg& other) { return other.kind == leg.kind; };
        auto skip = std::count_if(legs.begin(), legs.begin() + i, same_kind);
        auto old = std::find_if(x.legs.begin(), x.legs.end(), same_kind);
        while (skip && old != x.legs.end()) {
            old = std::find_if(old + 1, x.legs.end(), same_kind);
            --skip;
        }
        const bool live = !x.asleep && !first && old != x.legs.end();
        const auto prior = live ? x.work[old - x.legs.begin()] : Working{};
        work.push_back(renew(state_.tail, prior, terms(x.call, live ? *old : leg, prior_trail),
                             terms(next, leg, x.trail), made));
    }
    x.work = std::move(work);
    if (called) {
        x.legs = std::move(legs);
        x.call = called->call;
    }
    if (at_market(x.legs) && x.work.front().steps) {
        const auto& part = x.work.front();
        const Steps change = previous ? part.steps - previous : sign(side) * part.steps;
        play({x.call, side, part.steps, {}, {}, part.place, false}, change, lot.number);
    }
    x.asleep = false;
    if (called || first) {
        for (std::size_t i = 0; i < x.legs.size(); ++i) {
            const auto& leg = x.legs[i];
            if (leg.kind == Price::Trail && x.work[i].steps
                && improves(x.trail, leg, side, state_.here, false))
                advance_trail(x, i, state_);
        }
    }
}

void Machine::review(Lot& lot, const Cover* called, const std::vector<Ticket>& zeroed) {
    Exit* renewed = nullptr;
    if (called) {
        // A named call and a call for all lots can leave the same key
        // here twice. With or without prices, only the first is replaced.
        auto& exits = lot.exits;
        auto old = std::find_if(exits.begin(), exits.end(),
            [&](const Exit& x) { return x.call.key == called->call.key; });
        if (called->legs.empty()) {
            if (old == exits.end()) return;
            exits.erase(old);
        } else {
            if (old == exits.end()) {
                if (at_market(called->legs))
                    old = std::find_if(exits.begin(), exits.end(),
                        [](const Exit& x) { return !at_market(x.legs); });
                old = exits.insert(old, make_exit(lot, *called));
            }
            renewed = &*old;
            renewed->plan = amount(called->wish, lot.size);
        }
    }
    Steps left = std::abs(lot.steps);
    for (auto& x : lot.exits) {
        const Steps wanted = reserve(left, x.plan);
        // A fill cannot both take an exit to zero and renew it by cutting
        // the lot. The exit has seen this cut; another one or a
        // new call renews it.
        if (std::find(zeroed.begin(), zeroed.end(), x.number) != zeroed.end()) {
            for (auto& work : x.work) work = {0, wanted, 0};
            continue;
        }
        if (&x != renewed && !x.asleep && !x.work.empty() && x.work.front().made == wanted) continue;
        set_work(lot, x, wanted, &x == renewed ? called : nullptr);
    }
}

void Machine::exit(Call call, Scope scope, QuantityIntent wish, std::vector<Leg> legs) {
    const auto mine = ranked(scope);
    const bool market = at_market(legs);
    if (market) {
        call.group = {};
        for (auto* lot : mine) sleep_exits(*lot);
    }
    if (!legs.empty() && mine.empty() && std::none_of(orders().begin(), orders().end(),
        [&](const Order& o) { return !o.margin && !o.close && scope.includes(o.call.lot_id); })) return;

    const auto old = std::find_if(state_.cover.begin(), state_.cover.end(), [&](const Cover& c) {
        return c.call.key == call.key && c.scope.id == scope.id;
    });
    Cover next{std::move(call), std::move(scope), wish, std::move(legs), mine.empty()};
    const auto& id = next.call.key;
    for (auto* lot : mine) {
        if (std::find(lot->done.begin(), lot->done.end(), id) != lot->done.end()) continue;
        review(*lot, &next);
    }
    if (next.legs.empty()) {
        if (old != state_.cover.end()) state_.cover.erase(old);
    } else if (old == state_.cover.end()) {
        state_.cover.push_back(std::move(next));
    } else {
        *old = std::move(next);
    }
}

void Machine::open(const Fill& fill) {
    Lot lot{fill.lot, fill.call.lot_id, fill.call.ref, sign(fill.side) * fill.opened,
            fill.opened, fill.price, {}, {}};
    reset_book();
    state_.book.push_back({lot.id, lot.steps, lot.number});
    auto& seen = state_.seen;
    if (std::find(seen.begin(), seen.end(), lot.id) == seen.end()) seen.push_back(lot.id);
    // At birth each claim is made once. Put the lot in the book first
    // so a play can spend it without putting its new neighbours to sleep.
    for (bool general : {false, true}) {
        for (bool market : {true, false}) {
            for (auto& c : state_.cover) {
                if (c.scope.id.empty() != general || !c.scope.includes(lot.id)
                    || at_market(c.legs) != market) continue;
                c.waiting = false;
                lot.exits.push_back(make_exit(lot, c));
            }
        }
    }
    review(lot);
    state_.lots.push_back(std::move(lot));
}

Fill Machine::fill(const Turn& due, std::optional<double> through, Round& round) {
    const auto& order = due.order;
    const auto kind = order.working_price().kind;
    const double shift = kind == Price::Limit ? through.value_or(0) : market_.slippage;
    const double price = round.price + sign(order.side) * shift;
    Fill result{order.call, order.side, order.steps, price, {}, 0, 0, due.owner, due.leg, order.margin};
    bool stands = false;
    if (due.owner) {
        for (auto& lot : state_.lots) {
            if (lot.number != due.owner) continue;
            erase_if(lot.exits, [&](const Exit& x) {
                if (x.number != due.exit) return false;
                stands = x.order == due.asked && working(x);
                return true;
            });
            break;
        }
    }
    // The order is gone. A refusal leaves its play in the book and
    // spends nothing, even when part of the order could have closed a lot.
    if ((!through || kind == Price::Stop) && order.call.highest && order_action::nearest_tick(price, market_.tick, 0).mark > *order.call.highest) {
        result.steps = 0;
        result.refused = true;
        return result;
    }
    const auto effect = act(order.call.group, &due, &round);
    Lot* partial = nullptr; // Only the last cut can leave a lot to review.
    const Steps change = sign(order.side) * order.steps;
    const Steps rest = spend(state_.lots, change, [&](const Lot& lot) {
        if (due.owner) return lot.number == due.owner;
        return !order.close || order.close->includes(lot.id);
    }, [&](Lot& lot, Steps steps) {
        result.taken.push_back({lot.number, steps});
        if (!lot.steps) {
            erase_if(state_.cover, [&](const Cover& c) {
                return !c.scope.id.empty() && c.scope.id == lot.id;
            });
            return;
        }
        if (due.owner) {
            lot.done.push_back(order.call.key);
            if (lot.number != due.owner)
                erase_if(lot.exits, [&](const Exit& x) { return x.call.key == order.call.key; });
        }
        // A margin cut ends the old places even for plans that still
        // fit. Review keeps the plans and trail on this lot.
        for (auto& x : lot.exits) x.asleep |= order.margin;
        // A still live exit spent its own reservation. Its neighbours
        // keep theirs. A collected order can also outlive that reservation.
        if (lot.number != due.owner || !stands) partial = &lot;
    });
    if (money_ && !result.taken.empty())
        booked({result.taken.front().lot, rest - change, price, false,
                order.call.ref, order.steps, result.taken});
    if (partial) review(*partial, nullptr, effect.zeroed);
    erase_if(state_.lots, [](const Lot& lot) { return !lot.steps; });
    if (lots().empty() && !result.taken.empty())
        erase_if(state_.cover, [](const Cover& c) { return !c.waiting; });
    if (rest) {
        result.opened = std::abs(rest);
        result.lot = order.place;
        open(result);
        if (money_) booked({result.lot, rest, price, true, order.call.ref, order.steps, {}});
    }
    return result;
}

std::optional<double> Machine::next(double from, double to) const {
    std::optional<double> first;
    const auto consider = [&](Price price, Side side) {
        const auto due = trigger(price, side, market_.through);
        // Shorten the move to the nearest crossing found so far.
        if (!due.reached(side, from) && due.reached(side, first.value_or(to)))
            first = due.level;
    };
    for (const auto& order : orders()) consider(order.working_price(), order.side);
    for (const auto& lot : lots()) {
        const auto side = exit_side(lot);
        for (const auto& x : lot.exits) {
            for (std::size_t i = 0; i < x.legs.size(); ++i) {
                if (!x.work[i].steps) continue;
                const auto& leg = x.legs[i];
                if (leg.kind == Price::Trail && !x.trail.best)
                    consider({Price::Trail, leg.level}, side);
                else if (!x.asleep)
                    consider(*working_leg(leg, x.trail, side, market_.tick), side);
            }
        }
    }
    return first;
}

std::vector<Fill> Machine::jump(double price) {
    state_.here = price;
    return trade(From::NextPoint, std::nullopt, false, take_call());
}

std::vector<Fill> Machine::point(double price, bool on_the_way) {
    state_.here = price;
    return trade(From::NextPoint, market_.through, on_the_way);
}

std::vector<Fill> Machine::this_point() {
    return trade(From::ThisPoint, std::nullopt, false);
}

std::vector<Fill> Machine::margin_call(double price) {
    auto call = take_call();
    if (!call) return {};
    // Only the exits made by these fills may follow the call here.
    Round round{{}, {}, price};
    round.turn.push_back({std::move(*call), 0, 0});
    return rounds(std::move(round), From::NextPoint, std::nullopt, state_.tail);
}

std::vector<Fill> Machine::trade(From from, std::optional<double> through, bool on_the_way,
                                 std::optional<Order> call) {
    Round round{{}, {}, state_.here};
    if (call) round.later.push_back({std::move(*call), 0, 0});
    auto fills = rounds(std::move(round), from, through, 0);
    // Finish all orders at the old prices before any trail looks.
    // They look in the order their exits were made, whatever the lot.
    std::vector<std::pair<Lot*, Exit*>> exits;
    for (auto& lot : state_.lots)
        for (auto& x : lot.exits) exits.push_back({&lot, &x});
    std::sort(exits.begin(), exits.end(), [](const auto& a, const auto& b) {
        return a.second->number < b.second->number;
    });
    bool moved = false;
    for (const auto& [lot, x] : exits) {
        for (std::size_t i = 0; i < x->legs.size(); ++i) {
            const auto& leg = x->legs[i];
            if (leg.kind != Price::Trail || !x->work[i].steps
                || !improves(x->trail, leg, exit_side(*lot), state_.here, on_the_way)) continue;
            if (x->asleep) review(*lot); // the whole lot wakes
            if (!x->work[i].steps) continue;
            advance_trail(*x, i, state_);
            moved = true;
        }
    }
    if (moved) {
        auto more = rounds({{}, {}, state_.here}, from, through, 0);
        for (auto& fill : more) fills.push_back(std::move(fill));
    }
    return fills;
}

std::vector<Fill> Machine::rounds(Round round, From from, std::optional<double> through,
                                  Ticket after) {
    // A jump has no through distance. A move can have a distance of zero.
    const auto reached_at_point = [&](Price price, Side side) {
        return trigger(price, side, through.value_or(0)).reached(side, round.price);
    };
    const auto eligible = [from](const Call& call) {
        return from == From::NextPoint || call.from == From::ThisPoint;
    };
    const auto ready = [&](const Order& order) {
        return !order.margin && order.place > after && eligible(order.call);
    };
    std::vector<Fill> fills;
    auto& turn = round.turn;
    auto& later = round.later;
    // A collected order can outlive a sleep and wake. The same exit
    // gets only one turn, even when its working order is new.
    std::set<Ticket> collected;
    const auto earlier = [](const Turn& a, const Turn& b) {
        return priority(a.order) < priority(b.order);
    };
    const auto collect = [&](const Lot& lot, bool limits, std::vector<Turn>& batch) {
        const auto side = exit_side(lot);
        for (const auto& x : lot.exits) {
            if (!eligible(x.call) || x.asleep) continue;
            // Use the units, place and text of the first leg in trading order.
            std::optional<Turn> reached;
            for (std::size_t i = 0; i < x.legs.size(); ++i) {
                const auto& work = x.work[i];
                if (!work.steps || work.place <= after) continue;
                const auto leg = working_leg(x.legs[i], x.trail, side, market_.tick);
                if (!leg || !reached_at_point(*leg, side)) continue;
                Order order{x.call, side, work.steps, *leg, {}, work.place, false};
                order.call.text = x.legs[i].text;
                if (!reached || priority(order) < priority(reached->order))
                    reached = Turn{std::move(order), lot.number, x.number, x.order, i};
            }
            if (!reached || (reached->order.price.kind == Price::Limit) != limits) continue;
            if (!limits && !collected.insert(x.number).second) continue;
            batch.push_back(std::move(*reached));
        }
    };
    for (auto& o : state_.orders) {
        if (o.price.kind != Price::StopLimit || o.armed || !ready(o)
            || !reached_at_point(o.price, o.side)) continue;
        o.armed = true;
        price_changed(o.place, state_.tail);
    }
    // No new plain order can be submitted during a point. Move the
    // reached markets and stops out of the working queue just once.
    erase_if(state_.orders, [&](const Order& o) {
        const auto price = o.working_price();
        if (!ready(o) || price.kind == Price::Limit || !reached_at_point(price, o.side))
            return false;
        later.push_back({o, 0, 0});
        return true;
    });

    // A batch owns its quantities. A cut can remove the live exit but
    // cannot reduce the order already in this list.
    Side side = Side::Buy;
    const auto next_on_side = [&] {
        return std::find_if(turn.begin(), turn.end(),
                            [&](const Turn& due) { return due.order.side == side; });
    };
    for (;;) {
        auto next = next_on_side();
        if (next == turn.end()) {
            for (const auto& lot : lots()) collect(lot, false, later);
            std::sort(later.begin(), later.end(), earlier);
            for (auto& due : later) turn.push_back(std::move(due));
            later.clear();
            if (turn.empty()) {
                for (const auto& o : orders())
                    if (ready(o) && reached_at_point(o.working_price(), o.side))
                        later.push_back({o, 0, 0});
                for (const auto& lot : lots()) collect(lot, true, later);
                if (later.empty()) break;
                turn.push_back(std::move(*std::min_element(later.begin(), later.end(), earlier)));
                later.clear();
                if (!turn.front().owner) {
                    const auto place = turn.front().order.place;
                    erase_if(state_.orders, [&](const Order& o) { return o.place == place; });
                }
            }
            side = Side::Buy;
            next = next_on_side();
            if (next == turn.end()) {
                side = Side::Sell;
                next = turn.begin();
            }
        }
        const Turn due = std::move(*next);
        turn.erase(next);
        fills.push_back(fill(due, through, round));
        // A newborn lot's reached stops have their size now, even if
        // another fill spends the lot before the next collection.
        if (fills.back().opened) collect(lots().back(), false, later);
    }
    return fills;
}

} // namespace pineforge::order_machine
