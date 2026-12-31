// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>

#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pine::orders {
namespace om = pineforge::order_machine;

// Zero is a supplied value, including when it ends a waiting order.
inline constexpr double none = std::numeric_limits<double>::quiet_NaN();
inline constexpr double infinity = std::numeric_limits<double>::infinity();

enum class SizeKind { Units, PercentOfEquity, Cash };
enum Function : std::uint8_t { Entry = 1, Order, Close, Exit };

struct Sender {
    std::uint8_t function = 0;
    std::size_t ref = 0;
    std::size_t text = 0;

    bool operator==(const Sender& other) const {
        return function == other.function && ref == other.ref && text == other.text;
    }
};

struct CallOrigin {
    std::int32_t bar = -1;
    std::int32_t position_side = 0;
    std::int64_t position_cycle_seq = 0;
    double equity = none, mark = none;
    double requested_units = none, frozen_units = none;
    // What an entry asks to open for itself, as the funds have left it at the call. What the limit on the position has
    // taken from it stands in its order (om::Order::spare).
    double granted_units = none;
    double carry = 0;
    bool close_only = false;
    double sizing_price = none; // Last accepted call's sizing price, for observation only.
    double rate = none, requested_percent = none;
};

struct Call {
    std::string key, lot_id;
    std::uint8_t function = 0;
    std::size_t ref = 0;
    om::From from = om::From::NextPoint;
    om::Group group = {};
    std::size_t text = 0;
    std::optional<double> highest = {};

    Sender sender() const { return {function, ref, text}; }
    om::Instruction terms() const {
        if (highest && std::isnan(*highest))
            throw std::invalid_argument("order machine: Call::highest must be a number other than NaN, got "
                                        + std::to_string(*highest));
        return {key, lot_id, from, group, highest, true}; // under one id a script takes from a lot once
    }
};

struct KeepLabel {
    void operator()(Sender&, om::Outcome::Why, double) const {}
};

// Carry the observed price alongside the machine's size only until submission.
struct SizedOrder : om::OrderSize {
    double price;
    SizedOrder(om::OrderSize size, double basis = none) : om::OrderSize(size), price(basis) {}
};

// The leg's client_terms is the text number, also carried by its working price.
using Leg = om::Leg;

// Keep the adapter data in the same object as the broker so a copied
// desk owns its own labels. The broker's State is independently usable.
class Desk : public om::Machine {
    using Ticket = om::Ticket;
    using Price = om::Price;
    using Wish = pineforge::QuantityIntent;
    using Results = om::Outcomes;
    using What = om::Outcome::What;
    using Why = om::Outcome::Why;

    struct PlacedCall {
        Sender sender;
        CallOrigin origin;
    };
    struct Bracket : PlacedCall {
        // Trail and fixed stop compete for the same working stop.
        std::array<Sender, Price::Limit + 1> work{};
    };
    // Labels by the ticket of their owner. Most scripts have only a few orders, covers,
    // exits and lots at a time. The labels of those stand here and are written in place.
    // The table takes the others. A label stays where it was put until its owner ends.
    template<class T>
    class Labels {
        static constexpr std::size_t room = 4;
        static constexpr Ticket nobody = std::numeric_limits<Ticket>::max(); // no such ticket is given
        std::array<Ticket, room> owners_{nobody, nobody, nobody, nobody};
        std::array<T, room> near_{};
        om::storage::Index<T> table_;

        // Where the owner's label stands here, `room` if it doesn't.
        std::size_t place(Ticket owner) const {
            std::size_t at = 0;
            while (at < room && owners_[at] != owner) ++at;
            return at;
        }
    public:
        explicit Labels(const om::storage::Shared& pool) : table_(pool) {}
        // The same labels, those of the table in another pool.
        Labels(const Labels& other, const om::storage::Shared& pool)
            : owners_(other.owners_), near_(other.near_), table_(other.table_, pool) {}

