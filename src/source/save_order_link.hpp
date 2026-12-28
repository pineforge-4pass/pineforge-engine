#pragma once
// The orders of a script: its waiting calls, the lots with their exits, the notes
// and the texts that they name, and the account.
//
// Calls, orders and exits name a note or a text by its number. Each keeps its
// number, and a number that is free stays free. The letters are written once.
#include "../order_account_turn.hpp"
#include "order_link_run.hpp"

#include <pineforge/save/orders.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace pineforge::save {

PF_SAVED(::pine::orders::Sender, function, ref, text);
PF_SAVED(::pine::orders::CallOrigin, bar, position_side, position_cycle_seq, equity, mark, requested_units,
         frozen_units, granted_units, carry, close_only, sizing_price, rate, requested_percent);
PF_SAVED(::pine::orders::Desk::PlacedCall, sender, origin);
PF_SAVED(::pine::orders::Desk::Bracket, sender, origin, work);
PF_SAVED(::pine::orders::Desk::Departure, number, owner);
PF_SAVED(::pine::orders::Desk::EndedCall, number, lots);
PF_SAVED(order_machine::storage::Index<::pine::orders::Desk::PlacedCall>, slots_);
PF_SAVED(order_machine::storage::Index<::pine::orders::Desk::Bracket>, slots_);
PF_SAVED(order_machine::storage::Index<::pine::orders::Sender>, slots_);
PF_SAVED(::pine::orders::Desk::Labels<::pine::orders::Desk::PlacedCall>, owners_, near_, table_);
PF_SAVED(::pine::orders::Desk::Labels<::pine::orders::Desk::Bracket>, owners_, near_, table_);
PF_SAVED(::pine::orders::Desk::Labels<::pine::orders::Sender>, owners_, near_, table_);
PF_SAVED(::pine::orders::Desk::Records, orders, covers, exits, lots);
PF_SAVED_BASE(::pine::orders::Desk, order_machine::Machine);
PF_SAVED(::pine::orders::Desk, records_, delivery_, withdrawals_, departed_, ended_calls_, departed_lots_, pending_,
         balance_, repeats_, batch);
PF_SAVED_NOT(::pine::orders::Desk, call_origin, "a function that the run gives its desk");
PF_SAVED_NOT(::pine::orders::Desk, funding, "a rule of the run");
PF_SAVED_NOT(::pine::orders::Desk, had_batch, "nothing between two inputs");
PF_SAVED_NOT(::pine::orders::Desk, first_ticket_, "worked out from the queue");
PF_SAVED_NOT(::pine::orders::Desk, indexed_, "worked out from the queue");
PF_SAVED_NOT(::pine::orders::Desk, indexed_revision_, "worked out from the queue");

PF_SAVED(::pine::orders::QuantityStep, declared);
PF_SAVED(::pine::orders::Settings, step, tick, point_value, entries, size_kind, size, factor, digits, fee_per_unit,
         fee_per_order, slippage, longs, shorts, most_units, close_by_id, unit, margin_long, margin_short, lowers);
PF_SAVED(::pine::orders::LossLimit, amounts);
PF_SAVED(::pine::orders::RiskLimits, loss_per_day, drawdown, fills_per_day, losing_days);
PF_SAVED_BASE(::pine::orders::Risk, order_machine::Limits);
PF_SAVED_BY_HAND(::pine::orders::Risk, declared_);
PF_SAVED_NOT(::pine::orders::Risk, rules_, "a rule of the run");

PF_SAVED(BrokerStateHashSink, h);

PF_SAVED(source::memlink_a::BorrowedBytes, end_, kept_);
PF_SAVED_NOT(source::memlink_a::BorrowedBytes, file_, "letters that the notes and the texts bring back");
PF_SAVED_NOT(source::memlink_a::BorrowedBytes, window_, "the memory rule of the run");
PF_SAVED_NOT(source::memlink_a::BorrowedBytes, lease_, "the memory rule of the run");
PF_SAVED_NOT(source::memlink_a::BorrowedBytes, prefix_, "letters that the notes and the texts bring back");
PF_SAVED_NOT(source::memlink_a::BorrowedBytes, view_, "a view of the file, made again for whoever reads");
PF_SAVED(source::memlink_a::TextNumbers, made_);
PF_SAVED_BY_HAND(source::memlink_a::TextNumbers, slots_);
PF_SAVED_BY_HAND(source::memlink_a::TextNumbers::Slot, key);
PF_SAVED_NONE(source::memlink_a::TextNumbers::Slot, "worked out from the letters", digest, hash, ref);
PF_SAVED_NOT(source::memlink_a::TextNumbers, count_, "counted as the texts come in");
PF_SAVED_NOT(source::memlink_a::TextNumbers, free_, "the lowest number without a text");
PF_SAVED(source::memlink_a::Accepted::Record, place, incarnation, run, birth, trigger, anchor, steps, signed_units,
         call, parent, cover, index, note, text);
