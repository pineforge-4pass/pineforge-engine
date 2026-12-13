#pragma once

#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <orders/call.hpp>
#include <orders/risk.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pineforge::source {

// What the three files of the link share:
//   order_link.cpp        starts a run and plays the bar through the machine;
//   order_link_calls.cpp  turns the script's calls into calls of the library;
//   order_link_book.cpp   writes each fill into the host's position and trades.
struct OrderLink::Run final : order_machine::Host {
    explicit Run(PineStrategyHost& host);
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
    // strategy.close calls by their place in the script, counted from 1 as
    // they first come up. Without a place every entry id is one of its own.
    std::map<std::pair<std::uint64_t, std::string>, std::size_t> close_numbers;

    // The bar being played and the point where the script stands.
    ChartBar bar{};
    const std::function<void(bool closing)>* script = nullptr;
    double here = 0;      // the point's price as the chart gives it
    bool closing = false; // the calculation at the bar's close
    double rate = 1;      // account currency for one unit of the symbol's

    // What the library wants to know about the point of a call.
    pine::orders::Moment moment() const;

    // order_machine::Host
    bool passed(double price) override;
    void calculate(double price, bool closing) override;
    void filled(const order_machine::Fill& fill) override;

    // The host's lot for each open lot of the machine, with the steps it
    // still has. Both books lose the same units in the same order.
    struct Held {
        std::uint64_t opening = 0; // the host lot's entry_incarnation
        order_machine::Steps steps = 0;
    };
    std::unordered_map<order_machine::Ticket, Held> held;
    std::uint64_t last_opening = 0;
    std::size_t closed = 0; // trades closed so far: one for each lot a fill took
    // Writes one fill: first a row for each lot it took, then the new lot.
    void settle(const order_machine::Fill& fill);

    // Ends the run: the machine can't decide this yet.
    [[noreturn]] static void missing(const std::string& name);
};

} // namespace pineforge::source