        std::optional<T> find(Ticket owner) const {
            const auto at = place(owner);
            return at < room ? std::optional<T>(near_[at]) : table_.find(owner);
        }
        T at(Ticket owner) const {
            const auto at = place(owner);
            return at < room ? near_[at] : table_.at(owner);
        }
        bool count(Ticket owner) const { return place(owner) < room || table_.count(owner); }
        // Every label, in no order that means anything.
        template<class Visit>
        void each(Visit visit) const {
            for (std::size_t at = 0; at < room; ++at)
                if (owners_[at] != nobody) visit(near_[at]);
            table_.each(visit);
        }
        // Writes on the owner's label, on an empty one if it had none.
        template<class Write>
        void edit(Ticket owner, Write write) {
            auto at = place(owner);
            if (at == room) {
                auto label = table_.find(owner);
                if (!label) at = place(nobody);
                if (at == room) {
                    if (!label) label.emplace();
                    write(*label);
                    table_.set(owner, *label);
                    return;
                }
                owners_[at] = owner;
                near_[at] = T{};
            }
            write(near_[at]);
        }
        void set(Ticket owner, const T& label) { edit(owner, [&](T& old) { old = label; }); }
        // A fresh ticket can take the old one's slot without an erase and another search.
        void replace(Ticket old, Ticket fresh, const T& label) {
            if (old) {
                const auto at = place(old);
                if (at < room) {
                    owners_[at] = fresh;
                    near_[at] = label;
                    return;
                }
                table_.erase(old);
            }
            set(fresh, label);
        }
        void insert(Ticket owner, const T& label = {}) { if (!count(owner)) set(owner, label); }
        void erase(Ticket owner) {
            if (const auto at = place(owner); at < room) owners_[at] = nobody;
            else table_.erase(owner);
        }
        template<class Drop>
        void erase_if(Drop drop) {
            for (auto& owner : owners_)
                if (owner != nobody && drop(owner)) owner = nobody;
            table_.erase_if(drop);
        }
    };
    struct Records {
        explicit Records(const om::storage::Shared& pool)
            : orders(pool), covers(pool), exits(pool), lots(pool) {}
        Labels<PlacedCall> orders, covers;
        Labels<Bracket> exits;
        Labels<Sender> lots; // who opened each
    } records_{order_pool()};

    // A collected leg is no longer tied to the lifetime of its exit.
    // Delivery finishes before the book rests.
    om::storage::Index<Sender> delivery_{order_pool()};
    om::storage::Index<> withdrawals_{order_pool()};
    // What has ended since labels were last retired. A lot's label can
    // still be needed by the account after the lot leaves the book.
    enum class Owner { Order, Exit };
    struct Departure { Ticket number; Owner owner; };
    struct EndedCall { Ticket number; om::Name lots; }; // the id of its lots
    std::vector<Departure, pineforge::detail::Live<Departure>> departed_;
    std::vector<EndedCall, pineforge::detail::Live<EndedCall>> ended_calls_;
    std::vector<Ticket, pineforge::detail::Live<Ticket>> departed_lots_;
    PlacedCall pending_;
    PlacedCall balance_;

    template<template<class> class Map, class T>
    static T lookup(const Map<T>& map, Ticket ticket) {
        return map.find(ticket).value_or(T{});
    }

    // A kept ticket takes the labels and origin of the last call the order took.
    // An exit keeps those of its working prices until they are priced anew.
    template<class T>
    static void record_call(Labels<T>& labels, Ticket ticket, const PlacedCall& call) {
        labels.edit(ticket, [&](PlacedCall& label) { label = call; });
    }

public:
    // What a call has in the list of calls, and an exit of a lot in the list of these exits.
    static constexpr std::size_t call_slot_bytes = om::storage::Index<PlacedCall>::slot_bytes,
                                 exit_slot_bytes = om::storage::Index<Bracket>::slot_bytes;

    template<class... Args>
    Desk(om::Market market, Args&&... args) : om::Machine(market, std::forward<Args>(args)...) {}

    std::function<CallOrigin(Sender, double, double)> call_origin =
        [](Sender, double, double) { return CallOrigin{}; };
    // The last place that an order of another sender has got in this queue, 0 as long as there
    // was none. What a script sends behind it is a batch of its own: between two senders the
    // order of sending decides.
    std::uint64_t batch = 0;
    // A call that is made again (om::Machine::call_anew) has the batch that it had the first time.
    std::optional<std::uint64_t> had_batch;

    // Another sender's order is named by a number. A script's calls name texts, so they find
    // and withdraw no other order, also where a script calls one of its own "5".
    static bool named(const om::Order& order) noexcept {
        return !order.margin && !order.terms.key.number();
    }

    PlacedCall placement(const om::Order& order) const { return lookup(records_.orders, order.place); }
    PlacedCall placement(const om::Cover& c) const { return lookup(records_.covers, c.number); }
    // A call that repeats the last one is noted once, at the cover.
    PlacedCall placement(const om::Exit& x) const {
        const auto call = records_.covers.find(x.cover);
        return call ? *call : lookup(records_.exits, x.number);
    }
    Sender sender(const om::Order& order) const { return placement(order).sender; }
    Sender lot_sender(Ticket ticket) const { return lookup(records_.lots, ticket); }
    Sender sender(const om::Lot& lot) const { return lot_sender(lot.number); }
    Sender sender(const om::Cover& c) const { return placement(c).sender; }
    Sender sender(const om::Exit& x) const { return placement(x).sender; }
    Sender sender(const om::Fill& fill) const { return lookup(delivery_, fill.place); }
    Sender sender(const om::Booked& posting) const { return lookup(delivery_, posting.place); }
    std::size_t leg_text(const om::Cover& c, std::size_t leg) const {
        return c.legs.at(leg).client_terms;
    }
    std::size_t leg_text(const om::Exit& x, std::size_t leg) const {
        return x.legs.at(leg).client_terms;
    }
    Sender sender(const om::Exit& x, const om::Working& price) const {
        return records_.exits.at(x.number).work.at(price.kind);
    }
    // Every sender that an order, a call, an exit, a lot or a fill on its way still names.
    template<class Visit>
    void visit_senders(Visit visit) const {
        records_.orders.each([&](const PlacedCall& call) { visit(call.sender); });
        records_.covers.each([&](const PlacedCall& call) { visit(call.sender); });
        records_.exits.each([&](const Bracket& call) {
            visit(call.sender);
            for (const auto& price : call.work) visit(price);
        });
        records_.lots.each(visit);
        delivery_.each(visit);
    }

