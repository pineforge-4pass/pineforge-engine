// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>

#include <algorithm>
#include <any>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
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
    double carry = 0;
    std::uint64_t calculation = 0;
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
        return {key, lot_id, from, group, highest};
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
public:
    struct OwnedUsage {
        std::size_t limit = pineforge::CacheDefaults::DeskWindows{}.desk_owned_bytes;
        std::size_t receipt_bytes = 0;
        std::size_t snapshot_bytes = 0;
        std::size_t peak_bytes = 0;
        std::size_t resident_bytes() const noexcept { return receipt_bytes + snapshot_bytes; }
        // Stable owners contribute pressure but cannot be evicted or refused.
        std::size_t spill_pressure_bytes() const noexcept {
            const auto live = resident_bytes();
            return live > limit ? live - limit : 0;
        }
    };

private:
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
    // Unlike a scratch range, a borrowed object cannot be evicted. Charge
    // before constructing its payload. A copy owns another charge; a move,
    // including a ticket transfer, carries the old one.
    class RunUsage : public OwnedUsage {
    public:
        pineforge::detail::StoreLease lease;
        void account() noexcept {
            lease.resize(pineforge::detail::Store::desk, resident_bytes());
        }
    };
    using Budget = std::shared_ptr<RunUsage>;
    class Charge {
        using Counter = std::size_t OwnedUsage::*;
        Budget budget_;
        Counter counter_ = nullptr;
        std::size_t bytes_ = 0;
    public:
        Charge() = default;
        Charge(const Budget& budget, Counter counter, std::size_t bytes)
            : budget_(budget), counter_(counter), bytes_(bytes) {
            if (!budget_) return;
            (*budget_).*counter_ += bytes;
            budget_->peak_bytes = std::max(budget_->peak_bytes, budget_->resident_bytes());
            budget_->account();
        }
        Charge(const Charge& other) : Charge(other.budget_, other.counter_, other.bytes_) {}
        Charge(Charge&&) noexcept = default;
        Charge& operator=(Charge other) noexcept {
            budget_.swap(other.budget_);
            std::swap(counter_, other.counter_);
            std::swap(bytes_, other.bytes_);
            return *this;
        }
        ~Charge() {
            if (budget_) {
                (*budget_).*counter_ -= bytes_;
                budget_->account();
            }
        }
    };

    struct ReceiptEntry {
        Charge charge;
        std::any value;

        template<class Receipt>
        ReceiptEntry(const Budget& budget, std::in_place_type_t<Receipt>, std::size_t extra)
            : charge(budget, &OwnedUsage::receipt_bytes, cost<Receipt>(extra)),
              value(std::in_place_type<Receipt>) {}

        template<class Receipt>
        static std::size_t cost(std::size_t extra) {
            // A tree node has no retained bucket array after erasure. Allow
            // four words for its links/colour and charge even inline values.
            constexpr auto fixed = sizeof(std::pair<const Ticket, ReceiptEntry>)
                                 + 4 * sizeof(void*) + sizeof(Receipt);
            if (extra > std::numeric_limits<std::size_t>::max() - fixed)
                throw std::length_error("desk receipt size");
            return fixed + extra;
        }
    };

    struct Bracket : PlacedCall {
        // Trail and fixed stop compete for the same working stop.
        std::array<Sender, Price::Limit + 1> work{};
    };
    struct Opening {
        Sender sender;
        std::size_t done = 0;
    };
    struct Records {
        explicit Records(const om::storage::Shared& pool = om::storage::make_pool())
            : orders(pool), covers(pool), exits(pool), lots(pool), done(pool), filled(pool) {}
        om::storage::Index<PlacedCall> orders, covers;
        om::storage::Index<Bracket> exits;
        om::storage::Index<Opening> lots;
        om::storage::Index<om::storage::Text> done;
        om::storage::Index<Ticket> filled;
        // Only an explicitly borrowed client object needs a stable address.
        Budget budget = std::make_shared<RunUsage>();
        std::map<Ticket, ReceiptEntry> receipts;
    } records_{order_pool()};

    // A collected leg is no longer tied to the lifetime of its exit.
    // Delivery finishes before the next calculation starts.
    om::storage::Index<Sender> delivery_{order_pool()};
    om::storage::Index<> withdrawals_{order_pool()};
    // What has ended since labels were last retired. A lot's label can
    // still be needed by the account after the lot leaves the book.
    enum class Owner { Order, Exit };
    struct Departure { Ticket number; Owner owner; };
    struct EndedCall { Ticket number; om::Scope scope; };
    std::vector<Departure, pineforge::detail::Live<Departure>> departed_;
    std::vector<EndedCall, pineforge::detail::Live<EndedCall>> ended_calls_;
    std::vector<Ticket, pineforge::detail::Live<Ticket>> departed_lots_;
    bool restored_ = false; // a saved book keeps labels, not what had ended
    PlacedCall pending_;
    PlacedCall balance_;

    template<class T>
    static T lookup(const om::storage::Index<T>& map, Ticket ticket) {
        return map.find(ticket).value_or(T{});
    }

    // A kept ticket takes the labels and origin of the last call the order took.
    template<class Record>
    static void record_call(om::storage::Index<Record>& records, Ticket ticket,
                            const PlacedCall& call) {
        auto value = lookup(records, ticket);
        value.origin = call.origin;
        value.sender = call.sender;
        records.set(ticket, value);
    }

