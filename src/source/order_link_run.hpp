#pragma once

#include "order_link_hash_prefix.hpp"
#include "memlink_a.hpp"

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/row_list.hpp>
#include <pineforge/native_order_link.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "fill_index.hpp"

#include <orders/call.hpp>
#include <orders/risk.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace pineforge::source {

// The library's word for a kind of size in the engine's numbers.
inline pine::orders::SizeKind size_kind(int type) {
    switch (static_cast<QtyType>(type)) {
    case QtyType::CASH: return pine::orders::SizeKind::Cash;
    case QtyType::PERCENT_OF_EQUITY: return pine::orders::SizeKind::PercentOfEquity;
    default: return pine::orders::SizeKind::Units;
    }
}

// What the files of the link share:
//   order_link.cpp           starts a run and plays the bar through the machine;
//   order_link_calls.cpp     turns the script's calls into calls of the library;
//   order_link_requests.cpp  takes in the native orders that the host sends beside them;
//   order_link_book.cpp      writes each fill into the host's position and trades.
struct OrderLink::Run final : order_machine::Host, order_machine::Money {
    struct Pricing {
        order_machine::Market market;
        std::optional<order_machine::PriceSteps> declared;
        NativeOrderRules rules;
    };
    Run(PineStrategyHost& host, const PineStrategyConfig& config);
    Run(PineStrategyHost& host, const PineStrategyConfig& config, Pricing pricing);
    Run(const Run&) = delete; // machine, account and walk point at each other
    Run& operator=(const Run&) = delete;

    PineStrategyHost& host;
    const CacheDefaults::LinkWindows windows;
    using Store = ::pineforge::detail::Store;
    order_machine::storage::Shared window(std::size_t bytes, Store id = Store::settlement) const {
        auto pool = order_machine::storage::make_pool(bytes, id);
        pool->set_scratch(host.report_scratch_directory(), host.scratch_io_policy_for_run());
        return pool;
    }
    order_machine::storage::Shared note_pool = window(windows.note_window_bytes / 2, Store::notes);
    order_machine::storage::Shared order_pool = window(windows.order_window_bytes, Store::definitions);
    order_machine::storage::Shared settlement_pool = window(windows.settlement_window_bytes);
    // Writes the rows that stand anew once most of what a pool holds has ended.
    void renew_pools();
    memlink_a::BorrowedBytes borrowed{windows.note_window_bytes - windows.note_window_bytes / 2,
                                     host.report_scratch_directory(), host.scratch_io_policy_for_run()};

    pine::orders::Settings call_settings(const PineStrategyConfig& config) const noexcept;
    // Refresh call settings, margins, fill slippage and the closing round.
    void configure_calls(const PineStrategyConfig& config) noexcept;
    bool configured = false; // a new run takes its declaration once
    order_machine::Market market;
    pine::orders::Settings settings;
    order_machine::Terms terms;
    order_machine::Account account;
    pine::orders::Risk risk; // the machine asks it, so it stands before that
    struct JournalDesk final : pine::orders::Desk {
        template<class... Args>
        JournalDesk(Run& owner, const order_machine::storage::Shared& pool, Args&&... args)
            : Desk(std::forward<Args>(args)...), run(owner), accepted_orders(pool) {}
        using Place = order_machine::Ticket;
        Run& run;
        // The current turn locates the definition. Its handle belongs to the order.
        memlink_a::Accepted accepted_orders;

        Place incarnation(Place place) const {
            return accepted_orders.incarnation(place);
        }

        // The host supplies the trade-list owners at the start of calculate().
        void start() override { start_book(); }
        using Desk::Changes;
        using Desk::SameExit;
        using Desk::Stood;
        using Desk::account_as;
        using Desk::account_close_waits;
        using Desk::begin_changes;
        using Desk::bind_trails;
        using Desk::book_revision;
        using Desk::call_anew;
        using Desk::changes_;
        using Desk::comes_to_start;
        using Desk::count_here;
        using Desk::counts_every_lot;
        using Desk::due_at;
        using Desk::each_collected;
        using Desk::each_trail;
        using Desk::end_collected;
        using Desk::end_moved_exits;
        using Desk::exit_from;
        using Desk::first_place;
        using Desk::follows;
        using Desk::go_back;
        using Desk::halts_at_starts;
        using Desk::in_round;
        using Desk::legs_left;
        using Desk::match_pool;
        using Desk::note;
        using Desk::note_opener;
        using Desk::play_calls;
        using Desk::play_waiting;
        using Desk::release_lot;
        using Desk::retire;
        using Desk::sees_opening;
        using Desk::send_at;
        using Desk::sends_in;
        using Desk::show_new;
        using Desk::slot_of;
        using Desk::start_of;
        using Desk::start_trail;
        using Desk::stops_to_back;
        using Desk::take_sides;
        using Desk::tick_or_price;
        using Desk::trade_first;