    // Journal lookups use the same first non-margin ticket as a call.
    Ticket waiting_place(const std::string& key) { return address(key).place; }
    om::Funding funding = {}; // when the money of an entry or a plain order is asked
    // How many orders and exits have left since the labels were last retired, and
    // the ticket of one of them: zero for an exit.
    std::size_t departed() const noexcept { return departed_.size(); }
    Ticket departed_order(std::size_t at) const {
        return departed_[at].owner == Owner::Order ? departed_[at].number : 0;
    }
    void start() override;
    // Plain units are cut in the unit that the book has for them.
    Results entry(const Call& call, om::Side side, double units, std::size_t cap, Price price = {},
                  std::optional<om::OrderSize> limit = {}) {
        make_room(units);
        return entry(call, side, cut(units), cap, price, limit);
    }
    Results entry(const Call& call, om::Side side, SizedOrder size, std::size_t cap, Price price = {},
                  std::optional<om::OrderSize> limit = {}) {
        return send(call, side, size, price, cap, limit);
    }
    Results order(const Call& call, om::Side side, double units, Price price = {}) {
        make_room(units);
        return order(call, side, cut(units), price);
    }
    Results order(const Call& call, om::Side side, SizedOrder size, Price price = {}) {
        return send(call, side, size, price, {});
    }
    template<class Label = KeepLabel>
    Results send(const Call&, om::Side, SizedOrder, Price, std::optional<std::size_t>,
                 std::optional<om::OrderSize> limit = {}, Label label = {});
    Results close(const Call& call, om::Scope scope, Wish wish, bool by_id = false);
    Results exit(const Call& call, om::Scope scope, Wish wish, om::storage::Held<Leg> legs);
    Results cancel(const std::string& key);
    // The orders with a name, or with `every` those of all senders.
    Results cancel_all(bool every = false);
    // Orders, calls and exits by their numbers. The others of their groups work on.
    Results remove(const om::storage::Index<>& tickets) {
        withdrawals_.clear();
        auto result = remove_selected(tickets);
        end_collected([&](const om::Order& order, Ticket exit) {
            return tickets.count(exit ? exit : order.place) != 0;
        }, result);
        retire_calls();
        return result;
    }

    std::optional<om::Instruction> balance_close(const Call& call) {
        balance_ = {call.sender(), call_origin(call.sender(), none, none)};
        return om::Machine::balance_close(call.terms());
    }

protected:
    // A caller that has already found the working order can pass its ticket
    // straight through. The quote, funding and placement rules are shared.
    template<class Label>
    Results send_at(Address, om::Instruction&&, Sender, om::Side, SizedOrder, Price,
                    std::optional<std::size_t>, std::optional<om::OrderSize>, Label&);
    // Both an owned Call and the link's borrowed exit provide a key,
    // a sender and the instruction to put in the book.
    template<class Words>
    Results exit_from(const Words&, const om::Scope&, Wish, om::storage::Held<Leg>&&);
    // What the script has here, with the labels of all of it.
    struct Stood : om::Machine::Stood {
        template<class T>
        using Rows = std::vector<std::pair<Ticket, T>, pineforge::detail::Live<std::pair<Ticket, T>>>;
        Rows<PlacedCall> order_labels, call_labels;
        Rows<Bracket> exit_labels;
    };
    void note(Stood& stood);
    void put_back(const Stood& stood);
    struct Changes : om::Machine::Changes {
        Stood stood;
        std::vector<PlacedCall, pineforge::detail::Live<PlacedCall>> labels; // one per step
    };
    void begin_changes(Changes& changes) const {
        om::Machine::begin_changes(changes);
        changes.labels.clear();
    }
    void note_all() override { note(static_cast<Changes&>(*changes_).stood); }
    // A call for exits that has come again (om::Machine::Changes::Step), in the words that stand here for it.
    struct SameExit {
        Call call;
        om::Scope scope;
        Wish wish;
        om::storage::Held<Leg> legs;
    };
    // `tell` hears of each step, from the last one to the first, what its call has said.
    template<class Tell>
    void go_back(const Changes& changes, const Tell& tell);
    void start_book() { om::Machine::start(); }
    void retire_calls();
    // The same in a round, where only the labels of what it has collected stay.
    void settle_labels();
    bool has_collected(Ticket place) const;
    template<class StillHeld>
    void retire(StillHeld held);
    void move_rows(const om::storage::Shared& pool) override {
        om::Machine::move_rows(pool);
        om::storage::move_to(records_.orders, pool);
        om::storage::move_to(records_.covers, pool);
        om::storage::move_to(records_.exits, pool);
        om::storage::move_to(records_.lots, pool);
        om::storage::move_to(delivery_, pool);
        om::storage::move_to(withdrawals_, pool);
        om::storage::move_to(first_ticket_, pool);
    }
    // The book notes who opened its own lots. The list of trades can open one alone and says it
    // for that one, while it takes the fill.
    void note_opener(const om::Fill& fill) { records_.lots.set(fill.place, sender(fill)); }
    // Whoever still held a lot after it left the book lets go of it.
    void release_lot(Ticket lot) { departed_lots_.push_back(lot); }

