// SPDX-License-Identifier: Apache-2.0
#include "order_link_run.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <numeric>
#include <optional>

namespace pineforge::source {
namespace {
using order_machine::Leg;
using order_machine::Order;
using order_machine::Price;
using order_machine::Ticket;
using Row = OrderLink::StandingOrder;

// The machine names a price by its tag. The readers give each price a
// field of its own. A distance is still a distance until a lot exists.
struct Levels {
    std::array<std::optional<double>, Price::Trail + 1> price{}, ticks{};

    bool read(const Leg& leg, double tick) {
        if (std::isnan(leg.level)) return false;
        if (leg.from_opening) ticks[leg.kind] = leg.level / tick;
        else price[leg.kind] = leg.level;
        return true;
    }

    template<class Output>
    void give_prices(Output& row, double second = Row::absent) const {
        // Only a stop-limit carries a second price. Once armed the
        // machine supplies the remaining limit as the sole level.
        row.limit = price[Price::Limit].value_or(price[Price::StopLimit] ? second : Row::absent);
        row.stop = price[Price::Stop].value_or(price[Price::StopLimit].value_or(Row::absent));
        row.profit_ticks = ticks[Price::Limit].value_or(Row::absent);
        row.loss_ticks = ticks[Price::Stop].value_or(Row::absent);
        row.trail_points = ticks[Price::Trail].value_or(Row::absent);
        row.trail_price = price[Price::Trail].value_or(Row::absent);
    }

    void give(Row& row, double second = Row::absent) const {
        give_prices(row, second);
        row.market_units = price[Price::Market] ? row.units : Row::absent;
    }

    void give(PineExitLevels& prices) const { give_prices(prices); }

