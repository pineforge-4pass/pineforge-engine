#pragma once

#include "order_link_hash_prefix.hpp"
#include "memlink_a.hpp"

#include <pineforge/detail/live_memory.hpp>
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
#include <cstddef>
#include <cstdint>
#include <functional>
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

// What the three files of the link share:
//   order_link.cpp        starts a run and plays the bar through the machine;
//   order_link_calls.cpp  turns the script's calls into calls of the library;
//   order_link_book.cpp   writes each fill into the host's position and trades.
struct OrderLink::Run final : order_machine::Host, order_machine::Money {
    struct Pricing {
        order_machine::Market market;
        std::optional<order_machine::PriceSteps> declared;
    };
    Run(PineStrategyHost& host, const PineStrategyConfig& config);
    Run(PineStrategyHost& host, const PineStrategyConfig& config, Pricing pricing);
    Run(const Run&) = delete; // machine, account and walk point at each other
    Run& operator=(const Run&) = delete;
    // Take the run's part of the snapshot; OrderLink restores the host ledger.
    void restore(Snapshot& saved);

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
    const order_machine::storage::Shared settlement_pool = window(windows.settlement_window_bytes);
    memlink_a::BorrowedBytes borrowed{windows.note_window_bytes - windows.note_window_bytes / 2,
                                     host.report_scratch_directory(), host.scratch_io_policy_for_run()};

    pine::orders::Settings call_settings(const PineStrategyConfig& config) const noexcept;
    // Refresh call settings, margins, fill slippage and the closing round.
    void configure_calls(const PineStrategyConfig& config) noexcept;
    bool configured = false; // a new or restored run takes its declaration once
    order_machine::Market market;
    pine::orders::Settings settings;
    order_machine::Terms terms;
    order_machine::Account account;
    struct JournalDesk final : pine::orders::Desk {
        template<class... Args>
        JournalDesk(const order_machine::storage::Shared& pool, Args&&... args)
            : Desk(std::forward<Args>(args)...), accepted_orders(pool) {}
        using Place = order_machine::Ticket;
        // The current turn locates the definition. Its handle belongs to the order.
        memlink_a::Accepted accepted_orders;

        Place incarnation(Place place) const {
            return accepted_orders.incarnation(place);
        }

        // The host supplies the trade-list owners at the start of calculate().
        void start() override { start_book(); }
        using Desk::book_revision;
        using Desk::match_pool;
        using Desk::release_lot;
        using Desk::retire;

        void requeued(Place old, Place place) override {
            Desk::requeued(old, place);
            accepted_orders.requeue(old, place);
        }
    } machine;
    // Disposable positions, never addresses into a movable book or a
    // borrowed note. Rebuilt on demand, outside State and Snapshot.
    struct BookIndex {
        struct Queue {
            order_machine::Steps projected;
            std::vector<std::size_t> turns; // empty for an already ordered queue
        };
        struct Claim {
            std::size_t lot, item; // lots.size() denotes a waiting cover
            order_machine::Steps units; // zero visits the whole grant
        };
        std::uint64_t revision = 0;
        std::optional<Queue> queue;
        std::optional<std::vector<Claim>> claims;
    };
    mutable BookIndex book_index;
    // The book's revision when the accepted legs were last looked up in it.
    // Outside the Snapshot too: a restored run counts its revisions anew.
    std::optional<std::uint64_t> legs_looked_up;
    BookIndex& current_index() const;
    const std::vector<BookIndex::Claim>* index_claims() const;
    using Visitor = std::function<bool(const StandingOrder&)>;
    int standing_orders(const Visitor& visit, int index) const;
    int pending_orders(const Visitor& visit, int index) const;

    order_machine::Run walk;
    pine::orders::Risk risk;

