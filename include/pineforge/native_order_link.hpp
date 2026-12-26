// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/detail/row_list.hpp>
#include <pineforge/execution_consumer.hpp>
#include <pineforge/native_order.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/order_money.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <utility>
#include <variant>

namespace pineforge {

struct PyramidEntry;
enum class PositionSide;
namespace detail { using OpenLots = RowList<PyramidEntry, Live<PyramidEntry>>; }

inline namespace engine_script_run_v23 {
class NativeStrategyHost;
struct NativeWorkingRequest;
} // inline namespace engine_script_run_v23

// What a call would get at its own price, in plain numbers: how many steps, or why
// none. The accepted call makes its order of them.
struct NativeOrderQuote {
    order_machine::Price price; // as the request names it
    order_machine::Steps steps = 0;
    order_machine::Side side = order_machine::Side::Buy;
    bool target = false; // the steps include what a turn to a target closes
    order_machine::Outcome::Why why = order_machine::Outcome::Why::None;
    std::optional<double> highest = {}; // up to where the money reaches, if the call asks for it
    std::optional<order_machine::Unpaid> unpaid = {}; // the money that is missing at the call
};

// One run. The request journal owns the public handles. Machine keys are
// their incarnations, not the (possibly empty or repeated) display labels.
class NativeOrderLink final : private order_machine::Money {
public:
    using Ticket = order_machine::Ticket;
    using Steps = order_machine::Steps;
    using Fill = order_machine::Deal;
    using Price = order_machine::Price;
    using Quote = NativeOrderQuote;
    using Due = order_machine::Due;
    using Request = native_order::Request;
    using Live = native_order::LiveRequest;

    // The journal lives longer than the link.
    // smaller_bars: the run walks its bars through smaller ones or a made path.
    NativeOrderLink(const native_order::WorkingRequestCore& journal, const NativeRunSpec&,
                    order_machine::RunGrid, bool smaller_bars = false);
    NativeOrderLink(const NativeOrderLink&) = delete;
    NativeOrderLink& operator=(const NativeOrderLink&) = delete;

    void set_order_cache_policy(const CacheDefaults& policy, const std::string& directory,
                                const ScratchIoPolicy& io) {
        machine_.set_order_cache_policy(policy, directory, io);
    }

    // Where the orders of the run stand, and whose money they move: see below.
    class Queue;
    Queue& queue() const noexcept { return *queue_; }
    // From here on they stand in that queue. The driver goes on leading the link's own machine
    // over the prices. A script's orders are walked by the script's own walk over the same bar,
    // so the machine that the driver leads stays empty there. The answer hears for the requests
    // what a machine tells its money side. The run's order rules say how the calls of the front end
    // go. A request beside them goes by none of eight of those words, as a native order without them
    // does. A limit has slippage too, as far as its own level, and it needs no distance behind a stop
    // or with smaller bars. A trail begins with the first price after its call. A group that loses
    // units lowers all its members where they stand. The other three belong to its turn, and its queue
    // sees to them: a trail rides its best price, no order at market trades on the way, and behind the
    // closing calculation none at a price does.
    order_machine::Money& trade_in(Queue& queue) noexcept {
        queue_ = &queue;
        market_.limits_slip = true;
        market_.limit_distance_behind_stop = false;
        touch_ = smaller_bars_;
        market_.trail_counts_call = false;
        lowers_ = order_machine::Group::ReduceAll;
        return *this;
    }
    // Are the members of a group that end and those that lose units two groups, also under one name?
    bool two_groups() const noexcept { return lowers_ == order_machine::Group::Reduce; }

    void rate(double fx) {
        if (fx != fx_) spared_.reset();
        fx_ = fx;
        account_.rate(fx);
    }
    double equity(double mark) const { return account_.equity(mark); }
    std::optional<double> liquidation_price() const;
    const order_action::SizeStep& book_unit() const noexcept { return queue_->machine.quantity_step(); }
    bool has_room(double units) { return queue_->machine.has_room(units); }
    // Machine::make_room. `replaced`: the waiting order that goes for the new one, 0 if none does.
    // True: the book has another unit.
    bool make_room(double units, Ticket replaced) {
        return queue_->machine.make_room(units, place_of(replaced));
    }
    // Back to the unit that the book had before a question. No order has come in since, so every
    // count is whole there.
    void count_again(const order_action::SizeStep& unit);
    // Can the sizes that the journal keeps be counted in this unit, and the declared step?
    bool counts_in(const order_action::SizeStep& unit) const;
    // The book of the queue has another unit from now on.
    void recounted() noexcept { sized_.reset(); }
    // The count of the units named at a turn, or none if the book cannot count them.
    std::optional<Steps> named_steps(double units) const { return queue_->machine.named_steps(units); }
    // The step of a size that the book works out itself: the declared one, or its unit if that is larger.
    const order_action::SizeStep& cut_step() const noexcept;
    double units(Steps count) const { return order_machine::book_units(count, book_unit()); }
    // How the run works with its money and its sizes, as it says itself.
    static order_action::Arithmetic arithmetic(const NativeRunSpec&);
    // The grid of the run's fills, which its levels don't have to be on.
    static order_machine::TickGrid fill_grid(const NativeRunSpec&);
    // What a sized request may spend, in the words of the account.
    static order_machine::Budget budget(const native_order::Sized&, const NativeRunSpec&);
    // What the driver leads: the link's own machine and its account.
    const order_machine::State& state() const { return machine_.state(); }
    std::uint64_t rows_touched() const noexcept { return machine_.rows_touched(); }
    std::uint64_t bands_drawn() const noexcept { return machine_.bands_drawn(); }
    const order_machine::Account::State& balances() const { return account_.state(); }
    // The account whose money the orders move.
    const order_machine::Account& account() const { return queue_->account; }
    // How often the journal was asked for the time of an order's call. A test's
    // probe, never read by the run.
    std::uint64_t looks() const noexcept { return looks_; }
    // The name of the last margin call that look_at() sent, also where its order got a label.
    std::string margin_call_name() const {
        return order_machine::margin_call_name(state().margin_calls - 1);
    }
    // Every order of the queue goes. It answers how many of them were no requests.
    std::size_t withdraw();