    void requeued(Ticket old, Ticket place) override;
    void executed(const om::Fill&) override;
    void rested() override { delivery_.clear(); }
    std::uint64_t sends_in() const override { return batch; }
    bool limits_bind_orders() const override { return false; }

private:
    std::uint64_t own_batch() const noexcept { return had_batch ? *had_batch : batch; }
    template<class Words>
    om::Instruction instruction(const Words& call) const {
        auto terms = call.terms();
        terms.batch = own_batch();
        return terms;
    }

    // Derived from the queue. Appends preserve the first ticket for each name.
    // As few orders as most scripts have are asked for their names one by one.
    static constexpr std::size_t few_orders = 8;
    om::storage::Index<Ticket> first_ticket_{order_pool()};
    std::size_t indexed_ = 0;
    std::uint64_t indexed_revision_ = 0;
    void removing_order(const om::Order& order) override;
    void ended(const om::Cover& c) override { ended_calls_.push_back({c.number, c.scope.id}); }
    void ended(const om::Exit& x) override { departed_.push_back({x.number, Owner::Exit}); }
    Address address(const std::string& key);
    std::size_t cover_place(const std::string& key, const om::Scope&) const;
    template<class Words>
    om::Cover bracket(const Words&, om::Scope, Wish, om::storage::Held<Leg>);
    Results issue(Sender, Address, Quote&&, double own = none, bool close_only = false,
                  double sizing_price = none, const Wish* close_wish = nullptr, double granted = none);
    void reserved(Ticket old, Ticket number) override {
        records_.covers.replace(old, number, pending_);
    }
    // Once a call was repeated, the label at its cover can be newer than those
    // of its exits. One that outlives the call then takes that label over. It
    // stands on a lot that the call was meant for.
    bool repeats_ = false;
    template<class Ended>
    void keep_labels(const om::Name& id, Ended ended) {
        if (!repeats_ || !exit_count()) return;
        each_named(id, [&](std::size_t, const om::Lot& lot) {
            for (const auto& x : lot.exits)
                if (const auto call = ended(x.cover)) record_call(records_.exits, x.number, *call);
        });
    }
    void replaced(const om::Name& id, Ticket ticket, const PlacedCall& last) {
        if (!ticket || records_.covers.count(ticket)) return;
        keep_labels(id, [&](Ticket cover) { return cover == ticket ? std::optional{last} : std::nullopt; });
    }
    void closing_order(Ticket place) override { record_call(records_.orders, place, balance_); }
    void collected(const om::Exit&, const om::Working&) override;
    void withdrawn(const om::Cover&, Results&) override;
    void withdrawn(const om::Exit&, Results&) override;
    void attached(Ticket number, Ticket cover) override;
    void priced(Ticket number, const om::Working&) override;
};

inline void Desk::removing_order(const om::Order& order) {
    departed_.push_back({order.place, Owner::Order});
    if (indexed_revision_ != order_revision()) return;
    // One key per indexed row proves there are no duplicates or margin
    // rows in that prefix. Otherwise we need the entire queue indexed to
    // locate the next namesake; leave a partial index stale for address().
    const bool distinct = first_ticket_.size() == indexed_;
    if (!distinct && indexed_ != orders().size()) return;
    const om::storage::Key key{0, order.terms.key.letters()};
    const bool first = named(order) && first_ticket_.find(key) == order.place;
    if (first) {
        const auto end = orders().end();
        auto next = distinct ? end : std::find_if(orders().begin(), end,
                                                  [&](const om::Order& row) { return &row == &order; });
        while (next != end && (&*next == &order || !named(*next) || next->terms.key != order.terms.key)) ++next;
        if (next == end) first_ticket_.erase(key);
        else first_ticket_.update(key, next->place);
    }
    // With distinct keys, an unrecognised ticket is in the unindexed suffix.
    if (first || !distinct) --indexed_;
    ++indexed_revision_;
}

