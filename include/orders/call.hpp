// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>

#include <algorithm>
#include <any>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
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

struct Leg {
    om::Price::Kind kind = om::Price::Stop;
    double level = 0;
    bool from_opening = false;
    double offset = 0;
    std::size_t text = 0;

    om::Leg price() const { return {kind, level, from_opening, offset, text}; }
};

// Keep the adapter data in the same object as the broker so a copied
// desk owns its own labels. The broker's State is independently usable.
class Desk : public om::Machine {
    using Ticket = om::Ticket;
    using Price = om::Price;
    using Wish = pineforge::QuantityIntent;
    using Results = std::vector<om::Outcome>;
    using What = om::Outcome::What;
    using Why = om::Outcome::Why;

    struct Placement {
        Sender sender;
        std::any receipt;
    };
    struct Labels {
        Sender sender;
        std::vector<std::size_t> texts;

        std::size_t text(std::size_t leg) const {
            return texts.empty() ? 0 : texts.at(leg);
        }
    };
    struct Bracket {
        Labels labels;
        // Trail and fixed stop compete for the same working stop.
        std::array<Sender, Price::Limit + 1> work{};
    };
    struct Opening {
        Sender sender;
        std::vector<std::string> done;
        std::unordered_map<std::string, Ticket> filled;
    };
    struct Records {
        std::unordered_map<Ticket, Placement> orders;
        std::unordered_map<Ticket, Labels> covers;
        std::unordered_map<Ticket, Bracket> exits;
        std::unordered_map<Ticket, Opening> lots;
    } records_;

    // A collected leg is no longer tied to the lifetime of its exit.
    // Delivery finishes before the next calculation starts.
    std::unordered_map<Ticket, Sender> delivery_;
    std::set<std::pair<std::string, std::size_t>> withdrawals_;
    Labels pending_;
    Sender balance_;

    template<class Map>
    static const typename Map::mapped_type& lookup(const Map& map, Ticket ticket) {
        static const typename Map::mapped_type empty{};
        const auto it = map.find(ticket);
        return it == map.end() ? empty : it->second;
    }

public:
    using om::Machine::Machine;

    struct Snapshot {
        om::State broker;
        Records records;
    };
    Snapshot snapshot() const { return {state(), records_}; }
    void restore(Snapshot saved) {
        om::Machine::restore(std::move(saved.broker));
        records_ = std::move(saved.records);
        delivery_.clear();
        withdrawals_.clear();
        pending_ = {};
        balance_ = {};
    }

    Sender sender(const om::Order& order) const { return lookup(records_.orders, order.place).sender; }
    Sender sender(const om::Lot& lot) const { return lookup(records_.lots, lot.number).sender; }
    Sender sender(const om::Cover& c) const { return lookup(records_.covers, c.number).sender; }
    Sender sender(const om::Exit& x) const { return lookup(records_.exits, x.number).labels.sender; }
    Sender sender(const om::Fill& fill) const { return lookup(delivery_, fill.place); }
    Sender sender(const om::Booked& posting) const { return lookup(delivery_, posting.place); }
    const auto& done(const om::Lot& lot) const { return lookup(records_.lots, lot.number).done; }
    std::size_t leg_text(const om::Cover& c, std::size_t leg) const {
        return lookup(records_.covers, c.number).text(leg);
    }
    std::size_t leg_text(const om::Exit& x, std::size_t leg) const {
        return lookup(records_.exits, x.number).labels.text(leg);
    }
    const Sender& sender(const om::Exit& x, const om::Working& price) const {
        return records_.exits.at(x.number).work.at(price.kind);
    }

    template<class Receipt>
    const Receipt* receipt(const om::Order& order) const noexcept {
        const auto it = records_.orders.find(order.place);
        return it == records_.orders.end() ? nullptr : std::any_cast<Receipt>(&it->second.receipt);
    }
    template<class Receipt>
    Receipt* mutable_receipt(Ticket place) {
        for (const auto& order : orders()) {
            if (order.place != place) continue;
            auto& value = records_.orders[place].receipt;
            if (!value.has_value()) return &value.emplace<Receipt>();
            return std::any_cast<Receipt>(&value);
        }
        return nullptr;
    }

    void start() override;
    Results entry(const Call& call, om::Side side, double units, std::size_t cap, Price price = {},
                  std::optional<om::Steps> room = {}) {
        return entry(call, side, cut(units), cap, price, room);
    }
    Results entry(const Call& call, om::Side side, om::OrderSize size, std::size_t cap, Price price = {},
                  std::optional<om::Steps> room = {}) {
        return send(call, side, size, price, cap, room);
    }
    Results order(const Call& call, om::Side side, double units, Price price = {}) {
        return order(call, side, cut(units), price);
    }
    Results order(const Call& call, om::Side side, om::OrderSize size, Price price = {}) {
        return send(call, side, size, price, {});
    }
    Results offset_holding(const Call& call) {
        const auto position = held();
        const auto side = position > 0 ? om::Side::Sell : om::Side::Buy;
        return issue(call, address(call.key), {{call.terms(), side, std::abs(position), {}, om::Scope{}}});
    }
    Results close(const Call& call, om::Scope scope, Wish wish, bool by_id = false);
    Results exit(const Call& call, om::Scope scope, Wish wish, const std::vector<Leg>& legs);
    Results refuse(const std::string& key);
    Results cancel(const std::string& key);
    Results cancel_all();