    // Price without moving a queue place.
    static bool can_quote(const native_order::Trigger&);
    Quote quote(const Request&, double signed_units) const;
    // Is nothing in the way of this order at its call? A size that is worked out there, at
    // this price, has to fit the limits and the money there. Every other one is asked later.
    // One that has its highest price from its quote has the answer of the money already.
    bool fits_at_call(const Request&, double signed_units, double price, std::optional<double> highest) const;
    // One that doesn't fit there, if it is the money that is missing.
    std::optional<order_machine::Unpaid> unpaid_at_call(const Request&, double signed_units, double price) const;
    // A cancel or a replace names one order and retires its prices and claims.
    // The other members of its group keep working. `goes_on`: with its number it keeps its turn
    // among the trails, too (Order::began).
    void place(const Live&, Ticket previous = 0, const std::optional<Quote>& quote = {}, bool goes_on = false);
    // The same for a new order at market for itself: a trade in units of its own, or a close of
    // so many units or of everything. `units` are its steps, 0 for everything.
    void place_alone(const Live& live, Steps units) {
        using Row = order_machine::State::AtMarket;
        using Side = order_machine::Side;
        using From = order_machine::From;
        using Funding = order_machine::Funding;
        auto& machine = queue_->machine;
        const auto& birth = live.birth();
        const auto call = birth.acceptance_ordinal;
        const auto* trade = std::get_if<native_order::Transact>(&live.request().intent);
        // A close has the side against the lots, and that of a sale while there are none.
        const auto side = trade ? (trade->signed_units > 0 ? Side::Buy : Side::Sell)
                                : machine.closing_side().value_or(Side::Sell);
        latest_decision_ = std::max(latest_decision_, birth.decision_time_lower_bound);
        Queue::Turn turn{call, call, From::ThisPoint};
        queue_->takes_place(turn, live);
        if (turn.call == call && turn.from == From::ThisPoint
            && machine.wait_at_market(live.handle().incarnation, call, side, units,
                                      trade ? Row::Plain : Row::All,
                                      {Funding::At::Fill, units ? Funding::Size::Units : Funding::Size::Turn}))
            return queue_->placed(live);
        place_beside(live, side, units);
    }
    // The same for an order that is sent anew at a stop or a limit and says nothing new but
    // its price: a close of the whole book or of so many units, or a trade of its own. `row`
    // is where it stood among the living orders of the journal.
    void move_order(const Live&, Ticket previous, std::size_t row);
    // An order has got another price and keeps all else, its number too. `row` as above.
    void reprice(const Live&, std::size_t row);
    void cancel(Ticket incarnation);
    void cancel_requests(std::size_t count, const std::function<Ticket(std::size_t)>& at);
    // A cancel of the program looks at every lot, also when it has found nothing.
    void look_behind_cancel() { queue_->machine.wake_everywhere(); }
    // Has a limit of the run left this close without units? `likely` as in best_of().
    bool sleeps(Ticket incarnation, std::size_t likely) const;
    // Does it stand in the queue with units? A close that sleeps or that waits for its lots has none.
    bool has_units(Ticket incarnation) const;
    bool activate(Ticket incarnation, double price) {
        return queue_->machine.activate(place_of(incarnation), price);
    }
    static bool needs_terms(const Live&);
    // Is this price a print? Nobody has traded at an opening that is carried over.
    static bool printed(const NativeDriverPoint& point) noexcept {
        return point.coordinate.provenance != NativePriceProvenance::CarriedOpen;
    }
    order_machine::OrderSize book_size(double units) const noexcept {
        const double magnitude = std::abs(units);
        return sized_ && sized_->first == magnitude ? sized_->second : count_size(magnitude);
    }
    // The units of an order that names them: whole steps as asked, or nothing.
    // Without a declared step they are their count. A larger unit of the book cuts no size.
    // A close can also name more steps than a double tells apart.
    std::optional<double> named_units(double units, std::optional<double> declared, bool closes) const noexcept {
        const auto whole = [&](double step) { return order_action::whole_in(units, step); };
        if (book_unit() != order_action::quantity_unit) {
            // Less than one unit counts as none.
            if (!declared && std::abs(units) < book_unit()) return 0.0;
            if (!whole(book_unit())) return {};
            if (!declared) return units;
        }
        // Without a declared step an order has the units that the book counts.
        if (!declared) return std::copysign(book_size(units).units, units);
        if (closes && whole(*declared) && whole(order_action::quantity_unit)) return units;
        return order_machine::named_units(units, declared, tolerance_, book_unit().arithmetic());
    }
    // What a size names beyond this count, as PyramidEntry::uncounted has it.
    double uncounted(double units, Steps count) const noexcept;
    bool bookable(const Live&) const noexcept;
    static bool after_arm_print(const Request&);
    // How many orders were written elsewhere before they stood in the queue. A test's
    // probe, never read by the run.
    std::uint64_t handed_orders() const noexcept { return machine_.handed; }
    // Which lots a close takes: all, those of one opening, of a list or of a roster.
    // The closes on one roster share its set. A lot joins that as it opens and
    // leaves it with its last unit.
    order_machine::Scope scope(const Live&);
    // The same into a scope that is still empty, where it stays.
    void read_scope(const Live&, order_machine::Scope&);
    // The same for a request that is only just called: the openings its owner names, or
    // all. The journal has not checked them yet. None when a list cannot be read.
    static std::optional<order_machine::Scope> scope(const Request&);
    // Is a lot of this opening held?
    bool holds_lot(Ticket opening) const;
    // The last opening of which a close has a lot: its own, or one of its list or roster.
    // 0 if none is held, and for a request that names no opening.
    Ticket held_opening(const Live&) const;
    // The side on which a request trades: the one that it names, or for a close the one
    // against the position, and while that is zero the one that it had at its call. A close has
    // none while it waits for its parent, or while nothing is held and it is bound to nothing.
    std::optional<native_order::Side> side_of(const Live&) const;
    bool buys(const Live& live) const { return side_of(live) == native_order::Side::Long; }
    // The side of one that stands in the queue. A close keeps the one that it got there, also where
    // units below zero have turned the position since and its lots have stayed.
    std::optional<native_order::Side> side_in_queue(const Live&) const;
    // What the request pays if it trades at once, starting from this price.
    double fill_price(double start, const Live& live) const {
        return market_.fill_price(start, buys(live) ? order_machine::Side::Buy : order_machine::Side::Sell);
    }
    // The program has put this opening on the roster. The journal can have refused that.
    void joined_roster(native_order::CohortHandle, const native_order::RequestHandle& opening);
    // It has taken an opening off, here by the first request of its chain.
    void left_roster(native_order::CohortHandle, const native_order::RequestHandle& first);
    // Does the machine hold an order of this request?
    bool holds(Ticket incarnation) const;
    // The requests that wait for another one to open, by their numbers. Such a child
    // leaves its parent as that opens, or as the child itself ends. It is no order yet and
    // stands in no queue, so the list is the one of the link's own machine.
    const order_machine::Children& children() const { return machine_.state().children; }
    void leave_parent(Ticket child) { machine_.leave_parent(child); }
    // The closes that a fill has ended by taking the last of their lots, in the order of the
    // journal's book, each with its place there. Whoever writes down their ends clears the
    // list, which keeps its memory for the next fill.
    struct Close {
        std::uint64_t place;
        Ticket incarnation;
    };
    using Closes = std::vector<Close, detail::Live<Close>>;
    Closes& closes_of_lost_lots();
    // Has this fill ended a close, or does another order wait for it? Those of its group count
    // apart.
    bool reaches_others(Ticket filler) const { return !lost_.empty() || children().first(filler); }
    // What a fill of its parent makes of a waiting child: nothing when it opened no lot
    // that the child closes. `units` is what the fill opened, for a child that closes as
    // many. `level` is the fill's price plus the child's distance, on the tick its
    // rounding asks for.
    struct Arm {
        std::optional<double> units, level;
    };
    static std::optional<Arm> arm(const Request& child, const native_order::ExecutionAppliedEvent& fill,
                                  double price_tick);
    // Has this order of the queue not ended yet?
    bool stands(Ticket incarnation) const;

