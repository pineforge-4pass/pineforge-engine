// SPDX-License-Identifier: Apache-2.0
#include "order_link_run.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <optional>

namespace pineforge::source {
namespace {
using order_machine::Cover;
using order_machine::Leg;
using order_machine::Price;
using order_machine::State;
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

    void give(Row& row, double second = Row::absent) const {
        // Only a stop-limit carries a second price. Once armed the
        // machine supplies the remaining limit as the sole level.
        row.limit = price[Price::Limit].value_or(price[Price::StopLimit] ? second : Row::absent);
        row.stop = price[Price::Stop].value_or(price[Price::StopLimit].value_or(Row::absent));
        row.market_units = price[Price::Market] ? row.units : Row::absent;
        row.profit_ticks = ticks[Price::Limit].value_or(Row::absent);
        row.loss_ticks = ticks[Price::Stop].value_or(Row::absent);
        row.trail_points = ticks[Price::Trail].value_or(Row::absent);
        row.trail_price = price[Price::Trail].value_or(Row::absent);
    }
};

void request(Row& row, const Cover& cover) {
    row.from_entry = cover.scope.id;
    row.wish = &cover.wish;
    if (cover.wish.kind() == QuantityIntent::Kind::Fraction)
        row.percent = cover.wish.numerator();
}

// An exit can outlive its cover. Only its own ticket identifies a live request.
const Cover* covering(const State& state, order_machine::Ticket number) {
    for (const auto& cover : state.cover)
        if (cover.number == number) return &cover;
    return nullptr;
}
} // namespace

PineCancellationReceipt* OrderLink::mutable_cancellation(std::uint64_t place) {
    return run_->machine.mutable_receipt<PineCancellationReceipt>(place);
}