        void requeued(Place old, Place place) override {
            Desk::requeued(old, place);
            accepted_orders.requeue(old, place);
        }
        void executed(const order_machine::Fill& fill) override {
            Desk::executed(fill);
            if (!requested(fill.terms)) run.end_calls(); // their orders have their turns now
            if (!fill.refused) run.traded(fill);
        }
        void calls_come() override { run.calls_come(); }
        // Behind the last order of a batch the host hears of its fills. Until then it can't send one
        // anew whose turn is still to come in that batch.
        void batch_ended(std::uint64_t) override {
            if (!run.requests.in_turn) return;
            run.requests.whole_batch = false;
            run.requests.tell_turns();
        }
    } machine;
    // Disposable positions, never addresses into a movable book or a
    // borrowed note. Rebuilt on demand, outside State.
    struct BookIndex {
        struct Queue {
            order_machine::Steps projected;
            std::vector<std::size_t, ::pineforge::detail::Live<std::size_t>> turns; // empty for an ordered queue
        };
        struct Claim {
            std::size_t lot, item; // lots.size() denotes a waiting cover
            order_machine::Steps units; // zero visits the whole grant
        };
        std::uint64_t revision = 0;
        std::optional<Queue> queue;
        std::optional<std::vector<Claim, ::pineforge::detail::Live<Claim>>> claims;
    };
    mutable BookIndex book_index;
    // How many times legs had left the book when the accepted ones were last looked up in it.
    std::optional<std::uint64_t> legs_looked_up;
    BookIndex& current_index() const;
    const decltype(BookIndex::claims)::value_type* index_claims() const;
    using Visitor = std::function<bool(const StandingOrder&)>;
    // Also those that the running round has taken out of the queue: what has not had its turn waits.
    int standing_orders(const Visitor& visit, int index) const;
    int pending_orders(const Visitor& visit, int index) const;
    std::size_t called_orders() const; // in the queue, that have a row there
    std::size_t collected_orders() const; // by the round, that have one

    order_machine::Run walk;

    // The account checks every fill and mark. Its rates determine the
    // requirement; both daily limits use the same account turn.
    const order_machine::Account* payer() const override { return &account; }
    order_machine::Due booked(const order_machine::Booked& lot, order_machine::Steps waiting) override;
    order_machine::Due look(double price, order_machine::Steps waiting) override;
    bool can_count_in(const order_action::SizeStep& unit) const override;
    void count_in(const order_action::SizeStep& unit) override;
    // Derived: the last look, unless it found a margin call due. At the same
    // print the account has nothing new to see until the book, the results or
    // the rate change.
    struct Looked {
        double print = pine::orders::none;
        std::uint64_t book = 0;
        double gain = 0, loss = 0, equity = 0;
        std::optional<double> highest;
    } looked;
    void keep_look(double price, double equity,
                   std::optional<double> highest = std::numeric_limits<double>::infinity());
    void call_issued(order_machine::Ticket number) override;
    void traded(const order_machine::Fill& fill);
    void activated(const order_machine::Instruction&, order_machine::Ticket, order_machine::Trigger,
                   double, order_machine::Side, order_machine::Steps, order_machine::Ticket) override;
    void sees_zero(order_machine::Ticket lot) override { account.observe_lot(lot, 0); }
    memlink_a::Activations opening_starts{order_pool};

    // The native orders that the host sends beside its script. They stand in the machine under
    // the numbers of their requests, and the driver decides at their turns. So the machine and
    // the account of the script are the queue of the run.
    static bool requested(const order_machine::Instruction& terms) noexcept {
        return terms.key.number() != 0;
    }
    // The number of an order in the journal. A call of the script has the ticket it came with.
    order_machine::Ticket number_of(const order_machine::Fill& fill) const {
        return requested(fill.terms) ? fill.terms.key.number() : machine.incarnation(fill.place);
    }
    struct Requests final : NativeOrderLink::Queue {
        explicit Requests(Run& owner) : Queue(owner.machine, owner.account), run(owner) {}
        Run& run;
        NativeOrderLink* link = nullptr;        // of the driver
        order_machine::Money* hears = nullptr;  // what the machine tells of a request
        // The host has sent an order of its own. From its first word on each fill is written in its turn, so
        // that the host hears of it before the next batch trades. If it listens it has that from the start
        // (OrderLink::bind). Otherwise all fills of a round are written behind it.
        bool in_turn = false;
        // One of them belongs to the batch that is trading. The host hears of all that this batch trades
        // behind its last order, also of the account's close at a limit: this has its turn with the newest
        // batch that waits as it is made. In a batch of the script's own, and a margin call belongs to one,
        // it hears of each fill where it happens.
        bool whole_batch = false;
        bool wait_in(std::uint64_t batch) const; // for their turns
        const order_machine::Fill* told = nullptr; // the fill of the script that is being told
        // The last ticket given before the round of the present opening, print or close of the chart's own,
        // or before the one behind the closing calculation. An order at market that comes later waits for
        // the next one, and a limit that comes later has not waited through that print
        // (OrderLink::live_prices).
        order_machine::Ticket before_round = 0;
        // The last ticket given before the present way of the path. It begins with the round behind the
        // calculation at the last point. An order at a price that comes later was sent on the way, and
        // up to the next point it trades only where the path comes to its price. Nobody asks for it
        // before the host's first word.
        order_machine::Ticket before_way = std::numeric_limits<order_machine::Ticket>::max();
        void arrived() { before_way = run.machine.state().tail; }
        // The last number of the journal before the present calculation.
        std::uint64_t before_calculation = 0;
        void calculation_begins();