    template<class Output>
    void read_definition(const order_machine::storage::Held<Leg>& legs, double tick, Output& row) {
        for (const auto& leg : legs) {
            if (read(leg, tick) && leg.kind == Price::Trail)
                row.trail_offset = leg.offset / tick;
        }
        give(row);
    }
};

// Visit each distinct working size once. A grant with no prices is visible;
// a reservation whose last working price was reduced to zero is not.
template<class Desk, class Visit>
void visit_claims(const Desk& desk, Visit visit) {
    const auto& lots = desk.lots();
    for (std::size_t i = 0; i < lots.size(); ++i) {
        const auto& exits = lots[i].exits;
        for (std::size_t j = 0; j < exits.size(); ++j) {
            const auto& exit = exits[j];
            if (exit.asleep || !desk.sender(exit).ref) continue;
            const auto live = exit.work.empty() ? int(exit.made != 0)
                : std::count_if(exit.work.begin(), exit.work.end(),
                                [](const auto& work) { return work.steps != 0; });
            // Rule 11: a stop and limit can have different units after a
            // reduction. Only equal grants can share a pending row.
            if (live == 2 && exit.work[0].steps != exit.work[1].steps) {
                for (const auto& work : exit.work)
                    if (!visit(i, j, 1, work.steps)) return;
            } else if (live && !visit(i, j, live, 0)) return;
        }
    }
    const auto& covers = desk.cover();
    for (std::size_t j = 0; j < covers.size(); ++j) {
        const auto& cover = covers[j];
        if (cover.waiting && desk.sender(cover).ref && !visit(lots.size(), j, 1, 0)) return;
    }
}

// Arming and group reductions assign new tickets in place. Sort offsets, never the
// queue. Stable byte passes give the same unsigned ticket order despite any gaps.
using Turns = std::vector<std::size_t, ::pineforge::detail::Live<std::size_t>>;
Turns ticket_order(const order_machine::OrderQueue& orders) {
    const auto earlier = [](const Order& a, const Order& b) { return a.place < b.place; };
    if (std::is_sorted(orders.begin(), orders.end(), earlier)) return {};
    Turns turns(orders.size()), scratch(orders.size());
    std::iota(turns.begin(), turns.end(), std::size_t{0});
    for (int shift = 0; shift < std::numeric_limits<Ticket>::digits; shift += 8) {
        const auto digit = [&](std::size_t i) { return (orders[i].place >> shift) & 255; };
        std::array<std::size_t, 256> next{};
        for (auto i : turns) ++next[digit(i)];
        std::exclusive_scan(next.begin(), next.end(), next.begin(), std::size_t{0});
        for (auto i : turns) scratch[next[digit(i)]++] = i;
        turns.swap(scratch);
    }
    return turns;
}

// Without room for the permutation, select just one ticket, high byte
// first. The requested rank always lies in one of the nonempty buckets.
// `each` visits the orders that the list has.
template<class Each>
const Order& select_ticket(std::size_t rank, const Each& each) {
    Ticket prefix = 0;
    for (int shift = std::numeric_limits<Ticket>::digits - 8; shift >= 0; shift -= 8) {
        std::array<std::size_t, 256> sizes{};
        each([&](const Order& order) {
            const auto key = order.place >> shift;
            if ((key >> 8) == prefix) ++sizes[key & 255];
        });
        std::size_t digit = 0;
        while (rank >= sizes[digit]) rank -= sizes[digit++];
        prefix = (prefix << 8) | digit;
    }
    const Order* found = nullptr;
    each([&](const Order& order) {
        if (order.place == prefix) found = &order;
    });
    return *found;
}

// Publish only complete indexes. A book must remain readable without room for one,
// be it in memory or in the work file, including on the first read.
template<class T, class Build>
const T* cached(std::optional<T>& value, Build build) {
    if (value) return &*value;
    try {
        return &value.emplace(build());
    } catch (const std::exception&) {
        return nullptr;
    }
}

} // namespace

double PineExecutionAdapter::fixture_close_logical_units(const SourceId& id) const noexcept {
    const auto* link = pending_view_.link();
    if (!link) return 0.0;
    const auto& run = *link->run_;
    order_machine::Steps total = 0;
    for (const auto& lot : run.machine.lots())
        if (lot.id == id) total += std::abs(lot.steps);
    return order_machine::book_units(total, run.market.step);
}

std::size_t PineExecutionAdapter::fixture_close_logical_count() const noexcept {
    const auto* link = pending_view_.link();
    if (!link) return 0;
    const auto& lots = link->run_->machine.lots();
    std::size_t count = 0;
    for (auto it = lots.begin(); it != lots.end(); ++it)
        count += std::none_of(lots.begin(), it, [&](const auto& lot) { return lot.id == it->id; });
    return count;
}

OrderLink::Run::BookIndex& OrderLink::Run::current_index() const {
    const auto revision = machine.book_revision();
    if (book_index.revision != revision) {
        book_index = {};
        book_index.revision = revision;
    }
    return book_index;
}

auto OrderLink::Run::index_claims() const -> const decltype(BookIndex::claims)::value_type* {
    return cached(current_index().claims, [&] {
        decltype(BookIndex::claims)::value_type claims;
        visit_claims(machine, [&](std::size_t lot, std::size_t item, auto, auto units) {
            claims.push_back({lot, item, units});
            return true;
        });
        return claims;
    });
}

int OrderLink::standing_orders(const Run::Visitor& visit) const {
    return run_->standing_orders(visit, -1);
}

// Those of the script's calls. A request of the host has its row in the driver's list.
std::size_t OrderLink::Run::called_orders() const {
    const auto& orders = machine.orders();
    if (!requests.in_turn) return orders.size(); // there never was a request
    return static_cast<std::size_t>(std::count_if(orders.begin(), orders.end(),
        [](const Order& order) { return !requested(order.terms); }));
}

// The same for those that the running round has taken out of the queue. Their turns are still to come.
std::size_t OrderLink::Run::collected_orders() const {
    std::size_t count = 0;
    machine.each_collected([&](const Order& order) { count += !requested(order.terms); });
    return count;
}

int OrderLink::Run::standing_orders(const Visitor& visit, int index) const {
    using order_machine::book_units;
    using order_machine::Side;
    using order_machine::Steps;
    const auto& run = *this;
    const auto& state = run.machine.state();
    const auto& orders = state.orders;
    const auto called = called_orders(), listed = called + collected_orders();
    const char* const limit = close_to_come();
    const auto by_call = [](const Order& order) { return !requested(order.terms); };
    if (!visit) {
        auto count = listed + (limit != nullptr);
        visit_claims(machine, [&](auto, auto, auto live, auto) {
            count += live;
            return true;
        });
        return static_cast<int>(count);
    }
    const auto* queue = cached(current_index().queue, [&] {
        auto turns = ticket_order(orders);
        if (called != orders.size()) {
            // The others go behind all rows that are read here.
            if (turns.empty()) {
                turns.resize(orders.size());
                std::iota(turns.begin(), turns.end(), std::size_t{0});
            }
            std::stable_partition(turns.begin(), turns.end(),
                                  [&](std::size_t i) { return by_call(orders[i]); });
        }
        return BookIndex::Queue{machine.projected(), std::move(turns)};
    });
    const auto queued = [&](std::size_t i) -> const Order& {
        return orders[queue->turns.empty() ? i : queue->turns[i]];
    };
    // What a round has collected stands among the others where its ticket says.
    struct Collected { std::size_t at; const Order* order; };
    std::optional<std::vector<Collected, ::pineforge::detail::Live<Collected>>> of_round;
    const auto* collected = !queue ? nullptr : cached(of_round, [&] {
        std::vector<Collected, ::pineforge::detail::Live<Collected>> rows;
        machine.each_collected([&](const Order& order) {
            if (by_call(order)) rows.push_back({0, &order});
        });
        std::sort(rows.begin(), rows.end(), [](const Collected& a, const Collected& b) {
            return a.order->place < b.order->place;
        });
        std::size_t ahead = 0; // so many of the queue
        for (std::size_t i = 0; i < rows.size(); ++i) {
            for (auto end = called; ahead < end;) {
                const auto middle = ahead + (end - ahead) / 2;
                if (queued(middle).place < rows[i].order->place) ahead = middle + 1;
                else end = middle;
            }
            rows[i].at = ahead + i;
        }
        return rows;
    });
    const auto& step = run.market.step;
    const double tick = run.market.tick;
    const auto projected = queue ? queue->projected : run.machine.projected();
    int count = 0;
    const auto emit = [&](const Row& row) {
        ++count;
        const bool more = visit(row);
        run.borrowed.release_pages();
        return more;
    };
    const auto describe = [&](const auto& item) {
        // A close note names the target. The standing order has its own key.
        using Note = Run::Note;
        using Family = PineOrderFamily;
        enum IdSource { NoteId, OrderKey };
        static constexpr auto labels = [] {
            struct Label { Family family; std::string_view prefix; IdSource id = NoteId; };
            std::array<Label, Note::Limit + 1> names{};
            names[Note::Entry] = {Family::Entry, ""};
            names[Note::Order] = {Family::Order, ""};
            names[Note::Close] = {Family::Close, "", OrderKey};
            names[Note::CloseAll] = {Family::CloseAll, "", OrderKey};
            names[Note::Exit] = {Family::ExitLimit, ""};
            names[Note::MarginCall] = {Family::Margin, ""};
            names[Note::Limit] = {Family::Risk, ""};
            return names;
        }();
        const auto& call = run.machine.placement(item);
        const auto& origin = call.origin;
        const auto note = run.notes[call.sender.ref];
        const auto& label = labels[note.kind];
        const std::array<std::string_view, 2> ids{note.id, item.terms.key.letters()};
        Row row;
        row.created_bar = origin.bar;
        row.created_position_side = origin.position_side;
        row.created_position_cycle_seq = origin.position_cycle_seq;
        row.sizing_equity = origin.equity;
        row.sizing_mark = origin.mark;
        row.sizing_price = origin.sizing_price;
        row.requested_units = origin.requested_units;
        row.percent = origin.requested_percent;
        row.frozen_units = origin.frozen_units;
        row.close_only = origin.close_only;
        row.carry = origin.carry;
        row.sizing_fx = origin.rate;
        row.family = label.family;
        if (note.kind == Note::Order) row.wish = run.notes.wish(call.sender.ref, note.request);
        row.prefix = label.prefix;
        row.id = ids[label.id];
        row.comment = note.comment;
        row.group = item.terms.group.name.letters();
        row.group_kind = static_cast<int>(item.terms.group.kind);
        return row;
    };
    const auto request = [&](const auto& item) {
        auto row = describe(item);
        row.from_entry = item.scope.id.letters();
        row.wish = &item.wish;
        // A close can claim a lot too, but only an exit defines prices.
        if (row.family == PineOrderFamily::ExitLimit && !item.legs.empty())
            row.definition = &item.legs;
        // Before a lot supplies a grant, only an absolute request has units.
        if (item.wish.kind() == QuantityIntent::Kind::Units)
            row.units = row.requested_units = item.wish.units();
        else if (item.wish.kind() == QuantityIntent::Kind::Fraction)
            row.percent = item.wish.numerator();
        return row;
    };
    const auto order_row = [&](const Order& order) {
        // A shortfall has no order name until the account issues the call.
        // A balance close in the same queue carries its own reason.
        const bool account = order.margin && order_machine::is_account_call(order.terms);
        Row row = account ? Row{} : describe(order);
        row.buy = order.side == Side::Buy;
        // A limit's close that a round has collected no longer has the mark of the account's orders.
        if (order.margin || row.family == PineOrderFamily::Risk) {
            row.family = PineOrderFamily::Margin;
            if (account) {
                row.comment = order_machine::margin_call_comment;
                row.id = order.terms.lot_id.letters();
            } else {
                // A limit's close keeps the side it was made with.
                row.id = row.comment;
            }
        }
        row.units = book_units(order.steps, step);
        row.armed = order.armed;
        row.place = order.place;
        if (order.close) row.from_entry = order.close->id.letters();
        const auto price = order.working_price();
        Levels levels;
        levels.price[price.kind] = price.level;
        levels.give(row, price.limit);
        if (!order.close && !order.margin) {
            // A market order meets what the turns before it leave, and so does a stop that a round has
            // collected. Any other priced order comes after every market call already in the book.
            const bool in_turn = price.kind == Price::Market
                || (run.machine.in_round() && run.machine.order_at(order.place) != &order);
            const auto before = in_turn ? run.machine.position_at_turn(order) : projected;
            const auto opposite = std::max<Steps>(0, row.buy ? -before : before);
            row.opening = book_units(opposite ? std::max<Steps>(0, order.steps - opposite) : order.steps, step);
            row.partition = run.notes[run.machine.sender(order).ref].partition;
        }
        return emit(row);
    };

    // The prefix has one host row per order. Only a bulk visit uses -1.
    const auto selected = static_cast<std::size_t>(index);
    const auto at = [&](std::size_t i) -> const Order& {
        if (!collected)
            return select_ticket(i, [&](const auto& use) {
                const auto called_one = [&](const Order& order) {
                    if (by_call(order)) use(order);
                };
                std::for_each(orders.begin(), orders.end(), called_one);
                machine.each_collected(called_one);
            });
        const auto next = std::lower_bound(collected->begin(), collected->end(), i,
            [](const Collected& row, std::size_t place) { return row.at < place; });
        if (next != collected->end() && next->at == i) return *next->order;
        return queued(i - static_cast<std::size_t>(next - collected->begin()));
    };
    if (selected < listed) {
        order_row(at(selected));
        return count;
    }
    if (index < 0)
        for (std::size_t i = 0; i < listed; ++i)
            if (!order_row(at(i))) return count;
    // Behind them the close of a limit that has been reached. Nobody knows its units before it is made.
    if (limit && (index < 0 || selected == listed)) {
        Row row;
        row.family = PineOrderFamily::Margin;
        row.buy = run.machine.held() < 0;
        row.id = row.comment = limit;
        if (!emit(row) || index >= 0) return count;
    }

    const auto claim_row = [&](std::size_t owner, std::size_t item, Steps only) {
        if (owner < state.lots.size()) {
            const auto& lot = state.lots[owner];
            const auto& exit = lot.exits[item];
            const auto claim = [&](Steps units) {
                auto row = request(exit);
                row.exit_number = exit.number;
                row.cover_number = exit.cover;
                row.buy = lot.side() == Side::Sell;
                row.units = book_units(units, step);
                row.plan = book_units(exit.plan, step);
                row.basis = book_units(lot.size, step);
                return row;
            };
            // Show the grant once if none of its legs has a place yet.
            // A leg reduced to zero still exists and must not reappear.
            if (exit.work.empty()) return emit(claim(exit.made));
            for (const auto& work : exit.work) {
                if (!work.steps || (only && work.steps != only)) continue;
                auto row = claim(work.steps);
                row.place = work.place;
                const auto& leg = exit.legs[work.leg];
                row.comment = run.texts[run.machine.sender(exit, work).text];
                Levels levels;
                if (leg.from_opening) levels.read(leg, tick);
                levels.price[work.kind] = work.level;
                levels.give(row);
                // The fixed stop and the trail share one place. A dormant
                // trail has a start but need not have a stop price yet.
                if (!levels.price[Price::Limit] && exit.trail.place) {
                    row.activation = exit.trail.start;
                    row.trail_price = exit.trail.price.value_or(Row::absent);
                    row.trail_points = exit.trail.distance.value_or(Row::absent) / tick;
                    row.trail_offset = exit.trail.offset / tick;
                }
                if (!emit(row)) return false;
            }
            return true;
        }
        const auto& cover = state.cover[item];
        auto row = request(cover);
        row.cover_number = cover.number;
        Levels{}.read_definition(cover.legs, tick, row);
        // An absolute start alone is known. When a distance also competes
        // for first reach, only the future lot can settle the comparison.
        if (std::isnan(row.trail_points)) row.activation = row.trail_price;
        return emit(row);
    };
    const auto offset = selected - listed - (limit != nullptr);
    if (const auto* claims = index_claims()) {
        if (index < 0) {
            for (const auto& slot : *claims)
                if (!claim_row(slot.lot, slot.item, slot.units)) break;
        } else if (offset < claims->size()) {
            const auto& slot = (*claims)[offset];
            claim_row(slot.lot, slot.item, slot.units);
        }
    } else {
        std::size_t i = 0;
        visit_claims(machine, [&](auto lot, auto item, auto, auto units) {
            if (index < 0) return claim_row(lot, item, units);
            if (i++ != offset) return true;
            claim_row(lot, item, units);
            return false;
        });
    }
    return count;
}

int OrderLink::pending_orders(const Run::Visitor& visit) const {
    return run_->pending_orders(visit, -1);
}

PineExitLevels OrderLink::definition_prices(const StandingOrder& row) const {
    PineExitLevels prices;
    if (row.definition) Levels{}.read_definition(*row.definition, run_->market.tick, prices);
    return prices;
}

bool OrderLink::pending_order(int index, StandingOrder& row) const {
    if (index < 0) return false;
    const auto copy = [&](const Row& value) {
        row = value;
        return false;
    };
    return run_->pending_orders(std::cref(copy), index) != 0;
}

int OrderLink::Run::pending_orders(const Visitor& visit, int index) const {
    if (!visit) {
        const auto orders = called_orders() + collected_orders() + (close_to_come() != nullptr);
        if (const auto* claims = index_claims()) return static_cast<int>(orders + claims->size());
        auto n = orders;
        visit_claims(machine, [&](auto, auto, auto, auto) { ++n; return true; });
        return static_cast<int>(n);
    }
    // Consecutive prices share a row only while the same units work at both.
    std::optional<Row> pending;
    int count = 0;
    const auto emit = [&](const Row& row) {
        ++count;
        return visit(row);
    };
    const auto collect = [&](const Row& row) {
        if (pending && (pending->exit_number != row.exit_number || pending->units != row.units)) {
            const bool more = emit(*pending);
            pending.reset();
            if (!more) return false;
        }
        if (!row.exit_number) return emit(row);
        if (!pending) {
            pending = row;
        } else {
            const auto merge = [](double& first, double next) {
                if (!std::isnan(next)) first = next;
            };
            merge(pending->limit, row.limit);
            merge(pending->stop, row.stop);
            merge(pending->profit_ticks, row.profit_ticks);
            merge(pending->loss_ticks, row.loss_ticks);
            merge(pending->trail_points, row.trail_points);
            merge(pending->trail_price, row.trail_price);
            merge(pending->trail_offset, row.trail_offset);
            merge(pending->activation, row.activation);
        }
        return true;
    };
    standing_orders(std::cref(collect), index);
    if (pending) emit(*pending);
    return count;
}

} // namespace pineforge::source
