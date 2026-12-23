#include <pineforge/order_run.hpp>
#include <pineforge/order_action.hpp>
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

void Run::jump(double price, NativePathPhase next) {
    open(price);
    reply(next);
}

bool Run::quiet(double price) {
    if (!machine_.quiet(price, price)) return false;
    assert(machine_.nothing_due(price));
    return true;
}

void Run::reply(NativePathPhase next) {
    if (!asks_ || !quiet(machine_.state().here)) deliver(machine_.reply(at_turn_, trades_here_));
    kept_.called = false;
    host_.leaving(next);
}

template<class LegAt>
void Run::prices(double price, Machine::Visit visit, double end, LegAt leg_at) {
    auto leg = leg_at(end);
    machine_.state_.here = leg.from;
    if (asks_ && machine_.pass(price, visit, leg)) return;
    double first = end;
    if (leg.from != price && machine_.mark(leg.from) != end) {
        const double& here = machine_.state().here;
        const bool up = price > leg.from;
        // Between two ticks only an order has a turn whose prices stay what they are. The others
        // have been asked up to the tick before. What its fill brings them has its turn at the next.
        const auto keeps = [&](const Order& order) { return order.terms.as_sent && trades_here_(order); };
        double asked = leg.from;
        std::optional<double> owed;
        const auto nearer = [&](const std::optional<double>& a, const std::optional<double>& b) {
            return !a || (b && (up ? *b < *a : *b > *a)) ? b : a;
        };
        const auto next = [&] {
            if (!trades_here_) return machine_.next_to_tick(here, price, end);
            // The host first: a close that it has sent on the way can get its side here. On a leg
            // that is no whole one the orders only trade at the end.
            const auto own = host_.halts_at(end);
            auto level = nearer(machine_.next_to_tick(asked, price, end), owed);
            if (own && leg_at(*own).to == *own) level = nearer(level, own);
            return level;
        };
        // The stop of a trail that lies at its best price is met where the way leaves that price.
        if (trades_here_) {
            const auto level = machine_.next(here, price, true);
            if ((level == here || level == machine_.mark(here)) && leg_at(*level).to == *level)
                deliver(machine_.depart(price, at_turn_, keeps));
        }
        while (const auto level = next()) {
            if (*level == end) break;
            auto crossing = leg_at(*level);
            // Only complete legs trade here. Leave the first interior
            // crossing to the round that owns the rest of its leg.
            if (*level != crossing.to) {
                first = *level;
                break;
            }
            const bool between = trades_here_ && !machine_.on_a_tick(*level);
            const auto fills = machine_.between(*level, &crossing, at_turn_,
                                                between ? Machine::Eligible(keeps) : trades_here_);
            asked = between ? machine_.tick_beside(*level, !up) : *level;
            const double tick = between ? machine_.tick_beside(*level, up) : end;
            if (!between) owed.reset();
            else if (!fills.empty() && (up ? tick < end : tick > end)) owed = tick;
            deliver(fills);
        }
        // A start at the destination gets its halt before the chart print.
        if (first == end && machine_.start_at(end))
            deliver(machine_.between(end, &leg, at_turn_, trades_here_));
    }
    machine_.state_.here = first;
    deliver(machine_.halt(price, visit, leg, at_turn_, trades_here_,
                          visit == Machine::Visit::Opening ? announced() : std::nullopt));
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
    reply(NativePathPhase::Close);
    prices(price, Machine::Visit::Point);
    pass(price);
}

void Run::move(double price, NativePathPhase destination) {
    if (when_.host_looks) return travel(price);
    reply(destination);
    // The close of a smaller bar is no extreme.
    prices(price, destination == NativePathPhase::Close ? Machine::Visit::Point : Machine::Visit::Extreme);
    point(price);
}

void Run::move_after_reply(double price) {
    prices(price, Machine::Visit::Extreme);
    point(price);
}

void Run::travel(double price) {
    do {
        while (const auto at = host_.looks_again()) way(*at, price);
        if (!host_.sets_out()) return;
    } while (!way(price, price));
    point(price);
}

bool Run::way(double price) { return way(price, {}); }

bool Run::way(double price, std::optional<double> onward) {
    const double& here = machine_.state().here;
    const auto index = [&](double level) { return machine_.print_tick(level); };
    const double end = machine_.mark(price);
    if (index(here) != index(price)) machine_.way.falls = here > price;
    const auto crossing = [&](const Order& order) {
        return (when_.market_on_the_way || order.price.kind != Price::Market)
            && (!trades_here_ || trades_here_(order));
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
        const bool waits = onward && here != price && !machine_.state().run_past.empty();
        // The end has the chart's own price, a halt the one of its level.
        const bool ends = waits || !level || *level == end;
        const double at = waits ? here : ends ? price : *level;
        const bool walks = index(at) != index(here);
        const bool fresh = host_.arrives(at, walks, ends);
        // Where the way comes to a place once more, the first to trade there says anew what
        // the price is. A look at the last halt again leaves the path there.
        if (walks) machine_.way.crossed.reset();
        if (!ends || walks) machine_.way.halted = !ends;
        // The stop of a trail that lies where a stretch begins has its turn there once.
        leaving = ends || walks;
        if (waits || (walks && !ends)) deliver(machine_.point(at, true, at_turn_, crossing, onward));
        else if (ends) deliver(machine_.point(price, !fresh, at_turn_, trades_here_, onward));
        else deliver(machine_.depart(price, at_turn_, crossing));
        if (host_.goes_back()) deliver(machine_.point(here, true, at_turn_, crossing, onward));
        else if (ends && !waits) return true;
        if (host_.halted(here)) return false;
    }
}

void Run::prices(Quote previous, Quote current, bool new_state) {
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
                                    new_state || ends[i] != from};
        prices(ends[i], Machine::Visit::Extreme, leg.to, [leg](double) { return leg; });
        leave(leg);
    }
}

void Run::leave(const Machine::PriceLeg& leg) {
    deliver(machine_.leave_leg(leg, at_turn_, trades_here_));
    host_.leaving(NativePathPhase::None);
}

void Run::leave_opening(double price) {
    leave({price, machine_.mark(price), Passage::Jump});
}

void Run::made_print(double price, bool opens, bool quiet) {
    if (quiet) machine_.pass_print(price);
    else deliver(machine_.jump(price, at_turn_, trades_here_, announced(), opens));
    point(price);
}

void Run::made_quote(double price, bool trades) {
    if (trades) deliver(machine_.jump(price, at_turn_, trades_here_, announced(), false, 0, /*leaves=*/true));
    else machine_.pass_print(price);
    pass(price);
}

void Run::print(double price, bool opens, bool quiet) {
    {
        Fills fills;
        if (quiet) machine_.pass_print(price);
        else fills = opens ? machine_.jump(price, at_turn_, trades_here_, announced(), false)
                           : machine_.observed(price, at_turn_, trades_here_, announced());
        machine_.met_print(met_print_); // what the fills make the host send meets the next one first
        deliver(fills);
    } // the calculation takes their room again
    machine_.look(price);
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
    reply(NativePathPhase::Close);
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
        deliver(machine_.immediate(at_turn_, trades_here_));
        machine_.closing_look();
    }
    if (when_.on_close) {
        if (asks_ && quiet(price)) machine_.look(price);
        else deliver(machine_.on_close(at_turn_, trades_here_, !when_.priced_on_close));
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
