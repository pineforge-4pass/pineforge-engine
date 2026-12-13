#pragma once

#include <pineforge/order_machine.hpp>

#include <vector>

namespace pineforge::order_machine {

// A bar is its opening and the stretches from there to each turning
// point, the last one to its closing print. With smaller bars inside,
// each brings its own opening, extremes and close. If the closing print
// differs from the last smaller close, the price jumps to it. At every point:
//   1. the look for a margin call;
//   2. Host::passed();
//   3. a calculation, if one is due.
// What waits then trades when the next stretch begins:
//   - A move begins here: first the margin call, then the orders.
//   - A jump trades them at the new price in one round, at an opening
//     or before the steps of a separate closing print.
//   - Behind the closing print no stretch begins. At the print itself:
//     the margin call, another look, the trails, the immediate closes
//     and, with orders on close, all others and one more look. Then Host::passed()
//     once more. What is left waits for the next opening, and so does
//     what that last passed() sends.
//
// A stretch may have no length. The end of a bar is a point of its own
// even when the price is there already. The caller decides whether to
// put back the orders between prices of a live bar, with restore().

// When the script calculates, beside the closing print of every bar.
struct When {
    bool after_fills = false;  // once at the end of a stretch with a trade, margin calls included
    bool every_point = false;  // at every point
    bool on_close = false;     // orders of the closing calculation trade at the print
};

class Host {
public:
    virtual ~Host() = default;
    // After the look and before the calculation, at the closing print
    // too. At the print it comes a second time, as the last thing of all.
    // True when it sent orders. It calls start() itself before sending.
    virtual bool passed(double price) = 0;
    // The machine's start() has been called. Nothing trades while the script runs.
    virtual void calculate(double price, bool closing) = 0;
    // Each fill and refusal in order, before the next price.
    // A round always goes on to its end.
    virtual void filled(const Fill& fill) = 0;
};

class Run {
public:
    Run(Machine& machine, When when, Host& host);

    void open(double price);   // a jump to an opening, a smaller bar's too
    void move(double price);   // an extreme, a smaller bar's close or a live price
    void close(double price);  // a move to the bar's closing print
    void jump_to_close(double price);  // a jump to the bar's closing print

    // Save and put back between points, never from inside a Host's
    // function. The machine's State first, then the money side, then
    // this. Both flags are false after close().
    struct Kept {
        bool traded = false;  // something traded since the last calculation's point
        bool called = false;  // the last point's orders still await their round
        // Derived, not measured: no recorded program needs this mark; one
        // derived row does (a limit touched at a quiet point with a distance past it).
    };
    Kept kept() const;
    void restore(Kept kept);

private:
    Machine& machine_;
    When when_;
    Host& host_;
    Kept kept_;

    void deliver(const std::vector<Fill>& fills);
    void advance(double price, bool high_or_low);
    void point(double price, bool closing);
    void closing_print(double price);
};

} // namespace pineforge::order_machine