public:
    using om::Machine::Machine;

    std::function<CallOrigin(Sender, double, double)> call_origin =
        [](Sender, double, double) { return CallOrigin{}; };
    std::uint64_t calculation = 0; // Only while the source callback runs.

    // Copies of the desk, its saved states and any desk restoring one
    // share the same allowance, just as they share the order pool.
    void set_desk_cache_policy(pineforge::CacheDefaults::DeskWindows policy) {
        if (records_.budget->resident_bytes())
            throw std::logic_error("desk budget changed while objects are borrowed");
        records_.budget->limit = policy.desk_owned_bytes;
    }
    OwnedUsage owned_cache_usage() const noexcept { return *records_.budget; }

    struct Snapshot {
    private:
        Charge charge_;

        static std::size_t bytes(const om::State& state) {
            std::size_t total = sizeof(Snapshot);
            const auto add = [&](std::size_t n, std::size_t width = 1) {
                if (n > (std::numeric_limits<std::size_t>::max() - total) / width)
                    throw std::length_error("desk snapshot size");
                total += n * width;
            };
            const auto text = [&](const std::string& s) { add(s.size()); add(1); };
            const auto terms = [&](const om::Instruction& t) {
                text(t.key);
                text(t.lot_id);
                text(t.group.name);
            };
            // The destination copies populated rows, not spare vector
            // capacity. Scratch ranges already count against their pools.
            add(state.orders.size(), sizeof(om::Order));
            for (const auto& order : state.orders) {
                terms(order.terms);
                if (order.close) text(order.close->id);
            }
            add(state.cover.size(), sizeof(om::Cover));
            for (const auto& cover : state.cover) {
                terms(cover.terms);
                text(cover.scope.id);
                add(cover.legs.listed(), sizeof(Leg)); // its exits share them
            }
            add(state.lots.size(), sizeof(om::Lot));
            for (const auto& lot : state.lots) {
                text(lot.id);
                add(lot.exits.size(), sizeof(om::Exit));
                for (const auto& exit : lot.exits) {
                    terms(exit.terms);
                    text(exit.scope.id);
                    add(exit.work.listed(), sizeof(om::Working));
                }
            }
            return total;
        }

    public:
        om::State broker;
        Records records;
        Snapshot() = default;
        Snapshot(const om::State& state, const Records& source)
            : charge_(source.budget, &OwnedUsage::snapshot_bytes, bytes(state)),
              broker(state), records(source) {}
        Snapshot(const Snapshot& other) : Snapshot(other.broker, other.records) {}
        Snapshot(Snapshot&&) noexcept = default;
        Snapshot& operator=(Snapshot&&) noexcept = default;
        Snapshot& operator=(const Snapshot& other) {
            if (this != &other) *this = Snapshot(other);
            return *this;
        }
    };
    Snapshot snapshot() const { return {state(), records_}; }
    void restore(Snapshot saved) {
        om::Machine::restore(std::move(saved.broker));
        records_ = std::move(saved.records);
        delivery_ = om::storage::Index<Sender>(order_pool());
        departed_.clear();
        ended_calls_.clear();
        departed_lots_.clear();
        restored_ = true;
        first_ticket_ = om::storage::Index<Ticket>(order_pool());
        indexed_ = 0;
        withdrawals_ = om::storage::Index<>(order_pool());
        pending_ = {};
        balance_ = {};
    }

    PlacedCall placement(const om::Order& order) const { return lookup(records_.orders, order.place); }
    PlacedCall placement(const om::Cover& c) const { return lookup(records_.covers, c.number); }
    // A call that repeats the last one is noted once, at the cover.
    PlacedCall placement(const om::Exit& x) const {
        const auto call = records_.covers.find(x.cover);
        return call ? *call : lookup(records_.exits, x.number);
    }
    Sender sender(const om::Order& order) const { return placement(order).sender; }
    Sender lot_sender(Ticket ticket) const { return lookup(records_.lots, ticket).sender; }
    Sender sender(const om::Lot& lot) const { return lot_sender(lot.number); }
    Sender sender(const om::Cover& c) const { return placement(c).sender; }
    Sender sender(const om::Exit& x) const { return placement(x).sender; }
    Sender sender(const om::Fill& fill) const { return lookup(delivery_, fill.place); }
    Sender sender(const om::Booked& posting) const { return lookup(delivery_, posting.place); }
    struct Spent {
        const Records& records;
        Ticket lot;
        std::size_t length;
        using Iterator = om::storage::Reader<Spent, std::string>;
        std::size_t size() const { return length; }
        bool empty() const { return !size(); }
        std::string operator[](std::size_t i) const {
            return records.done.pool()->load(records.done.at({lot, i}));
        }
        Iterator begin() const { return {this, 0}; }
        Iterator end() const { return {this, length}; }
        bool operator==(const std::vector<std::string>& keys) const {
            return keys.size() == size() && std::equal(begin(), end(), keys.begin());
        }
    };
    Spent done(const om::Lot& lot) const {
        return {records_, lot.number, lookup(records_.lots, lot.number).done};
    }
    std::size_t leg_text(const om::Cover& c, std::size_t leg) const {
        return c.legs.at(leg).client_terms;
    }
    std::size_t leg_text(const om::Exit& x, std::size_t leg) const {
        return x.legs.at(leg).client_terms;
    }
    Sender sender(const om::Exit& x, const om::Working& price) const {
        return records_.exits.at(x.number).work.at(price.kind);
    }

    template<class Receipt>
    const Receipt* receipt(const om::Order& order) const noexcept {
        const auto it = records_.receipts.find(order.place);
        return it == records_.receipts.end() ? nullptr : std::any_cast<Receipt>(&it->second.value);
    }
    template<class Receipt>
    Receipt* mutable_receipt(Ticket place) {
        return mutable_receipt<Receipt>(place, 0);
    }
    // A host with indirect storage reserves its maximum extra payload on
    // the first borrow. Repeated borrows neither allocate nor reprice it.
    template<class Receipt>
    Receipt* mutable_receipt(Ticket place, std::size_t extra_bytes) {
        for (const auto& order : orders()) {
            if (order.place != place) continue;
            const auto [it, added] = records_.receipts.try_emplace(
                place, records_.budget, std::in_place_type<Receipt>, extra_bytes);
            if (added) {
                try { records_.orders.insert(place); }
                catch (...) { records_.receipts.erase(it); throw; }
            }
            return std::any_cast<Receipt>(&it->second.value);
        }
        return nullptr;
    }

    // Journal lookups use the same first non-margin ticket as a call.
    Ticket waiting_place(const std::string& key) { return address(key).place; }
    // How many orders and exits have left since the labels were last retired, and
    // the ticket of one of them: zero for an exit.
    std::size_t departed() const noexcept { return departed_.size(); }
    Ticket departed_order(std::size_t at) const {
        return departed_[at].owner == Owner::Order ? departed_[at].number : 0;
    }
    void start() override;
    Results entry(const Call& call, om::Side side, double units, std::size_t cap, Price price = {},
                  std::optional<om::OrderSize> limit = {}) {
        return entry(call, side, cut(units), cap, price, limit);
    }
    Results entry(const Call& call, om::Side side, SizedOrder size, std::size_t cap, Price price = {},
                  std::optional<om::OrderSize> limit = {}) {
        return send(call, side, size, price, cap, limit);
    }
    Results order(const Call& call, om::Side side, double units, Price price = {}) {
        return order(call, side, cut(units), price);
    }
    Results order(const Call& call, om::Side side, SizedOrder size, Price price = {}) {
        return send(call, side, size, price, {});
    }
    template<class Label = KeepLabel>
    Results send(const Call&, om::Side, SizedOrder, Price, std::optional<std::size_t>,
                 std::optional<om::OrderSize> limit = {}, Label label = {});
    Results offset_holding(const Call& call) {
        const auto position = held();
        const auto side = position > 0 ? om::Side::Sell : om::Side::Buy;
        return issue(call.sender(), address(call.key), {{call.terms(), side, std::abs(position), {}, om::Scope{}}});
    }
    Results close(const Call& call, om::Scope scope, Wish wish, bool by_id = false);
    Results exit(const Call& call, om::Scope scope, Wish wish, std::vector<Leg> legs);
    Results refuse(const std::string& key);
    Results cancel(const std::string& key);
    Results cancel_all();

    std::optional<om::Instruction> balance_close(const Call& call) {
        balance_ = {call.sender(), call_origin(call.sender(), none, none)};
        return om::Machine::balance_close(call.terms());
    }
    void account_close(const Call& call) {
        if (auto terms = balance_close(call)) om::Machine::account_close(std::move(*terms));
    }

