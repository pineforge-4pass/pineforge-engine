#pragma once
// For the engine's own use: these names can change with any version.
//
// The orders, the open lots and the account of a run.
//
// The book lies in tables that point into pools of memory. Neither the pools nor
// a place in them is saved: a book that is loaded lies in the pools of the run
// that loads it. What follows from the rows alone, as the tables that find a row
// by its name, is made again when the rows are back.
#include <pineforge/native_order.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>
#include <pineforge/save/value.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge::save {

PF_SAVED(QuantityIntent, value_);
PF_SAVED(QuantityIntent::Units, amount);
PF_SAVED(QuantityIntent::Fraction, numerator, denominator);
PF_SAVED(QuantityIntent::AtLeastOneStep, numerator, denominator);
PF_SAVED(QuantityIntent::Counted, amount, steps);

PF_SAVED(order_action::CommissionBasis, amount, count, rounded, how, whole_size);
PF_SAVED_BY_HAND(order_action::SizeStep, value_, how_);
PF_SAVED_NONE(order_action::SizeStep, "worked out from the value", decimal_, smallest_);

PF_SAVED_BY_HAND(native_order::SessionKey, ptr_);
PF_SAVED(native_order::RunIdentity, session_key, run_number);
PF_SAVED(native_order::RequestHandle, run, incarnation);
PF_SAVED(native_order::Birth, acceptance_ordinal, decision_time_lower_bound);
PF_SAVED(native_order::Limit, price, fill_through, ignore_penetration);
PF_SAVED(native_order::Stop, price);
PF_SAVED(native_order::StopLimit, stop, limit);
PF_SAVED(native_order::TrailTicks, ticks);
PF_SAVED(native_order::Trail, offset, arm_price, ticks, best_seed);
PF_SAVED(native_order::FromOwnerFill, offset, ticks, rounding);

PF_SAVED_BY_HAND(order_machine::Name, bytes_);
PF_SAVED(order_machine::Price, kind, level, limit);
PF_SAVED(order_machine::Group, kind, name, subgroup);
PF_SAVED(order_machine::MarketRank, open, path);
PF_SAVED(order_machine::Funding, at, size);
PF_SAVED(order_machine::Instruction, key, lot_id, from, group, highest, once_per_lot, funding, account_call,
         as_sent, ticks_through, batch, call, rank, opened);
PF_SAVED(order_machine::Openings, numbers, elsewhere);
PF_SAVED_NOT(order_machine::Openings, since, "only the link of a program writes and reads it");
PF_SAVED(order_machine::Scope, id, set, closed_by, complete, bound);
PF_SAVED(order_machine::Leg, kind, level, from_opening, offset, client_terms);
PF_SAVED(order_machine::Cover, terms, scope, wish, legs, waiting, number);
PF_SAVED(order_machine::TrailState, price, distance, start, offset, best, place, halt, zero);
PF_SAVED(order_machine::Grant, level, units, client_terms, limit);
PF_SAVED(order_machine::Working, kind, level, leg, place, steps, reservation, last_call, client_terms,
         first_leg, entry);
PF_SAVED(order_machine::Exit, number, terms, plan, made, legs, work, trail, asleep, team, cover, scope, wish);
PF_SAVED(order_machine::Lot, number, id, steps, size, opened_at, exits, spent, below, takers);
PF_SAVED_NOT(order_machine::Lot, arrival, "worked out from the order of the lots");
PF_SAVED_NOT(order_machine::Lot, due, "the first look behind a load asks every lot that has an exit");
PF_SAVED_NOT(order_machine::Lot, seen, "only spares a look for its id; a loaded lot pays for it");
PF_SAVED(order_machine::BookLot, id, steps, lot, below);
PF_SAVED(order_machine::Order::Target, kind_, scope_);
PF_SAVED(order_machine::Order, terms, side, steps, price, close, place, armed, margin, team, first_leg, no_side,
         lowered, sent, seed, joined, spare);