PF_SAVED(source::memlink_a::Accepted, queued_, paired_, through_, revision_);
PF_SAVED_NOT(source::memlink_a::Accepted, parents_, "made again from the rows");
PF_SAVED_NOT(source::memlink_a::Accepted, legs_, "made again from the rows");
PF_SAVED_NONE(source::memlink_a::Accepted, "the last requests, kept to spare making them from their rows", latest_,
              written_);
PF_SAVED(order_machine::storage::Index<order_machine::storage::Range<order_machine::storage::Text>>, slots_);
PF_SAVED(source::memlink_a::Activations, owners_);
PF_SAVED(source::detail::FillIndex<std::int64_t>, first_, used_, extent_);
PF_SAVED_NOT(source::detail::FillIndex<std::int64_t>, count_, "counted as the rows come in");
PF_SAVED_NOT(source::detail::FillIndex<std::int64_t>, id_, "the memory of the run");
PF_SAVED_NOT(source::detail::FillIndex<std::int64_t>, lease_, "the memory of the run");
PF_SAVED_NOT(source::detail::FillIndex<std::int64_t>, file_, "the memory of the run");
PF_SAVED_NOT(source::detail::FillIndex<std::int64_t>, window_, "the memory of the run");
PF_SAVED_NOT(source::detail::FillIndex<std::int64_t>, capacity_, "the memory of the run");
PF_SAVED_NOT(source::detail::FillIndex<std::int64_t>, read_first_, "the rows that were read last");
PF_SAVED_NOT(source::detail::FillIndex<std::int64_t>, read_count_, "the rows that were read last");

PF_SAVED(source::OrderLink::Piece, open, high, low, close);
PF_SAVED_NOT(source::OrderLink::Piece, volume, "history ticks alone read it, and a live bar has none");
PF_SAVED(source::OrderLink::Stamp, time_ms, index, day, piece_count);
PF_SAVED(source::OrderLink::Run::ChildKey, parent, cover, leg);
PF_SAVED(source::OrderLink::Run::PendingChild, ticket, birth);
PF_SAVED(source::OrderLink::Run::Pending::Row, key, child);
PF_SAVED(source::OrderLink::Run::Pending, items);
PF_SAVED(source::OrderLink::Run::ListedLot, ticket, opening, steps, place);
PF_SAVED(source::OrderLink::Run::Opening, number, place, standing);
PF_SAVED(order_machine::storage::Index<source::OrderLink::Run::Opening>, slots_);

// The orders that the host sends by itself, beside the calls of its script.
PF_SAVED_NOT(source::OrderLink::Run::Requests, whole_batch, "nothing between two inputs");
PF_SAVED(source::OrderLink::Run::Requests, before_round, before_way);
PF_SAVED_NOT(source::OrderLink::Run::Requests, in_turn, "no: a run whose host has sent such an order is refused");
PF_SAVED_NONE(source::OrderLink::Run::Requests, "from the start: the driver's link", link, hears);
PF_SAVED_NONE(source::OrderLink::Run::Requests, "nothing between two inputs", told, naming_, traded_,
              before_calculation, first_turn, counted, unsent, before_halt);

PF_SAVED_BY_HAND(source::OrderLink::Run::Notes::Record, kind, id, comment, wish, partition, reason, requested,
                 previous);
PF_SAVED_NOT(source::OrderLink::Run::Notes::Record, digest, "worked out from the words");
PF_SAVED_BY_HAND(source::OrderLink::Run::Notes, records);
PF_SAVED_NOT(source::OrderLink::Run::Notes, bytes, "from the start: the letters beside it");
PF_SAVED_NOT(source::OrderLink::Run::Notes, current, "the note that was read last");
PF_SAVED_BASE(source::OrderLink::Run::JournalDesk, ::pine::orders::Desk);
PF_SAVED_BY_HAND(source::OrderLink::Run::JournalDesk, accepted_orders);
PF_SAVED_BY_HAND(order_machine::Market, step);
PF_SAVED_NONE(order_machine::Market, "a rule of the run", tick, slippage, through, unit, unseen, limits_slip, fills,
              levels, limit_distance_at_opening, limit_distance_behind_stop, limit_level_at_start, trail_counts_call,
              zero_start_is_none, trail_meets_at_best, grows);