protected:
    void start_book() {
        delivery_.clear();
        om::Machine::start();
    }
    void retire_calls();
    template<class StillHeld>
    void retire(StillHeld held);
    // Whoever still held a lot after it left the book lets go of it.
    void release_lot(Ticket lot) { departed_lots_.push_back(lot); }

    template<class Map>
    static void move_placement(Map& records, Ticket old, Ticket place) {
        if (auto node = records.extract(old)) {
            node.key() = place;
            records.insert(std::move(node));
        }
    }
    void requeued(Ticket old, Ticket place) override;
    // A chosen start that counts to zero ticks runs from the call with a best of zero.
    std::optional<double> trail_best_at_call(double start) const override {
        if (start == 0) return 0.0;
        return std::nullopt;
    }

private:
    // Derived from the queue. Appends preserve the first ticket for each name.
    om::storage::Index<Ticket> first_ticket_{order_pool()};
    std::size_t indexed_ = 0;
    std::uint64_t indexed_revision_ = 0;
    void removing_order(const om::Order& order) override;
    void ended(const om::Cover& c) override { ended_calls_.push_back({c.number, c.scope}); }
    void ended(const om::Exit& x) override { departed_.push_back({x.number, Owner::Exit}); }
    Address address(const std::string& key);
    Ticket cover_ticket(const std::string& key, const om::Scope&) const;
    Targets targets(const Call&, const om::Scope&) const;
    om::Cover bracket(const Call&, om::Scope, Wish, std::vector<Leg>);
    Results issue(Sender, Address, Quote, double own = none, bool close_only = false,
                  double sizing_price = none, const Wish* close_wish = nullptr);
    void reserved(Ticket old, Ticket number) override {
        if (old != number) records_.covers.erase(old);
        records_.covers.set(number, pending_);
    }
    // An exit that outlives the call at its cover keeps the label itself. It
    // stands on a lot of that call's scope.
    template<class Ended>
    void keep_labels(const om::Scope& scope, Ended ended) {
        each_lot(scope, [&](std::size_t, const om::Lot& lot) {
            for (const auto& x : lot.exits)
                if (const auto call = ended(x.cover)) record_call(records_.exits, x.number, *call);
        });
    }
    void replaced(const om::Scope& scope, Ticket ticket, const PlacedCall& last) {
        if (!ticket || records_.covers.count(ticket)) return;
        keep_labels(scope, [&](Ticket cover) { return cover == ticket ? std::optional{last} : std::nullopt; });
    }
    void closing_order(Ticket place) override { record_call(records_.orders, place, balance_); }
    om::storage::Index<> reduced(const om::Lot& lot, const om::Order& order) override {
        auto opening = lookup(records_.lots, lot.number);
        records_.done.set({lot.number, opening.done++}, records_.done.pool()->save(order.terms.key));
        records_.lots.set(lot.number, opening);
        records_.filled.set({lot.number, order.terms.key}, order.place);
        om::storage::Index<> matches(match_pool()); // The account's calls have no key. Each has its number in lot_id.
        for (const auto& x : lot.exits) if (x.terms.key == order.terms.key
            && (!om::is_account_call(x.terms) || x.terms.lot_id == order.terms.lot_id)) matches.insert(x.number);
        return matches;
    }
    Ticket cover_to_end(const om::Order& order, const om::Fill& fill) const override {
        // Only a price first made by a named call ends the unnamed one, when it has
        // filled and no lot of that name is open, whichever order closed the last.
        if (!fill.owner || !order.close || order.close->id.empty()) return 0;
        const auto twin = cover_ticket(order.terms.key, {});
        if (twin && std::none_of(lots().begin(), lots().end(),
                                 [&](const om::Lot& lot) { return lot.id == order.close->id; }))
            return twin;
        return 0;
    }
    void collected(const om::Exit&, const om::Working&) override;
    void executed(const om::Fill&) override;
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
    const om::storage::Key key{0, order.terms.key};
    const bool first = !order.margin && first_ticket_.find(key) == order.place;
    if (first) {
        const auto* end = orders().data() + orders().size();
        const auto* next = distinct ? end : &order + 1;
        while (next != end && (next->margin || next->terms.key != order.terms.key)) ++next;
        if (next == end) first_ticket_.erase(key);
        else first_ticket_.update(key, next->place);
    }
    // With distinct keys, an unrecognised ticket is in the unindexed suffix.
    if (first || !distinct) --indexed_;
    ++indexed_revision_;
}

