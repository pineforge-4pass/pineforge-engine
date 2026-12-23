#include <pineforge/order_run.hpp>
#include <pineforge/order_action.hpp>
#include <utility>

namespace pineforge::order_machine {

Run::Run(Machine& machine, When when, Host& host)
    : machine_(machine), when_(when), host_(host) {}

Run::Kept Run::kept() const { return kept_; }

void Run::restore(Kept kept) { kept_ = kept; }

void Run::deliver(const Fills& fills) {
    for (const auto& fill : fills) {
        if (!fill.refused) kept_.traded = true;
        host_.filled(fill);
    }
}

void Run::point(double price, bool closing) {
    kept_.called = host_.passed(price);
    if (closing || when_.every_point || (when_.after_fills && kept_.traded)) {
        rest();
        host_.calculate(price, closing);
        kept_.traded = false;
        kept_.called = true;
    }
}

void Run::open(double price) {
    prices(price, Machine::Visit::Opening);
    point(price, false);
}

void Run::jump(double price, NativePathPhase next) {
    open(price);
    reply(next);
}

void Run::reply(NativePathPhase next) {
    deliver(machine_.reply());
    kept_.called = false;
    host_.leaving(next);
}

template<class LegAt>
void Run::prices(double price, Machine::Visit visit, double end, LegAt leg_at) {
    auto leg = leg_at(end);
    machine_.state_.here = leg.from;
    double first = end;
    if (leg.from != price && machine_.mark(leg.from) != end) {
        while (const auto level = machine_.next_to_tick(machine_.state().here, price, end)) {
            if (*level == end) break;
            auto crossing = leg_at(*level);
            // Only complete legs trade here. Leave the first interior
            // crossing to the round that owns the rest of its leg.
            if (*level != crossing.to) {
                first = *level;
                break;
            }
            deliver(machine_.between(*level, &crossing));
        }
        // A start at the destination gets its halt before the chart print.
        if (first == end && visit != Machine::Visit::OnTheWay && machine_.start_at(end))
            deliver(machine_.between(end, &leg));
    }
    if (visit == Machine::Visit::OnTheWay) {
        deliver(machine_.between(end, &leg));
        machine_.state_.here = price;
    } else {
        machine_.state_.here = first;
        deliver(machine_.halt(price, visit, leg));
    }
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

void Run::through(double price) {
    reply(NativePathPhase::Close);
    prices(price, Machine::Visit::OnTheWay);
}

void Run::pause_before_jump(double price) {
    reply(NativePathPhase::Close);
    prices(price, Machine::Visit::Point);
    kept_.called = host_.passed(price);
}

void Run::move(double price, NativePathPhase destination) {
    reply(destination);
    // The close of a smaller bar is no extreme.
    prices(price, destination == NativePathPhase::Close ? Machine::Visit::Point : Machine::Visit::Extreme);
    point(price, false);
}

void Run::move_after_reply(double price) {
    prices(price, Machine::Visit::Extreme);
    point(price, false);
}

void Run::prices(Quote previous, Quote current) {
    double ends[3]{};
    int count = 0;
    const auto append = [&](double price) {
        if (!count || ends[count - 1] != price) ends[count++] = price;
    };
    if (current.high > previous.high) append(current.high);
    if (current.low < previous.low) append(current.low);
    if (count == 2) {
        const double tick = machine_.market_.tick;
        const auto index = [tick](double price) { return order_action::tick_index(price, tick); };
        const double origin = index(previous.price);
        const auto distance = [&](double price) { return std::abs(index(price) - origin); };
        if (distance(ends[1]) > distance(ends[0])) std::swap(ends[0], ends[1]);
    }
    append(current.price);

    // The previous calculation ranks the extremes. Crossings start where
    // the orders last traded or looked, including the new open (rule 1).
    for (int i = 0; i < count; ++i) {
        // Only the last destination is the quote, even if it repeats an extreme.
        const Machine::PriceLeg leg{machine_.state().here, machine_.mark(ends[i]),
                                    i ? Passage::Continuous : Passage::Jump};
        prices(ends[i], Machine::Visit::Extreme, leg.to, [leg](double) { return leg; });
        host_.leaving(NativePathPhase::None);
    }
}

void Run::take_waiting(double price, bool closes) {
    // A call already made at the preceding look has its units. It
    // trades at this print without moving the start of the next leg.
    const double from = std::exchange(machine_.state_.here, price);
    deliver(closes ? machine_.immediate() : machine_.margin_call(price));
    machine_.state_.here = from;
}

void Run::account_print(double price) {
    const double from = machine_.state().here;
    machine_.begin_tick(price);
    take_waiting(price);
    machine_.look(price);
    host_.leaving(NativePathPhase::None);
    // An account-only print did not walk the working orders.
    machine_.state_.here = from;
}

void Run::rest() {
    machine_.rest_limits();
    machine_.start();
}

void Run::calculate(double price) {
    rest();
    host_.calculate(price, false);
    kept_.traded = false;
    // Behind a live read the waiting call and each immediate close trade at its price.
    take_waiting(price, true);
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

bool Run::quiet_prices(const Machine::Prints& prices, Machine::Prints& marks) {
    return !when_.every_point && !kept_.called && !(when_.after_fills && kept_.traded)
        && machine_.inside_band(prices, marks);
}

void Run::pass_prices(double last) {
    machine_.state_.tick += Machine::Prints{}.size();
    machine_.state_.here = last;
}

void Run::closing_print(double price, std::optional<double> mark) {
    point(price, true);
    // Only the account looks when the calculation left nothing that could
    // trade, start or move a trail at the close.
    if (mark && machine_.inside_band(price, *mark)) {
        machine_.look(*mark);
    } else {
        if (!machine_.lots().empty()) machine_.stands(machine_.mark(price), 0);
        deliver(machine_.immediate());
        machine_.closing_look();
    }
    if (when_.on_close) deliver(machine_.on_close());
    // The last orders wait for the next opening. Only trades at that
    // opening can earn a calculation there.
    host_.passed(price);
    kept_.traded = kept_.called = false;
}

} // namespace pineforge::order_machine