        void join(NativeOrderLink& driver) {
            link = &driver;
            hears = &driver.trade_in(*this);
        }
        // Where the script calculates at each price of a bar, the end of each way is one for an order at
        // market.
        bool at_corner() const;
        // Does an order at market trade where the walk stands? It does there, at an opening, at a print,
        // at a close of the chart's own and in the round behind the closing calculation.
        bool market_trades() const;
        // Can this order trade where the walk stands?
        bool takes(const order_machine::Order&) const;
        // Where on the way to this price does one that was sent there meet its own again, or the way come to the start
        // of a trail for the first time?
        std::optional<double> halts_at(double to);
        // The closes that were sent since the way's last halt get the lots held here. Without any they end.
        // `onward`: the way goes on to this price.
        void meet_lots(std::optional<double> onward = {});
        // A running trail counts a price for the lots that are held when it is shown, as in a program by itself, and at
        // a single trade for those that come there, too.
        void counts_lots();
        // On a bar one that waits for a lot of its roster has met it with this, whoever has a turn here before it.
        void bind_trails();
        // A stretch begins: those that have met their lots since the last price was shown see the one it leaves.
        void show_trails();
        // And has anything been sent or traded since the last one began, or since the present opening?
        bool begins();
        void opens(); // the round of an opening is next
        std::pair<std::uint64_t, order_machine::Ticket> counted; // the last numbers of the journal and of the queue then
        // Has the host sent an order since this was asked last that still waits?
        bool sent();
        std::uint64_t unsent = 0; // the number of its next order then
        // The last ticket given before the way came to where it stands, 0 once the round there is over. One at a price
        // that is sent on the way trades where the way comes to that price, and not where it is sent.
        order_machine::Ticket before_halt = 0;
        // The same at the first turn of a halt, ahead of what the turn does.
        void shows(double price);
        bool first_turn = false; // the way has halted, and nobody has had a turn there yet
        // A call or a fill can have ended an order of the script. What waits for it ends too, also
        // what waits for this one, which has just been called anew.
        void let_go(order_machine::Ticket called = 0);
        void tell_turns(); // of what has traded in them
        // It has its turn there. Without an order the driver only writes down what has started or
        // ended.
        void give_turn(const order_machine::Instruction&, const order_machine::Order*, double raw,
                       double price, const order_machine::Machine::Take*);
        // The same behind a step of the walk, for what came without a turn.
        void tell_starts();
        // The host hears of what it has traded at once in a calculation, before the way goes on.
        void tell_trades();
        // The lots that a request names, where the list closes others than the machine has spent.
        const order_machine::Scope* naming() const { return naming_; }

        order_machine::Ticket called(order_machine::Ticket next) override;
        std::int64_t time_of_call(std::int64_t driver) const override;
        std::uint64_t sent_before() const override { return before_calculation; }
        void takes_place(Turn&, const native_order::LiveRequest&) const override;
        void placed(const native_order::LiveRequest&) override;
        void waits_for(order_machine::Scope&) const override;
        std::shared_ptr<order_machine::Openings> open_roster() const override;
        void each_held(const order_machine::Scope&, std::size_t rows, const Use&) const override;
        execution::Status allocation(NativeOrderLink::Delivery&, const order_machine::Scope&,
                                     const native_order::ExecutionPlan&, const ::pineforge::detail::OpenLots&,
                                     const order_action::SizeStep&, double tolerance, double asked,
                                     std::optional<order_machine::Steps> count) const override;
        void name_lots(order_machine::Deal& quote, const order_machine::Scope&) const override;
        void trade(const order_machine::Machine::Take&, const order_machine::Scope&, order_machine::Deal& moved,
                   order_machine::Machine::Amount, double price, std::optional<double> highest,
                   const order_machine::Machine::Affected&) override;
        std::optional<execution::Result> write(const Words& words, int bar) override;
        void opened(std::size_t row) override;
        void traded_at_once() override;
        double rate(double) const override { return run.rate; }
        double traded_at(double raw) const override;
        bool stands(order_machine::Ticket) const override;
        void list(std::vector<NativeWorkingRequest>&) const override;
        std::size_t withdraw(const Wanted&) override;

    private:
        void catch_up();
        bool stands_at(double level) const;
        // Was it called since the walk came to this opening, print or close of the chart's own?
        bool sent_here(const order_machine::Order&) const;
        bool sent_on_way(const order_machine::Order&) const;
        std::optional<double> met_at(const order_machine::Order&) const;
        order_machine::Steps held(const order_machine::Scope&) const; // in the list of the trades
        bool names(const order_machine::Scope&, const order_machine::Lot&) const;
        const order_machine::Scope* naming_ = nullptr;
        std::optional<order_machine::Fill> traded_; // until it is written, with all that it opens
    } requests{*this};