PF_SAVED_NOT(order_machine::Order, start_ahead, "only the trail of a program has it, and no run with one is saved");
PF_SAVED_NOT(order_machine::Order, looked, "only spares a look for its group");
PF_SAVED_NOT(order_machine::Order, began, "the run of a script never reads it, and none of a program is saved");
PF_SAVED_BY_HAND(order_machine::OrderQueue, rows_);
PF_SAVED_NOT(order_machine::OrderQueue, list_, "made as the orders come back, one behind the other");
using ListOfLots = detail::RowList<order_machine::Lot, detail::Live<order_machine::Lot>>;
PF_SAVED_BY_HAND(ListOfLots, rows_);
PF_SAVED_NOT(ListOfLots, first_, "places in front that lots have left");
PF_SAVED_BY_HAND(order_machine::storage::Rows<std::uint64_t>, rows_);
PF_SAVED_NOT(order_machine::storage::Rows<std::uint64_t>, pool_, "the memory of the run");
using RowsOfNumbers = order_machine::storage::Held<std::uint64_t>;
PF_SAVED_BY_HAND(RowsOfNumbers, near_, count_, list_);
PF_NEVER_SAVED(order_machine::storage::Text, "where letters lie; whoever keeps one saves the letters");
PF_SAVED_BY_HAND(order_machine::storage::NameRows<order_machine::storage::Text>, size_);
PF_SAVED_NOT(order_machine::storage::NameRows<order_machine::storage::Text>, pool_, "the memory of the run");
PF_SAVED_NOT(order_machine::storage::NameRows<order_machine::storage::Text>, offsets_, "where the rows lie");
PF_SAVED_BY_HAND(order_machine::storage::Strings, rows_);
using IndexOfKeys = order_machine::storage::Index<bool>;
PF_SAVED(IndexOfKeys, slots_);
PF_SAVED_NOT(IndexOfKeys, spare_, "room for the next time that the table grows");
PF_SAVED_NOT(IndexOfKeys, size_, "counted as the rows come in");
PF_SAVED_NOT(IndexOfKeys, deleted_, "places of rows that have left");
using IndexOfNumbers = order_machine::storage::Index<std::uint64_t>;
PF_SAVED(IndexOfNumbers, slots_);
PF_SAVED(order_machine::Groups, table_, kind_, number_, alone_);
using IndexOfTexts = order_machine::storage::Index<order_machine::storage::Text>;
PF_SAVED(IndexOfTexts, slots_);
PF_NEVER_SAVED(order_machine::storage::SavedName, "a name as its table keeps it; the name itself is saved");
PF_SAVED_BY_HAND(order_machine::ProjectedBook::Row, id, steps, lot, below);
PF_SAVED_NOT(order_machine::ProjectedBook::Row, room, "how many letters fit where its name lies");
PF_SAVED_BY_HAND(order_machine::ProjectedBook, rows_);
PF_SAVED_NOT(order_machine::ProjectedBook, vacant_, "places of lots that have left");
PF_SAVED_NOT(order_machine::ProjectedBook, balance_, "added up as the rows come in");
PF_SAVED(order_machine::Children, links_);

PF_SAVED(order_machine::State::AtMarket, number, place, call, steps, side, target, first_leg, funding);
PF_SAVED(order_machine::State, lots, orders, at_market, book, cover, seen, tail, here, run_past, groups, takers,
         spent_keys, children, margin_calls, name_places, tick);
PF_SAVED_NOT(order_machine::State, seen_at, "worked out from seen and name_places");

PF_SAVED(order_machine::Machine::Way, to, falls, halted, crossed, level);
PF_SAVED_NONE(order_machine::Machine::Way, "only the run of a program has them, and none of these is saved", start,
              woken);
