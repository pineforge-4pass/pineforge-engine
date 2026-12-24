// SPDX-License-Identifier: Apache-2.0
// An order can keep its prices as they were sent (Instruction::as_sent), beside orders that count in
// whole ticks. A level of it between two ticks works from there on, and what it pays goes on no
// tick. The way halts at such a level for these orders alone. The others have their turn at the
// next tick.
//
// Derived, not measured: made-up prices, a tick of 1 and a slippage of one tick. A row is written
// for a buyer, in ticks from 100, and played a second time for a seller with the prices mirrored
// there.
#include <pineforge/order_run.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace om = pineforge::order_machine;
using om::Price;
using om::Side;
using Trades = std::vector<std::pair<std::string, double>>; // who, and the price in ticks from 100

struct Program final : om::Host {
    struct Desk : om::Machine {
        using Machine::Machine;
        using Machine::place_price;
    };
    const int side; // 1 for the buyer, -1 for the seller
    Desk machine;
    om::Run run;
    Trades trades;
    std::function<void(Program&)> after_own; // behind the first fill of the order `own`
    std::uint64_t calls = 0;

    Program(int way, double price_step)
        : side(way), machine({1, 1, 1, 0, price_step}), run(machine, {}, *this, true) { machine.start(); }

    double at(double ticks) const { return 100 + side * ticks; }

    // Every order is a batch of its own, so the one sent first has the first turn.
    om::Instruction words(const char* name, bool as_sent) {
        om::Instruction terms{name, name};
        terms.batch = terms.call = ++calls;
        terms.as_sent = as_sent;
        return terms;
    }
    void send(const char* name, int units, Price price, bool as_sent) {
        if (price.kind != Price::Market) price.level = at(price.level);
        if (price.kind == Price::StopLimit) price.limit = at(price.limit);
        machine.place_price(words(name, as_sent), units * side > 0 ? Side::Buy : Side::Sell, price, std::abs(units));
    }
    // One order that keeps its prices, and one that doesn't.
    void send_both(int units, const Price& price) {
        send("own", units, price, true);
        send("other", units, price, false);
    }
    // The same with a trail. That can only close, so there is a lot for it: two units from an open
    // at 0. Each of the two orders closes one of them.
    void trail_both(double start, double distance) {
        send("lot", 2, {}, false);
        run.open(at(0));
        trades.clear();
        machine.start();
        for (const bool as_sent : {true, false})
            machine.place_price(words(as_sent ? "own" : "other", as_sent), side > 0 ? Side::Sell : Side::Buy,
                                {Price::Trail, at(start), distance}, 1, om::Scope{});
    }

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const om::Fill& fill) override {
        const auto name = fill.terms.key.text();
        trades.push_back({name, side * (fill.price - 100)});
        if (name == "own") if (const auto then = std::exchange(after_own, {})) then(*this);
    }
};

struct Row {
    const char* name;
    void (*play)(Program&);
    Trades expected;
    double price_step = 0; // of a symbol whose tick is several of them
};

const Row rows[] = {
    // The other one stands on 3. Both pay a tick more.
    {"a stop", [](Program& p) {
        p.send_both(1, {Price::Stop, 2.4});
        p.run.open(p.at(0));
        p.run.move(p.at(5));
    }, {{"own", 3.4}, {"other", 4}}},
    {"a limit", [](Program& p) {
        p.send_both(-1, {Price::Limit, 2.4});
        p.run.open(p.at(0));
        p.run.move(p.at(5));
    }, {{"own", 2.4}, {"other", 3}}},
    // Four price steps are a tick. Only the other one stays on its tick.
    {"a limit where a tick is several price steps", [](Program& p) {
        p.send_both(-1, {Price::Limit, 2.25});
        p.run.open(p.at(0));
        p.run.move(p.at(5));
    }, {{"own", 2.25}, {"other", 3}}, 0.25},
    // The limits are met on the way back, at 1.6 and at 1.
    {"a stop-limit", [](Program& p) {
        p.send_both(1, {Price::StopLimit, 2.4, 1.6});
        p.run.open(p.at(0));
        p.run.move(p.at(5));
        p.run.move(p.at(0));
    }, {{"own", 1.6}, {"other", 1}}},
    // Behind a best price of 5 their stops stand at 3.5 and at 3.
    {"a trail", [](Program& p) {
        p.trail_both(2.4, 1.5);
        p.run.move(p.at(5));
        p.run.move(p.at(0));
    }, {{"own", 2.5}, {"other", 2}}},
    // Its stop is its best price. A price there meets the other one, which sells where it starts.
    // This one waits for a price beyond and sells where the way turns.
    {"a trail without a distance", [](Program& p) {
        p.trail_both(1, 0);
        p.run.move(p.at(5));
        p.run.move(p.at(0));
    }, {{"other", 0}, {"own", 4}}},
    // An opening and a print that lie between two ticks. The other one takes the nearest tick.
    {"at market", [](Program& p) {
        p.send_both(1, {});
        p.run.open(p.at(0.4));
    }, {{"own", 1.4}, {"other", 1}}},
    {"a stop behind a print", [](Program& p) {
        p.send_both(1, {Price::Stop, 2.4});
        p.run.print(p.at(0), true);
        p.run.print(p.at(2.6));
    }, {{"own", 3.6}, {"other", 4}}},
    // A price past the level of `late` as it is sent. Its turn is at 3, the next tick.
    {"an order that such a fill brings", [](Program& p) {
        p.send("own", 1, {Price::Stop, 2.4}, true);
        p.after_own = [](Program& now) { now.send("late", 1, {Price::Stop, 1}, false); };
        p.run.open(p.at(0));
        p.run.move(p.at(5));
    }, {{"own", 3.4}, {"late", 4}}},
};

bool same(const Trades& got, const Trades& expected) {
    if (got.size() != expected.size()) return false;
    for (std::size_t i = 0; i < got.size(); ++i)
        if (got[i].first != expected[i].first || std::abs(got[i].second - expected[i].second) > 1e-9) return false;
    return true;
}
} // namespace

int main() {
    int failures = 0;
    for (const int side : {1, -1})
        for (const auto& row : rows) {
            Program p(side, row.price_step);
            row.play(p);
            if (same(p.trades, row.expected)) continue;
            ++failures;
            std::cerr << "FAIL " << (side > 0 ? "buyer, " : "seller, ") << row.name << ':';
            for (const auto& [name, price] : p.trades) std::cerr << ' ' << name << " at " << price;
            std::cerr << '\n';
        }
    return failures ? 1 : 0;
}