PF_SAVED_BY_HAND(source::OrderLink::Run, market, machine, borrowed, text_numbers, notes, note_numbers, free_note);
PF_SAVED(source::OrderLink::Run, account, settings, risk, walk, opening_starts,
         pending_children, notes_made, next_look, last_look, stood, fill_bar_opens, fill_bar_digest,
         exit_intent_digest, bar, source_time_ms, source_index, so_far, here, phase, destination, closing,
         long_names, rate, checked_position, at_point, entry_lots, last_opening, closed, openings, requests);
PF_SAVED_NOT(source::OrderLink::Run, quarter, "history ticks alone read it, and a live bar has none");
PF_SAVED_NONE(source::OrderLink::Run, "a guess where a search begins", note_behind, last_note, default_leg);
PF_SAVED_NOT(source::OrderLink::Run, call_point, "nothing between two calculations");
PF_SAVED_NOT(source::OrderLink::Run, calls, "for an order of the host, and a run whose host has sent one is refused");
PF_SAVED_NOT(source::OrderLink::Run, windows, "the memory rule of the run");
PF_SAVED_NOT(source::OrderLink::Run, note_pool, "the memory of the run");
PF_SAVED_NOT(source::OrderLink::Run, order_pool, "the memory of the run");
PF_SAVED_NOT(source::OrderLink::Run, settlement_pool, "the memory of the run");
PF_SAVED_NOT(source::OrderLink::Run, configured, "the next calculation takes the declaration again");
PF_SAVED_NOT(source::OrderLink::Run, terms, "worked out from the declaration");
PF_SAVED_NOT(source::OrderLink::Run, book_index, "worked out from the book when somebody asks");
PF_SAVED_NOT(source::OrderLink::Run, legs_looked_up, "only spares a look at a book that has not changed");
PF_SAVED_NOT(source::OrderLink::Run, looked, "only spares a second look at one price");
PF_SAVED_NOT(source::OrderLink::Run, texts, "a view of the texts");
PF_SAVED_NOT(source::OrderLink::Run, words_hashed, "a count of work that tests read");
PF_SAVED_NOT(source::OrderLink::Run, name_hash, "worked out from the names of the book");
PF_SAVED_NOT(source::OrderLink::Run, script, "nothing between two calculations");
PF_SAVED_NOT(source::OrderLink::Run, read_rate, "only spares a reading of lots that have not changed");
PF_SAVED_NOT(source::OrderLink::Run, rows, "nothing between two inputs");
PF_SAVED_NOT(source::OrderLink::Run, positions, "nothing between two inputs");
PF_SAVED_NOT(source::OrderLink::Run, next_excursion, "a guess where a search begins");
PF_SAVED(source::OrderLink, run_);
PF_SAVED_NOT(source::OrderLink, generated_, "from the start: the script's class");

template<>
struct Kind<::pine::orders::Desk> {
    using Desk = ::pine::orders::Desk;
    static void write(Writer& out, const Desk& desk) {
        save::write(out, static_cast<const order_machine::Machine&>(desk));
        each_member(desk, [&out](const auto& member) { save::write(out, member); });
    }
    static void read(Reader& in, Desk& desk) {
        save::read(in, static_cast<order_machine::Machine&>(desk));
        each_member(desk, [&in](auto& member) { save::read(in, member); });
    }
};

// The limits that the script has declared, and what has been counted for them.
template<>
struct Kind<::pine::orders::Risk> {
    using Risk = ::pine::orders::Risk;
    static void write(Writer& out, const Risk& risk) {
        save::write(out, static_cast<const order_machine::Limits&>(risk));
        out.number(risk.terms().loss_days.has_value()); // whether it has declared any
        save::write(out, risk.limits());
    }
    static void read(Reader& in, Risk& risk) {
        save::read(in, static_cast<order_machine::Limits&>(risk));
        const bool declared = in.number<bool>();
        ::pine::orders::RiskLimits limits;
        save::read(in, limits);
        if (declared) risk.declare(limits);
    }
};

// The bars that had a fill, each with its opening time.
template<class Value>
struct Kind<source::detail::FillIndex<Value>> {
    using Table = source::detail::FillIndex<Value>;
    static void write(Writer& out, const Table& table) {
        const auto [first, used, extent] = tie_members(table);
        const std::uint64_t end = std::max<std::uint64_t>(first + used, extent);
        out.count(table.size());
        for (std::uint64_t key = 0; key < end; ++key)
            if (const auto value = table.find(key)) {
                out.number(key);
                save::write(out, *value);
            }
    }
    static void read(Reader& in, Table& table) {
        if (table.size()) throw Refused("the run that a state is loaded into has traded before");
        for (std::size_t left = in.count(); left; --left) {
            const auto key = in.number<std::uint64_t>();
            Value value{};
            save::read(in, value);
            if (!table.emplace(key, value)) throw Refused("the saved state holds a key of a table twice");
        }
    }
};

