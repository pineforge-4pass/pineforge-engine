#pragma once

#include <pineforge/market_driver.hpp>
#include <pineforge/order_machine.hpp>

#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

namespace pineforge::order_machine {

// When the script calculates, beside the closing print of every bar.
struct When {
    bool after_fills = false;  // once at the next eligible point after a trade, margin calls included
    bool every_point = false;  // at every point
    bool on_close = false;     // orders of the closing calculation trade at the print
    // At the prices of a made bar the host looks for the account itself, in Host::passed(). What
    // it sends where a way begins or halts has a look there before the way goes on. Without this the
    // way from one price of the bar to the next is one step: the account looks where it ends, and a
    // host that hears of the fills there sends its orders from that price.
    //
    // For a program's own bars either way to a bar's close ends in a point like any other. Behind it
    // the host makes the closing calculation itself, and asks the machine for the round there
    // (Machine::after_close).
    bool host_looks = false;
    bool priced_on_close = true;    // in the round of on_close orders at a price have a turn, too
    bool market_on_the_way = false; // at a halt of Run::way() a market order has a turn, too
};

class Host {
public:
    virtual ~Host() = default;
    // After the look and before the calculation, at the closing print
    // too. At the print it comes a second time, as the last thing of all.
    // True when it sent orders. It calls start() itself before sending.
    virtual bool passed(double price) = 0;
    // The account has looked at a single trade (Run::print), and some have their turn behind that look. What the
    // look has found is told ahead of them. passed() comes behind them.
    virtual void looked(double) {}
    // The same where the way to a single trade, or that trade itself, has come to the start of a trail for the
    // first time: the account has looked at this start. What it sends has its turn at that trade.
    virtual void looked_at_start(double) {}
    // The machine's start() has been called, but not behind print() and
    // carried_open(). Nothing trades while the script runs.
    virtual void calculate(double price, bool closing) = 0;
    // Each fill and refusal in order, before the next price.
    // A round always goes on to its end.
    virtual void filled(const Fill& fill) = 0;
    // The point's reply is complete. None means no modeled leg follows.
    virtual void leaving(NativePathPhase) {}
    // Only with When::host_looks. Each makes the host ready for what comes next.
    //
    // Where a way begins, and at a halt on it, what the host has sent there has a look. This is the
    // price of the next one, and it is asked again behind each. Without a price the way goes on.
    // A move in a run with `decides` asks it, too, where a trail has traded as the way left its price.
    virtual std::optional<double> looks_again() { return {}; }
    // A way, or the rest of it. What the last look has made the host send is asked on it. False if
    // the run doesn't go on.
    virtual bool sets_out() { return true; }

    // A run made with `decides` asks the next six. Any other run trades each order as it
    // was sent and asks nothing.
    //
    // The order has its turn at `raw`, and `price` has the slippage on top. What
    // `take` is called for trades. The lots that `first` names close first, and
    // `pending` counts the turns still to come at this price.
    virtual void at_turn(const Order& order, double raw, double price, const Machine::Preferred& first,
                         const Machine::Take& take, std::size_t pending) {
        Machine::as_placed(order, raw, price, first, take, pending);
    }
    // May it trade at this price, or meet its lots here? If not, it waits on.
    virtual bool trades_here(const Order&) { return true; }
    // The number of the opening or the print among the calls. An order of a later call was
    // sent at that very price, before its round (Machine::jump).
    virtual std::optional<std::uint64_t> announced() { return {}; }
    // Has it met this print? Only then a later one that jumps over its limit trades it at
    // that level.
    virtual bool met_print(const Order&) { return true; }
    // Has the host booked a fill itself since the run asked last? filled() never hears of
    // such a one. Asked behind passed(), which can trade too.
    virtual bool has_booked() { return false; }
    // A modeled move begins here, ahead of the round for what was sent at this price. False if nothing has come since the
    // last one began. Then every order has had its turn here but the stop of a trail that lies at its best price, and
    // that one leaves with the way.
    virtual bool begins() { return true; }

    // A stretch of the way to this price begins. The next price on it at which the host wants
    // a halt. Those at the levels of the orders come without it. Run::way() asks it always, a
    // modeled move only in a run with `decides`.
    virtual std::optional<double> halts_at(double) { return {}; }