inline om::Machine::Address Desk::address(const std::string& key) {
    if (indexed_revision_ != order_revision()) {
        first_ticket_.clear();
        indexed_ = 0;
        indexed_revision_ = order_revision();
    }
    if (orders().empty()) return {};
    if (orders().size() == 1) {
        const auto& order = orders().front();
        return !order.margin && order.terms.key == key ? order.place : Ticket{};
    }
    for (; indexed_ < orders().size(); ++indexed_) {
        const auto& order = orders()[indexed_];
        if (!order.margin) first_ticket_.insert({0, order.terms.key}, order.place);
    }
    return first_ticket_.find({0, key}).value_or(Ticket{});
}

template<class Label>
inline Desk::Results Desk::send(const Call& call, om::Side side, SizedOrder size, Price price,
                               std::optional<std::size_t> cap, std::optional<om::OrderSize> limit, Label label) {
    const auto target = address(call.key);
    auto quoted = quote(call.terms(), side, size, price, cap, target, limit);
    auto sender = call.sender();
    label(sender, quoted.why, size.units);
    if (quoted.why == Why::UnrepresentableQuantity)
        return place(std::move(quoted), target.place);
    // The entry quote includes the opposite book. Only the funds check
    // can drop a positive opening and still admit that closing amount.
    const auto opposite = cap ? (side == om::Side::Buy ? -projected() : projected()) : 0;
    const bool close_only = opposite > 0 && size.clipped(limit ? limit->steps : std::nullopt) > 0
        && quoted.order.steps == opposite;
    return issue(sender, target, std::move(quoted), size.units, close_only, size.price);
}