PF_SAVED(order_machine::Machine::Common, row, lot, count);
PF_SAVED(order_machine::Machine::Earlier, order, until, corrected);
PF_SAVED(order_machine::Machine, before_calculation_, newest_call, way, common_, names_, members_, earlier_);
PF_SAVED_BY_HAND(order_machine::Machine, match_, output_, book_revision_, pushes_, state_);
PF_SAVED_NOT(order_machine::Machine, market_, "a rule of the run; the unit of its sizes is saved ahead of the book");
PF_SAVED_NOT(order_machine::Machine, marked_, "the last answers, kept to spare a question");
PF_SAVED_NOT(order_machine::Machine, band_gap_, "worked out from the rules of the run");
PF_SAVED_NOT(order_machine::Machine, grid_, "worked out from the rules of the run");
PF_SAVED_NOT(order_machine::Machine, changes_, "stands beside a call while that is made, so nothing between two inputs");
PF_SAVED_NOT(order_machine::Machine, money_, "from the start: the account beside it");
PF_SAVED_NOT(order_machine::Machine, limits_, "from the start: the limits beside it");
PF_SAVED_NOT(order_machine::Machine, holdings_, "added up as the lots come back");
PF_SAVED_NOT(order_machine::Machine, awaited_, "added up as the orders come back");
PF_SAVED_NOT(order_machine::Machine, exits_, "counted as the lots come back");
PF_SAVED_NOT(order_machine::Machine, closes_, "counted as the orders come back");
PF_SAVED_NOT(order_machine::Machine, by_opening_, "worked out from the lots");
PF_SAVED_NOT(order_machine::Machine, indexed_, "worked out from the lots");
PF_SAVED_NOT(order_machine::Machine, arrivals_, "counted as the lots come back");
PF_SAVED_NOT(order_machine::Machine, shown_, "only a program shows its trails the prices of a way");
PF_SAVED_NOT(order_machine::Machine, trails_, "worked out from the orders");
PF_SAVED_NOT(order_machine::Machine, sleeps_, "worked out from the orders");
PF_SAVED_NOT(order_machine::Machine, due_looks_, "the first look behind a load asks every lot that has an exit");
PF_SAVED_NOT(order_machine::Machine, lots_by_name_, "a table that is made when a name is asked for");
PF_SAVED_NOT(order_machine::Machine, calls_by_name_, "a table that is made when a name is asked for");
PF_SAVED_NOT(order_machine::Machine, orders_by_name_, "a table that is made when a name is asked for");
PF_SAVED_NOT(order_machine::Machine, exit_keys_, "a table that is made when a name is asked for");
PF_SAVED_NOT(order_machine::Machine, keys_asked_, "says when it is worth to make that table");
PF_SAVED_NOT(order_machine::Machine, found_, "a guess where a search begins");
PF_SAVED_NOT(order_machine::Machine, standing_, "the prices between which nothing happens, worked out from the book");
PF_SAVED_NOT(order_machine::Machine, known_, "only spares a look at exits that stand; the next call looks again");
PF_SAVED_NOT(order_machine::Machine, named_, "only spares putting the lots in order; the next call puts them there again");
PF_SAVED_NOT(order_machine::Machine, settled_, "only spares a look at lots that need nothing; the next one looks again");
PF_SAVED_NOT(order_machine::Machine, order_revision_, "counts changes, so that an answer can be kept");
PF_SAVED_NOT(order_machine::Machine, legs_left_, "counts changes, so that an answer can be kept");
PF_SAVED_NOT(order_machine::Machine, told_, "behind a load every order counts as told");
PF_SAVED_NOT(order_machine::Machine, losses_, "counts changes, so that an answer can be kept");
PF_SAVED_NOT(order_machine::Machine, max_unfilled_orders_, "a rule of the run");
PF_SAVED_NOT(order_machine::Machine, in_place_, "a rule of the run");
PF_SAVED_NOT(order_machine::Machine, halts_at_starts, "a rule of the run");
PF_SAVED_NOT(order_machine::Machine, round_, "nothing between two inputs");
PF_SAVED_NOT(order_machine::Machine, market_turn_, "empty room");
PF_SAVED_NOT(order_machine::Machine, lists_, "empty room");
PF_SAVED_NOT(order_machine::Machine, exit_storage_, "empty room");
PF_SAVED_NOT(order_machine::Machine, place_storage_, "empty room");
PF_SAVED_NOT(order_machine::Machine, found_storage_, "empty room");
PF_SAVED_NOT(order_machine::Machine, survivor_storage_, "empty room");
PF_SAVED_NOT(order_machine::Machine, close_storage_, "empty room");
PF_SAVED_NOT(order_machine::Machine, trail_rows_, "empty room");
PF_SAVED_NOT(order_machine::Machine, bands_drawn_, "a count of work that tests read");
PF_SAVED_NOT(order_machine::Machine, rows_touched_, "a count of work that tests read");

PF_SAVED(order_machine::Account::Lot, number, steps, price, fee, best, worst, run_up_percent, drawdown_percent,
         below);
