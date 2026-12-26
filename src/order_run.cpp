#include <pineforge/order_run.hpp>
#include <pineforge/order_action.hpp>
#include <algorithm>
#include <cassert>
#include <utility>

namespace pineforge::order_machine {

Run::Run(Machine& machine, When when, Host& host, bool decides)
    : machine_(machine), when_(when), host_(host) {
    if (decides) ask();
}

void Run::ask() {
    if (trades_here_) return;
    at_turn_ = turn_;
    trades_here_ = trades_;
    met_print_ = met_;
}

Run::Kept Run::kept() const { return kept_; }

void Run::restore(Kept kept) { kept_ = kept; }

void Run::deliver(const Fills& fills) {
    if (fills.empty()) return;
    struct Back {
        Telling& now;
        const Telling before;
        ~Back() { now = before; }
    } back{telling_, std::exchange(telling_, {&fills})};
    tell_rest();
}

void Run::tell_rest() {
    while (telling_.fills && telling_.next < telling_.fills->size()) {
        const auto fill = telling_.fills->at(telling_.next++);
        if (!fill.refused) kept_.traded = true;
        host_.filled(fill);
    }
}

std::optional<std::uint64_t> Run::announced() {
    return trades_here_ ? host_.announced() : std::nullopt;
}

void Run::pass(double price) {
    kept_.called = host_.passed(price);
    if (trades_here_ && host_.has_booked()) kept_.traded = true; // only a run with `decides` asks
}

void Run::call(double price, bool closing) {
    host_.calculate(price, closing);
    kept_.traded = false;
    kept_.called = true;
}

void Run::point(double price) {
    pass(price);
    if (when_.every_point || (when_.after_fills && kept_.traded)) {
        rest(true);
        call(price, false);
    }
}

void Run::open(double price) {
    prices(price, Machine::Visit::Opening);
    point(price);
}

void Run::jump(double price, NativePathPhase next, std::optional<double> onward) {
    open(price);
    reply(next, onward);
}

bool Run::quiet(double price) {
    if (!machine_.quiet(price, price)) return false;
    assert(machine_.nothing_due(price));
    return true;
}

void Run::reply(NativePathPhase next) { reply(next, {}); }

// The round where a way begins. What trades as the way leaves this price has its turn in it.
void Run::reply(NativePathPhase next, std::optional<double> onward) {
    if (!trades_here_ || !host_.begins()) onward.reset(); // only a host with a say sends such an order
    if (!asks_ || !quiet(machine_.state().here)) {
        deliver(machine_.reply(at_turn_, trades_here_, onward));
        if (onward) rounds_behind(*onward);
    }
    kept_.called = false;
    host_.leaving(next);
}

bool Run::arrive(double price, bool walks, bool ends) {
    const bool fresh = host_.arrives(price, walks, ends);
    // Where the way comes to a place once more, the first to trade there says anew what
    // the price is. A look at the last halt again leaves the path there.
    if (walks) {
        machine_.way.crossed.reset();
        machine_.way.start = false;
    }
    if (!ends || walks) machine_.way.halted = !ends;
    return fresh;
}

// A halt on the way can lie between two ticks. An order that counts in ticks has no turn there and waits for the next.
void Run::once_more(double onward) {
    const double here = machine_.state().here;
    const auto keeps = [&](const Order& order) {
        return (order.terms.as_sent || order.margin) && trades_here_(order);
    };
    const bool between = machine_.way.halted && !machine_.on_a_tick(here);
    deliver(machine_.point(here, true, at_turn_, between ? Machine::Eligible(keeps) : trades_here_, onward));
}

bool Run::rounds_behind(double onward) {
    if (!trades_here_) return false;
    const double& here = machine_.state().here;
    for (bool back = false;;) {
        if (host_.goes_back()) {
            back = true;
            deliver(machine_.point(here, true, at_turn_, trades_here_, onward, !machine_.on_one_tick(here, onward)));
        } else if (host_.halted(here)) {
            once_more(onward);
        } else {
            return back;
        }
    }
}

template<class LegAt>
void Run::prices(double price, Machine::Visit visit, double end, LegAt leg_at) {
    auto leg = leg_at(end);
    const double& here = machine_.state().here;
    machine_.state_.here = leg.from;
    // A way that a fill has sent back goes on from halt to halt.
    if (asks_ && !machine_.way.halted && machine_.pass(price, visit, leg)) return;
    double first = end;
    // Inside one tick nothing is new for the orders that count in ticks. On a whole leg that begins or ends between
    // two ticks an order whose price stays what it is can lie there all the same.
    const auto& orders = machine_.orders();
    const bool farther = machine_.mark(leg.from) != end;
    const bool whole = trades_here_ && leg_at(leg.from).to == leg.from && leg_at(price).to == price;
    const bool past_tick = whole && !machine_.on_a_tick(price);
    const auto inside = [&] {
        return (past_tick || (whole && !machine_.on_a_tick(leg.from)))
            && std::any_of(orders.begin(), orders.end(), [](const Order& order) { return order.terms.as_sent; });
    };
    if (leg.from != price && (farther || inside())) {
        const bool up = price > leg.from;
        // Between two ticks only an order has a turn whose prices stay what they are. The others
        // have been asked up to the tick before. What its fill brings them has its turn at the next.
        const auto keeps = [&](const Order& order) { return order.terms.as_sent && trades_here_(order); };
        double asked = leg.from;
        std::optional<double> owed; // that one, but none at Market::unseen: the way doesn't halt for a level there
        const auto nearer = [&](const std::optional<double>& a, const std::optional<double>& b) {
            return !a || (b && (up ? *b < *a : *b > *a)) ? b : a;
        };
        std::optional<double> own; // the next price of what the host has sent on this way
        const auto next = [&] {
            if (!trades_here_) return machine_.next_to_tick(here, price, end);
            // The host first: a close that it has sent on the way can get its side here. On a leg
            // that is no whole one the orders only trade at the end.
            own = host_.halts_at(price);
            auto level = nearer(machine_.next_to_tick(asked, price, end), owed);
            if (own && leg_at(*own).to == *own) level = nearer(level, own);
            return level;
        };
        // The tick of the end can lie ahead of the end itself. An order whose price stays what it is trades where the
        // way comes to that tick, the others at the end.
        const auto waits_ahead = [&] {
            return past_tick && (up ? here < end && end < price : price < end && end < here)
                && (own == end || std::any_of(orders.begin(), orders.end(), [&](const Order& order) {
                       return order.has_side() && machine_.due_at(order).level == end && keeps(order);
                   }));
        };
        // The stop of a trail that lies at its best price is met where the way leaves that price. What the host sends as
        // it hears of that has a look there, as on a way that halts for it (travel()). Then the way leaves anew.
        const auto trails = [&](const Order& order) { return order.trailing() && trades_here_(order); };
        const auto leave_price = [&] {
            for (bool again = true; again;) {
                host_.halts_at(price); // a trail that has just met its lots has its side now
                const auto level = machine_.next(here, price, true);
                if ((level != here && level != machine_.mark(here)) || leg_at(*level).to != *level) return;
                host_.looks_again(); // only what comes from here on has yet to look
                const auto fills = machine_.depart(price, at_turn_, trails);
                deliver(fills);
                if (rounds_behind(price)) asked = here;
                // A trail behind these has waited for the units that they leave.
                for (again = !fills.empty(); host_.looks_again(); again = true) {
                    once_more(price);
                    if (rounds_behind(price)) asked = here;
                }
            }
        };
        if (trades_here_) leave_price();
        while (const auto level = next()) {
            if (*level == end && !waits_ahead()) break;
            auto crossing = leg_at(*level);
            // Only complete legs trade here. Leave the first interior
            // crossing to the round that owns the rest of its leg.
            if (*level != crossing.to) {
                first = *level;
                break;
            }
            const bool between = trades_here_ && (*level == end || !machine_.on_a_tick(*level));
            // Where the way itself ends between two ticks there is one round for all, behind these.
            if (between && *level == price) break;
            if (trades_here_) arrive(*level, /*walks=*/true, /*ends=*/false);
            // The way goes on from here, so the stop of a trail that lies at its best price has its turn in
            // this round, too, among the others that are due.
            const auto fills = machine_.between(*level, &crossing, at_turn_,
                                                between ? Machine::Eligible(keeps) : trades_here_,
                                                trades_here_ ? std::optional<double>(price) : std::nullopt);
            const double passed = between ? machine_.tick_beside(*level, !up) : *level;
            asked = up ? std::max(asked, passed) : std::min(asked, passed);
            const double tick = between ? machine_.tick_beside(*level, up) : end;
            if (!between) owed.reset();
            else if (!fills.empty() && (up ? tick < end : tick > end) && tick != machine_.market_.unseen) owed = tick;
            deliver(fills);
            if (rounds_behind(price)) asked = here;
            if (trades_here_) leave_price();
        }
        // A start at the destination gets its halt before the chart print.
        if (farther && first == end && machine_.start_at(end))
            deliver(machine_.between(end, &leg, at_turn_, trades_here_, {},
                                     /*counted=*/trades_here_ && (up ? price < end : end < price)));
    }
    // The last stretch of such a host begins at the last halt.
    if (trades_here_ && !arrive(price, here != price, /*ends=*/true)) leg.from = here;
    deliver(machine_.halt(price, visit, leg, at_turn_, trades_here_,
                          visit == Machine::Visit::Opening ? announced() : std::nullopt, first));
    // A fill there can have sent the way back. Then the rest of it comes once more.
    if (rounds_behind(price)) prices(price, visit, end, leg_at);
}

void Run::prices(double price, Machine::Visit visit) {
    // A jump exposes only the print. On a modeled move each working
    // price ends a leg, and the book supplies the next one after it trades.
    const auto passage = visit == Machine::Visit::Opening || visit == Machine::Visit::CloseJump
        ? Passage::Jump : Passage::Continuous;
    prices(price, visit, machine_.mark(price), [&](double to) {
        return Machine::PriceLeg{passage == Passage::Jump ? price : machine_.state().here,
                                 to, passage};
    });
}

void Run::pause_before_jump(double price) {
    reply(NativePathPhase::Close, price);
    prices(price, Machine::Visit::Point);
    pass(price);
}

void Run::move(double price, NativePathPhase destination) {
    if (when_.host_looks) return travel(price);
    reply(destination, price);
    // The close of a smaller bar is no extreme.
    prices(price, destination == NativePathPhase::Close ? Machine::Visit::Point : Machine::Visit::Extreme);
    point(price);
}

void Run::move_after_reply(double price) {
    prices(price, Machine::Visit::Extreme);
    point(price);
}

void Run::travel(double price) {
    const double began = machine_.state().here;
    do {
        while (const auto at = host_.looks_again()) way(*at, price, began);
        if (!host_.sets_out()) return;
    } while (!way(price, price, began));
    point(price);
}

bool Run::way(double price, std::optional<double> onward, std::optional<double> began) {
    const double& here = machine_.state().here;
    const auto index = [&](double level) { return machine_.print_tick(level); };
    const double end = machine_.mark(price);
    if (index(here) != index(price)) machine_.way.falls = here > price;
    const auto crossing = [&](const Order& order) {
        return (when_.market_on_the_way || order.price.kind != Price::Market)
            && (!trades_here_ || trades_here_(order));
    };
    // Does what the way has run past unseen have its turn here? A halt on the tick where the stretch ends
    // is its end already: the corner comes first, and the turn where the next stretch begins. Only the
    // start of a trail is a halt of its own there.
    const auto turns_here = [&] {
        return machine_.state().run_past.empty() || !onward || !began || here == *began || machine_.way.start
            || !machine_.on_one_tick(here, *onward);
    };
    for (bool leaving = true;;) {
        // A close sent since the last halt belongs to the lots held there. If the way goes no
        // farther, the round there asks it in its turn.
        if (index(here) != index(price)) machine_.take_sides(crossing);
        const auto own = host_.halts_at(price);
        auto level = machine_.next(here, price, leaving);
        if (own) {
            const double from = index(here), place = index(*own), to = index(level.value_or(price));
            if (from < to ? from < place && place < to : to < place && place < from) level = own;
        }
        // What the way here has run past unseen has its turn before it goes on.
        const bool waits = onward && here != price && !machine_.state().run_past.empty() && turns_here();
        // The end has the chart's own price, a halt the one of its level.
        const bool ends = waits || !level || *level == end;
        const double at = waits ? here : ends ? price : *level;
        const bool walks = index(at) != index(here);
        const bool fresh = arrive(at, walks, ends);
        // The stop of a trail that lies where a stretch begins has its turn there once.
        leaving = ends || walks;
        if (waits || (walks && !ends)) deliver(machine_.point(at, true, at_turn_, crossing, onward));
        else if (ends) deliver(machine_.point(price, !fresh, at_turn_, trades_here_, onward, turns_here()));
        else deliver(machine_.depart(price, at_turn_, crossing));
        if (host_.goes_back())
            deliver(machine_.point(here, true, at_turn_, crossing, onward, turns_here()));
        else if (ends && !waits) return true;
        if (host_.halted(here)) return false;
    }
}

void Run::prices(Quote previous, Quote current, bool new_state, Ticket before) {
    double ends[3]{};
    int count = 0;
    const auto append = [&](double price) {
        if (!count || ends[count - 1] != price) ends[count++] = price;
    };
    if (current.high > previous.high) append(current.high);
    if (current.low < previous.low) append(current.low);
    if (count == 2) {
        const auto index = [&](double price) { return machine_.print_tick(price); };
        const double origin = index(previous.price);
        const auto distance = [&](double price) { return std::abs(index(price) - origin); };
        if (distance(ends[1]) > distance(ends[0])) std::swap(ends[0], ends[1]);
    }
    append(current.price);

    // The previous calculation ranks the extremes. Crossings start where
    // the orders last traded or looked, including the new open (rule 1).
    for (int i = 0; i < count; ++i) {
        // Only the last destination is the quote, even if it repeats an extreme.
        const double from = machine_.state().here;
        const Machine::PriceLeg leg{from, machine_.mark(ends[i]), i ? Passage::Continuous : Passage::Jump, {},
                                    new_state || ends[i] != from, before};
        prices(ends[i], Machine::Visit::Extreme, leg.to, [leg](double) { return leg; });
        leave(leg);
    }
}

void Run::leave(const Machine::PriceLeg& leg) {
    deliver(machine_.leave_leg(leg, at_turn_, trades_here_));
    host_.leaving(NativePathPhase::None);
}

// The first trade of a bar has met all that waited for this bar. So the first leg of those limits ends
// here, and from the bar's first state on each of them trades at its own level.
void Run::leave_opening(double price) {
    leave({price, machine_.mark(price), Passage::Jump});
    machine_.met_print(met_print_);
}

// At a quiet single trade the trails see its price like every other.
void Run::quiet_print(double price) {
    machine_.pass_print(price);
    machine_.saw_quiet(/*every=*/true);
}

void Run::made_print(double price, bool opens, bool quiet) {
    if (quiet) return quiet_way(price);
    deliver(machine_.jump(price, at_turn_, trades_here_, announced(), opens, 0, /*leaves=*/false, /*made=*/true));
    point(price);
}

void Run::quiet_way(double price) {
    machine_.pass_print(price);
    machine_.saw_quiet(/*every=*/false);
    point(price);
}

void Run::made_quote(double price, bool trades, bool quiet) {
    if (trades) {
        deliver(machine_.jump(price, at_turn_, trades_here_, announced(), false, 0, /*leaves=*/true, /*made=*/true));
    } else {
        machine_.pass_print(price);
        if (quiet) machine_.saw_quiet(/*every=*/false);
    }
    pass(price);
}

void Run::look_at_start(double start) {
    machine_.look(start);
    host_.looked_at_start(start);
}

// The first visit to the start of a trail is a pause.
void Run::pause_at_starts(double price) {
    while (const auto start = machine_.comes_to_start(/*shows=*/false)) {
        look_at_start(*start);
        const auto fills = machine_.point(price, false, at_turn_, trades_here_, price);
        machine_.met_print(met_print_);
        deliver(fills);
    }
}

void Run::print(double price, bool opens, bool quiet) {
    {
        Fills fills;
        const auto at_start = [this](double start) { look_at_start(start); };
        if (quiet) quiet_print(price);
        else fills = opens ? machine_.jump(price, at_turn_, trades_here_, announced(), false, 0, /*leaves=*/true)
                           : machine_.observed(price, at_turn_, trades_here_, announced(), at_start);
        machine_.met_print(met_print_); // what the fills make the host send meets the next one first
        deliver(fills);
    } // the calculation takes their room again
    pause_at_starts(price);
    machine_.look(price);
    if (!machine_.state().run_past.empty() || machine_.trail_waits_here()) {
        host_.looked(price);
        leave_opening(price);
        machine_.met_print(met_print_); // those that had to wait for that turn, and the children of its fills
        pause_at_starts(price);
    }
    pass(price);
    if (when_.every_point || (when_.after_fills && kept_.traded)) call(price, false);
}

void Run::carried_open(double price, bool quiet) {
    if (quiet) machine_.pass_print(price);
    else deliver(machine_.carried_open(price, at_turn_, trades_here_, announced()));
    machine_.look(price);
    pass(price);
    if (when_.after_fills && kept_.traded) call(price, false);
}

void Run::rest(bool calculates) {
    // Since the last time at most the stops of trails have gone along, and nobody
    // has used the workspaces, so all that waits rests already.
    const auto touched = [this] { return machine_.book_revision_ - machine_.pushes_; };
    if (rested_ == touched() && !machine_.workspaces_used()
        && (!calculates || machine_.shows_lots())) return;
    machine_.rest_limits();
    if (calculates) machine_.start();
    else machine_.rest(false);
    rested_ = touched();
}

void Run::calculate(double price) {
    rest(true);
    host_.calculate(price, false);
    kept_.traded = false;
    // As behind the calls of a bar's close, the waiting call and each immediate close trade here,
    // in queue order. The account and the trails don't look behind them: no recording shows it, and
    // the next state looks anyway. The next leg still starts where the orders last traded or looked.
    const double from = std::exchange(machine_.state_.here, price);
    deliver(machine_.immediate(at_turn_, trades_here_));
    machine_.state_.here = from;
    kept_.called = false;
    host_.leaving(NativePathPhase::None);
}

void Run::close(double price) {
    reply(NativePathPhase::Close, price);
    close_after_reply(price);
}

void Run::close_after_reply(double price) {
    prices(price, Machine::Visit::Point);
    closing_print(price);
}

void Run::jump_to_close(double price) {
    prices(price, Machine::Visit::CloseJump);
    closing_print(price);
}

const Band* Run::quiet_band(double low, double high) {
    if (when_.every_point || kept_.called || (when_.after_fills && kept_.traded)
        || !machine_.quiet(low, high)) return nullptr;
    return &*machine_.standing_.band;
}

void Run::pass_prices(double last, std::size_t prints) {
    machine_.state_.tick += prints;
    machine_.state_.here = last;
    machine_.state_.run_past.clear();
    machine_.saw_quiet(/*every=*/machine_.shown_ == Machine::every_lot);
}

void Run::closing_print(double price, std::optional<double> mark) {
    assert(!mark || (machine_.state().here == price && !kept_.called));
    if (!mark) pass(price);
    rest(true);
    call(price, true);
    // Only the account looks when the calculation left nothing that could
    // trade, start or move a trail at the close.
    if ((mark || asks_) && quiet(price)) {
        machine_.look(mark.value_or(price));
    } else {
        // Where a call doesn't count its price, only a trail that ran before has come to its start.
        if (!machine_.lots().empty())
            machine_.stands(machine_.mark(price), 0, !machine_.market_.trail_counts_call);
        // If a host has sent an order at market before the account's own, and that one trades on this close, both have
        // their turns in that round.
        const bool follows = trades_here_ && when_.on_close && machine_.call_follows(/*only_markets=*/true);
        const auto others = [this](const Order& order) { return !order.margin && trades_here_(order); };
        deliver(machine_.immediate(at_turn_, follows ? Machine::Eligible(others) : trades_here_));
        machine_.closing_look();
    }
    if (when_.on_close) {
        if (asks_ && quiet(price)) {
            machine_.look(price);
        } else {
            // An order that trades here can have put a trail of the host to its start. The account has looked there
            // then, and what it sends has its turn at once.
            do {
                deliver(machine_.on_close(at_turn_, trades_here_, !when_.priced_on_close));
            } while (trades_here_ && host_.halted(price));
        }
    }
    // The last orders wait for the next opening. Only trades at that
    // opening can earn a calculation there.
    pass(price);
    kept_.traded = kept_.called = false;
    machine_.state_.run_past.clear(); // at that opening an order like any other
}

std::size_t Run::name_bytes(const Machine& machine) {
    std::size_t bytes = 0;
    const auto add = [&](const Instruction& terms, const Name& lots) {
        bytes += terms.key.heap_bytes() + terms.lot_id.heap_bytes() + terms.group.name.heap_bytes()
               + lots.heap_bytes();
    };
    for (const auto& order : machine.orders()) add(order.terms, order.close->id); // empty without a close
    for (const auto& cover : machine.cover()) add(cover.terms, cover.scope.id);
    for (const auto& lot : machine.lots()) {
        bytes += lot.id.heap_bytes();
        for (const auto& exit : lot.exits) add(exit.terms, exit.scope.id);
    }
    return bytes;
}

std::uint64_t Run::revision(const Machine& machine) noexcept { return machine.book_revision(); }

void Run::make_room(Machine& machine) {
    using ::pineforge::detail::make_room;
    auto& state = machine.state_;
    make_room(state.orders);
    make_room(state.at_market);
    make_room(state.cover);
    make_room(state.lots);
    for (auto& lot : state.lots) make_room(lot.exits);
    make_room(machine.standing_.levels); // one row beside each order
}

} // namespace pineforge::order_machine
