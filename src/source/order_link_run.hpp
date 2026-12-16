#pragma once

#include "order_link_hash_prefix.hpp"

#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <orders/call.hpp>
#include <orders/risk.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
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

    PineStrategyHost& host;

    // Refresh call settings without changing the market or the account.
    pine::orders::Settings call_settings(const PineStrategyConfig& config) const noexcept;
    void configure_calls(const PineStrategyConfig& config) noexcept;
    order_machine::Market market;
    pine::orders::Settings settings;
    order_machine::Terms terms;
    order_machine::Account account;
    pine::orders::Desk machine;
    order_machine::Run walk;
    pine::orders::Risk risk;

    // The account checks every fill and mark. Its rates determine the
    // requirement; both daily limits use the same account turn.
    order_machine::Allowed asked(const order_machine::Asked& call) override {
        return account.asked(call, machine.call_steps());
    }
    order_machine::ExitLevel exit_level() const override;
    bool watching_position_loss() const;
    void arrive(double price) override;
    order_machine::Due booked(const order_machine::Booked& lot, order_machine::Steps waiting) override;
    order_machine::Due look(double price, order_machine::Steps waiting) override;
    std::string margin_call_id(order_machine::Ticket number) const override {
        return host.margin_call_id(number);
    }
    void traded(const order_machine::Fill& fill) override;
    void activated(const order_machine::Instruction&, order_machine::Ticket, order_machine::Trigger,
                   double, order_machine::Side, order_machine::Steps, order_machine::Ticket) override;
    std::unordered_map<order_machine::Ticket, std::vector<native_order::ActivatedEvent>> opening_starts;
    std::optional<pine::orders::Call> close_for(pine::orders::Risk::Reason reason);
    void send_account_close(pine::orders::Risk::Reason reason);

    // Check the proposed working key before keeping any part of its call.
    void require_live_id(const std::string& id) const;
    pine::orders::Call admit_close(const pine::orders::CloseCall& call) const;

    // Ticket records index the notes. Equal notes share one number,
    // so a call in every bar adds nothing.
    using RiskReason = pine::orders::Risk::Reason;
    struct Note {
        enum Kind { Entry, Order, Close, CloseAll, Exit, MarginCall, Limit } kind = Entry;
        std::string id;      // its own; for Close the entry id it closes
        std::string comment; // for Limit the text of the limit
        pf_fill_qty_partition_t partition = PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT;
        RiskReason reason = RiskReason::None;
        QuantityIntent request = QuantityIntent::all();
    };
    std::vector<Note> notes;
    using NoteKey = std::tuple<Note::Kind, std::string, std::string, pf_fill_qty_partition_t,
                               RiskReason, double>;
    std::map<NoteKey, std::size_t> note_numbers;
    std::size_t note(Note::Kind kind, const std::string& id, const std::string& comment,
                     pf_fill_qty_partition_t partition = PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT,
                     RiskReason reason = RiskReason::None, double requested = 0);
    // The comments themselves. Two calls differ in their text exactly when
    // these numbers differ. A collected leg retains its winning text
    // through settlement. Number 0 is the empty text.
    std::vector<std::string> texts{std::string{}};
    std::unordered_map<std::string, std::size_t> text_numbers;
    std::size_t text(const std::string& value);

    mutable ::pineforge::detail::HashPrefix note_hash, text_hash;

    // Pine reads the chart open by the ledger's bar index. Remember each
    // bar with a fill once, even when several lots change on that bar.
    std::unordered_map<int, std::int64_t> fill_bar_opens;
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
    void publish_orders(order_machine::Ticket previous);
    // The opening and the cover together identify one set of waiting legs.
    using ChildKey = std::tuple<order_machine::Ticket, order_machine::Ticket, std::size_t>;
    struct PendingChild {
        order_machine::Ticket ticket;
        native_order::Birth birth;
    };
    std::map<ChildKey, PendingChild> pending_children;
    order_machine::Ticket pending_ticket(order_machine::Ticket opening, order_machine::Ticket cover,
                                         std::size_t index) const override {
        const auto it = pending_children.find({opening, cover, index});
        return it == pending_children.end() ? 0 : it->second.ticket;
    }
    native_order::RequestDefinition child_order(
        native_order::RequestHandle parent, bool parent_buy, order_machine::Ticket cover,
        const std::string& id, std::size_t index, const order_machine::Leg& leg,
        std::optional<double> level, order_machine::Ticket place) const;

    // The trade list in opening order. Only a close by id spends the
    // same lots as the machine; FIFO spends these oldest first.
    struct Held {
        std::uint64_t opening = 0; // the host lot's entry_incarnation
        order_machine::Steps steps = 0;
        std::size_t index = 0; // in the trade list and the host's entries
    };
    std::unordered_map<order_machine::Ticket, Held> held;
    std::vector<order_machine::Ticket> entry_lots;
    std::uint64_t last_opening = 0;
    std::size_t closed = 0; // rows written to the trade list so far
    // Writes one fill: first a row for each trade it closes, then the new lot.
    native_order::ExecutionAppliedEvent settle(const order_machine::Fill& fill,
                                               pine::orders::Sender sender,
                                               bool whole_child = false,
                                               Trade* close_slices = nullptr,
                                               std::size_t close_slice_count = 0);
    native_order::ExecutionAppliedEvent execution_event(
        const order_machine::Fill& fill, const execution::Fill& part, Note::Kind kind) const;
    void update_open_excursions();

    // The same number for every lot ever opened, also behind the machine's.
    std::unordered_map<order_machine::Ticket, std::uint64_t> openings;
    // The account's closed trades still to be matched with the host's rows.
    std::deque<order_machine::Account::Closed> rows;

    // Consecutive children of one leg at one point, in execution order.
    struct Child : order_machine::Fill {
        pine::orders::Sender label;
    };
    std::vector<Child> children;
    std::size_t child_rows = 0;
    void finish_children();
    bool book_children();
    void book_fill(const order_machine::Fill& fill, pine::orders::Sender sender);
    void publish(native_order::ExecutionAppliedEvent event, const order_machine::Fill& fill);

    // Ends the run: the machine can't decide this yet.
    [[noreturn]] static void missing(const std::string& name);
};

} // namespace pineforge::source