PF_SAVED_NOT(order_machine::Account::Lot, lowest, "only spares looks; the first one behind a load starts it anew");
PF_SAVED_NOT(order_machine::Account::Lot, highest, "only spares looks; the first one behind a load starts it anew");
PF_SAVED_NOT(order_machine::Account::Lot, size, "worked out from its units");
PF_SAVED_NOT(order_machine::Account::Lot, charge, "worked out from its units and its fee");
PF_SAVED(order_machine::Account::State, lots, gain, loss, last, best_price, fees);
PF_SAVED(order_machine::Account, rate_);
PF_SAVED_BY_HAND(order_machine::Account, state_);
PF_SAVED_NOT(order_machine::Account, market_, "a rule of the run; the unit of its sizes is saved ahead of the book");
PF_SAVED_NOT(order_machine::Account, terms_, "a rule of the run");
PF_SAVED_NOT(order_machine::Account, counted_rate_, "the first look behind a load starts it anew");
PF_SAVED_NOT(order_machine::Account, unread_, "from the first lot on; whoever reads the lots reads all of them again");
PF_SAVED_NOT(order_machine::Account, quote_, "the last answer, kept to spare a question");
PF_SAVED_NOT(order_machine::Account, called_, "the last answer, kept to spare a question");
PF_SAVED_NOT(order_machine::Account, fee_answer_, "the last answer, kept to spare a question");
PF_SAVED_NOT(order_machine::Account, basis_, "added up from the lots");
PF_SAVED_NOT(order_machine::Account, added_up_, "added up from the lots");
PF_SAVED_NOT(order_machine::Account, settled_, "nothing between two inputs");
PF_SAVED_NOT(order_machine::Account, left_, "nothing between two inputs");
PF_SAVED_NOT(order_machine::Account, fee_left_, "nothing between two inputs");

PF_SAVED(order_machine::LossStreak, previous_close_, count_);
PF_SAVED(order_machine::Limits::State, day, fills, losses, peak, day_open, stops);
PF_SAVED(order_machine::Limits::Reached, kind, limit, observed, day);
PF_SAVED(order_machine::Limits, due_);
PF_SAVED_BY_HAND(order_machine::Limits, state_);
PF_SAVED_NOT(order_machine::Limits, terms_, "a rule of the run, or declared anew by whoever saves the script's limits");
PF_SAVED_NOT(order_machine::Limits, until_, "the calendar is asked again");
PF_SAVED(order_machine::Run::Kept, traded, called);
PF_SAVED_BY_HAND(order_machine::Run, kept_, rested_);
PF_SAVED_NOT(order_machine::Run, asks_, "a rule of the run");
PF_SAVED_NOT(order_machine::Run, when_, "a rule of the run");
PF_SAVED_NOT(order_machine::Run, after_fills_at_start_, "a rule of the run");
PF_SAVED_NOT(order_machine::Run, turn_, "from the start: how the machine asks its host");
PF_SAVED_NOT(order_machine::Run, trades_, "from the start: how the machine asks its host");
PF_SAVED_NOT(order_machine::Run, met_, "from the start: how the machine asks its host");
PF_SAVED_NOT(order_machine::Run, at_turn_, "from the start: how the machine asks its host");
PF_SAVED_NOT(order_machine::Run, trades_here_, "from the start: how the machine asks its host");
PF_SAVED_NOT(order_machine::Run, met_print_, "from the start: how the machine asks its host");
PF_SAVED_NOT(order_machine::Run, telling_, "nothing between two inputs");

template<>
inline QuantityIntent blank<QuantityIntent>() { return QuantityIntent::all(); }
template<>
inline order_machine::Cover blank<order_machine::Cover>() {
    return {{}, {}, QuantityIntent::all(), {}};
}

// A number, or 0 and the letters of a text.
template<>
struct Kind<order_machine::Name> {
    static void write(Writer& out, const order_machine::Name& name) {
        out.number(name.number());
        if (!name.number()) out.text(name.letters());
    }
    static void read(Reader& in, order_machine::Name& name) {
        const auto number = in.number<std::uint64_t>();
        name = number ? order_machine::Name(number) : order_machine::Name(in.text());
    }
};

// The value of a step says all: its shortest decimal is worked out from it.
template<>
struct Kind<order_action::SizeStep> {
    static void write(Writer& out, const order_action::SizeStep& step) {
        out.number(static_cast<double>(step));
        save::write(out, step.arithmetic());
    }
    static void read(Reader& in, order_action::SizeStep& step) {
        const auto value = in.number<double>();
        order_action::Arithmetic how{};
        save::read(in, how);
        step = order_action::SizeStep(value, how);
    }
};

// A session is told by its text. Runs of one process share one text for it.
template<>
struct Kind<native_order::SessionKey> {
    static void write(Writer& out, const native_order::SessionKey& key) { out.text(key.string()); }
    static void read(Reader& in, native_order::SessionKey& key) { key = in.text(); }
};

template<class Row, class A>
struct Kind<detail::RowList<Row, A>> : ListKind<detail::RowList<Row, A>> {};