    // The account checks every fill and mark. Its rates determine the
    // requirement; both daily limits use the same account turn.
    order_machine::Allowed asked(const order_machine::Asked& call) override {
        return account.asked(call, machine.call_steps());
    }
    order_machine::ExitLevel exit_level() const override;
    order_machine::Due booked(const order_machine::Booked& lot, order_machine::Steps waiting) override;
    order_machine::Due look(double price, order_machine::Steps waiting) override;
    void observe_lot(order_machine::Ticket owner, double price) override {
        account.observe_lot(owner, price);
    }
    // The issuing look owns the figures, even if settling the fill
    // discovers a new shortfall before the first receipt is delivered.
    struct MarginFigures {
        double equity = 0, required = 0;
    };
    MarginFigures margin_decision;
    mutable MarginFigures issued_margin;
    std::string margin_call_id(order_machine::Ticket number) const override {
        issued_margin = margin_decision;
        return host.margin_call_id(number);
    }
    void traded(const order_machine::Fill& fill) override;
    void activated(const order_machine::Instruction&, order_machine::Ticket, order_machine::Trigger,
                   double, order_machine::Side, order_machine::Steps, order_machine::Ticket) override;
    memlink_a::Activations opening_starts{order_pool};
    std::optional<pine::orders::Call> close_for(pine::orders::Risk::Reason reason);
    std::optional<double> quiet_piece(const Bar& piece, bool high_first); // the mark of its close

    // Check the proposed working key before keeping any part of its call.
    void require_live_id(const std::string& id) const;
    std::size_t check_live_id(const std::string& id, std::uint64_t limit) const;
    pine::orders::Call admit_close(const pine::orders::CloseCall& call) const;

    // Ticket records index the notes. Equal notes share one number,
    // so a call in every bar adds nothing.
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
            std::size_t previous; // one-based collision chain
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
    // The comments themselves. Number 0 is the empty text. The upper half of
    // a leg's number is a check number of its alert text, 0 without one. A
    // collected leg retains its winning text through settlement.
    memlink_a::TextNumbers text_numbers{note_pool};
    memlink_a::Texts texts{borrowed, text_numbers};
    std::size_t text(const std::string& comment, const std::string& alert = {});

    mutable ::pineforge::detail::HashPrefix note_hash, text_hash, name_hash;

    // Pine reads the chart open by the ledger's bar index. Remember each
    // bar with a fill once, even when several lots change on that bar.
    detail::FillIndex<std::int64_t> fill_bar_opens;
    BrokerStateHashSink fill_bar_digest, exit_intent_digest;

    // A modeled quote belongs to the smaller bar being walked.
    Stamp bar{};
    std::int64_t source_time_ms = 0;
    int source_index = 0;
    // The point where the script stands: the prices reached so far.
    Piece so_far{};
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
    bool closing = false; // the closing calculation and its fills
    double rate = 1;      // account currency for one unit of the symbol's
    double checked_position = pine::orders::none;
    bool at_point = false; // a jump or closing calculation has no stretch to locate

    // What the library wants to know about the point of a call.
    pine::orders::Moment moment() const;