inline om::Machine::Address Desk::address(const std::string& key) {
    if (orders().size() <= few_orders) {
        for (const auto& order : orders())
            if (named(order) && order.terms.key == key) return order.place;
        return {};
    }
    if (indexed_revision_ != order_revision()) {
        first_ticket_.clear();
        indexed_ = 0;
        indexed_revision_ = order_revision();
    }
    for (; indexed_ < orders().size(); ++indexed_) {
        const auto& order = orders()[indexed_];
        if (named(order)) first_ticket_.insert({0, order.terms.key.letters()}, order.place);
    }
    return first_ticket_.find({0, key}).value_or(Ticket{});
}

template<class Label>
inline Desk::Results Desk::send(const Call& call, om::Side side, SizedOrder size, Price price,
                               std::optional<std::size_t> cap, std::optional<om::OrderSize> limit, Label label) {
    const auto target = address(call.key);
    return send_at(target, call.terms(), call.sender(), side, size, price, cap, limit, label);
}

template<class Label>
inline Desk::Results Desk::send_at(Address target, om::Instruction&& terms, Sender sender, om::Side side,
                                  SizedOrder size, Price price, std::optional<std::size_t> cap,
                                  std::optional<om::OrderSize> limit, Label& label) {
    terms.batch = own_batch();
    terms.funding = funding;
    // A script's market order is in no group. It keeps the group's name, which
    // tells two calls under one id apart.
    if (price.kind == Price::Market) terms.group.kind = om::Group::None;
    // The size comes counted in 0.00000001, and so does the limit. A larger unit of the book
    // counts both anew. It can't count a size below it.
    make_room(size.units, target.place);
    if (grown()) {
        const auto count = [&](double units) { return om::whole_step_size(units, quantity_step()).steps; };
        const auto steps = count(size.units);
        size.steps = steps == om::Steps{0} && size.steps != steps ? std::nullopt : steps;
        if (limit) limit->steps = count(limit->units);
    }
    auto quoted = quote(std::move(terms), side, size, price, cap, target, limit);
    label(sender, quoted.why, size.units);
    if (quoted.why == Why::UnrepresentableQuantity)
        return place(std::move(quoted), target.place);
    // The entry quote includes the opposite book. Only the funds check
    // can drop a positive opening and still admit that closing amount.
    const auto opposite = cap ? (side == om::Side::Buy ? -projected() : projected()) : 0;
    const bool close_only = opposite > 0 && size.clipped(limit ? limit->steps : std::nullopt) > 0
        && quoted.order.steps == opposite;
    const auto lost = std::min<om::Steps>(0, quoted.order.spare); // to the limit on the position
    const double granted = cap
        ? om::book_units(quoted.order.steps - std::max<om::Steps>(0, opposite) - lost, quantity_step()) : none;
    return issue(sender, target, std::move(quoted), size.units, close_only, size.price, nullptr, granted);
}

inline Desk::Results Desk::issue(Sender sender, Address target, Quote&& quoted, double own, bool close_only,
                                double sizing_price, const Wish* close_wish, double granted) {
    PlacedCall placed{sender, call_origin(sender, own, sizing_price)};
    placed.origin.close_only = close_only;
    placed.origin.granted_units = granted;
    // A FIFO close keeps only its working steps in the queue.
    if (close_wish && close_wish->kind() == Wish::Kind::Units)
        placed.origin.requested_units = close_wish->units();
    if (close_wish && close_wish->kind() == Wish::Kind::Fraction)
        placed.origin.requested_percent = close_wish->numerator();
    withdrawals_.clear();
    const auto written = changes_ ? changes_->orders.size() : 0;
    auto result = target.place ? amend(target, std::move(quoted)) : place(std::move(quoted));
    const auto& outcome = result.front();
    if (changes_ && changes_->orders.size() != written) {
        auto& labels = static_cast<Changes&>(*changes_).labels;
        if (outcome.what == What::Kept && target.place == outcome.place) {
            records_.orders.edit(target.place, [&](PlacedCall& old) {
                labels.push_back(old);
                old = placed;
            });
            return result;
        }
        labels.push_back(lookup(records_.orders, target.place));
    }
    if (target.place && target.place != outcome.place) records_.orders.erase(target.place);
    if (outcome.place && outcome.what != What::Refused && outcome.what != What::Nothing)
        record_call(records_.orders, outcome.place, placed);
    return result;
}

inline Desk::Results Desk::close(const Call& call, om::Scope scope, Wish wish, bool by_id) {
    make_room(0);
    if (by_id) {
        const auto place = cover_place(call.key, scope);
        const auto ticket = place < cover().size() ? cover()[place].number : 0;
        const auto last = lookup(records_.covers, ticket);
        auto next = bracket(call, scope, wish, {{Price::Market, 0, false, 0, call.text}});
        Results result{close_lots(ticket, std::move(next))};
        replaced(scope.id, ticket, last);
        return result;
    }
    return issue(call.sender(), address(call.key), closing(instruction(call), std::move(scope), wish),
                 none, false, none, &wish);
}