// The orders as they stand one behind the other. In which row of the table one lies
// tells nobody anything.
template<>
struct Kind<order_machine::OrderQueue> {
    static void write(Writer& out, const order_machine::OrderQueue& queue) {
        out.count(queue.size());
        for (const auto& order : queue) save::write(out, order);
    }
    static void read(Reader& in, order_machine::OrderQueue& queue) {
        queue = order_machine::OrderQueue();
        for (std::size_t left = in.count(); left; --left) save::read(in, queue.emplace_back());
    }
};

template<class T, template<class> class Place>
struct Kind<order_machine::storage::Rows<T, Place>> {
    using Rows = order_machine::storage::Rows<T, Place>;
    static void write(Writer& out, const Rows& rows) {
        out.count(rows.size());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const T row = rows[i];
            save::write(out, row);
        }
    }
    static void read(Reader& in, Rows& rows) {
        rows.clear();
        for (std::size_t left = in.count(); left; --left) {
            T row = blank<T>();
            save::read(in, row);
            rows.push_back(row);
        }
    }
};

template<class T>
struct Kind<order_machine::storage::Held<T>> {
    using Rows = order_machine::storage::Held<T>;
    static void write(Writer& out, const Rows& rows) {
        out.count(rows.size());
        for (const T& row : rows) save::write(out, row);
    }
    static void read(Reader& in, Rows& rows) {
        rows = Rows();
        for (std::size_t left = in.count(); left; --left) {
            T row = blank<T>();
            save::read(in, row);
            rows.push_back(row);
        }
    }
};

template<>
struct Kind<order_machine::storage::Strings> {
    using Strings = order_machine::storage::Strings;
    static void write(Writer& out, const Strings& texts) {
        out.count(texts.size());
        for (std::size_t i = 0; i < texts.size(); ++i) out.text(texts[i]);
    }
    static void read(Reader& in, Strings& texts) {
        texts = Strings(texts.pool());
        for (std::size_t left = in.count(); left; --left) texts.push_back(in.text());
    }
};

// A table that finds a row by its key, in the order of the keys. A value that is a
// place of letters in the pool is saved by the letters.
template<class T>
struct Kind<order_machine::storage::Index<T>> {
    using Table = order_machine::storage::Index<T>;
    using Pool = order_machine::storage::Pool;
    using Text = order_machine::storage::Text;
    struct Row {
        std::uint64_t number, part;
        std::string name;
        T value;
        bool operator<(const Row& other) const {
            return std::tie(number, part, name) < std::tie(other.number, other.part, other.name);
        }
    };
    static void write(Writer& out, const Table& table) {
        const Pool& pool = *table.pool();
        std::vector<Row> rows;
        rows.reserve(table.size());
        for (const auto& slot : std::get<0>(tie_members(table)))
            if (slot.status == slot.Used)
                rows.push_back({slot.number, slot.part, pool.load(slot.text), slot.value});
        std::sort(rows.begin(), rows.end());
        out.count(rows.size());
        for (const Row& row : rows) {
            out.number(row.number);
            out.number(row.part);
            out.text(row.name);
            if constexpr (std::is_same_v<T, Text>) out.text(pool.load(row.value));
            else save::write(out, row.value);
        }
    }
    static void read(Reader& in, Table& table) {
        table.clear();
        for (std::size_t left = in.count(); left; --left) {
            const auto number = in.number<std::uint64_t>();
            const auto part = in.number<std::uint64_t>();
            const std::string name(in.text());
            order_machine::storage::Key key(number, name);
            key.part = part;
            T value{};
            if constexpr (std::is_same_v<T, Text>) value = table.pool()->save(in.text());
            else save::read(in, value);
            if (!table.insert(key, value)) throw Refused("the saved state holds a key of a table twice");
        }
    }
};

// The rows that stand. The places of those that have left are not saved.
template<>
struct Kind<order_machine::ProjectedBook> {
    static void write(Writer& out, const order_machine::ProjectedBook& book) {
        out.count(book.size());
        for (std::size_t i = 0; i < book.size(); ++i) {
            const order_machine::BookLot row = book[i];
            save::write(out, row);
        }
    }
    static void read(Reader& in, order_machine::ProjectedBook& book) {
        book.clear();
        for (std::size_t left = in.count(); left; --left) {
            order_machine::BookLot row;
            save::read(in, row);
            book.push_back(row);
        }
    }
};