double PineExecutionAdapter::fixture_close_logical_units(const SourceId& id) const noexcept {
    const auto* link = pending_view_.link();
    if (!link) return 0.0;
    const auto& run = *link->run_;
    double units = 0.0;
    for (const auto& lot : run.machine.lots())
        if (lot.id == id) units += order_action::step_units(std::abs(lot.steps), run.market.step);
    return units;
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

int PineExecutionAdapter::source_entry_slot_count() const noexcept {
    const auto* link = pending_view_.link();
    const auto slots = link ? link->run_->machine.lots().size() : 0;
    return static_cast<int>(std::min<std::size_t>(slots, std::numeric_limits<int>::max()));
}

int OrderLink::standing_orders(const std::function<bool(const StandingOrder&)>& visit) const {
    using order_action::step_units;
    using order_machine::Order;
    using order_machine::Side;
    using order_machine::Steps;
    using order_machine::Ticket;
    const auto& run = *run_;
    const auto& state = run.machine.state();
    const double step = run.market.step, tick = run.market.tick;
    const auto held = run.machine.held();
    const auto projected = run.machine.projected();
    int count = 0;
    const auto emit = [&](const Row& row) {
        ++count;
        return !visit || visit(row);
    };
    const auto describe = [&](const auto& item) {
        // Decode the source labels once for both readers. The machine's
        // private key for a close is not its public name.
        using Note = Run::Note;
        using Family = PineOrderFamily;
        static constexpr auto labels = [] {
            struct Label { Family family; std::string_view prefix; };
            std::array<Label, Note::Limit + 1> names{};
            names[Note::Entry] = {Family::Entry, ""};
            names[Note::Order] = {Family::Order, ""};
            names[Note::Close] = {Family::Close, "__close__"};
            names[Note::CloseAll] = {Family::CloseAll, "__close__"};
            names[Note::Exit] = {Family::ExitLimit, ""};
            names[Note::MarginCall] = {Family::Margin, ""};
            names[Note::Limit] = {Family::Risk, ""};
            return names;
        }();
        const auto& note = run.notes[run.machine.sender(item).ref];
        Row row;
        row.family = labels[note.kind].family;
        if (note.kind == Note::Order) row.wish = &note.request;
        row.prefix = labels[note.kind].prefix;
        row.id = note.id;
        row.comment = note.comment;
        row.group = item.terms.group.name;
        row.group_kind = static_cast<int>(item.terms.group.kind);
        return row;
    };
    const auto order_row = [&](const Order& order) {
        // A margin call has no script note and takes its side at its turn.
        Row row = order.margin ? Row{} : describe(order);
        if (order.margin) {
            row.family = PineOrderFamily::Margin;
            row.id = kMarginCallLabel;
            row.comment = "Margin call";
        }
        row.buy = order.margin ? held < 0 : order.side == Side::Buy;
        row.units = step_units(order.steps, step);
        row.armed = order.armed;
        row.place = order.place;
        row.cancellation = run.machine.receipt<PineCancellationReceipt>(order);
        if (order.close) row.from_entry = order.close->id;
        const auto price = order.working_price();
        Levels levels;
        levels.price[price.kind] = price.level;
        levels.give(row, price.limit);
        if (!order.close && !order.margin) {
            // Market calls already played into the book. Only a priced
            // order can use that balance without counting its own play.
            const auto before = price.kind == Price::Market ? held : projected;
            const auto opposite = std::max<Steps>(0, row.buy ? -before : before);
            row.opening = step_units(std::max<Steps>(0, order.steps - opposite), step);
            row.partition = run.notes[run.machine.sender(order).ref].partition;
        }
        return emit(row);
    };

    // Arming and group reductions move places in situ. In the usual
    // ordered case walk straight through. Even a reordered book must be
    // readable with allocation disabled, without sorting the machine.
    const auto& orders = state.orders;
    const auto earlier = [](const Order& a, const Order& b) { return a.place < b.place; };
    if (!visit) {
        count = static_cast<int>(orders.size());
    } else if (std::is_sorted(orders.begin(), orders.end(), earlier)) {
        for (const auto& order : orders)
            if (!order_row(order)) return count;
    } else {
        Ticket after = 0;
        for (;;) {
            const Order* next = nullptr;
            for (const auto& order : orders)
                if (order.place > after && (!next || earlier(order, *next))) next = &order;
            if (!next) break;
            if (!order_row(*next)) return count;
            after = next->place;
        }
    }

    for (const auto& lot : state.lots) {
        for (const auto& exit : lot.exits) {
            // Only a declared order has a note, even while waiting for its lot below.
            if (exit.asleep || !run.machine.sender(exit).ref) continue;
            const auto* cover = covering(state, exit.cover);
            const auto claim = [&](Steps units) {
                auto row = describe(exit);
                row.exit_number = exit.number;
                row.from_entry = lot.id;
                if (cover) request(row, *cover);
                row.buy = lot.steps < 0;
                row.units = step_units(units, step);
                row.plan = step_units(exit.plan, step);
                row.basis = step_units(lot.size, step);
                return row;
            };
            // Show the grant once if none of its legs has a place yet.
            // A leg reduced to zero still exists and must not reappear.
            if (exit.work.empty() && exit.made > 0 && !emit(claim(exit.made))) return count;
            for (const auto& work : exit.work) {
                if (!work.steps) continue;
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
                    row.best = exit.trail.best.value_or(Row::absent);
                }
                if (!emit(row)) return count;
            }
        }
    }
    for (const auto& cover : state.cover) {
        if (!cover.waiting || !run.machine.sender(cover).ref) continue;
        auto row = describe(cover);
        request(row, cover);
        Levels levels;
        for (const auto& leg : cover.legs) {
            if (levels.read(leg, tick) && leg.kind == Price::Trail)
                row.trail_offset = leg.offset / tick;
        }
        levels.give(row);
        // An absolute start alone is known. When a distance also competes
        // for first reach, only the future lot can settle the comparison.
        if (std::isnan(row.trail_points)) row.activation = row.trail_price;
        if (!emit(row)) return count;
    }
    return count;
}

int OrderLink::pending_orders(const std::function<bool(const StandingOrder&)>& visit) const {
    // The working prices of an exit are consecutive. Keep the first live
    // price's place, units and labels even if its sibling was reduced.
    std::optional<Row> pending;
    int count = 0;
    const auto emit = [&](const Row& row) {
        ++count;
        return !visit || visit(row);
    };
    const auto collect = [&](const Row& row) {
        if (pending && pending->exit_number != row.exit_number) {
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
    standing_orders(std::cref(collect));
    if (pending) emit(*pending);
    return count;
}

} // namespace pineforge::source