    // The calls that the script has made in its last calculation, as long as the orders that they have sent have had
    // no turn yet. An order that the host sends beside them can trade ahead of these, at once or at a turn of its own.
    // Then the calls are made again on the position that it leaves (docs/order-machine.md, rule 6).
    struct Calls {
        // The door that a call has come through. The host's own checks belong to HostExit and Bracket. A SameExit has
        // come again in words that stood in the machine, see JournalDesk::SameExit.
        enum class Door : std::uint8_t {
            Entry, Order, Close, CloseAll, Exit, HostExit, Bracket, Cancel, CancelAll, SameExit
        };
        // One call in the script's words. A script calls on every bar, and mostly no call is made again. So it is one
        // row that is written, and its texts stand in `letters`, one behind the other. A call for exits that comes
        // again, in the same words or at other prices, has no row: its words stand in the machine, which writes down
        // the step (`before`). It gets one here when the calls are taken back.
        struct Call {
            struct Text {
                static constexpr std::uint32_t none = std::numeric_limits<std::uint32_t>::max(); // it says nothing here
                std::uint32_t at, size;
            };
            Door door;
            bool buys = false, immediately = false;
            bool thrown = false;   // its program has caught what it threw
            bool has_step = false; // the machine has written one for it
            int group_kind = 0, qty_kind = -1;
            std::uint64_t place = 0; // of a close, see OrderLink::close; of a SameExit in `same`
            std::array<Text, 11> texts;
            std::array<double, 9> numbers;
            std::size_t steps;    // so many had been written ahead of it
            std::size_t declared; // see Declared
            std::uint64_t batch;
            // A size in cash or percent is worked out for this one. Each gets it when they are taken back first.
            std::optional<pine::orders::Moment> moment;
            std::int32_t bar; // see CallOrigin
        };
        template<class T> using Rows = std::vector<T, ::pineforge::detail::Live<T>>;
        using Repeated = Rows<std::optional<JournalDesk::SameExit>>;
        std::basic_string<char, std::char_traits<char>, ::pineforge::detail::Live<char>> letters;
        Rows<Call> made;
        std::size_t used = 0; // only this prefix belongs to the calculation; reuse the other rows
        Rows<JournalDesk::SameExit> same;
        // What the script had declared. The first row is written ahead of its first new word since these calls began.
        // Without one all of them have what stands in the run.
        struct Declared {
            std::size_t steps; // see Call::steps
            pine::orders::Settings settings;
            pine::orders::RiskLimits limits;
        };
        Rows<Declared> declared;
        // A converted script sends nothing beside its calls. So its run keeps none, unless its host does.
        bool kept = false;
        bool open = false;   // the calculation is on
        bool looked = false; // the look behind it is over
        bool begun = false;  // there is one of them, with a row or a step
        bool lost = false;   // there was no room for one, so none of them can be made again
        JournalDesk::Changes before; // what they have changed
        // Tests can enable assertions when the library doesn't. Keep the same layout in both.
        JournalDesk::Stood all; // populated only by assertion builds
        double here = 0;             // the price at which they were made
        double price = 0, rate = 1;  // for the moment of those that have none yet
        std::int32_t bar = 0;
        const Call* again = nullptr; // the one that is made again
        // The batch that had its turn last. The calls up to this one have had theirs as well.
        std::optional<std::uint64_t> turn;
        // While an order of the host trades ahead of them: the script's orders as they waited before it, and the last
        // ticket given until then.
        struct Waited {
            order_machine::Name id;
            order_machine::Ticket place;
        };
        Rows<Waited> waited;
        order_machine::Ticket previous = 0;
        bool taken_back = false;
        bool made_again = false; // since the orders were published last
    } calls;
    bool keeps_calls() const noexcept { return calls.kept && calls.open && !calls.again && !machine.in_round(); }
    void begin_calls();
    // A named close or exit with no target needs an earlier call to give it one on replay.
    bool can_come_to_stand() const noexcept { return calls.begun && calls.used != 0; }
    // Null for a text that the call doesn't have. `rest` writes what else it says.
    Calls::Call& keep_call(Calls::Door door, std::initializer_list<const std::string*> texts);
    template<class Rest>
    Kept keep(Calls::Door door, std::initializer_list<const std::string*> texts, const Rest& rest) {
        if (!calls.begun) begin_calls();
        try {
            rest(keep_call(door, texts));
        } catch (...) {
            calls.lost = true;
            throw;
        }
        ++calls.used;
        return Kept(*this);
    }
    void keep_exit(Calls::Door door, const ExitWords& call, const ExitAlertTexts* alerts);
    void make(const Calls::Call& call);
    void end_calls() noexcept { calls.begun = false; }
    // The script declares something else, about its orders or about the risk.
    template<class Change>
    void declares(const Change& change) {
        const auto row = [&](std::size_t steps) { calls.declared.push_back({steps, settings, risk.limits()}); };
        if (calls.begun && calls.declared.empty()) row(0);
        change();
        if (calls.begun) row(calls.before.steps.size());
    }
    // Each call that has only a step gets a row, in its place among the others.
    void write_steps(Calls::Repeated said);
    static bool as_before(const JournalDesk::Stood& then, const JournalDesk::Stood& now, bool account_closes);
    // Around the trade of such an order.
    void take_calls_back();
    void make_calls_again();
    void make_again(std::size_t from, std::size_t to);

