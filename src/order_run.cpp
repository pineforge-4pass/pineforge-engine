#include <pineforge/order_run.hpp>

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

void Run::point(double price, bool closing) {
    kept_.called = host_.passed(price);
    if (closing || when_.every_point || (when_.after_fills && kept_.traded)) {
        machine_.start();
        host_.calculate(price, closing);
        kept_.traded = false;
        kept_.called = true;
    }
}

void Run::open(double price) {
    deliver(machine_.halt(price, Machine::Visit::Opening, machine_.state().here, {}));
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

double Run::approach(double price) {
    const double here = machine_.state().here;

    const double end = machine_.mark(price);
    while (const auto level = machine_.next(machine_.state().here, price)) {
        if (*level == end) break;
        deliver(machine_.between(*level));
    }
    return here;
}

void Run::through(double price) {
    reply(NativePathPhase::Close);
    approach(price);
    deliver(machine_.between(machine_.mark(price)));
    // Compare boundary observations in the chart's own prices.
    machine_.state_.here = price;
}

void Run::advance(double price, bool high_or_low) {
    const double here = approach(price);
    // A start at the very end of a move precedes the chart print.
    const double end = machine_.mark(price);
    if (machine_.mark(here) != end && machine_.start_at(end))
        deliver(machine_.between(end));
    const auto visit = high_or_low ? Machine::Visit::Extreme : Machine::Visit::Point;
    deliver(machine_.halt(price, visit, here, machine_.market_.through));
}

void Run::move(double price, NativePathPhase destination) {
    reply(destination);
    move_after_reply(price);
}

void Run::move_after_reply(double price) {
    advance(price, true);
    point(price, false);
}

void Run::close(double price) {
    reply(NativePathPhase::Close);
    close_after_reply(price);
}

void Run::close_after_reply(double price) {
    advance(price, false);
    closing_print(price);
}

void Run::jump_to_close(double price) {
    const double last = machine_.state().here;
    if (when_.every_point && last != price) point(last, false);
    deliver(machine_.halt(price, Machine::Visit::Point, last, {}));
    closing_print(price);
}

void Run::closing_print(double price) {
    point(price, true);
    machine_.stands(machine_.mark(price));
    deliver(machine_.immediate());
    machine_.closing_look();
    if (when_.on_close) deliver(machine_.on_close());
    // The last orders wait for the next opening. Only trades at that
    // opening can earn a calculation there.
    host_.passed(price);
    kept_ = {};
}

} // namespace pineforge::order_machine
