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

void Run::point(double price, bool closing, bool allows_fill_calculation) {
    machine_.look(price);
    kept_.called = host_.passed(price);
    if (closing || when_.every_point ||
        (allows_fill_calculation && when_.after_fills && kept_.traded)) {
        machine_.start();
        host_.calculate(price, closing);
        kept_ = {false, true};
    }
}

void Run::open(double price) {
    deliver(machine_.jump(price));
    point(price, false);
}

void Run::advance(double price, bool high_or_low) {
    const double here = machine_.state().here;
    // A waiting call trades in one round with what was sent here. A round
    // at a quiet point would fill a merely touched limit.
    deliver(kept_.called ? machine_.jump(here) : machine_.margin_call(here));

    // Each round can change which level is next. Leave the end for
    // its own visit, even when it is a level or the stretch is empty.
    while (const auto level = machine_.next(machine_.state().here, price)) {
        if (*level == machine_.mark(price)) break;
        deliver(machine_.point(*level, true));
    }
    deliver(high_or_low ? machine_.extreme(price) : machine_.point(price));
}

void Run::move(double price, bool allows_fill_calculation) {
    advance(price, true);
    point(price, false, allows_fill_calculation);
}

void Run::close(double price) {
    advance(price, false);
    closing_print(price);
}

void Run::jump_to_close(double price) {
    deliver(machine_.jump(price));
    closing_print(price);
}

void Run::closing_print(double price) {
    point(price, true);
    deliver(machine_.margin_call(price));
    machine_.look(price);
    // The trails see the closing calls before any of them can trade.
    deliver(machine_.this_point());
    if (when_.on_close) {
        deliver(machine_.jump(price));
        machine_.look(price);
    }
    // The last orders wait for the next opening. Only trades at that
    // opening can earn a calculation there.
    host_.passed(price);
    kept_ = {};
}

} // namespace pineforge::order_machine
