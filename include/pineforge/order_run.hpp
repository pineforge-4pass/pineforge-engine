#pragma once

#include <pineforge/order_machine.hpp>

#include <vector>

namespace pineforge::order_machine {

// When the script calculates, beside the closing print of every bar.
struct When {
    bool after_fills = false;  // once at the next eligible point after a trade, margin calls included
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

// Each point trades the orders it reaches, then the trails look, then
// the account, then Host::passed(). One calculation sees all fills since
// the last calculation, including fills on the way and in the preceding
// point's second round. A script that runs at every point needs no fill.
//
// The next stretch determines whether the point has a second round:
//   - A move from an opening or either extreme starts with a round here
//     for the new orders and any waiting margin call. An opening shared
//     by the chart and its first smaller bar is one such point.
//   - A separate chart open and an intermediate smaller close can both
//     calculate, but have no second round. The next step is an opening
//     jump. Orders still reached there trade in its first round at the
//     new price. Other levels wait for the rest of the walk.
//   - The chart close owns the last stretch's calculation. If the last
//     smaller close differs, visit it before jumping to the chart print;
//     only a script running at every point calculates at both.
//     At the print itself: the margin call and the immediate closes in
//     queue order, another look, the trails and, with orders on close, all
//     others and one more look. Then Host::passed() once more. What is left
//     waits for the next opening, and so does what that last passed() sends.
//
// A trail's first visit to its start adds a stop without a calculation.
// A stretch may have no length. The end of a bar is a point of its own
// even when the price is there already. The caller decides whether to
// put back the orders between prices of a live bar, with restore().
class Run {
public:
    Run(Machine& machine, When when, Host& host);

    void open(double price);   // a jump to an opening, a smaller bar's too
    void move(double price, bool allows_fill_calculation = true);
    void close(double price);  // a move to the bar's closing print
    void jump_to_close(double price);  // a jump to the bar's closing print

    // Save and put back between points, never from inside a Host's
    // function. The machine's State first, then the money side, then
    // this. Both flags are false after close().
    struct Kept {
        bool traded = false;  // something traded since the last calculation's point
        bool called = false;  // the last point's orders still await their round
        Ticket since = 0; // end of the round before the last calculation
    };
    Kept kept() const;
    void restore(Kept kept);

private:
    Machine& machine_;
    When when_;
    Host& host_;
    Kept kept_;

    void deliver(const std::vector<Fill>& fills);
    Machine::Print advance(double price, bool high_or_low);
    void point(double price, bool closing, Ticket since,
               bool allows_fill_calculation = true);
    void closing_print(double price, Machine::Print print);
};

} // namespace pineforge::order_machine