// Who waits for whom: the children of each parent, in the order in which they wait.
template<>
struct Kind<order_machine::Children> {
    using Children = order_machine::Children;
    static void write(Writer& out, const Children& children) {
        std::set<std::uint64_t> parents;
        std::size_t count = 0;
        if (const auto& links = std::get<0>(tie_members(children)))
            for (const auto& link : links->rows)
                if (link.parent != detail::NumberPages::none) {
                    parents.insert(links->rows[link.parent].number);
                    ++count;
                }
        out.count(count);
        for (const auto parent : parents)
            for (auto child = children.first(parent); child; child = children.next(child)) {
                out.number(child);
                out.number(parent);
            }
    }
    static void read(Reader& in, Children& children) {
        children = Children();
        for (std::size_t left = in.count(); left; --left) {
            const auto child = in.number<std::uint64_t>();
            const auto parent = in.number<std::uint64_t>();
            children.add(child, parent);
        }
    }
};

// An object that gives out its state and takes it back by restore(), which works
// out all that follows from it. The line names what stands beside the state.
template<class Object>
struct StateKind {
    static void write(Writer& out, const Object& object) {
        save::write(out, object.state());
        if constexpr (has_line<Object>)
            each_member(object, [&out](const auto& member) { save::write(out, member); });
    }
    static void read(Reader& in, Object& object) {
        auto state = object.state(); // its tables lie in the pools of this run
        save::read(in, state);
        object.restore(std::move(state));
        if constexpr (has_line<Object>)
            each_member(object, [&in](auto& member) { save::read(in, member); });
    }
};
template<>
struct Kind<order_machine::Machine> {
    using Machine = order_machine::Machine;
    static void write(Writer& out, const Machine& machine) {
        const auto [before, newest, way, common, names, members, earlier] = tie_members(machine);
        save::write(out, machine.state());
        save::write(out, before);
        save::write(out, newest);
        save::write(out, way);
        save::write(out, common);
        save::write(out, earlier);
        // The members of a group follow from the orders and the exits. Beside them
        // stands whether the group of an order has the name of its call for sure: as
        // long as it does, a new price leaves the order's place in the group.
        for (const auto& order : machine.orders())
            if (order.team) {
                const auto member = members.find({order.team, order.joined});
                out.number(member != members.end() && member->second.named == names);
            }
    }
    static void read(Reader& in, Machine& machine) {
        auto state = machine.state(); // its tables lie in the pools of this run
        save::read(in, state);
        machine.restore(std::move(state));
        const auto [before, newest, way, common, names, members, earlier] = tie_members(machine);
        save::read(in, before);
        save::read(in, newest);
        save::read(in, way);
        save::read(in, common);
        save::read(in, earlier);
        for (const auto& order : machine.orders())
            if (order.team && in.number<bool>()) {
                const auto member = members.find({order.team, order.joined});
                if (member != members.end()) member->second.named = names;
            }
    }
};
template<>
struct Kind<order_machine::Account> : StateKind<order_machine::Account> {
    // An account without a fee so far has none or 0. That is the same to it, and a
    // loaded one has the 0.
    static void write(Writer& out, const order_machine::Account& account) {
        auto state = account.state();
        if (!account.lot_by_lot()) state.fees = state.fees.value_or(0);
        save::write(out, state);
        each_member(account, [&out](const auto& member) { save::write(out, member); });
    }
};
template<>
struct Kind<order_machine::Limits> : StateKind<order_machine::Limits> {};
template<>
struct Kind<order_machine::Run> {
    static void write(Writer& out, const order_machine::Run& walk) { save::write(out, walk.kept()); }
    static void read(Reader& in, order_machine::Run& walk) {
        order_machine::Run::Kept kept;
        save::read(in, kept);
        walk.restore(kept);
    }
};

// Whether all that waits in the book rests already. Then the next calculation leaves
// the book as it is, with what the last fills have told; else it goes through it. A
// loaded walk has to do the same, so this is saved behind the book and its walk.
inline void write_rest(Writer& out, const order_machine::Machine& machine, const order_machine::Run& walk) {
    const auto [match, output, revision, pushes, state] = tie_by_hand(machine);
    const auto [kept, rested] = tie_by_hand(walk);
    out.number(rested == revision - pushes && !(match && match->used()) && !(output && output->used())
               && !state.groups.pool()->due());
}
inline void read_rest(Reader& in, order_machine::Machine& machine, order_machine::Run& walk) {
    if (!in.number<bool>()) return;
    auto& before = std::get<0>(tie_members(machine));
    const auto saved = before;
    walk.rest();
    before = saved;
}

} // namespace pineforge::save