    struct Delivery {
        Ticket incarnation = 0;
        double at = 0;
        Fill fill;
        // What the account has booked for each cut of the fill. A quote has nothing here yet.
        order_machine::CutRows<order_machine::Account::Posted> closed;
        // PyramidEntry::uncounted of the lot this fill opens or leaves cut, and
        // whether nothing of its request is left.
        double uncounted = 0;
        bool spent = false;
        bool begins = false; // the way of its order begins here (Machine::Take::begins)
        Steps lowered = 0; // what its group has taken of a size that is still open
        std::uint64_t late = 0; // the way on which its order came late (Machine::came_late), 0: none
        std::optional<double> best; // of a trail, as its stop is met
        // The lots that name_lots() has listed for it lie from here to there in the pool of the round.
        std::uint64_t listed_from = 0, listed_to = 0;
    };
    // The same in units for a request, at its turn or while it has none.
    double lowered(const Live&, const Delivery* turn) const;
    struct Activation {
        Ticket incarnation, batch;
        double at;
        Price::Kind kind;
        order_machine::Side side;
        bool ended = false; // a close that has found none of its lots at its turn
        std::uint64_t late = 0; // as for a delivery
        std::optional<double> best = {}; // of a trail, as it starts
        bool no_start = false; // every price starts this trail, also if its request names a start of 0
    };
    using Activations = order_machine::storage::Rows<Activation>;
    class Receiver;
    // The turn on offer. settle() takes it, and an empty one is none.
    class Take {
    public:
        Take() = default;
        explicit operator bool() const noexcept { return offer_; }
        // The order trades at this price. If the way had to come farther for it, it goes on from
        // this price behind the round, unless the run lets it go on from where a limit has got its
        // extra ticks.
        void go_on_from(double price) const;
        // The highest price that the order has from its call, and whether this one is above it.
        const std::optional<double>& highest() const noexcept { return offer_->order.terms.highest; }
        bool too_high(double price) const;
    private:
        friend class NativeOrderLink;
        // The machine's turn, with those who share the group of its order.
        struct Offer {
            NativeOrderLink& link;
            const order_machine::Machine::Take& take;
            Receiver& receiver;
            Ticket incarnation;
            const order_machine::Order& order;
        };
        explicit Take(const Offer& offer) noexcept : offer_(&offer) {}
        const Offer* offer_ = nullptr;
    };
    // A run has one queue. As it is here it is a program's: the link's own machine and account,
    // and nobody beside the requests. A front end whose calls trade in a machine of its own
    // brings that one (trade_in()). What its host sends by itself then stands between those calls
    // and moves the same position. Each of these is something to do, and the owner of the machine
    // does it in its own way. Nobody asks whose queue it is.
    class Queue {
    public:
        Queue(order_machine::Machine& machine, order_machine::Account& account) noexcept
            : machine(machine), account(account) {}
        virtual ~Queue() = default;