    // order_machine::Host and Money, for an order of either kind.
    void at_turn(const order_machine::Order&, double raw, double price,
                 const order_machine::Machine::Preferred&, const order_machine::Machine::Take&,
                 std::size_t) override;
    bool trades_here(const order_machine::Order& order) override {
        return !requested(order.terms) || requests.takes(order);
    }
    bool met_print(const order_machine::Order& order) override { return trades_here(order); }
    std::optional<double> halts_at(double to) override {
        requests.bind_trails();
        return requests.halts_at(to);
    }
    bool halted(double) override; // has the way come to the start of a trail of the host for the first time?
    bool begins() override { return requests.begins(); }
    std::optional<double> looks_again() override {
        return requests.sent() ? std::optional(machine.state().here) : std::nullopt;
    }
    bool arrives(double, bool walks, bool ends) override {
        requests.first_turn = requests.in_turn && walks && !ends;
        if (walks) requests.before_halt = machine.state().tail;
        return true;
    }
    void closed_nothing(const order_machine::Instruction&, order_machine::Ticket, double at, bool turn) override;
    void lost_lots(const order_machine::Instruction& terms) override {
        if (requested(terms)) requests.hears->lost_lots(terms);
    }
    std::optional<pine::orders::Call> close_for(pine::orders::Risk::Reason reason);
    // The text of a limit that a fill of the running round has reached. The account's next look makes its
    // close, for all that is held by then. Null without one, or while nothing is held.
    const char* close_to_come() const;
    // How many smaller bars from this one on can the walk leave out? They are kept in one go.
    template<class PieceAt>
    std::size_t quiet_pieces(const PieceAt& piece_at, std::size_t from, std::size_t count);
    template<class PieceAt>
    bool keep_pieces(const PieceAt& piece_at, std::size_t first, std::size_t end, double low, double high);

    // Check the proposed working key before keeping any part of its call.
    std::uint64_t live_id_limit() const; // zero without a limit
    void require_live_id(const std::string& id) const;
    std::size_t check_live_id(const std::string& id, std::uint64_t limit) const;
    pine::orders::Call admit_close(const pine::orders::CloseCall& call) const;

    // Ticket records index the notes. Equal notes share one number,
    // so a call in every bar adds nothing. A number that no record
    // names any more goes to another note.
    using RiskReason = pine::orders::Risk::Reason;
    struct Note {
        enum Kind { Entry, Order, Close, CloseAll, Exit, MarginCall, Limit } kind = Entry;
        std::string_view id;      // its own; for Close the entry id it closes
        std::string_view comment; // for Limit the text of the limit
        pf_fill_qty_partition_t partition = PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT;
        RiskReason reason = RiskReason::None;
        QuantityIntent request = QuantityIntent::all();