inline Desk::Results Desk::issue(Sender sender, Address target, Quote quoted,
                                double own, bool close_only, double sizing_price, const Wish* close_wish) {
    PlacedCall placed{sender, call_origin(sender, own, sizing_price)};
    placed.origin.close_only = close_only;
    // A FIFO close keeps only its working steps in the queue.
    if (close_wish && close_wish->kind() == Wish::Kind::Units)
        placed.origin.requested_units = close_wish->units();
    if (close_wish && close_wish->kind() == Wish::Kind::Fraction)
        placed.origin.requested_percent = close_wish->numerator();
    withdrawals_.clear();
    auto result = target.place ? amend(target, std::move(quoted)) : place(std::move(quoted));
    const auto& outcome = result.front();
    if (target.place && target.place != outcome.place) {
        records_.orders.erase(target.place);
        records_.receipts.erase(target.place);
    }
    if (outcome.place && outcome.what != What::Refused && outcome.what != What::Nothing)
        record_call(records_.orders, outcome.place, placed);
    return result;
}

inline Desk::Results Desk::close(const Call& call, om::Scope scope, Wish wish, bool by_id) {
    if (by_id) {
        const auto ticket = cover_ticket(call.key, scope);
        const auto last = lookup(records_.covers, ticket);
        const auto owners = targets(call, scope);
        auto next = bracket(call, scope, wish, {{Price::Market, 0, false, 0, call.text}});
        Results result{close_lots(ticket, std::move(next), owners)};
        replaced(scope, ticket, last);
        return result;
    }
    return issue(call.sender(), address(call.key), closing(call.terms(), std::move(scope), wish),
                 none, false, none, &wish);
}

