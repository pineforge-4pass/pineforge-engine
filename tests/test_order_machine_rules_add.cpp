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
using Machine = pine::orders::Desk;
using pine::orders::Call;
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
        m.restore(saved.snapshot());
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

Call grouped(const std::string& key) {
    Call call{key, key};
    call.group = {Group::Reduce, "bundle"};
    return call;
}

// The rule is recorded on TradingView; the cases here are our own.
void repeat_stop(double start, double offset) {
    Machine m({1, 1}, in_order);
    m.start();
    m.order({"elm", "elm"}, Side::Buy, 17);
    m.jump(61);
    m.start();
    m.exit(grouped("trim"), {}, QuantityIntent::units(5), {{Price::Limit, 61}});
    const auto guard = [&](double activation, double distance) {
        return m.exit(grouped("guard"), {}, QuantityIntent::all(),
                      {{Price::Stop, 59}, {Price::Trail, activation, false, distance}});
    };
    guard(60, 6);
    m.point(61);
    const auto before = m.lots().at(0).exits.at(0);
    require(before.made == 12 && before.work.at(0).steps == 7,
            "expected a stop reduced from twelve to seven");
    m.start();
    const auto outcome = guard(start, offset);
    const auto& after = m.lots().at(0).exits.at(0);
    require(outcome.at(0).what == Outcome::What::Kept && after.number == before.number
            && after.work.at(0).place == before.work.at(0).place
            && after.work.at(0).level == 59 && after.work.at(0).steps == 7,
            "trail terms replaced a reduced stop");
    require(after.trail.start == start && after.trail.offset == offset, "lost the new trail terms");
    const auto fills = m.point(59);
    require(fills.size() == 1 && fills.front().place == before.work.at(0).place
            && fills.front().steps == 7 && m.held() == 5, "wrong stop fill");
}

// The rule is recorded on TradingView; the cases here are our own.
void group_lifetime() {
    Machine m({1, 1}, in_order);
    m.start();
    m.order({"ash", "ash"}, Side::Buy, 19);
    m.jump(83);
    m.start();
    const auto six = QuantityIntent::units(6);
    m.exit(grouped("trim"), {}, six, {{Price::Limit, 85}});
    m.exit(grouped("guard"), {}, six, {{Price::Stop, 76}});
    const auto old = m.lots().at(0).exits.at(1).team;
    const auto first = m.point(85);
    require(old && first.size() == 1 && first.front().steps == 6 && m.held() == 13,
            "expected a six-unit reduction");
    const auto& guard = m.lots().at(0).exits.at(0);
    require(guard.plan == 6 && guard.work.at(0).steps == 0 && !guard.team
            && m.state().groups.empty(), "a spent exit kept the group alive");

    m.start();
    m.order(grouped("next"), Side::Sell, 2, {Price::Limit, 87});
    const auto fresh = m.orders().at(0).team;
    require(fresh && fresh != old, "the next order inherited an empty group");
    m.exit(grouped("guard"), {}, six, {{Price::Stop, 75}});
    require(guard.team == fresh && guard.work.at(0).steps == 6,
            "the restored stop missed the new group");
    m.point(87);
    const auto fills = m.point(75);
    require(fills.size() == 1 && fills.front().steps == 4 && m.held() == 7,
            "the new group did not reduce the restored stop");
}

// The rule is recorded on TradingView; the cases here are our own.
void no_units() {
    Machine m({1, 1}, in_order);
    m.start();
    m.order({"fir", "fir"}, Side::Buy, 9);
    m.jump(37);
    m.start();
    m.exit({"older", "older"}, {}, QuantityIntent::all(), {{Price::Limit, 41}});
    m.exit(grouped("later"), {}, QuantityIntent::all(), {{Price::Stop, 34}});
    const auto& later = m.lots().at(0).exits.at(1);
    require(later.work.at(0).steps == 0 && !later.team && m.state().groups.empty(),
            "an exit with no available units founded a group");
}
} // namespace

int main() {
    try {
        extreme_at_open();
        name_order();
        repeat_stop(60, 8);
        repeat_stop(58, 6);
        group_lifetime();
        no_units();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