        template<class SetName>
        Trade::ExitIntent label_trade(SetName set_name) const;
    };
    struct Notes {
        struct Record {
            Note::Kind kind;
            order_machine::storage::Text id, comment, wish;
            pf_fill_qty_partition_t partition;
            RiskReason reason;
            double requested;
            std::size_t previous; // one-based collision chain, or the next free number
            std::uint64_t digest; // of the words, whatever number they have
        };
        memlink_a::BorrowedBytes* bytes;
        order_machine::storage::Rows<Record> records;
        struct Decoded {
            Note::Kind kind;
            std::string id, comment;
            pf_fill_qty_partition_t partition;
            RiskReason reason;
            QuantityIntent request;
        };
        mutable Decoded current{Note::Entry, {}, {}, PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT,
                                RiskReason::None, QuantityIntent::all()};
        std::size_t size() const { return records.size(); }
        // A transient note borrows its spilled text from the caller.
        struct Local { std::string id, comment; };
        Note read(std::size_t i, Local* local) const {
            if (!local) bytes->release_pages();
            const auto r = records[i];
            return {r.kind, bytes->get(r.id, local ? &local->id : nullptr),
                bytes->get(r.comment, local ? &local->comment : nullptr), r.partition, r.reason,
                r.kind == Note::Order && r.partition == PF_FILL_QTY_PARTITION_EXPLICIT
                    ? QuantityIntent::units(r.requested) : QuantityIntent::all()};
        }
        Note operator[](std::size_t i) const { return read(i, nullptr); }
        // A single owning decode for callers borrowing a complete record.
        // The book walk and hash use operator[]'s non-owning views.
        const Decoded& at(std::size_t i) const {
            const auto view = (*this)[i];
            return current = {view.kind, std::string(view.id), std::string(view.comment),
                              view.partition, view.reason, view.request};
        }
        const QuantityIntent* wish(std::size_t i, const QuantityIntent& value) const {
            return bytes->wish(records[i].wish, value);
        }
    } notes{&borrowed, order_machine::storage::Rows<Notes::Record>(note_pool)};
    order_machine::storage::Index<std::size_t> note_numbers{note_pool};
    std::size_t note(Note::Kind kind, const std::string& id, const std::string& comment,
                     pf_fill_qty_partition_t partition = PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT,
                     RiskReason reason = RiskReason::None, double requested = 0);
    static order_machine::storage::Key note_key(std::string_view id, std::string_view comment, double requested) {
        return {std::hash<std::string_view>{}(id) ^ std::hash<double>{}(requested),
                std::hash<std::string_view>{}(comment)};
    }
    void put_note(std::size_t ref, const Note& words, double requested);
    std::size_t free_note = 0; // one-based, 0 without one
    std::size_t notes_made = 0;
    // A script mostly makes the same calls on every bar. So the note that came behind the last
    // one before is asked first. One-based as well.
    std::array<std::size_t, 16> note_behind{};
    std::size_t last_note = 0;
    std::pair<std::size_t, std::size_t> default_leg{}; // exit note and its default comment number
    // With none of its lots open a close makes no order and changes nothing
    // in the machine. Its words need no number: nothing would use them.
    bool nothing_to_close(const std::string& entry_id) const;
    // The comments themselves. Number 0 is the empty text. The upper half of
    // a leg's number is a check number of its alert text, 0 without one. A
    // collected leg retains its winning text through settlement.
    memlink_a::TextNumbers text_numbers{note_pool};
    memlink_a::Texts texts{borrowed, text_numbers};
    std::size_t text(const std::string& comment);
    static std::size_t alert_number(const std::string& alert); // the upper half alone

    // Frees the notes and texts that nothing names any more. It looks for them once enough new
    // ones have come, so that a call pays its share alone and a calculation without one nothing.
    void renew_notes();
    std::size_t words_made() const { return notes_made + text_numbers.made(); }
    static constexpr std::size_t least_words = 64;
    std::size_t next_look = least_words;
    std::size_t last_look = 0, stood = 0; // the words made by then, and how many could use them
    mutable std::size_t words_hashed = 0;

    mutable ::pineforge::detail::HashPrefix name_hash;

    // Pine reads the chart open by the ledger's bar index. Remember each
    // bar with a fill once, even when several lots change on that bar.
    detail::FillIndex<std::int64_t> fill_bar_opens;
    BrokerStateHashSink fill_bar_digest, exit_intent_digest;

    // A modeled quote belongs to the smaller bar being walked.
    Stamp bar{};
    std::int64_t source_time_ms = 0;
    int source_index = 0;
    // The point where the script stands: the prices reached so far, and the volume with them.
    Piece so_far{};
    double quarter = 0; // of the volume of the bar being walked: each of its four prices brings one
    const Calculate* script = nullptr;
    // A calculation borrows its caller's bar. Drop it before returning
    // from this step, also when the calculation throws.
    struct ScriptScope {
        Run& run;
        ScriptScope(Run& owner, const Calculate& calculate) : run(owner) {
            run.script = &calculate;
        }
        ~ScriptScope() { run.script = nullptr; }
    };
    double here = pine::orders::none; // chart price for calls at this point
    NativePathPhase phase = NativePathPhase::None; // current point through its reply, then the stretch
    double destination = 0;
    bool closing = false, long_names = false; // the closing calculation and its fills; see taking()
    double rate = 1;      // account currency for one unit of the symbol's
    double checked_position = pine::orders::none;
    bool at_point = false; // a jump or closing calculation has no stretch to locate

    // What the library wants to know about the point of a call.
    pine::orders::Moment moment() const;
    // The same for one call, worked out once for its size and for its origin.
    struct CallPoint {
        Run& run;
        const pine::orders::Moment moment = run.moment();
        explicit CallPoint(Run& owner) : run(owner) { run.call_point = &moment; }
        ~CallPoint() { run.call_point = nullptr; }
    };
    const pine::orders::Moment* call_point = nullptr;