// Events that wait for their opening, for each opening in the order in which they came.
template<>
struct Kind<source::memlink_a::Activations> {
    using Activations = source::memlink_a::Activations;
    using Events = order_machine::storage::Range<order_machine::storage::Text>;
    static void write(Writer& out, const Activations& waiting) {
        const auto& owners = std::get<0>(tie_members(waiting));
        const auto& pool = *owners.pool();
        std::map<std::uint64_t, Events> rows;
        for (const auto& slot : std::get<0>(tie_members(owners)))
            if (slot.status == slot.Used) rows.emplace(slot.number, slot.value);
        out.count(rows.size());
        for (const auto& [owner, events] : rows) {
            out.number(owner);
            out.count(events.count);
            for (std::size_t i = 0; i < events.count; ++i) out.text(pool.load(events.get(pool, i)));
        }
    }
    static void read(Reader& in, Activations& waiting) {
        auto& owners = std::get<0>(tie_members(waiting));
        auto& pool = *owners.pool();
        owners.clear();
        for (std::size_t left = in.count(); left; --left) {
            const auto owner = in.number<std::uint64_t>();
            Events events;
            for (std::size_t more = in.count(); more; --more) events.append(pool, pool.save(in.text()));
            if (!owners.insert(owner, events)) throw Refused("the saved state holds a key of a table twice");
        }
    }
};

// The definitions of the waiting orders, in the order of their rows. `revision` is
// the number of the queue in the machine that they belong to. It counts anew in a
// run that is loaded, so only whether the queue has changed since is saved.
inline void write_accepted(Writer& out, const source::memlink_a::Accepted& accepted, std::uint64_t revision) {
    std::size_t count = 0;
    accepted.each([&count](const auto&) { ++count; });
    out.count(count);
    accepted.each([&out](const auto& row) { save::write(out, row); });
    const auto [queued, paired, through, looked] = tie_members(accepted);
    save::write(out, queued);
    save::write(out, paired);
    save::write(out, through);
    out.number(looked == revision);
}
inline void read_accepted(Reader& in, source::memlink_a::Accepted& accepted, std::uint64_t revision) {
    for (std::size_t left = in.count(); left; --left) {
        source::memlink_a::Accepted::Record row;
        save::read(in, row);
        accepted.set(row);
    }
    const auto [queued, paired, through, looked] = tie_members(accepted);
    save::read(in, queued);
    save::read(in, paired);
    save::read(in, through);
    looked = in.number<bool>() ? revision : std::numeric_limits<std::uint64_t>::max();
}

