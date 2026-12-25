#pragma once
// The trade list of a run, row by row. Included at the end of engine_orders.cpp,
// where the inside of the list is known. Where a row lies, in memory or in a work
// file, is not saved: a list that is loaded puts its rows where it wants them.
#include "save_engine.hpp"

#include <type_traits>

namespace pineforge::save {

PF_SAVED_BY_HAND(TradeLedger, state_);
PF_NEVER_SAVED(TradeLedger::Hidden, "it only holds the state, whose lines stand here");
PF_SAVED_BY_HAND(TradeLedger::State, first_fill, direct_trades, profit_rewritten);
PF_SAVED_NONE(TradeLedger::State, "where the rows lie; each comes back by push_back()", history, window, first, end,
              resident_first, count, head, index, payload, payload_end, stored, text_stored, index_origin,
              payload_origin, index_zeroed_end, payload_zeroed_end, directory);
PF_SAVED_NONE(TradeLedger::State, "a run that has given a part of its trade list away is refused", retiring, released,
              payload_retired);
PF_SAVED_NONE(TradeLedger::State, "rows that somebody has read, kept to spare a look", cache_auto,
              cache_allocation_failed, cache_direct, materialized, project_text, published, cache_max_bytes,
              cache_rows, cache, cache_count, cache_allocated_slots, cache_generation, cache_failed_population,
              cache_stats, uncached, cache_diagnostics, at_hand, at_hand_reads);
PF_SAVED_NONE(TradeLedger::State, "how many of these rows stay; its readers show that once more", cache_grows,
              kept_pages, old_pages, visited, crossings, crossed_at, lost, gone_first, gone_last);
PF_SAVED_NONE(TradeLedger::State, "added up as the rows come back", sealed_percent, before_resident_percent,
              total_percent, first_percent_replacement);
PF_SAVED_NONE(TradeLedger::State, "from the start: the account, the book, and how the report shows a trade", account,
              book, leads, even_at_zero);
PF_SAVED_NOT(TradeLedger::State, rollback_failure, "a run that has failed is not saved");

void Kind<TradeLedger>::write(Writer& out, const TradeLedger& trades) {
    using State = std::remove_reference_t<decltype(*std::get<0>(tie_by_hand(trades)))>;
    const State& state = *std::get<0>(tie_by_hand(trades));
    if (trades.base() != 0) throw Refused("the run has given a part of its trade list away");
    save::write(out, state.first_fill);
    out.count(trades.size());
    for (std::size_t i = 0; i < trades.size(); ++i) {
        const Trade row = trades.at(i);
        save::write(out, row);
        // The entry fees that the lots still held behind this close.
        out.number(state.numeric_field<&State::Record::outstanding>(i));
    }
    out.number(static_cast<std::uint64_t>(state.direct_trades));
    save::write(out, state.profit_rewritten);
}

void Kind<TradeLedger>::read(Reader& in, TradeLedger& trades) {
    // An empty list has forgotten what the start gave it.
    const auto& begun = *std::get<0>(tie_by_hand(trades));
    const auto start = std::make_tuple(begun.account, begun.book, begun.leads, begun.even_at_zero);
    trades.clear();
    auto& state = *std::get<0>(tie_by_hand(trades));
    std::tie(state.account, state.book, state.leads, state.even_at_zero) = start;
    save::read(in, state.first_fill);
    for (std::size_t left = in.count(); left; --left) {
        Trade row{};
        save::read(in, row);
        trades.push_back(row, in.number<double>());
    }
    state.direct_trades = static_cast<std::size_t>(in.number<std::uint64_t>());
    save::read(in, state.profit_rewritten);
}

} // namespace pineforge::save