inline om::Ticket Desk::cover_ticket(const std::string& key, const om::Scope& scope) const {
    const auto place = find_call(scope, [&](const om::Cover& c) { return c.terms.key == key && !queued(c); });
    return place < cover().size() ? cover()[place].number : 0;
}

inline om::Machine::Targets Desk::targets(const Call& call, const om::Scope& scope) const {
    Targets owners(match_pool());
    each_lot(scope, [&](std::size_t, const om::Lot& lot) {
        const auto spent = records_.filled.find({lot.number, call.key});
        // Two scopes may have created the same key at birth. A new
        // submission updates only the first reservation on that lot.
        const auto it = std::find_if(lot.exits.begin(), lot.exits.end(),
            [&](const om::Exit& x) { return x.terms.key == call.key; });
        owners.insert(lot.number, spent.value_or(it == lot.exits.end() ? 0 : it->number));
    });
    return owners;
}

inline om::Cover Desk::bracket(const Call& call, om::Scope scope, Wish wish,
                              std::vector<Leg> legs) {
    om::Cover next{call.terms(), std::move(scope), wish, std::move(legs)};
    pending_ = {call.sender(), call_origin(call.sender(), none, none)};
    return next;
}

inline Desk::Results Desk::exit(const Call& call, om::Scope scope, Wish wish,
                               std::vector<Leg> legs) {
    const auto ticket = cover_ticket(call.key, scope);
    const auto last = lookup(records_.covers, ticket);
    auto next = bracket(call, scope, wish, std::move(legs));
    const auto used_up = [&](const om::Lot& lot) { return records_.filled.count({lot.number, call.key}); };
    // Another line of the script gives each working price another label.
    if (last.sender == pending_.sender)
        if (auto same = repeated(ticket, next, used_up)) return {std::move(*same)};
    const auto owners = targets(call, scope);
    Results result{ticket ? amend(ticket, std::move(next), owners) : protect(std::move(next), owners)};
    replaced(scope, ticket, last);
    return result;
}

inline Desk::Results Desk::refuse(const std::string& key) {
    const auto ticket = address(key).place;
    auto result = om::Machine::refuse(ticket, key);
    records_.orders.erase(ticket);
    records_.receipts.erase(ticket);
    return result;
}

inline Desk::Results Desk::cancel(const std::string& key) {
    om::storage::Index<> tickets(match_pool());
    if (address(key).place)
        for (const auto& order : orders())
            if (!order.margin && order.terms.key == key) tickets.insert(order.place);
    // A cancel by id leaves the account's own call.
    for (const auto& c : cover())
        if (!om::is_account_call(c.terms) && c.terms.key == key) tickets.insert(c.number);
    // A cover can lend its ticket to a waiting leg. Select the first
    // reservation on each lot independently, even if its cover has ended.
    Targets exits(match_pool());
    const auto asked = exit_count() ? lots().size() : 0;
    count_work(&pineforge::order_action::TradeWork::asked, asked);
    for (std::size_t i = 0; i < asked; ++i) {
        const auto& lot = lots()[i];
        for (const auto& x : lot.exits) {
            if (om::is_account_call(x.terms) || x.terms.key != key) continue;
            exits.insert(lot.number, x.number);
            break;
        }
    }
    withdrawals_.clear();
    auto result = cancel_selected(tickets, &exits);
    if (result.empty()) result.push_back({What::Nothing, key, 0, 0, Why::None, state().here});
    retire_calls();
    return result;
}

inline Desk::Results Desk::cancel_all() {
    for (const auto& order : orders())
        if (!order.margin || !order.close) departed_.push_back({order.place, Owner::Order});
    withdrawals_.clear();
    auto result = om::Machine::cancel_all();
    retire_calls();
    return result;
}

inline void Desk::withdrawn(const om::Cover& c, Results& result) {
    withdrawals_.insert({sender(c).ref, c.terms.key});
    om::Machine::withdrawn(c, result);
}

inline void Desk::withdrawn(const om::Exit& x, Results& result) {
    if (withdrawals_.insert({sender(x).ref, x.terms.key}))
        om::Machine::withdrawn(x, result);
}

inline void Desk::attached(Ticket number, Ticket cover) {
    record_call(records_.exits, number, lookup(records_.covers, cover));
}