// The name of the run's type is private, so the four below are templates.
//
// The letters of all texts and notes lie in one store that only grows until it is
// written anew. How far it has grown says when that is due, so each text goes back to
// the place where it lay.
template<class Run>
void write_words(Writer& out, const Run& run) {
    const auto [end, kept] = tie_members(run.borrowed);
    save::write(out, end);
    save::write(out, kept);
    const auto words = [&](const order_machine::storage::Text& text) {
        std::string local;
        out.text(run.borrowed.get(text, &local));
        if (text.size) out.number(static_cast<std::uint64_t>(text.offset));
    };
    out.count(run.text_numbers.size() - 1);
    for (std::size_t number = 1; number < run.text_numbers.size(); ++number) words(run.text_numbers.at(number));
    save::write(out, std::get<0>(tie_members(run.text_numbers)));

    const auto& records = run.notes.records;
    std::vector<bool> free(records.size());
    for (auto at = run.free_note; at; at = records[at - 1].previous) free[at - 1] = true;
    out.count(records.size());
    for (std::size_t i = 0; i < records.size(); ++i) {
        out.number(!free[i]);
        if (free[i]) continue;
        const auto row = records[i];
        save::write(out, row.kind);
        words(row.id);
        words(row.comment);
        save::write(out, row.partition);
        save::write(out, row.reason);
        save::write(out, row.requested);
        if (row.wish.size) out.number(static_cast<std::uint64_t>(row.wish.offset));
    }
}
template<class Run>
void read_words(Reader& in, Run& run) {
    std::size_t saved_end = 0, saved_kept = 0;
    save::read(in, saved_end);
    save::read(in, saved_kept);
    std::string letters(saved_end, '\0');
    const auto words = [&](std::size_t& place) {
        std::string text(in.text());
        place = text.empty() ? 0 : static_cast<std::size_t>(in.number<std::uint64_t>());
        if (place > letters.size() || text.size() > letters.size() - place)
            throw Refused("the saved state holds a text behind the end of all texts");
        text.copy(letters.data() + place, text.size());
        return text;
    };
    // A free number gets a text that no script can write, and is freed at once.
    const std::size_t texts = in.count();
    std::vector<std::size_t> places(texts + 1);
    std::vector<bool> used(texts + 1);
    for (std::size_t number = 1; number <= texts; ++number) {
        std::string text = words(places[number]);
        used[number] = !text.empty();
        if (text.empty()) text = std::string(1, '\0') + std::to_string(number);
        if (run.text_numbers.intern(run.borrowed, text) != number)
            throw Refused("the saved state holds a text twice");
    }
    save::read(in, std::get<0>(tie_members(run.text_numbers)));
    const auto& room = run.machine.match_pool();
    run.default_leg = {};
    run.text_numbers.sweep(run.borrowed, *room, [&used](std::size_t number) { return bool(used[number]); });
    run.borrowed.clear();

    auto& records = run.notes.records;
    records.clear();
    run.note_numbers.clear();
    records.resize(in.count());
    std::vector<bool> free(records.size());
    for (std::size_t i = 0; i < records.size(); ++i) {
        free[i] = !in.number<bool>();
        if (free[i]) continue;
        auto row = records[i];
        std::size_t id_place = 0, comment_place = 0;
        save::read(in, row.kind);
        const std::string id = words(id_place), comment = words(comment_place);
        save::read(in, row.partition);
        save::read(in, row.reason);
        save::read(in, row.requested);
        run.put_note(i, {row.kind, id, comment, row.partition, row.reason}, row.requested);
        row = records[i];
        row.id.offset = id_place;
        row.comment.offset = comment_place;
        if (row.wish.size) row.wish.offset = in.number<std::uint64_t>();
        records.set(i, row);
    }
    run.free_note = 0;
    for (std::size_t i = records.size(); i-- > 0;) {
        if (!free[i]) continue;
        auto row = records[i];
        row.previous = std::exchange(run.free_note, i + 1);
        records.set(i, row);
    }
    run.text_numbers.fill(run.borrowed, *room);
    if (room.use_count() == 1) room->rewind();

    // All of them have their numbers. Now each lies where it lay.
    auto& slots = std::get<0>(tie_by_hand(run.text_numbers));
    for (std::size_t number = 1; number <= texts; ++number) {
        if (!used[number]) continue;
        auto row = slots[number - 1];
        row.key.offset = places[number];
        slots.set(number - 1, row);
    }
    run.borrowed.clear();
    run.borrowed.save(letters);
    std::get<1>(tie_members(run.borrowed)) = saved_kept;
}

template<class Run>
void write_link(Writer& out, const Run& run) {
    if (run.script || !run.rows.empty() || !run.positions.empty())
        throw Refused("a run is saved between two inputs, and here a calculation is under way");
    save::write(out, run.market.step);
    write_words(out, run);
    save::write(out, static_cast<const ::pine::orders::Desk&>(run.machine));
    write_accepted(out, run.machine.accepted_orders, run.machine.order_revision());
    each_member(run, [&out](const auto& member) { save::write(out, member); });
    write_rest(out, run.machine, run.walk);
}
template<class Run>
void read_link(Reader& in, Run& run) {
    // The unit in which all sizes are counted comes ahead of the first count.
    save::read(in, run.market.step);
    order_machine::AccountTurn::set_book_unit(run.machine, run.account, run.market.step);
    read_words(in, run);
    save::read(in, static_cast<::pine::orders::Desk&>(run.machine));
    read_accepted(in, run.machine.accepted_orders, run.machine.order_revision());
    each_member(run, [&in](auto& member) { save::read(in, member); });
    read_rest(in, run.machine, run.walk);
}
template<>
struct Kind<source::OrderLink> {
    static void write(Writer& out, const source::OrderLink& link) {
        write_link(out, *std::get<0>(tie_members(link)));
    }
    static void read(Reader& in, source::OrderLink& link) {
        link.begin(); // a run in which nothing has happened
        read_link(in, *std::get<0>(tie_members(link)));
    }
};
// Has the host ever sent an order of its own beside the calls of its script?
inline bool sends_orders(const source::OrderLink& link) {
    return std::get<0>(tie_members(link))->requests.in_turn;
}

} // namespace pineforge::save