    // order_machine::Host
    void leaving(NativePathPhase next) override;
    bool passed(double price) override;
    void calculate(double price, bool closing) override;
    void filled(const order_machine::Fill& fill) override {
        if (!walk.decides()) return take_in(fill);
        // It has been taken in at its turn. The account has looked at this price only since then, so once the
        // input has ended the report's list of the open lots is taken again, see publish().
        if (!fill.refused && host.scheduler_.at_or_after_source_end()) host.record_applied_range_end();
    }
    void take_in(const order_machine::Fill& fill); // of a call of the script
    void deliver(const order_machine::Fill& fill, pine::orders::Sender sender);
    std::shared_ptr<native_order::RequestDefinition> placement(const order_machine::Order& order,
                                                               std::size_t ref) const;
    void publish_orders(order_machine::Ticket previous);
    template<class Command>
    void call_order(const std::string& id, Command send);
    // A call has made an order in the middle of a round. An older one of its id that the round has
    // collected ends before its turn.
    void end_older(const std::string& id);
    // The program takes orders away. In a round the script's others can have counted on them, and
    // get the size that they would have without them.
    void take_away(const ::pineforge::detail::Borrowed<void()>& ends);
    // The round is over in whose middle the program has called. Its calls are looked at once more, as
    // if they were made now.
    void calls_come();
    // Is this close for all that it finds, without units or a share of its own?
    bool for_all(const order_machine::Order& close) const;
    // The units that this entry asks to open for itself, whatever stood against it at its call and whatever the limit
    // on the position has left of them.
    order_machine::Steps own_units(const order_machine::Order& entry) const;
    // The book can't count this order, so it is gone. The run names the first one.
    void warn_uncounted(const char* function, const std::string& id) const noexcept;
    void withdrawn(order_machine::Ticket place, native_order::CancelReason reason);
    // The opening and the cover together identify one set of waiting legs.
    struct ChildKey {
        order_machine::Ticket parent, cover;
        std::size_t leg;
        bool operator<(const ChildKey& other) const {
            return std::tie(parent, cover, leg) < std::tie(other.parent, other.cover, other.leg);
        }
    };
    struct PendingChild {
        order_machine::Ticket ticket;
        native_order::Birth birth;
    };
    // Publication appends in queue order. Sort the completed replacement
    // once, in the exact key order used by the continuation digest.
    struct Pending {
        struct Row { ChildKey key; PendingChild child; };
        order_machine::storage::Rows<Row> items;
        explicit Pending(const order_machine::storage::Shared& pool) : items(pool) {}
        Pending(const Pending& other, const order_machine::storage::Shared& pool) : items(other.items, pool) {}
        std::size_t size() const { return items.size(); }
        bool empty() const { return items.empty(); }
        std::size_t lower(ChildKey key) const {
            std::size_t first = 0, last = items.size();
            while (first < last) {
                const auto mid = first + (last - first) / 2;
                if (items[mid].key < key) first = mid + 1;
                else last = mid;
            }
            return first;
        }
        std::optional<PendingChild> find(ChildKey key) const {
            const auto i = lower(key);
            if (i == items.size() || key < items[i].key) return {};
            return items[i].child;
        }
        void erase_parent(order_machine::Ticket parent) {
            auto out = lower({parent, 0, 0});
            auto in = out;
            while (in < items.size() && items[in].key.parent == parent) ++in;
            if (in == out) return;
            while (in < items.size()) items.set(out++, items[in++]);
            items.resize(out);
        }
    } pending_children{order_pool};
    // The leg of an exit on a new lot, as it stands under this ticket.
    std::shared_ptr<native_order::RequestDefinition> opening_leg(const order_machine::Fill::Arm& arm,
                                                                 order_machine::Ticket ticket) const;
    memlink_a::Accepted::Record child_order(
        native_order::RequestHandle parent, bool parent_buy, order_machine::Ticket cover,
        std::size_t index, const order_machine::Leg& leg,
        std::optional<double> level, order_machine::Ticket place) const;

    // The trade list in opening order, a row beside each of the host's
    // entries. It follows the cuts of the account. A close by id cuts the
    // machine's lots, FIFO the account's own oldest ones: beside a lot below
    // zero these can be others than the machine's.
    struct ListedLot {
        order_machine::Ticket ticket = 0;
        std::uint64_t opening = 0; // the host lot's entry_incarnation
        order_machine::Steps steps = 0;
        std::uint64_t place = 0; // rises along the list, from one
    };
    ::pineforge::detail::RowList<ListedLot, ::pineforge::detail::Live<ListedLot>> entry_lots;
    void label_opening(std::size_t index, std::string& entry_id) const;
    // The action of the lot that stands last, which this fill has just opened.
    void name_action();
    std::uint64_t last_opening = 0;
    std::size_t closed = 0; // rows written to the trade list so far
    // TradingView's report shows no profit for a trade that closed at a price of exactly 0. Whoever reads
    // the file of a replay adds the rows up to the money of the account, so beside it they show it.
    bool even_at_zero() const { return !host.report_replay_state(); }
    native_order::ExecutionAppliedEvent settle(const order_machine::Fill& fill,
                                               pine::orders::Sender sender);
    // What the rows of a fill say beside its prices and units.
    struct Words {
        const execution::Fill& part; // of the new lot
        std::string_view exit_id;
        Trade::ExitIntent intent;
        bool from_exit;
        std::int64_t time;
        // The number of its bar. The host can hear of a fill behind the last calculation of a bar and
        // trade there at once, when the walk has left that bar.
        int bar;
    };
    // Writes one fill: first a row for each trade it closes, then the new lot.
    execution::Result write_rows(const order_machine::Fill& fill, const Words& words);
    native_order::ExecutionAppliedEvent execution_event(
        const order_machine::Fill& fill, const execution::Fill& part, Note::Kind kind) const;
    // Where the walk stands for an order of these terms, and the time of a trade there.
    NativeCoordinate point_of(const order_machine::Instruction& terms) const;
    std::int64_t written_at(const NativeCoordinate& point) const;
    // Is it on its way from the last point to the next one?
    bool on_the_way() const {
        return !closing && !at_point && phase != NativePathPhase::Open
            && !host.scheduler_.input_is_observed_ticks();
    }
    void update_open_excursions();
    double read_rate = 0; // of its last reading
    // For a call that brings these texts. From the first one on that lies outside its
    // string, a run with a limit counts the names in its book.
    template<class... Text>
    Run& taking(const Text&... texts) noexcept {
        long_names = long_names || (... || (texts.size() > std::string().capacity()));
        return *this;
    }