        order_machine::Machine& machine;
        order_machine::Account& account;

        // A request is called. It gets this number or a later one: one count numbers all that
        // stands here.
        virtual Ticket called(Ticket next) { return next; }
        // The time of a call that a calculation sends. It is the driver's, which has taken the whole
        // bar, unless a walk of the owner's own stands on the way of that bar.
        virtual std::int64_t time_of_call(std::int64_t driver) const { return driver; }
        // Only what a calculation has sent itself can trade at once there. The last number given
        // before it, where the driver's callback holds more than one of them, or 0.
        virtual std::uint64_t sent_before() const { return 0; }
        // When an order has its turn. It comes with the number of its request's call, with the
        // batch of the request, and with the first price it can trade at. A request gives its prices
        // as they are: where this queue counts in ticks, they stay so (Instruction::as_sent).
        struct Turn {
            std::uint64_t call, batch;
            order_machine::From from;
            bool as_sent = false;
        };
        virtual void takes_place(Turn&, const Live&) const {}
        // It stands there now, or in the list of those that wait for their parent. What is called
        // from here on comes behind it.
        virtual void placed(const Live&) {}
        // How a close of this scope waits here.
        virtual void waits_for(order_machine::Scope&) const {}
        virtual std::shared_ptr<order_machine::Openings> open_roster() const;

        // The lots of a scope, by their places in the list of the host's open lots, which has so
        // many rows. A use that answers false ends the walk.
        using Use = detail::Borrowed<bool(std::size_t place)>;
        virtual void each_held(const order_machine::Scope&, std::size_t rows, const Use&) const;
        // See NativeOrderLink::allocation() and name_lots().
        virtual execution::Status allocation(Delivery&, const order_machine::Scope&,
                                             const native_order::ExecutionPlan&, const detail::OpenLots& lots,
                                             const order_action::SizeStep& step, double tolerance, double asked,
                                             std::optional<Steps> count) const;
        virtual void name_lots(Fill& quote, const order_machine::Scope&) const;
        // An order takes its turn, from the lots of its scope first. `moved` gets what it trades.
        virtual void trade(const order_machine::Machine::Take&, const order_machine::Scope&, Fill& moved,
                           order_machine::Machine::Amount, double price, std::optional<double> highest,
                           const order_machine::Machine::Affected&);
        // Writes that fill into the position and the trades. Without an answer that is left to the
        // driver, which keeps the lots of a program. `words` makes the names that its rows show. The
        // fill belongs to the bar with this number.
        using Words = detail::Borrowed<execution::Fill()>;
        virtual std::optional<execution::Result> write(const Words&, int /*bar*/) { return {}; }
        // That fill has opened a lot, and this is its row in the journal. What else has come with the
        // lot is written behind it.
        virtual void opened(std::size_t /*row*/) {}
        // An order has traded at once. The next call comes on this book.
        virtual void traded_at_once() {}
        // The rate at which the account books here, where the driver would take this one.
        virtual double rate(double fx) const { return fx; }
        // The price at which the order has traded whose fill is being told. Its row gives this one.
        virtual double traded_at(double raw) const { return raw; }