    // order_machine::Host
    void leaving(NativePathPhase next) override {
        finish_children();
        phase = next;
    }
    bool passed(double price) override;
    void calculate(double price, bool closing) override;
    void filled(const order_machine::Fill& fill) override;
    void deliver(const order_machine::Fill& fill, pine::orders::Sender sender);
    native_order::RequestDefinition placement(const order_machine::Order& order, std::size_t ref) const;
    void publish_orders(order_machine::Ticket previous);
    template<class Command>
    void call_order(const std::string& id, Command send);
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
        order_machine::Ticket place; // always zero: the opening assigns it; the digest keeps the field
    };
    // Publication appends in queue order. Sort the completed replacement
    // once, in the exact key order used by the continuation digest.
    struct Pending {
        struct Row { ChildKey key; PendingChild child; };
        order_machine::storage::Rows<Row> items;
        explicit Pending(const order_machine::storage::Shared& pool) : items(pool) {}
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
    order_machine::Ticket pending_ticket(order_machine::Ticket opening, order_machine::Ticket cover,
                                         std::size_t index) const override {
        const auto it = pending_children.find({machine.incarnation(opening), cover, index});
        return it ? it->place : 0;
    }
    memlink_a::Accepted::Record child_order(
        native_order::RequestHandle parent, bool parent_buy, order_machine::Ticket cover,
        std::size_t index, const order_machine::Leg& leg,
        std::optional<double> level, order_machine::Ticket place) const;

    // The trade list in opening order, a row beside each of the host's
    // entries. Only a close by id spends the same lots as the machine;
    // FIFO spends these oldest first.
    struct ListedLot {
        order_machine::Ticket ticket = 0;
        std::uint64_t opening = 0; // the host lot's entry_incarnation
        order_machine::Steps steps = 0;
        std::uint64_t place = 0; // rises along the list, from one
    };
    std::vector<ListedLot, ::pineforge::detail::Live<ListedLot>> entry_lots;
    // What the list adds up to, each term in the order of the list. A new
    // lot goes on from there. Unknown until the first fill after a restore.
    struct ListSum {
        order_machine::Steps steps = 0;
        order_machine::EntryValue value;
        void add(order_machine::Steps count, double price, double units) {
            steps += count;
            if (units) value.add(price, units);
        }
    };
    std::optional<ListSum> list_sum;
    void label_opening(std::size_t index, std::string& entry_id) const;
    std::uint64_t last_opening = 0;
    std::size_t closed = 0; // rows written to the trade list so far
    // Writes one fill: first a row for each trade it closes, then the new lot.
    native_order::ExecutionAppliedEvent settle(const order_machine::Fill& fill,
                                               pine::orders::Sender sender,
                                               bool whole_child = false);
    native_order::ExecutionAppliedEvent execution_event(
        const order_machine::Fill& fill, const execution::Fill& part, Note::Kind kind) const;
    void update_open_excursions();
    double read_rate = 0; // of its last reading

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

    // The account's closed trades still to be matched with the host's rows.
    struct Cuts {
        using Row = order_machine::Account::Closed;
        order_machine::storage::Rows<Row> cuts;
        std::size_t base = 0;
        explicit Cuts(const order_machine::storage::Shared& pool) : cuts(pool) {}
        void push_back(const Row& row) { cuts.push_back(row); }
        bool empty() const { return base == cuts.size(); }
        std::size_t size() const { return cuts.size() - base; }
        Row operator[](std::size_t i) const { return cuts[base + i]; }
        Row front() const { return (*this)[0]; }
        void pop_front() {
            if (++base == cuts.size()) {
                cuts.clear();
                base = 0;
            }
        }
    } rows{settlement_pool};

    // Consecutive children of one leg at one point, in execution order.
    struct Child : order_machine::Fill {
        pine::orders::Sender label;
    };
    struct Children {
        using Fill = order_machine::Fill;
        struct Record {
            order_machine::storage::SavedTerms terms;
            order_machine::Side side;
            order_machine::Steps steps;
            double price;
            order_machine::storage::Range<order_machine::Taken> taken;
            order_machine::Ticket lot, owner;
            std::size_t leg;
            bool margin;
            order_machine::Ticket place;
            order_machine::Steps left;
            order_machine::Price order;
            order_machine::Ticket cover, team;
            order_machine::storage::Range<Fill::ArmCodec::Record> arms;
            order_machine::Trigger trigger;
            double raw_price;
            pine::orders::Sender label;
        };
        order_machine::storage::Rows<Record> records;
        explicit Children(const order_machine::storage::Shared& pool) : records(pool) {}
        bool empty() const { return records.empty(); }
        std::size_t size() const { return records.size(); }
        void clear() { records.clear(); }
        // deliver() admits only a non-opening, non-refused, single-cut
        // child. Preserve its cut even after the match pool expires.
        void push_back(const Child& c) {
            auto& pool = *records.pool();
            order_machine::storage::Range<order_machine::Taken> cut;
            cut.append(pool, c.taken.front());
            order_machine::storage::Range<Fill::ArmCodec::Record> arms;
            for (const auto& arm : c.arms) arms.append(pool, Fill::ArmCodec::save(pool, arm));
            records.push_back({order_machine::storage::SavedTerms::save(pool, c.terms),
                c.side, c.steps, c.price, cut, c.lot, c.owner, c.leg, c.margin,
                c.place, c.left, c.price_order, c.general_cover, c.team, arms, c.trigger, c.raw_price, c.label});
        }
        Child operator[](std::size_t i) const {
            const auto r = records[i];
            const auto& pool = records.pool();
            return {{r.terms.read(*pool), r.side, r.steps, r.price, {pool, r.taken}, 0,
                     r.lot, r.owner, r.leg, r.margin, false, r.place, r.left, r.order,
                     r.cover, r.team, {pool, r.arms}, r.trigger, r.raw_price}, r.label};
        }
        Child front() const { return (*this)[0]; }
        using Iterator = order_machine::storage::Reader<Children, Child>;
        Iterator begin() const { return {this, 0}; }
        Iterator end() const { return {this, size()}; }
    } children{settlement_pool};
    std::size_t child_rows = 0;
    void finish_children();
    bool book_children();
    void book_fill(const order_machine::Fill& fill, pine::orders::Sender sender);
    void publish(native_order::ExecutionAppliedEvent event, const order_machine::Fill& fill);
    bool stops_margin_call() const override { return risk.stops_margin_call(); }

    // Recorded on TradingView: with a margin on one side only, the other side stays shut where
    // the minimum move is an even number. A symbol that gives only its tick has a move of one.
    // One whose step grows with its price goes by the lowest step of its table, counted in that
    // step's own last decimal place: 0.0001 is 1, 0.25 is 25 and 10 is 10.
    static bool free_side_opens(const SymInfo& info, const order_machine::Market& symbol) {
        const double move = !info.tick_table.empty() ? internal::PriceGrid{info.finest_tick()}.minmove()
                          : symbol.unit == 0 ? 1 : std::round(symbol.tick / symbol.unit);
        return std::fmod(move, 2) != 0;
    }

    // Ends the run: the machine can't decide this yet.
    [[noreturn]] static void missing(const std::string& name);
};