inline std::size_t Desk::cover_place(const std::string& key, const om::Scope& scope) const {
    return find_call(scope, [&](const om::Cover& c) {
        return !om::is_account_call(c.terms) && c.terms.key == key && !queued(c);
    });
}

template<class Words>
inline om::Cover Desk::bracket(const Words& call, om::Scope scope, Wish wish,
                              om::storage::Held<Leg> legs) {
    om::Cover next{instruction(call), std::move(scope), wish, std::move(legs)};
    pending_ = {call.sender(), call_origin(call.sender(), none, none)};
    return next;
}

inline Desk::Results Desk::exit(const Call& call, om::Scope scope, Wish wish,
                               om::storage::Held<Leg> legs) {
    return exit_from(call, scope, wish, std::move(legs));
}

template<class Words>
inline Desk::Results Desk::exit_from(const Words& call, const om::Scope& scope, Wish wish,
                                    om::storage::Held<Leg>&& legs) {
    make_room(0);
    const auto place = cover_place(call.key, scope);
    const auto ticket = place < cover().size() ? cover()[place].number : 0;
    const auto last = lookup(records_.covers, ticket);
    auto next = bracket(call, scope, wish, std::move(legs));
    // Another line of the script gives each working price another label.
    if (ticket && last.sender == pending_.sender && place < cover().size() && cover()[place].number == ticket) {
        // A call that changes nothing keeps its turn, among the batches too.
        if (batch) next.terms.batch = cover()[place].terms.batch;
        // One with other prices is a call of the batch that is sent now.
        if (auto same = repeated(ticket, next, next.terms.batch == own_batch(), place)) {
            // The same sender can have a different bar, price and equity on this call.
            if (changes_ && !changes_->whole) static_cast<Changes&>(*changes_).labels.push_back(last);
            repeats_ = true;
            return {std::move(*same)};
        }
        next.terms.batch = own_batch();
    }
    Results result{ticket ? amend(ticket, std::move(next)) : protect(std::move(next))};
    replaced(scope.id, ticket, last);
    return result;
}

inline Desk::Results Desk::cancel(const std::string& key) {
    om::storage::Index<> tickets(call_pool());
    if (address(key).place)
        for (const auto& order : orders())
            if (named(order) && order.terms.key == key) tickets.insert(order.place);
    Targets exits(match_pool());
    // Most scripts cancel an entry. Then no call and no exit has the name.
    if (may_have_exit(key)) {
        // A cancel by id leaves the account's own call.
        for (const auto& c : cover())
            if (!om::is_account_call(c.terms) && c.terms.key == key) tickets.insert(c.number);
        // A cover can lend its ticket to a waiting leg. Select the first
        // reservation on each lot independently, even if its cover has ended.
        const auto asked = exit_count() ? lots().size() : 0;
        count_work(&pineforge::order_action::TradeWork::asked, cover().size() + asked);
        for (std::size_t i = 0; i < asked; ++i) {
            const auto& lot = lots()[i];
            for (const auto& x : lot.exits) {
                if (om::is_account_call(x.terms) || x.terms.key != key) continue;
                exits.insert(lot.number, x.number);
                break;
            }
        }
    }
    withdrawals_.clear();
    auto result = cancel_selected(tickets, &exits);
    end_collected([&](const om::Order& order, Ticket) { return named(order) && order.terms.key == key; }, result);
    if (result.empty()) result.push_back({What::Nothing, key, 0, 0, Why::None, state().here});
    retire_calls();
    return result;
}

inline Desk::Results Desk::cancel_all(bool every) {
    // As long as nobody else has sent an order here, all are the script's.
    const auto other = [](const om::Order& order) { return !order.margin && !named(order); };
    const Stays stays = every || !batch ? Stays{} : Stays(other);
    // note() settles pending departures. Save the labels before marking them for retirement.
    if (!orders().empty()) changes_more();
    for (const auto& order : orders())
        if ((!order.margin || !order.close) && !(stays && stays(order)))
            departed_.push_back({order.place, Owner::Order});
    withdrawals_.clear();
    auto result = om::Machine::cancel_all(stays);
    end_collected([&](const om::Order& order, Ticket) { return !stays || !stays(order); }, result);
    retire_calls();
    return result;
}

inline void Desk::withdrawn(const om::Cover& c, Results& result) {
    withdrawals_.insert({sender(c).ref, c.terms.key.letters()});
    om::Machine::withdrawn(c, result);
}

inline void Desk::withdrawn(const om::Exit& x, Results& result) {
    if (withdrawals_.insert({sender(x).ref, x.terms.key.letters()}))
        om::Machine::withdrawn(x, result);
}