        // Does an order with this number stand here beside the requests?
        virtual bool stands(Ticket) const { return false; }
        // A row for each of those, by their numbers.
        virtual void list(std::vector<NativeWorkingRequest>&) const {}
        // Withdraws those of them that the test names, or without a test every order of the queue.
        // It answers how many of them have gone.
        using Wanted = detail::Borrowed<bool(const NativeWorkingRequest&)>;
        virtual std::size_t withdraw(const Wanted&);
    };
    // Who records what the orders do at the prices of the driver.
    class Receiver {
    public:
        virtual ~Receiver() = default;
        // It consumes the activations it can deliver on this turn. It can write its cuts into
        // the row, which is no one else's.
        virtual void receive(Activations&, Delivery*, const Take&) = 0;
        // A fill of `filler` reaches another order of its group, and does this to it. That is
        // decided: a request is over in the journal only with its order.
        virtual void reaches(Ticket filler, Ticket other, order_machine::Group::Cut) = 0;
        // Follows every batch that had its turn, before the next one is taken.
        virtual void tell() = 0;
    };
    // What an order at market pays from this price on. At the price of its turn the machine has
    // said so already.
    double pays_at_market(const Fill& quote, double start) const noexcept {
        return start == quote.raw_price ? quote.price : market_.fill_price(start, quote.side);
    }
    // The driver's stay at one price: which orders have a turn there and which have met it.
    // While it lasts the receiver hears of each batch.
    class Visit {
    public:
        // An order sent after the point was announced trades here only if its call is
        // no later than newest_call.
        Visit(NativeOrderLink&, const NativeDriverPoint&, Receiver&, std::uint64_t newest_call);
        Visit(const Visit&) = delete;
        ~Visit();
        // The price that every turn here has. Without one each has its own.
        std::optional<double> at;
        // What a run of the machine asks its host (order_machine::Host).
        void at_turn(const order_machine::Order&, double raw, double price, const order_machine::Machine::Take&);
        // The same turn for a receiver that is known by its function.
        template<class Receive>
        void offer(const order_machine::Order& order, double raw, double price,
                   const order_machine::Machine::Take& take, const Receive& receive) {
            link_.deliver(order, at.value_or(raw), raw, price, take, receiver_, receive);
        }
        bool trades_here(const order_machine::Order& order) {
            const bool market = order.price.kind == Price::Market;
            if (market && !point_.matching && !link_.market_on_the_way_) return false;
            // One that was sent ahead of this price is old enough where the time of every call has
            // come. An order at market has no level that the path could have missed. Only where the
            // way has gone back can it have had its turn already.
            return ((timely() && order.terms.call < point_.coordinate.ordinal) || born(order))
                && ((market && !link_.back_) || has_turn(order));
        }
        // Has the time of every call come at this price?
        bool timely() const noexcept {
            return point_.coordinate.effective_time_ms >= link_.latest_decision_;
        }
        // Every order at market that was sent before this call trades here, so nobody has to ask.
        std::uint64_t unasked() const noexcept {
            return timely() && point_.matching && !link_.back_ ? point_.coordinate.ordinal : 0;
        }
        bool met_print(const order_machine::Order&);
        std::optional<double> halts_at(double to);
        bool arrives(double price, bool walks, bool ends);
        bool goes_back();
        bool halted(const detail::Borrowed<bool()>& goes_on); // the driver says if the way does
        // Behind the turns of a halt, or of the price itself.
        void finish();
    private:
        void reach_price();
        bool born(const order_machine::Order&); // is it old enough for this price
        std::optional<double> missed(const order_machine::Order&) const; // the price it did not see
        bool has_turn(const order_machine::Order&) const;
        NativeOrderLink& link_;
        const NativeDriverPoint& point_;
        Receiver& receiver_;
        const std::uint64_t newest_call_; // 0 where none of those later calls trades
        Ticket before_halt_ = 0; // the last ticket given before the path came to its halt
        std::size_t known_ = 0; // the activations that waited when this price took its last calls
    };
    // An order that trades at once has its turn here, beside every round and starting from this
    // price. It leaves the queue for it. The account's own order does not stand there any more, or
    // never has. It brings its highest price along, if it has one.
    void trade_at_once(const Live&, double price, Receiver&, std::optional<double> highest = {});
    // An order has its turn on a walk that somebody else leads. What has started or ended before is
    // told first. Without an order only that is told.
    void take_turn(Receiver&, const order_machine::Order*, double raw, double price,
                   const order_machine::Machine::Take*);
    // Has something started or ended that no turn has told yet?
    bool has_news() const noexcept { return !activations_.empty(); }
    // Has the time of this order's call come? Only the journal has it, and it is asked where some
    // order was sent at a later time than this one.
    bool time_has_come(const order_machine::Order&, std::int64_t time);
    // The lots of these openings have gone from the list of a front end, with a fill of `filler`.
    // They leave their rosters, and the closes that name them and hold no other lot end.
    void lost_openings(const std::vector<Ticket>& openings, Ticket filler);
    void start(double price);
    // For a run whose trails count the price of their call: has this price started the trail that
    // the program has just sent? The start is for the driver to record.
    std::optional<Activation> start_trail(Ticket incarnation, double price);
    // The order that a child has waited for has traded at this price and has booked its lot at that one.
    // Where a trail counts the price of its call, that of the child begins with the booked one. Else it
    // counts the other one, first and also if the way goes on from a farther place.
    void show_opening(Ticket incarnation, double price, double booked);
    // Had this request its lots when the running trails last saw a price? At a single trade every lot counts.
    bool held_then(const Live&) const;
    // The best price of this trail while it runs in the queue. Who goes through a list in the same
    // order says at which place it mostly stands.
    std::optional<double> best_of(Ticket incarnation, std::size_t likely = std::string::npos) const;
    // The best price of a trail that has this one and sees that price.
    double best_after(const Live& live, double best, double price) const {
        const bool buy = side_in_queue(live) == native_order::Side::Long;
        return queue_->machine.best_after(best, price, buy ? order_machine::Side::Buy : order_machine::Side::Sell);
    }
    void release_workspace() noexcept {
        activations_ = Activations(nullptr);
        rosters_of_ = order_machine::storage::Index<std::uint64_t>(nullptr);
        lost_ = Closes();
        rosters_.clear();
        listed_.reset();
        machine_.release_workspace();
    }
    // An order that the account sends, and the terms that the program has given ahead of it. One
    // that has waited for its turn has the highest price of the look that sent it.
    struct AccountOrder {
        Request request;
        std::optional<native_order::ExecutionTerms> terms = {};
        native_order::RequestOrigin origin = native_order::RequestOrigin::KernelLiquidation;
        std::optional<double> highest = {};
    };
    using AskTerms = detail::Borrowed<std::optional<native_order::ExecutionTerms>(const Request&)>;
    // The account's look at one price, behind the orders this price has
    // reached: `at_halt`, or behind a fill on the way. A margin call answers with the close
    // that trades there at once: the shortage times the multiple in whole steps, at most what is
    // held. Where calls wait it goes into the queue instead, and nothing trades here.
    // `ask` asks the program once about that close, as it is at the run's own price. Its units
    // then cover what the program's price loses. No terms: the run has ended, and so has the call.
    std::optional<AccountOrder> look_at(double price, bool at_halt, const AskTerms& ask = {});
    // The account's order that has its turn, as the driver sends it. It keeps the units that it was
    // made with, and what isn't held any more opens the other side.
    AccountOrder account_order(const order_machine::Order&) const;
    // The same for the one that waits in the queue. It leaves the queue for it.
    std::optional<AccountOrder> waiting_order();
    // Do the account's own orders wait for their turn?
    bool closes_wait() const { return account_.terms().call_waits; }
    // Then an account that has looked within a fill doesn't look behind it. Its next look is at a halt.
    bool looks_at_halts() const { return closes_wait() && account_.terms().looks_after_each_lot; }
    // The order that closes everything for a limit, as it waits. closing() makes a request of it.
    static order_machine::Instruction limit_close();
    // It is sent for all that is held now: beside what the account has sent already, or in place of a
    // margin call.
    void wait_to_close(bool beside) {
        if (beside) machine_.account_close(limit_close());
        else machine_.replace_call(limit_close());
    }
    // The run's limits at one price. What is reached there keeps openings out from
    // now on, and a run that closes then gives the close that trades there at once.
    struct Breach {
        native_order::NativeRiskEvent event;
        std::optional<Request> close;
    };
    std::optional<Breach> look_at_limits(double price, bool tells = true); // see Limits::look
    // The same where none of them is reached. Between the prices of the looks before it has nothing
    // to keep either.
    void pass_limits(double price) {
        if (!(spared_ && spared_->low <= price && price <= spared_->high)) (void)look_at_limits(price);
    }
    // Can none of them be reached between these two prices? A look there keeps at most a new highest
    // equity. A close that meets its lots moves no equity, so it doesn't matter which comes first.
    bool spares(double low, double high);
    // The account looks at this price, and the loss of a day is asked there (Limits::asks_prices).
    void ask_day_loss(double price);
    // The first limit that has been reached and not told yet.
    std::optional<Breach> next_breach() { return breach(count_limits().next()); }
    // To count a day or a fill for them. No look is spared until a band is asked for anew.
    order_machine::Limits& count_limits() {
        spared_.reset();
        return limits_;
    }
    // What was in the way of a fill, in the journal's words.
    static native_order::MatchRejectReason reason(Fill::Refusal);
    // Can nothing here trade, start or follow between these two prices? The closes that
    // unmet() counts still have to meet their lots at the first of them, with meet().
    bool quiet(double low, double high);
    std::size_t unmet() const noexcept { return machine_.unmet(); }
    // With `named` it answers with the closes that have met them, in their order, and the
    // caller clears the list. Without it the journal has bound them already.
    Activations& meet(bool named);
    // Has nobody a turn at this print of a live bar, nor on the way to it from the last price?
    // A bar's first print and the opening of an interval without one are jumps (`opens`).
    bool quiet_print(double price, bool opens);
    // The same for the prints of a piece, of which these are the lowest and the highest. No
    // money is missing at any of them either.
    bool quiet_prices(double low, double high, const order_machine::Machine::Prints& prices);
    // Behind a quiet bar: strictly between these two prices the next ones are quiet too, no
    // money is missing, and if the run is `limited`, no look at its limits finds anything. It
    // holds until the book, the money, the rate or the day changes. Right behind a change of
    // the book no price is inside.
    order_machine::Band quiet_band(bool limited);
    // Does nothing here wait for a price, and can no money be missing at one? Then the band is
    // open: a price only moves the marks of the lots. It ends where a `limited` run has a limit near,
    // as the last yes of spares() has found.
    bool idle() const { return activations_.empty() && machine_.idle() && account_.counts_only(); }
    order_machine::Band open_band(bool limited) const noexcept;
    void pass_print(double last, std::uint64_t prints = 1) { machine_.pass_print(last, prints); }
    // The position sees every price that the results of its trades see.
    void see(double price) noexcept { account_.see(price); }
    // Where no money is missing, the account's look leaves its price and nothing else.
    void keep_look(double price) { account_.pass(price); }
    // The lots that a plan takes from the book of any run, for the lots of its host.
    // Without `of` a close may take every lot.
    // asked: the size before its cut, when it names more than its count.
    // count: the order's own, where the size of the plan reads as another one.
    static execution::Status pick(Delivery&, const order_machine::Machine& book,
                                  const order_machine::Machine::Preferred& of,
                                  const native_order::ExecutionPlan&, const detail::OpenLots& lots,
                                  const order_action::SizeStep& step, double tolerance, double asked = 0,
                                  std::optional<Steps> count = {});
    // For a close, a look ahead and a size that comes at its turn. The execution terms have
    // already priced this point. It writes what the order closes and opens. The lots stay
    // unnamed.
    execution::Status allocation(Delivery&, const order_machine::Scope&, const native_order::ExecutionPlan&,
                                 const detail::OpenLots& lots, const order_action::SizeStep& step,
                                 double tolerance, double asked = 0, std::optional<Steps> count = {}) const;
    // The same for a turn of a fixed size, which its row has already.
    void size_up(Delivery& row) const;
    // The lots that an order of this size would take, for whoever has to see them before it trades.
    void name_lots(Delivery& row, const order_machine::Scope&) const;
    // Such an order doesn't trade, and the list gives its room back. One price can bring thousands
    // of them, and each can list all open lots.
    void drop_lots(Delivery& row) const;
    // A close can name more units than its roster holds: those that it goes on with.
    Steps rest_of(const Live&, const order_machine::Scope&, const Delivery& quote, double closed) const;
    // It takes the turn on offer and trades what was quoted. It writes what has moved into the
    // row, and what the account has booked for it. An order with a highest price of its own
    // is not asked for the money. `closed` is what it closes in units: its size, where that
    // ends at a lot beside it.
    void settle(Delivery& booked, const Take&, const order_machine::Scope&, const Fill& quote, double closed,
                double price, const std::optional<double>& highest);

private:
    friend class ::pineforge::NativeExecutionConsumer;
    const order_machine::OrderSize& count_size(double magnitude) const noexcept;
    Steps steps(double magnitude) const;
    Steps lowered_steps(const Live&, const Delivery* turn) const;
    Steps noted_cut(const Live&) const;
    Steps beside(const Fill& quote, double closed) const;
    // The order of this request, if one stands in the queue.
    std::optional<std::size_t> slot_of(Ticket incarnation) const;
    const order_machine::Order* order_of(Ticket incarnation) const;
    Ticket place_of(Ticket incarnation) const;
    std::optional<std::size_t> older_slot(Ticket previous);
    void place_beside(const Live&, order_machine::Side, Steps units);
    static Price trigger(const native_order::Trigger&);
    static order_machine::Funding funding(const Request&);
    static Ticket batch(const Live& live) {
        const auto named = live.request().batch;
        return named ? named : live.birth().acceptance_ordinal;
    }
    void discard_activation(Ticket previous);
    void sort_by_batch(Activations&) const;
    const std::shared_ptr<order_machine::Openings>& roster(native_order::CohortHandle);
    void pass_rosters(Ticket previous, const Live& next);
    void join_rosters(Ticket opening);
    void leave_rosters(Ticket opening);
    bool left_behind(const native_order::Trigger&, order_machine::Side) const;
    std::uint64_t late(const order_machine::Instruction& terms) const {
        return machine_.came_late(terms) ? machine_.way.to : 0;
    }
    Ticket given_before(double next);
    std::optional<double> reached_unseen(const order_machine::Instruction&, Price, order_machine::Side,
                                         const NativeDriverPoint&) const;
    // Does this price lie beyond the other one, the way that the path walks?
    bool beyond(double price, double other) const {
        const auto& falls = machine_.way.falls;
        return falls && (*falls ? price < other : price > other);
    }
    // Where the round is, also when one of its fills has already sent the way back.
    double round_at() const { return back_ && back_->on ? back_->place : machine_.state().here; }
    bool written_at(const order_machine::Order&, double price) const;
    bool had_its_turn(const order_machine::Order&) const;
    // The request that this key of the machine names, 0 for one that names none. A number is read
    // where it stands. Only a text is worth a call.
    static Ticket request_of(const order_machine::Name& key) noexcept {
        const auto number = key.number();
        return number ? number : request_in(key);
    }
    static Ticket request_in(const order_machine::Name& text) noexcept;
    // Hands a turn of the machine to `receive`, which records it. `receiver` hears of the others
    // that its fill reaches. A key that names no request delivers to none.
    template<class Receive>
    void deliver(const order_machine::Order& order, double at, double raw, double price,
                 const order_machine::Machine::Take& take, Receiver& receiver, const Receive& receive) {
        Delivery quote;
        quote.incarnation = request_of(order.terms.key);
        quote.at = at;
        quote.fill.raw_price = raw;
        quote.fill.price = price;
        quote.fill.price_order = order.working_price();
        quote.fill.side = order.side;
        quote.fill.steps = order.steps;
        quote.lowered = order.lowered;
        // Only an order at a price can have come late or be a trail.
        if (order.price.kind != Price::Market) {
            quote.late = late(order.terms);
            quote.begins = take.begins();
            if (order.trailing()) quote.best = order.price.level;
        }
        const Take::Offer offer{*this, take, receiver, quote.incarnation, order};
        receive(activations_, quote, Take(offer));
    }
    void finish_visit(Activations&, Receiver&);
    // The account's own order as a request with this name.
    Request closing(const order_machine::Order&, std::string name) const;
    void complete(const Delivery& booked);
    const order_machine::Account* payer() const override { return &account_; }
    Due booked(const order_machine::Booked&, Steps waiting) override;
    Due look(double price, Steps waiting) override;
    // The limits are asked here as well. What is reached closes at once, in the driver's look.
    void pass(double price) override {
        if (limits_.asks_prices()) ask_day_loss(price);
        else account_.pass(price);
    }
    bool can_count_in(const order_action::SizeStep&) const override;
    void count_in(const order_action::SizeStep&) override;
    void activated(const order_machine::Instruction&, Ticket, order_machine::Trigger,
                   double at, order_machine::Side, Steps, Ticket) override;
    void closed_nothing(const order_machine::Instruction&, Ticket, double at, bool turn) override;
    void lost_lots(const order_machine::Instruction&) override;