// A completed bar has no borrowed calculation, undelivered fills or
// unbooked rows. Keep the values, never the Run's cross-references.
struct OrderLink::Snapshot {
    pine::orders::Desk::Snapshot desk;
    order_machine::Account::State account;
    order_machine::Run::Kept walk;
    pine::orders::Settings settings;
    pine::orders::Risk risk;
    Run::MarginFigures margin_decision, issued_margin;
    decltype(Run::JournalDesk::accepted_orders) accepted_orders;
    decltype(Run::pending_children) pending_children;

    // The desk stores indices into these tables, including on resting orders.
    order_machine::storage::Text borrowed;
    decltype(Run::Notes::records) notes;
    decltype(Run::note_numbers) note_numbers;
    decltype(Run::text_numbers) text_numbers;
    decltype(Run::fill_bar_opens) fill_bar_opens;
    BrokerStateHashSink fill_bar_digest, exit_intent_digest;
    Stamp bar;
    Piece so_far;
    double rate;

    // Tickets resolve physical openings; entries below own both id and comment.
    decltype(Run::entry_lots) entry_lots;
    decltype(Run::openings) openings;
    std::uint64_t last_opening;
    std::size_t closed;

    ::pineforge::detail::LotBook entries;
    PositionSide side;
    double entry_price, qty;
    std::int64_t entry_time, cycle, next_cycle;
    int entry_count, open_bar;
    TradeLedger trades;
    internal::ProfitSums profit;
    int wins, losses, even;
    metrics::EquityExtremes extremes;
    PineStrategyHost::CurveMarks curve_marks;
    double min_equity, max_equity;
    double max_contracts, max_long, max_short;
    std::uint64_t fills, callbacks;
    Bar current_bar;
    int bar_index, source_bar_index;
};

} // namespace pineforge::source
