#include "order_words.hpp"

#include <pineforge/order_run.hpp>

#include <cmath>
#include <cstddef>
#include <exception>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::size_t in_order(const std::string&, std::size_t, std::size_t) { return 0; }

struct Walk : Host {
    Machine machine{{1, 1}, in_order};
    Run run{machine, {}, *this};

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill&) override {}
};

// The rule is recorded on TradingView; the cases here are our own.
void extreme_at_open() {
    const auto best = [](double open, bool from_below) {
        Walk walk;
        auto& m = walk.machine;
        m.start();
        m.order({"oak", "oak"}, Side::Buy, 1);
        walk.run.open(open);
        if (from_below) walk.run.move(43);
        m.start();
        m.exit({"guard", "guard"}, {"oak"}, QuantityIntent::all(),
               {{Price::Trail, 47, false, 3}});
        walk.run.move(open);
        require(m.state().here == open, "lost the chart price at the high");
        return m.lots().at(0).exits.at(0).trail.best;
    };
    require(best(46.75, true) == 47, "the start tick was replaced by a lower high");
    require(best(47.25, false) == 47.25, "the opening price hid the high");
    const double beyond = std::nextafter(47.0, 48.0);
    require(best(beyond, true) == beyond, "lost the last bit beyond the start");
}

// The rule is recorded on TradingView; the cases here are our own.
void name_order() {
    const auto open = [](const std::string& names) {
        Machine m({1, 1}, order_words::lot_rank);
        m.start();
        for (char name : names) {
            const std::string id(1, name);
            m.order({id, id}, Side::Buy, 1);
        }
        m.jump(71);
        m.start();
        return m;
    };
    const auto trade = [](const Machine& saved, const std::string& expected) {
        Machine m({1, 1}, order_words::lot_rank);
        m.restore(saved.state());
        std::map<Ticket, char> owners;
        for (const auto& lot : m.lots()) owners.emplace(lot.number, lot.id.at(0));
        if (owners.size() != expected.size())
            throw std::runtime_error("NOT COMPARED: expected " + std::to_string(expected.size())
                                     + " lots, got " + std::to_string(owners.size()));
        m.exit({"sell", "sell"}, {}, QuantityIntent::all(), {{Price::Stop, 68}});
        std::string actual;
        for (const auto& fill : m.point(68)) actual += owners.at(fill.owner);
        if (actual != expected)
            throw std::runtime_error("expected fills " + expected + ", got " + actual);
    };

    // Q shares A's place until the next lookup, even across a restore.
    const auto last = open("ABCDEFGHIJKLQ");
    trade(last, "QABCDEFGHIJKL");
    auto named = last;
    named.exit({"look", "look"}, {"D"}, QuantityIntent::all(), {{Price::Limit, 79}});
    named.cancel("look");
    trade(named, "ABCDEFGHIJKLQ");
    auto close = last;
    close.close({"cut", "cut"}, {"D"}, QuantityIntent::all());
    close.cancel("cut");
    trade(close, "ABCDEFGHIJKLQ");
    trade(open("ABCDEFGHIJKLQa"), "aABCDEFGHIJKLQ");
    trade(open("abcdefghijklmABCDEFGHIJKLM"), "ABCDEFGHIJKLMabcdefghijklm");
    trade(open("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123"),
          "0123ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz");
}
} // namespace

int main() {
    try {
        extreme_at_open();
        name_order();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