    // Run::way() asks the next three always, a modeled move only in a run with `decides`.
    //
    // The way has come to this price, and the round there is next. `walks`: from another one.
    // `ends`: it goes no farther. Where it ends, the trails that run see the price behind the
    // orders there. False if they don't: a host can show them the prices of the way itself. In a
    // move that only says that the host goes along from halt to halt.
    virtual bool arrives(double, bool /*walks*/, bool /*ends*/) { return true; }
    // Has a fill of that round sent the way back to its own price? What the fill has brought
    // has a round there, and the way goes on from it.
    virtual bool goes_back() { return false; }
    // The round of a halt is over. True if the way stops there, for a look at what the host
    // has sent. A move asks it where it begins and ends, too, and behind a yes has that look itself:
    // one more round, for an order of the account at the start of a trail.
    virtual bool halted(double) { return false; }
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
    // With `decides` the host has a say in each turn, see Host::at_turn().
    Run(Machine& machine, When when, Host& host, bool decides = false);
    Run(const Run&) = delete; // what the machine asks points here
    // From the next round on as with `decides`: the host has got an order to decide on, or it hears of
    // each fill before the next order trades.
    void ask();
    bool decides() const noexcept { return static_cast<bool>(trades_here_); }
    // Called from Host::filled(): the host hears at once of the other fills of that round.
    void tell_rest();
    // A run can suspend and resume its fill trigger, but cannot add one.
    void set_after_fills(bool enabled) noexcept {
        when_.after_fills = after_fills_at_start_ && enabled;
    }
    // It can give up the calculation at every point, for good.
    void end_every_point() noexcept { when_.every_point = false; }
    // Where nobody can have a turn, only the trails and the account look, and a stop goes along
    // with its trail in place. Off: every price walks over the whole book, and every exit whose
    // trail moves is made anew. The trades are the same.
    void ask_first(bool enabled) noexcept { asks_ = machine_.in_place_ = enabled; }

    // A jump has one point at the new price, including its reply and
    // departure. Use open alone to pause before the reply, for example
    // at a separate chart open whose orders wait for the next jump.
    // `onward`: the price to which the bar goes on from there.
    void jump(double price, NativePathPhase next = NativePathPhase::None, std::optional<double> onward = {});
    void open(double price);
    void move(double price, NativePathPhase destination = NativePathPhase::None);
    void pause_before_jump(double price);  // Look without a calculation or reply.
    void close(double price);  // a move to the bar's closing print
    void jump_to_close(double price);  // a jump to the bar's closing print

    // A move or close normally finishes the previous point first.
    // After jump or an explicit reply, resume directly on the next leg.
    void reply(NativePathPhase next = NativePathPhase::None);
    void move_after_reply(double price);
    void close_after_reply(double price);

    // The way to this price, with a halt at each level on it. The host hears of the fills of
    // one halt before the next has its turn, and what it sends there is asked on the rest of
    // the way. A market order waits for the end, unless When::market_on_the_way is on. Nobody
    // looks and nothing calculates here, not at the end either. False if the host has stopped the
    // way at a halt. The same call goes on from there. With When::host_looks this is the way of
    // move(). In passed() the host can call it with the price where the way has ended: a look for
    // what it has sent there. What the way has run past unseen (State::run_past) has no turn at
    // such a look without `onward`.
    // `onward`: the bar goes on from where it stands, to this price behind a look at `price`. So what
    // has been run past unseen has its turn there: behind the round of a halt, or where the next
    // stretch begins, in one round with all that is new there. `began`: the present stretch has begun
    // there. With it a halt on the tick of its end is that end already, unless a trail starts there.
    bool way(double price, std::optional<double> onward = {}, std::optional<double> began = {});

    // Each calculation walks only the newly exposed prices. A margin call that waits
    // trades at the first of them, at its place among the orders there. If the price has
    // stood still, it does so only at a new state of the chart. The end of a bar is one.
    // `before`: the last ticket given before the previous print. For a limit that keeps its price as it was
    // sent (Instruction::as_sent) and came later, this print is the first.
    struct Quote { double price, high, low; };
    void prices(Quote previous, Quote current, bool new_state = false,
                Ticket before = std::numeric_limits<Ticket>::max());
    // The first trade of a live bar, behind open(): it ends like the leg of any other trade.
    void leave_opening(double price);
    // A print of a live bar, then a point. The first of its bar (`opens`) trades
    // what it reaches at its own price, a later one is one jump from the last
    // price. Either ends the first leg of the limits that wait on. With `quiet`
    // nobody has a turn there or on the way to it, and no round opens.
    // Where the account looks at the start of a trail (Machine::halts_at_starts), it
    // does so at each one that the way from the last price comes past for the first
    // time, ahead of the orders here, and what it sends at each has its turn here. One
    // at this very price is a pause: behind the orders the account looks, and a second
    // round follows for what it sends, for the stop of that trail and for what wakes there.
    // Behind the orders the account looks (Machine::look), whoever the host is. One
    // whose own orders don't wait only gets the price there. What it has to sell
    // trades at once, so its host looks in passed(). What the price has run past
    // unseen (State::run_past) has its turn behind that look, and so has the stop of
    // a trail that the price has moved to itself (Machine::leave_leg). Then the host
    // looks in Host::looked() ahead of them. If one of them brings a lot whose trail
    // starts at this very price, that is a pause as well.
    void print(double price, bool opens = false, bool quiet = false);
    // A print of a made bar, then a point. Nothing lies between it and the last price, so an order
    // that it jumps over trades at this price. The first opens the bar. `quiet`: as at a live one.
    void made_print(double price, bool opens = false, bool quiet = false);
    // The same where somebody can have a turn, for a host that hands over two functions of its own:
    // the one that takes each turn, and the one that says who may trade. They are called as
    // Host::at_turn() and Host::trades_here() are, and those two are not. `unasked` and `leaves` as in
    // Machine::jump().
    template<class AtTurn, class TradesHere>
    void made_print(double price, bool opens, bool leaves, std::uint64_t unasked, const AtTurn& at_turn,
                    const TradesHere& trades_here) {
        deliver(machine_.jump(price, std::cref(at_turn), std::cref(trades_here), announced(), opens, unasked,
                              leaves, /*made=*/true));
        point(price);
    }
    // The end of a way on which nobody has a turn, then a point.
    void quiet_way(double price);
    // The chart's own close, where its smaller bars end at another price: a print of a made bar
    // without a calculation. Only with `trades` have the orders a turn at it. `quiet`: they would have
    // had one, but none is due.
    void made_quote(double price, bool trades, bool quiet = false);
    // An interval without a print opens at the last price. Market orders and limits
    // trade there. Stops and trails wait for a print, and so does the first leg of a
    // limit. Only a fill brings a calculation. `quiet` and the account's look: as at a print.
    void carried_open(double price, bool quiet = false);
    // Consume the first leg even when the host does not calculate. Only a calculation
    // begins with a book that repeats the open lots.
    void rest(bool calculates = false);
    void calculate(double price); // at a live print; the round of a closing calculation follows
    // A quiet close brings its mark. pass_prices has led there, and the host has passed it itself.
    void closing_print(double price, std::optional<double> mark = {});