inline void Desk::attached(Ticket number, Ticket cover) {
    record_call(records_.exits, number, lookup(records_.covers, cover));
}

inline void Desk::priced(Ticket number, const om::Working& leg) {
    assert(records_.exits.count(number));
    records_.exits.edit(number, [&](Bracket& bracket) {
        auto& label = bracket.work.at(leg.kind);
        label = bracket.sender;
        label.text = leg.client_terms;
    });
}

inline void Desk::requeued(Ticket old, Ticket place) {
    const auto sender = records_.orders.find(old);
    if (!sender) return;
    records_.orders.erase(old);
    records_.orders.insert(place, *sender);
}

inline void Desk::collected(const om::Exit& x, const om::Working& price) {
    const auto& h = sender(x, price);
    delivery_.set(price.place, {sender(x).function, h.ref, h.text});
}

inline void Desk::executed(const om::Fill& fill) {
    const auto order = records_.orders.find(fill.place);
    if (order) {
        delivery_.set(fill.place, order->sender);
        records_.orders.erase(fill.place);
    }
    if (fill.opened) records_.lots.set(fill.lot, sender(fill));
    for (const auto& cut : fill.taken)
        if (!cut.remaining) departed_lots_.push_back(cut.lot);
}

inline void Desk::start() {
    retire([](Ticket) { return false; });
    start_book();
}

// Whoever ended an order, a cover or a reservation has told its number.
// A cover can lend its ticket to a reservation, so each has its own label.
inline void Desk::retire_calls() {
    // An order that a round has collected has left the queue, and its fill still needs its label.
    if (!in_round()) settle_labels();
}

inline void Desk::settle_labels() {
    count_work(&pineforge::order_action::TradeWork::asked, departed_.size() + ended_calls_.size());
    if (repeats_ && exit_count() && !ended_calls_.empty()) {
        om::storage::Index<> calls(match_pool()), ids(match_pool());
        for (const auto& call : ended_calls_) calls.insert(call.number);
        for (const auto& call : ended_calls_)
            if (call.lots.spell([&](std::string_view id) { return ids.insert({0, id}); }))
                keep_labels(call.lots, [&](Ticket cover) {
                    return calls.count(cover) ? records_.covers.find(cover) : std::nullopt;
                });
    }
    for (const auto& call : ended_calls_) records_.covers.erase(call.number);
    ended_calls_.clear();
    std::size_t kept = 0;
    for (const auto departure : departed_) {
        const auto [number, owner] = departure;
        if (owner == Owner::Exit) records_.exits.erase(number);
        else if (in_round() && has_collected(number)) departed_[kept++] = departure;
        else records_.orders.erase(number);
    }
    departed_.resize(kept);
}

inline bool Desk::has_collected(Ticket place) const {
    bool found = false;
    each_collected([&](const om::Order& order) { found = found || order.place == place; });
    return found;
}

inline void Desk::note(Stood& stood) {
    settle_labels();
    om::Machine::note(stood);
    const auto add = [](auto& rows, Ticket owner, const auto& label) {
        if (label) rows.emplace_back(owner, *label);
    };
    stood.order_labels.clear();
    stood.call_labels.clear();
    stood.exit_labels.clear();
    for (const auto& order : stood.orders) add(stood.order_labels, order.place, records_.orders.find(order.place));
    for (const auto& c : stood.calls) add(stood.call_labels, c.number, records_.covers.find(c.number));
    for (const auto& lot : stood.lots)
        for (const auto& x : lot.exits) add(stood.exit_labels, x.number, records_.exits.find(x.number));
}

inline void Desk::put_back(const Stood& stood) {
    for (const auto& order : orders())
        if (!order.terms.key.number()) records_.orders.erase(order.place);
    for (const auto& c : cover()) records_.covers.erase(c.number);
    for (const auto& lot : lots())
        for (const auto& x : lot.exits) records_.exits.erase(x.number);
    om::Machine::put_back(stood);
    for (const auto& [place, label] : stood.order_labels) records_.orders.set(place, label);
    for (const auto& [number, label] : stood.call_labels) records_.covers.set(number, label);
    for (const auto& [number, label] : stood.exit_labels) records_.exits.set(number, label);
}