    class Desk final : public order_machine::Machine {
    public:
        using Machine::Machine;
        NativeOrderLink* link = nullptr; // it keeps tables of its own in the machine's pool
        // Who hears of a batch that has traded, while a price is visited. It records first what
        // the orders of the batch have started, and that a close has ended at its turn. An
        // order that trades at once has a receiver of its own.
        Receiver* receiver = nullptr;
        void batch_ended(std::uint64_t batch) override;
        std::uint64_t newest_alone(std::uint64_t trades) const override;
        void move_rows(const order_machine::storage::Shared& pool) override {
            Machine::move_rows(pool);
            order_machine::storage::move_to(link->rosters_of_, pool);
            order_machine::storage::move_to(link->activations_, pool);
        }
        using Machine::newest_call;
        using Machine::way;
        using Machine::sees_opening;
        using Machine::came_late;
        using Machine::level_counts;
        using Machine::past_limit;
        using Machine::trail_print;
        using Machine::best_after;
        using Machine::show;
        using Machine::show_new;
        using Machine::saw_quiet;
        using Machine::seen;
        using Machine::unseen_trails;
        using Machine::stops_to_back;
        using Machine::shown;
        using Machine::bind_trails;
        using Machine::take_sides;
        using Machine::halts_at_starts;
        using Machine::each_trail;
        using Machine::start_of;
        using Machine::comes_to_start;
        using Machine::closing_price;
        using Machine::call_here;
        using Machine::take_waiting;
        using Machine::project_sum_alone;
        using Machine::release_workspace;
        using Machine::allocation;
        using Machine::size_up;
        using Machine::activate;
        using Machine::start_trail;
        using Machine::Sent;
        using Machine::place_sent;
        using Machine::set_calculation_price;
        using Machine::wait_at_market;
        using Machine::market_row;
        using Machine::write_out;
        using Machine::lots_settled;
        using Machine::move_order;
        using Machine::reprice;
        using Machine::closing_side;
        using Machine::meet_lots;
        using Machine::rest_closes;
        using Machine::in_the_way_at_call;
        using Machine::leave_for_turn;
        using Machine::trade_at_once;
        // An order that was written before it had a place in the queue.
        std::uint64_t handed = 0;
        order_machine::Outcomes submit(Machine::Quote next, Address target, Ticket continuing) {
            ++handed;
            return Machine::submit(std::move(next), target, continuing);
        }
        using Machine::remove_selected;
        using Machine::slot_of;
        using Machine::withdraw;
        using Machine::order_pool;
        using Machine::match_pool;
        using Machine::call_pool;
        using Machine::book_revision;
    };
    // The queue's words for a request. `from`: the first price it can trade at. `opened`: the
    // point that has just armed this child, 0 for any other order. `highest`: from its quote.
    Desk::Sent sent(const Live&, order_machine::From from, std::uint64_t opened,
                    std::optional<double> highest = {}) const;
    std::optional<Breach> breach(const std::optional<order_machine::Limits::Reached>& found) const;
    const native_order::WorkingRequestCore& journal_;
    order_machine::Market market_;
    order_machine::Account account_;
    order_machine::Limits limits_;
    order_machine::Group::Kind lowers_; // what GroupEffect::Reduce is in this run
    bool smaller_bars_;  // the run walks its bars through smaller ones or a made path
    bool touch_ = false; // a touch is enough for a limit, whatever the queue asks of its own orders
    bool money_at_call_; // NativeOrderRules::money_at_call
    bool market_on_the_way_; // NativeOrderRules::market_trades_on_the_way
    bool way_on_from_distance_; // NativeOrderRules::way_on_from_distance
    // Between these prices a look at the limits is spared. A quiet bar asks for them.
    struct Spared : order_machine::PriceBand {
        Spared(const order_machine::PriceBand& band) : PriceBand(band) {}
        // The lowest and the highest price of the looks since then. The equity rises or falls with
        // the price, so between the two it is no higher than the run has seen it.
        double low = std::numeric_limits<double>::infinity();
        double high = -std::numeric_limits<double>::infinity();
    };
    std::optional<Spared> spared_;
    double tolerance_ = 0;  // of an explicit size, in units
    std::uint64_t looks_ = 0;
    Desk machine_;
    Queue own_{machine_, account_};
    Queue* queue_ = &own_; // the one in which the orders stand
    Closes lost_; // see closes_of_lost_lots()
    // The openings on each roster that have a lot. A roster without one is here for the
    // closes that name it.
    std::map<std::uint64_t, std::shared_ptr<order_machine::Openings>> rosters_;
    // The rosters of an opening, from the program's call to its last unit, by its number
    // and 1, 2 and so on. An opening that replaced others is found from the first of them:
    // that one's number and 0 lead to its own.
    order_machine::storage::Index<std::uint64_t> rosters_of_{machine_.order_pool()};
    // Each table is looked through for what has ended once it has this many rows.
    std::size_t rosters_due_ = 64, rosters_of_due_ = 64;
    // The openings of the list that was asked about last. Memory for the next one.
    std::shared_ptr<order_machine::Openings> listed_;
    double fx_;
    // The size that was counted last. One call asks for the same one up to three times.
    mutable std::optional<std::pair<double, order_machine::OrderSize>> sized_;
    // The latest decision behind any order placed so far. From that time on the number of
    // an order's call alone says whether it was sent before a price.
    std::int64_t latest_decision_ = std::numeric_limits<std::int64_t>::min();
    // While a fill trades: where its delivery gets what the account books for each cut.
    order_machine::CutRows<order_machine::Account::Posted>* closed_ = nullptr;
    struct Posting;
    Activations activations_{machine_.order_pool()};
    // The last ticket given before the path came to the level that it has crossed (Way::crossed).
    Ticket before_crossed_ = 0;
    // The last point that has armed a child. On the way to a later one no child has missed a price.
    std::uint64_t last_opening_ = 0;
    // Has a way led to where the path stands? Not at a print, and not where a way begins.
    bool arrived_ = false;
    // Has it come to a new place on it where nobody has had a turn yet?
    bool first_turn_ = false;
    // Has a roster got a lot while it held none? A running trail can still wait for that lot.
    bool begun_ = false;
    // The place from which the way has last gone back to the price of a fill, on this stretch,
    // with the last ticket and the last lot from before that fill.
    struct Back {
        double place;
        Ticket last;
        std::uint64_t arrived;
        std::uint64_t known; // the last call from before the first fill that sent it back from there
        bool on; // the round there isn't over yet. Behind it the way goes back
    };
    std::optional<Back> back_;
};

} // namespace pineforge