    om::Instruction balance_close(const Call& call) {
        balance_ = call.sender();
        return call.terms();
    }
    void account_close(const Call& call) { om::Machine::account_close(balance_close(call)); }

private:
    Address address(const std::string& key) const;
    Ticket cover_ticket(const std::string& key, const om::Scope&) const;
    Targets targets(const Call&, const om::Scope&) const;
    om::Cover bracket(const Call&, om::Scope, Wish, const std::vector<Leg>&);
    Results send(const Call&, om::Side, om::OrderSize, Price, std::optional<std::size_t>,
                 std::optional<om::Steps> room = {});
    Results issue(const Call&, Address, Quote);
    void retire();
    void reserved(Ticket old, Ticket number) override {
        records_.covers.erase(old);
        records_.covers[number] = std::move(pending_);
    }
    void closing_order(Ticket place) override { records_.orders[place].sender = balance_; }
    std::set<Ticket> reduced(const om::Lot& lot, const om::Order& order) override {
        auto& opening = records_.lots[lot.number];
        opening.done.push_back(order.terms.key);
        opening.filled[order.terms.key] = order.place;
        std::set<Ticket> matches;
        for (const auto& x : lot.exits)
            if (x.terms.key == order.terms.key) matches.insert(x.number);
        return matches;
    }
    Ticket general_twin(const om::Order& order) const override {
        return cover_ticket(order.terms.key, {});
    }
    void requeued(Ticket old, Ticket place) override;
    void collected(const om::Exit&, const om::Working&) override;
    void executed(const om::Fill&) override;
    void withdrawn(const om::Cover&, Results&) override;
    void withdrawn(const om::Exit&, Results&) override;
    void attached(Ticket number, Ticket cover) override;
    void priced(Ticket number, const om::Working&) override;
};

inline om::Machine::Address Desk::address(const std::string& key) const {
    for (const auto& order : orders())
        if (!order.margin && order.terms.key == key) return order.place;
    return {};
}

inline Desk::Results Desk::send(const Call& call, om::Side side, om::OrderSize size, Price price,
                               std::optional<std::size_t> cap, std::optional<om::Steps> room) {
    const auto target = address(call.key);
    // Only a new id needs room. A working order already has its place.
    const auto steps = size.clipped(target.place ? std::nullopt : room);
    return issue(call, target, quote(call.terms(), side, steps, price, cap, target));
}

inline Desk::Results Desk::issue(const Call& call, Address target, Quote quoted) {
    withdrawals_.clear();
    auto result = target.place ? amend(target, std::move(quoted)) : place(std::move(quoted));
    const auto& outcome = result.front();
    if (target.place && target.place != outcome.place)
        records_.orders.erase(target.place);
    if (outcome.place && outcome.what != What::Refused && outcome.what != What::Nothing)
        records_.orders[outcome.place].sender = call.sender();
    return result;
}

inline Desk::Results Desk::close(const Call& call, om::Scope scope, Wish wish, bool by_id) {
    if (by_id) {
        const auto ticket = cover_ticket(call.key, scope);
        const auto owners = targets(call, scope);
        auto next = bracket(call, std::move(scope), wish, {{Price::Market, 0, false, 0, call.text}});
        return {close_lots(ticket, std::move(next), owners)};
    }
    return issue(call, address(call.key), closing(call.terms(), std::move(scope), wish));
}

inline om::Ticket Desk::cover_ticket(const std::string& key, const om::Scope& scope) const {
    for (const auto& c : cover()) {
        if (c.terms.key != key || c.scope.id != scope.id || queued(c)) continue;
        return c.number;
    }
    return 0;
}

inline om::Machine::Targets Desk::targets(const Call& call, const om::Scope& scope) const {
    Targets owners;
    for (const auto& lot : lots()) {
        if (!scope.includes(lot.id)) continue;
        const auto& filled = lookup(records_.lots, lot.number).filled;
        const auto spent = filled.find(call.key);
        // Two scopes may have created the same key at birth. A new
        // submission updates only the first reservation on that lot.
        const auto it = std::find_if(lot.exits.begin(), lot.exits.end(),
            [&](const om::Exit& x) { return x.terms.key == call.key; });
        owners.emplace(lot.number, spent != filled.end() ? spent->second
                                 : it == lot.exits.end() ? 0 : it->number);
    }
    return owners;
}

inline om::Cover Desk::bracket(const Call& call, om::Scope scope, Wish wish,
                              const std::vector<Leg>& legs) {
    om::Cover next{call.terms(), std::move(scope), wish, {}};
    pending_ = {call.sender(), {}};
    next.legs.reserve(legs.size());
    pending_.texts.reserve(legs.size());
    for (const auto& leg : legs) {
        next.legs.push_back(leg.price());
        pending_.texts.push_back(leg.text);
    }
    return next;
}