inline void Desk::priced(Ticket number, const om::Working& leg) {
    auto bracket = records_.exits.at(number);
    auto& label = bracket.work.at(leg.kind);
    label = bracket.sender;
    label.text = leg.client_terms;
    records_.exits.set(number, bracket);
}

inline void Desk::requeued(Ticket old, Ticket place) {
    // Receipt identity follows the placement, even when arming or
    // reduction gives it a later turn. A replacement starts empty.
    const auto sender = records_.orders.find(old);
    if (!sender) return;
    records_.orders.erase(old);
    records_.orders.insert(place, *sender);
    move_placement(records_.receipts, old, place);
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
        records_.receipts.erase(fill.place);
    }
    if (fill.opened) records_.lots.set(fill.lot, {sender(fill)});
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
    count_work(&pineforge::order_action::TradeWork::asked, departed_.size() + ended_calls_.size());
    if (!ended_calls_.empty()) {
        om::storage::Index<> calls(match_pool()), names(match_pool());
        for (const auto& call : ended_calls_) calls.insert(call.number);
        for (const auto& call : ended_calls_)
            if (names.insert({0, call.scope.id}))
                keep_labels(call.scope, [&](Ticket cover) {
                    return calls.count(cover) ? records_.covers.find(cover) : std::nullopt;
                });
        for (const auto& call : ended_calls_) records_.covers.erase(call.number);
        ended_calls_.clear();
    }
    for (const auto [number, owner] : departed_) {
        if (owner == Owner::Exit) records_.exits.erase(number);
        else {
            records_.orders.erase(number);
            records_.receipts.erase(number);
        }
    }
    departed_.clear();
}

template<class StillHeld>
inline void Desk::retire(StillHeld held) {
    retire_calls();
    count_work(&pineforge::order_action::TradeWork::asked, departed_lots_.size());
    for (const auto number : departed_lots_) {
        const auto lot = records_.lots.find(number);
        if (!lot) continue;
        for (std::size_t i = 0; i < lot->done; ++i) {
            const om::storage::Key key{number, i};
            const auto text = records_.done.find(key);
            if (!text) continue;
            records_.filled.erase({number, records_.done.pool()->load(*text)});
            records_.done.erase(key);
        }
        if (!held(number)) records_.lots.erase(number);
    }
    departed_lots_.clear();
    if (!std::exchange(restored_, false)) return;

    // Only a restored book can hold a label that nobody gave up here.
    if (auto* work = pineforge::order_action::TradeWork::active) ++work->label_walks;
    om::storage::Index<> live(match_pool());
    for (const auto& order : orders()) live.insert(order.place);
    for (const auto& c : cover()) live.insert(c.number);
    for (const auto& lot : lots()) {
        live.insert(lot.number);
        for (const auto& x : lot.exits) live.insert(x.number);
    }
    const auto retired = [&](Ticket number) { return !live.count(number); };
    keep_labels({}, [&](Ticket cover) { return retired(cover) ? records_.covers.find(cover) : std::nullopt; });
    records_.orders.erase_if(retired);
    // FIFO can still need the opening sender after the physical lot is gone.
    records_.lots.erase_if([&](Ticket number) { return retired(number) && !held(number); });
    records_.covers.erase_if(retired);
    records_.exits.erase_if(retired);
    records_.done.erase_if(retired);
    records_.filled.erase_if(retired);
    for (auto it = records_.receipts.begin(); it != records_.receipts.end();) {
        if (retired(it->first)) it = records_.receipts.erase(it);
        else ++it;
    }
}

inline om::From close_start(bool immediately, bool closing) {
    return immediately && closing ? om::From::ThisPoint : om::From::NextPoint;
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
    double share_limit = infinity;  // Declaration only; sizing uses the current margins.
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

    // Only a share of equity reserves commission. A call can
    // replace the declared size, so set every operand on each declaration.
    void declare_size(SizeKind kind, double value, om::Terms::Fee charge = om::Terms::Percent,
                      double fee = 0, double limit = infinity) noexcept {
        size_kind = kind;
        size = value;
        share_limit = limit;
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
    bool bar_closing;
};

// Entries and plain orders share the same named groups.
inline om::Group oca_group(const std::string& name, int type) {
    if (name.empty()) return {};
    if (type == 1) return {om::Group::Cancel, name};
    if (type == 2) return {om::Group::Reduce, name};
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