template<class Tell>
void Desk::go_back(const Changes& changes, const Tell& tell) {
    // What has ended since then stands again, so nobody takes its label away any more.
    settle_labels();
    if (changes.whole) put_back(changes.stood);
    assert(changes.labels.size() == changes.steps.size());
    for (auto index = changes.steps.size(); index-- > 0;) {
        const auto& step = changes.steps[index];
        if (step.order) {
            take_back(changes, index);
            records_.orders.erase(step.now);
            records_.orders.set(step.before, changes.labels[index]);
            continue;
        }
        const auto standing = std::find_if(cover().begin(), cover().end(),
                                           [&](const om::Cover& c) { return c.number == step.now; });
        assert(standing != cover().end());
        const auto& terms = standing->terms;
        const auto label = lookup(records_.covers, step.now);
        Call call;
        call.key = terms.key.letters();
        call.lot_id = terms.lot_id.letters();
        call.function = label.sender.function;
        call.ref = label.sender.ref;
        call.text = label.sender.text;
        call.from = terms.from;
        call.group = terms.group;
        call.highest = terms.highest;
        tell(index, SameExit{std::move(call), standing->scope, standing->wish, standing->legs});
        take_back(changes, index);
        records_.covers.erase(step.now);
        records_.covers.set(step.before, changes.labels[index]);
    }
    for (const auto ticket : changes.added) records_.orders.erase(ticket);
    gone_back(changes);
}

template<class StillHeld>
inline void Desk::retire(StillHeld held) {
    retire_calls();
    count_work(&pineforge::order_action::TradeWork::asked, departed_lots_.size());
    for (const auto number : departed_lots_)
        if (!held(number)) records_.lots.erase(number);
    departed_lots_.clear();
}

// Keep an absent declaration distinct from an explicit 1e-8. Both use
// the same book unit for lots, limits and reductions.
struct QuantityStep {
    using Step = pineforge::order_action::SizeStep;
    Step declared;

    constexpr QuantityStep(double value = 0) : declared(value) {}
    constexpr QuantityStep(Step value) : declared(value) {}
    operator const Step&() const noexcept {
        static constexpr Step unit{pineforge::order_action::quantity_unit};
        return declared ? declared : unit;
    }
    operator double() const noexcept { return static_cast<const Step&>(*this); }
};

struct Settings {
    QuantityStep step;
    double tick, point_value;
    std::size_t entries = 1;
    SizeKind size_kind = SizeKind::Units;
    double size = 1;
    double factor = 1;
    double digits = none;
    double fee_per_unit = 0;
    double fee_per_order = 0;
    double slippage = 0;  // In ticks.
    bool longs = true, shorts = true;
    double most_units = infinity;
    bool close_by_id = false;
    double unit = 0;  // The price step, 1 / pricescale; 0 = the tick is the price step.
    double margin_long = 0, margin_short = 0;  // Declared percentages.
    om::Group::Kind lowers = om::Group::Reduce;  // What a group is whose members lose units.

    // Only a share of equity reserves commission. A call can
    // replace the declared size, so set every operand on each declaration.
    void declare_size(SizeKind kind, double value, om::Terms::Fee charge = om::Terms::Percent,
                      double fee = 0) noexcept {
        size_kind = kind;
        size = value;
        factor = 1;
        digits = none;
        fee_per_unit = kind == SizeKind::PercentOfEquity && charge == om::Terms::PerUnit ? fee : 0;
        fee_per_order = kind == SizeKind::PercentOfEquity && charge == om::Terms::PerOrder ? fee : 0;
        if (kind != SizeKind::PercentOfEquity) return;
        if (charge == om::Terms::Percent && fee > 0) {
            factor = 1 + fee / 100;
            digits = 10;
        }
    }
};

struct Moment {
    double price;
    double equity;
    double rate = 1;  // Account currency per unit of the symbol's currency.
};

// Entries and plain orders share the same named groups.
inline om::Group oca_group(const std::string& name, int type, om::Group::Kind lowers) {
    if (name.empty()) return {};
    if (type == 1) return {om::Group::Cancel, name};
    if (type == 2) return {lowers, name};
    return {om::Group::None, name}; // joins no group, but tells two calls under one id apart
}

struct OrderCall {
    std::string id;
    om::Side side;
    double qty = none, limit = none, stop = none;
    om::Group group = {};
    std::size_t text = 0;
    std::size_t ref = 0;
};

struct CloseCall {
    std::string entry_id;
    std::size_t number = 0;  // Identifies the call in the script, even when it runs in a loop.
    double qty = none, percent = none;
    bool immediately = false;
    std::size_t text = 0, ref = 0;
};

struct ExitCall {
    std::string id, from_entry;
    double qty = none, percent = none;
    double limit = none, stop = none, trail_price = none;
    double profit = none, loss = none, trail_points = none, trail_offset = none;
    std::string group;
    // Each price shares one number between its comment and alert message.
    std::size_t limit_text = 0, stop_text = 0, trail_text = 0;
    std::size_t ref = 0;
};

// Prices as the script gave them. The machine puts them on the tick.
inline om::Price terms(double limit, double stop) {
    if (std::isnan(stop)) {
        if (std::isnan(limit)) return {};
        return {om::Price::Limit, limit};
    }
    if (std::isnan(limit)) return {om::Price::Stop, stop};
    return {om::Price::StopLimit, stop, limit};
}

} // namespace pine::orders
