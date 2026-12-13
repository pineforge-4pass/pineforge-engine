#include <pineforge/order_run.hpp>

#include <utility>

namespace pineforge::order_machine {

Run::Run(Machine& machine, When when, Host& host)
    : machine_(machine), when_(when), host_(host) {}

Run::Kept Run::kept() const { return kept_; }

void Run::restore(Kept kept) { kept_ = kept; }

void Run::deliver(const std::vector<Fill>& fills) {
    for (const auto& fill : fills) {
        if (!fill.refused) kept_.traded = true;
        host_.filled(fill);
    }
}

void Run::point(double price, bool closing, Ticket since,
                bool allows_fill_calculation) {
    kept_.since = since;
    kept_.called = host_.passed(price);
    if (closing || when_.every_point ||
        (allows_fill_calculation && when_.after_fills && kept_.traded)) {
        machine_.start();
        host_.calculate(price, closing);
        kept_.traded = false;
        kept_.called = true;
    }
}

void Run::open(double price) {
    Machine::Print print;
    deliver(machine_.halt(price, Machine::Visit::Point, machine_.state().here, {}, print));
    point(price, false, print.since);
}

Machine::Print Run::advance(double price, bool high_or_low) {
    const double here = machine_.state().here;
    deliver(machine_.reply(kept_.since));

    // A start at the very end of a move precedes the chart print.
    const double end = machine_.mark(price);
    while (const auto level = machine_.next(machine_.state().here, price)) {
        if (*level == end && !machine_.start_at(end)) break;
        deliver(machine_.between(*level));
    }
    const auto visit = high_or_low ? Machine::Visit::Extreme : Machine::Visit::Point;
    Machine::Print print;
    deliver(machine_.halt(price, visit, here, machine_.market_.through, print));
    return print;
}

void Run::move(double price, bool allows_fill_calculation) {
    const auto print = advance(price, true);
    point(price, false, print.since, allows_fill_calculation);
}

void Run::close(double price) {
    closing_print(price, advance(price, false));
}

void Run::jump_to_close(double price) {
    Machine::Print print;
    deliver(machine_.halt(price, Machine::Visit::Point, machine_.state().here, {}, print));
    closing_print(price, std::move(print));
}

void Run::closing_print(double price, Machine::Print print) {
    point(price, true, print.since);
    // Everything after the calculation belongs to one round here.
    deliver(machine_.closing_call(price, print.since));
    deliver(machine_.immediate(print.since));
    machine_.closing_look(print);
    if (when_.on_close) deliver(machine_.on_close(print));
    machine_.stands(machine_.mark(price), print);
    // The last orders wait for the next opening. Only trades at that
    // opening can earn a calculation there.
    host_.passed(price);
    kept_ = {};
}

} // namespace pineforge::order_machine