inline Desk::Results Desk::exit(const Call& call, om::Scope scope, Wish wish,
                               const std::vector<Leg>& legs) {
    const auto ticket = cover_ticket(call.key, scope);
    const auto owners = targets(call, scope);
    auto next = bracket(call, std::move(scope), wish, legs);
    return {ticket ? amend(ticket, std::move(next), owners) : protect(std::move(next), owners)};
}

inline Desk::Results Desk::refuse(const std::string& key) {
    const auto ticket = address(key).place;
    auto result = om::Machine::refuse(ticket, key);
    records_.orders.erase(ticket);
    return result;
}

inline Desk::Results Desk::cancel(const std::string& key) {
    std::set<Ticket> tickets;
    for (const auto& order : orders())
        if (!order.margin && order.terms.key == key) tickets.insert(order.place);
    for (const auto& c : cover())
        if (c.terms.key == key && !queued(c)) tickets.insert(c.number);
    for (const auto& lot : lots())
        for (const auto& x : lot.exits)
            if (x.terms.key == key) tickets.insert(x.number);
    withdrawals_.clear();
    auto result = om::Machine::cancel(tickets);
    if (result.empty()) result.push_back({What::Nothing, key, 0, 0, Why::None, state().here});
    retire();
    return result;
}

inline Desk::Results Desk::cancel_all() {
    withdrawals_.clear();
    auto result = om::Machine::cancel_all();
    retire();
    return result;
}

inline void Desk::withdrawn(const om::Cover& c, Results& result) {
    withdrawals_.emplace(c.terms.key, sender(c).ref);
    om::Machine::withdrawn(c, result);
}

inline void Desk::withdrawn(const om::Exit& x, Results& result) {
    if (withdrawals_.emplace(x.terms.key, sender(x).ref).second)
        om::Machine::withdrawn(x, result);
}

inline void Desk::attached(Ticket number, Ticket cover) {
    records_.exits[number].labels = lookup(records_.covers, cover);
}

inline void Desk::priced(Ticket number, const om::Working& leg) {
    auto& bracket = records_.exits.at(number);
    auto& label = bracket.work.at(leg.kind);
    label = bracket.labels.sender;
    label.text = bracket.labels.text(leg.leg);
}

inline void Desk::requeued(Ticket old, Ticket place) {
    // Receipt identity follows the placement, even when arming or
    // reduction gives it a later turn. A replacement starts empty.
    auto node = records_.orders.extract(old);
    if (node.empty()) return;
    node.key() = place;
    records_.orders.insert(std::move(node));
}

inline void Desk::collected(const om::Exit& x, const om::Working& price) {
    const auto& h = sender(x, price);
    delivery_[price.place] = {sender(x).function, h.ref, h.text};
}

inline void Desk::executed(const om::Fill& fill) {
    const auto order = records_.orders.find(fill.place);
    if (order != records_.orders.end()) {
        delivery_[fill.place] = order->second.sender;
        records_.orders.erase(order);
    }
    if (fill.opened) records_.lots[fill.lot].sender = sender(fill);
}

inline void Desk::start() {
    delivery_.clear();
    retire();
    om::Machine::start();
}

inline void Desk::retire() {
    // Tickets are unique. Count the labels still in use before building
    // a set to identify any that were left behind. A margin order, for
    // example, need not have a label.
    const auto visit = [&](auto mark) {
        for (const auto& order : orders()) mark(records_.orders, order.place);
        for (const auto& c : cover()) mark(records_.covers, c.number);
        for (const auto& lot : lots()) {
            mark(records_.lots, lot.number);
            for (const auto& x : lot.exits) mark(records_.exits, x.number);
        }
    };
    std::size_t retained = 0;
    visit([&](const auto& entries, Ticket number) { retained += entries.count(number); });
    if (retained == records_.orders.size() + records_.covers.size()
                  + records_.lots.size() + records_.exits.size()) return;

    std::set<Ticket> live;
    visit([&](const auto&, Ticket number) { live.insert(number); });
    const auto trim = [&](auto& entries) {
        for (auto it = entries.begin(); it != entries.end();) {
            if (live.count(it->first)) ++it;
            else it = entries.erase(it);
        }
    };
    trim(records_.orders);
    trim(records_.lots);
    trim(records_.covers);
    trim(records_.exits);
}

inline om::From close_start(bool immediately, bool closing) {
    return immediately && closing ? om::From::ThisPoint : om::From::NextPoint;
}

struct Settings {
    double step, tick, point_value;
    std::size_t entries = 1;
    SizeKind size_kind = SizeKind::Units;
    double size = 1;
    double share_limit = infinity;
    double factor = 1;
    double digits = none;
    double fee_per_unit = 0;
    double fee_per_order = 0;
    double slippage = 0;  // In ticks.
    bool longs = true, shorts = true;
    double most_units = infinity;
    bool close_by_id = false;
    double unit = 0;  // The price step, 1 / pricescale; 0 = the tick is the price step.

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
        if (limit != infinity) size = std::min(limit, value);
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
    return {};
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