    // Either book can hold a lot the other has already spent. The lot
    // leaves this table with the last of the two.
    struct Opening {
        std::uint64_t number = 0; // the host lot's entry_incarnation
        std::uint64_t place = 0;  // of its row in the trade list, zero without one
        bool standing = false;    // in the machine
    };
    order_machine::storage::Index<Opening> openings;
    enum class Book { Machine, List };
    void spent(order_machine::Ticket ticket, Book by);
    // Where a lot stands in the trade list, and the account's lot of a row.
    std::optional<std::size_t> list_index(order_machine::Ticket ticket) const;
    const order_machine::Account::Lot* account_lot(std::size_t index) const;
    std::size_t next_excursion = 0; // where excursion() looks first

    // What the account has booked of a round, until the host takes it fill by fill.
    template<class Row>
    struct Waiting {
        order_machine::storage::Rows<Row> booked;
        std::size_t base = 0;
        explicit Waiting(const order_machine::storage::Shared& pool) : booked(pool) {}
        void push_back(const Row& row) { booked.push_back(row); }
        bool empty() const { return base == booked.size(); }
        std::size_t size() const { return booked.size() - base; }
        Row operator[](std::size_t i) const { return booked[base + i]; }
        Row front() const { return (*this)[0]; }
        void pop_front() {
            if (++base == booked.size()) {
                booked.clear();
                base = 0;
            }
        }
    };
    // Its closed trades: a row of the trade list for each.
    Waiting<order_machine::Account::Closed> rows{settlement_pool};
    // Behind each fill the position as the account has it, signed, and what its lots have paid
    // at their entries. Behind a margin call also the price at which its money ends, or 0.
    struct Position {
        order_machine::Steps steps;
        double units, average, fees, level;
    };
    Waiting<Position> positions{settlement_pool};
    // A fill that has closed so many trades is written. The position is the one behind it.
    Position leave_booked(std::size_t trades);

    // `left`: the position behind this fill.
    void publish(native_order::ExecutionAppliedEvent event, const order_machine::Fill& fill,
                 const Position& left);

    // The number of a close to which the C++ program gives none. By default the close of an entry keeps its number as
    // long as it waits, so the same entry again is the same order. Another entry gets a number that is free, the first
    // one 0. A number that the program gives stands for one written strategy.close, whatever entries it names.
    std::size_t own_number(const std::string& entry) const;
    // Where a second close without a number is the same order, less can be closed than the program asks for. The run
    // says so and changes no trade.
    void send_close(const pine::orders::CloseCall& call, const pine::orders::Call& event, bool numbered);
    // The units of the close that waits under this key. With "ANY" those that this calculation closes so far of this
    // entry, in the middle of a round what is called there.
    order_machine::Steps closing_now(const std::string& key, const std::string& entry);
    // Has each lot of this entry given units to a close of this key? It gives it no more.
    bool all_served(const std::string& key, const std::string& entry) const;
    void warn_closes(const char* code, const char* hint, const std::string& entry) const noexcept;
};

// When the bar of a fill opened. Until an observed print comes, that is the fill's own time.
// Such a print can be later than the open even for the first fill of a bar, and a trade that
// the host has booked itself can have any time. A script may ask for every trade on every bar,
// so the bar's number isn't fetched from the row before it is needed.
inline std::int64_t OrderLink::fill_bar_open(const int& index, std::int64_t filled) const {
    const auto open = [&] { return run_->fill_bar_opens.find(index).value_or(0); };
    if (host_.scheduler_.input_is_observed_ticks() || host_.direct_trade_count() != 0) return open();
    assert(filled == open());
    return filled;
}

// From the lot's own count, as the units of the position are (recorded, up to 10^18 steps).
inline std::optional<double> OrderLink::size_at(std::size_t index) const {
    const auto& run = *run_;
    if (index >= run.entry_lots.size()) return std::nullopt;
    return run.terms.units(run.entry_lots[index].steps, run.market.step);
}

} // namespace pineforge::source
