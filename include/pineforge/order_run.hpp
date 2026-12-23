#pragma once

#include <pineforge/market_driver.hpp>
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
    // The point's reply is complete. None means no modeled leg follows.
    virtual void leaving(NativePathPhase) {}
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
//   - A separate chart open or a smaller close before another opening
//     can calculate but has no second round. A waiting margin call joins
//     the next opening's first round as a market order. Buys fill before
//     a margin sale, which keeps its place among the sells.
//   - A distinct final smaller close lets orders trade and the trails
//     and account look. Only the chart print gets a calculation.
//     After the closing calculation only the waiting margin call and
//     immediate closes trade, in queue order. Then the account and trails
//     look. With orders on close, the other orders reached here trade
//     and the account looks again. Then Host::passed() once more. What
//     is left waits for the next opening, as does what that last call sends.
//
// A trail's first visit to its start adds a stop without a calculation.
// A stretch may have no length. The end of a bar is a point of its own
// even when the price is there already. The caller decides whether to
// put back the orders between prices of a live bar, with restore().
class Run {
public:
    Run(Machine& machine, When when, Host& host);
    // A run can suspend and resume its fill trigger, but cannot add one.
    void set_after_fills(bool enabled) noexcept {
        when_.after_fills = after_fills_at_start_ && enabled;
    }
    // It can give up the calculation at every point, for good.
    void end_every_point() noexcept { when_.every_point = false; }

    // A jump has one point at the new price, including its reply and
    // departure. Use open alone to pause before the reply, for example
    // at a separate chart open whose orders wait for the next jump.
    void jump(double price, NativePathPhase next = NativePathPhase::None);
    void open(double price);
    void move(double price, NativePathPhase destination = NativePathPhase::None);
    void through(double price); // cross a price without a halt
    void pause_before_jump(double price); // look without a calculation or reply
    void close(double price);  // a move to the bar's closing print
    void jump_to_close(double price);  // a jump to the bar's closing print

    // A move or close normally finishes the previous point first.
    // After jump or an explicit reply, resume directly on the next leg.
    void reply(NativePathPhase next = NativePathPhase::None);
    void move_after_reply(double price);
    void close_after_reply(double price);

    // Each calculation walks only the newly exposed prices.
    struct Quote { double price, high, low; };
    void prices(Quote previous, Quote current);
    void take_waiting(double price, bool closes = false); // before the walk supplies the account look
    void account_print(double price);
    void rest(); // consume the first leg even when the host does not calculate
    void calculate(double price); // at a live print; the round of a closing calculation follows
    void closing_print(double price, std::optional<double> mark = {}); // the mark of a quiet close

    // A calculation at an intermediate print needs the ordinary walk.
    bool quiet_prices(const Machine::Prints& prices, Machine::Prints& marks);
    void pass_prices(double last);

    // Save and put back between points, never from inside a Host's
    // function. The machine's State first, then the money side, then
    // this. Both flags are false after close().
    struct Kept {
        bool traded = false;  // something traded since the last calculation's point
        bool called = false;  // the last point's orders still await their round
    };
    Kept kept() const;
    void restore(Kept kept);

private:
    Machine& machine_;
    When when_;
    const bool after_fills_at_start_ = when_.after_fills;
    Host& host_;
    Kept kept_;

    void deliver(const Fills& fills);
    void prices(double price, Machine::Visit visit);
    template<class LegAt>
    void prices(double price, Machine::Visit visit, double end, LegAt leg_at);
    void point(double price, bool closing);
};

} // namespace pineforge::order_machine