    // Can the walk leave out all prices between these two? Then this is how far the
    // price can go until the book changes. A calculation at an intermediate print
    // needs the walk.
    const Band* quiet_band(double low, double high);
    void pass_prices(double last, std::size_t prints);

    // Save and put back between points, never from inside a Host's
    // function. The machine's State first, then the money side, then
    // this. Both flags are false after close().
    struct Kept {
        bool traded = false;  // something traded since the last calculation's point
        bool called = false;  // the last point's orders still await their round
    };
    Kept kept() const;
    void restore(Kept kept);

    // For a run that counts the names of its book, between two bars: what the names in
    // these tables take on the heap beside their rows, and a number that changes with
    // every change of the book.
    static std::size_t name_bytes(const Machine& machine);
    static std::uint64_t revision(const Machine& machine) noexcept;
    // Moves these tables to the work file as far as the names need their room. Nobody
    // may hold a row of them.
    static void make_room(Machine& machine);

private:
    // Each hands on to the host what the machine asks.
    struct Turn {
        Host& host;
        void operator()(const Order& order, double raw, double price, const Machine::Preferred& first,
                        const Machine::Take& take, std::size_t pending) const {
            host.at_turn(order, raw, price, first, take, pending);
        }
    };
    template<bool (Host::*ask)(const Order&)>
    struct Question {
        Host& host;
        bool operator()(const Order& order) const { return (host.*ask)(order); }
    };
    Machine& machine_;
    When when_;
    const bool after_fills_at_start_ = when_.after_fills;
    Host& host_;
    Kept kept_;
    const Turn turn_{host_};
    const Question<&Host::trades_here> trades_{host_};
    const Question<&Host::met_print> met_{host_};
    // The machine gets these in every round. An empty one asks nobody.
    Machine::AtTurn at_turn_ = Machine::as_placed;
    Machine::Eligible trades_here_, met_print_;
    // Derived: the book that rest() has gone through. No book has this number.
    std::uint64_t rested_ = std::numeric_limits<std::uint64_t>::max();
    bool asks_ = true;
    // The fills that deliver() has in hand, and the next one the host hears of.
    struct Telling {
        const Fills* fills = nullptr;
        std::size_t next = 0;
    } telling_;

    bool quiet(double price); // nobody has another turn at the price where the walk stands
    void quiet_print(double price);
    void look_at_start(double start); // see Host::looked_at_start()
    void pause_at_starts(double price); // the account looks at those that stand at this print
    void deliver(const Fills& fills);
    void prices(double price, Machine::Visit visit);
    template<class LegAt>
    void prices(double price, Machine::Visit visit, double end, LegAt leg_at);
    void leave(const Machine::PriceLeg& leg); // a live one
    std::optional<std::uint64_t> announced(); // only a run with `decides` asks the host
    void travel(double price); // move() with When::host_looks
    void reply(NativePathPhase next, std::optional<double> onward); // the way goes on to that price
    bool arrive(double price, bool walks, bool ends); // the way has come to this price, see Host::arrives()
    // What a host with a say has where a round of a move is over, before it goes on to that price: a
    // round at the price to which a fill has sent the way back, and one for each halted(). True if the
    // way has gone back.
    bool rounds_behind(double onward);
    void once_more(double onward); // one more round where the way stands, before it goes on to that price
    void point(double price); // on the way to the close
    void pass(double price); // the host's part of a point, before the calculation
    void call(double price, bool closing); // and the calculation itself
};

} // namespace pineforge::order_machine
