#pragma once

#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <orders/call.hpp>
#include <orders/risk.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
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
    Run(PineStrategyHost& host, const PineStrategyConfig& config);
    Run(const Run&) = delete; // machine, account and walk point at each other
    Run& operator=(const Run&) = delete;

    PineStrategyHost& host;

    // The run's fixed terms, read once from the strategy's declaration
    // and the symbol.
    order_machine::Market market;
    pine::orders::Settings settings;
    order_machine::Terms terms;
    order_machine::Account account;
    order_machine::Machine machine;
    order_machine::Run walk;
    pine::orders::Risk risk;

    // The account checks every fill and mark. Its rates determine the
    // requirement; both daily limits use the same account turn.
    order_machine::Allowed asked(const order_machine::Asked& call) override {
        return account.asked(call);
    }
    order_machine::Due booked(const order_machine::Booked& lot, order_machine::Steps waiting) override;
    order_machine::Due look(double price, order_machine::Steps waiting) override;
    void traded(const order_machine::Fill& fill) override;
    std::optional<order_machine::Call> close_for(pine::orders::Risk::Reason reason);
    void send_account_close(pine::orders::Risk::Reason reason);

    // Check the proposed working key before keeping any part of its call.
    void require_live_id(const std::string& id) const;

    // Who sent an order and how its fill is named. A call carries the
    // note's number as `ref`, from the call to the fill. Equal notes share
    // one number, so a call in every bar adds nothing.
    struct Note {
        enum Kind { Entry, Order, Close, CloseAll, Exit, MarginCall, Limit } kind = Entry;
        std::string id;      // its own; for Close the entry id it closes
        std::string comment; // for Limit the text of the limit
    };
    std::vector<Note> notes;
    std::map<std::tuple<int, std::string, std::string>, std::size_t> note_numbers;
    std::size_t note(Note::Kind kind, const std::string& id, const std::string& comment);
    // The comments themselves. Two calls differ in their text exactly when
    // these numbers differ. An exit's fill brings the number of the price
    // that filled in Fill::call.text. Number 0 is the empty text.
    std::vector<std::string> texts{std::string{}};
    std::unordered_map<std::string, std::size_t> text_numbers;
    std::size_t text(const std::string& value);

    // Notes and texts only grow by appending. Cache the effect of each
    // prefix on the broker hash, since its incoming seed changes every bar.
    struct HashPrefix {
        std::size_t folded = 0;
        std::array<BrokerStateHashSink, 257> basis;

        HashPrefix() {
            for (std::size_t i = 0; i < basis.size(); ++i) basis[i].h = i;
        }

        template<class Row, class Write>
        void apply(BrokerStateHashSink& sink, const std::vector<Row>& rows, Write write) {
            sink.u(rows.size());
            for (; folded < rows.size(); ++folded)
                for (auto& seed : basis) write(seed, rows[folded]);

            // FNV-1a XORs only the low byte. Seeds differing by 256*q
            // keep the same low byte; each multiply scales their difference
            // by the same factor. F(256)-F(0) gives the final stride.
            const auto h = sink.h;
            sink.h = basis[h % 256].h + (h / 256) * (basis[256].h - basis[0].h);
        }
    };
    mutable HashPrefix note_hash, text_hash;

    // strategy.close calls by their place in the script, counted from 0 as
    // they first come up. Without a place every entry id is one of its own.
    std::map<std::pair<std::uint64_t, std::string>, std::size_t> close_numbers;

    // Trades keep the chart's stamp. A modeled quote belongs to the
    // smaller bar being walked, including its opening jump.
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
            run.remember_global_exits();
            run.script = &calculate;
        }
        ~ScriptScope() { run.script = nullptr; }
    };
    double here = pine::orders::none; // chart price of the previous halt, until the next look
    NativePathPhase phase = NativePathPhase::None; // current point through its reply, then the stretch
    double destination = 0;
    bool closing = false; // the closing calculation and its fills
    bool to_close = false; // the next look is the one at the bar's close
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
                                               bool whole_child = false);
    native_order::ExecutionAppliedEvent execution_event(
        const order_machine::Fill& fill, const execution::Fill& part, Note::Kind kind) const;
    void update_open_excursions();

    // The same number for every lot ever opened, also behind the machine's.
    std::unordered_map<order_machine::Ticket, std::uint64_t> openings;
    // The account's closed trades still to be matched with the host's rows.
    std::deque<order_machine::Account::Closed> rows;

    // The last close removes the cover before the walk delivers its fills.
    std::vector<std::size_t> global_exits;
    void remember_global_exits();
    // Consecutive children of one leg at one point, in execution order.
    std::vector<order_machine::Fill> children;
    std::size_t child_rows = 0;
    void finish_children();
    bool book_children();
    void book_fill(const order_machine::Fill& fill);
    void publish(native_order::ExecutionAppliedEvent event);

    // Ends the run: the machine can't decide this yet.
    [[noreturn]] static void missing(const std::string& name);
};

} // namespace pineforge::source
