#include "order_words.hpp"

#include <pineforge/order_run.hpp>

#include <cmath>
#include <cstddef>
#include <exception>
#include <iostream>
#include <map>
#include <optional>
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

// The call comes after the entry. A distance counts from the entry, not from zero.
void trail_at_call(Side side, double offset) {
    const bool long_lot = side == Side::Buy;
    const double d = long_lot ? 1 : -1;
    const auto check = [&](double level, bool distance, double start, std::optional<double> best) {
        Machine m({1, 1}, in_order);
        m.start();
        m.order({"lot", "lot"}, side, 1);
        m.jump(100);
        m.point(100 + 4*d);
        m.start();
        m.exit({"guard", "guard"}, {"lot"}, QuantityIntent::all(),
               {{Price::Trail, level, distance, offset}});
        const auto& exit = m.lots().at(0).exits.at(0);
        require(exit.trail.start == start && exit.trail.best == best, "wrong start or best at call");
        const auto stop = exit.work.at(0).level;
        require(best ? stop == *best - d*offset : !stop, "wrong stop at call");
        Machine resumed({1, 1}, in_order);
        resumed.restore(m.snapshot());
        const auto fills = resumed.jump(100 + 5*d);
        if (best == 0) {
            require(fills.size() == 1 && fills.front().price == 95 && fills.front().steps == 1
                    && resumed.held() == 0,
                    "the stop above zero missed the next open");
        } else {
            require(fills.empty(), "unexpected opening fill");
            const auto& trail = resumed.lots().at(0).exits.at(0).trail;
            require(best ? trail.best == 100 + 5*d : !trail.best, "wrong best after the open");
        }
    };
    check(0, false, 0, long_lot ? 104 : 0);
    check(-1, false, -1, long_lot ? std::optional<double>{104} : std::nullopt);
    check(0, true, 100, 100 + 4*d);
    check(-1, true, 100 - d, 100 + 4*d);
    // expectation corrected: no best -> 0, because the chosen start counts to zero ticks.
    if (!long_lot) check(0.25, false, 0, 0);
}

void repeat_zero_start() {
    Machine m({1, 1}, in_order);
    m.start();
    m.order({"lot", "lot"}, Side::Buy, 1);
    m.jump(100);
    const auto guard = [&](double start) {
        m.start();
        m.exit({"guard", "guard"}, {}, QuantityIntent::all(), {{Price::Trail, start, false, 5}});
        return m.lots().at(0).exits.at(0).trail;
    };
    const auto first = guard(0);
    m.point(110);
    m.point(108);
    const auto again = guard(0);
    require(again.place == first.place && again.best == 110, "repeat lost the peak");
    const auto waiting = guard(120);
    require(waiting.place > again.place && !waiting.best, "new start kept the peak");
    const auto back = guard(0);
    require(back.place > waiting.place && back.best == 108, "old peak returned with zero");
    require(m.point(105).empty() && m.point(103).size() == 1, "wrong stop after restart");
}

void zero_start_claim() {
    Machine m({1, 1}, in_order);
    m.start();
    m.order({"lot", "lot"}, Side::Sell, 2);
    m.jump(100);
    m.start();
    const auto reserve = [&](int units) {
        m.exit({"older", "older"}, {}, QuantityIntent::units(units), {{Price::Limit, 80}});
    };
    const auto guard = [&] {
        m.exit(grouped("guard"), {}, QuantityIntent::all(), {{Price::Trail, 0, false, 3}});
        return m.lots().at(0).exits.at(1).trail;
    };
    reserve(1);
    const auto first = guard();
    const auto again = guard();
    require(again.best == 0 && again.place == first.place, "repeat lost the zero best");
    // The nearer start is 90. The unused zero must not start the trail.
    m.exit(grouped("guard"), {}, QuantityIntent::all(),
           {{Price::Trail, 0, false, 3}, {Price::Trail, 10, true, 3}});
    const auto& waiting = m.lots().at(0).exits.at(1);
    require(waiting.trail.start == 90 && !waiting.trail.best && !waiting.work.at(0).level,
            "unused zero started the trail");
    const auto restarted = guard();
    require(restarted.place > again.place && restarted.best == 0, "zero start did not return");
    reserve(2);
    const auto& lost = m.lots().at(0).exits.at(1);
    require(!lost.trail.place && !lost.trail.best && !lost.work.at(0).level && !lost.team,
            "unclaimed trail kept its stop or group");
    m.point(96);
    reserve(1);
    const auto& back = m.lots().at(0).exits.at(1);
    require(back.trail.place > restarted.place && back.trail.best == 0 && back.work.at(0).level == 3
            && back.team, "restored claim did not start again");
    const auto fills = m.jump(97);
    require(fills.size() == 1 && fills.front().steps == 1 && m.held() == -1,
            "wrong units after claim restoration");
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
    // The restored stop stands beside the record of 76, so the look after this
    // fill makes it anew with all its units. From then on the record is its own.
    m.point(87);
    require(m.lots().at(0).exits.at(0).work.at(0).steps == 6 && m.held() == 11,
            "a stop beside its old record kept the group's cut");
    m.start();
    m.order(grouped("again"), Side::Sell, 2, {Price::Limit, 88});
    m.point(88);
    const auto fills = m.point(75);
    require(fills.size() == 1 && fills.front().steps == 4 && m.held() == 5,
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

// Rules 9 and 10. Both scopes attach at birth; the first fill spends
// the id but does not itself cause a look. Prices are synthetic.
// docs/order-machine.md: "At each look remove spent ids before dividing the
// lot." So the other call's half leaves, whichever of the two calls filled.
void spent_before_division() {
    for (auto side : {Side::Buy, Side::Sell}) for (bool fifo : {true, false})
    for (bool named : {true, false}) {
        const double d = side == Side::Buy ? 1 : -1;
        const auto half = QuantityIntent::fraction(1, 2);
        Account account({1, 1}, {10000, 1, 1, 1, Terms::Percent, 0, fifo});
        Machine m({1, 1}, in_order, &account);
        m.start_calculation(100);
        m.order({"lot", "lot"}, side, 10);
        const Scope fills{named ? "lot" : ""}, stays{named ? "" : "lot"};
        m.exit({"X", "X"}, fills, half, {{Price::Limit, 100 + 4*d}});
        m.exit(grouped("X"), stays, half, {{Price::Limit, 100 + 8*d}});
        require(m.jump(100).size() == 1 && m.lots().at(0).exits.size() == 2,
                "NOT COMPARED: expected one opening and two X claims");
        const auto first = m.point(100 + 4*d);
        require(first.size() == 1 && first.front().steps == 5 && m.lots()[0].exits.size() == 1,
                "NOT COMPARED: expected one half filled and one still standing");
        m.start();
        const auto saved = m.snapshot();
        Machine other({1, 1}, in_order);
        other.restore(saved);
        const auto before = other.point(100 + 8*d);
        require(before.size() == 1 && before.front().terms.key == "X" && before.front().steps == 5,
                "standing half vanished before the look");

        m.exit({"later", "later"}, {}, QuantityIntent::all(), {{Price::Limit, 100 + 12*d}});
        const auto& exits = m.lots()[0].exits;
        require(exits.size() == 1 && exits[0].terms.key == "later" && exits[0].made == 5,
                "spent X took the remaining five from the later exit");
        require(m.state().groups.empty() && m.point(100 + 8*d).empty(),
                "spent X kept its group or traded after the look");
        const auto last = m.point(100 + 12*d);
        require(last.size() == 1 && last.front().terms.key == "later" && last.front().steps == 5,
                "the later exit did not trade the remaining half");

        other.restore(saved);
        other.exit({"X", "X"}, {"lot"}, half, {{Price::Limit, 100 + 6*d}});
        // expectation corrected: 0 -> 1 standing exit, because a spent id
        // does not cover this lot. The old order can trade until the next look.
        require(other.lots()[0].exits.size() == 1 && other.point(100 + 6*d).empty(),
                "the spent call removed or repriced the standing half");
        const auto kept = other.point(100 + 8*d);
        require(kept.size() == 1 && kept.front().place == before.front().place
                && kept.front().steps == 5 && other.held() == 0,
                "the standing half lost its place or units after the spent call");
        other.restore(saved);
        other.cancel("absent");
        require(other.lots()[0].exits.empty(), "a cancel missed the spent id");
    }
}

// A better trail price can be the first look after the cut. Both trails
// still get their turn after the spent reservation ahead of them leaves.
void trails_after_spent_exit() {
    for (auto side : {Side::Buy, Side::Sell}) {
        const double d = side == Side::Buy ? 1 : -1;
        Machine m({1, 1}, in_order);
        m.start();
        m.order({"lot", "lot"}, side, 10);
        m.exit({"X", "X"}, {"lot"}, QuantityIntent::units(3), {{Price::Limit, 100 + 4*d}});
        m.exit({"X", "X"}, {}, QuantityIntent::units(3), {{Price::Limit, 100 + 12*d}});
        const double start = 100 + 7*d;
        m.exit({"A", "A"}, {}, QuantityIntent::units(2), {{Price::Trail, start, false, 3}});
        m.exit({"B", "B"}, {}, QuantityIntent::all(), {{Price::Trail, start, false, 4}});
        require(m.jump(100).size() == 1 && m.point(100 + 4*d).size() == 1,
                "NOT COMPARED: expected one opening and one cut");
        require(m.point(start).empty(), "unexpected trade at the trail start");
        const auto& exits = m.lots()[0].exits;
        require(exits.size() == 2 && exits[0].trail.best == start && exits[1].trail.best == start
                && exits[0].made == 2 && exits[1].made == 5,
                "trail look missed a survivor or split the seven units with spent X");
    }
}

// Recorded on TradingView with stops; the prices are our own. Four units are held and three
// orders at one price close them. An order called again keeps its place with the same units.
// With other units it goes to the back, also in the calculation that sent the first one.
void called_again(Side side, Price::Kind kind, Steps units) {
    const double d = side == Side::Buy ? 1 : -1;
    const Side out = side == Side::Buy ? Side::Sell : Side::Buy;
    const Price at{kind, 100 + (kind == Price::Limit ? 5 * d : -5 * d)};
    Machine m({1, 1}, in_order);
    m.start();
    m.order({"lot", "lot"}, side, 4);
    require(m.jump(100).size() == 1, "NOT COMPARED: expected one opening");
    m.start();
    m.order({"first", "first"}, out, 3, at);
    m.order({"rival", "rival"}, out, 2, at);
    m.order({"first", "first"}, out, units, at);
    const auto fills = m.point(at.level);
    require(fills.size() == 2, "NOT COMPARED: expected both orders to fill");
    const std::size_t first = units == 3 ? 0 : 1;
    require(fills[first].terms.key == "first" && fills[first].steps == units
            && fills[1 - first].terms.key == "rival" && fills[1 - first].steps == 2,
            units == 3 ? "the same order called again lost its place"
                       : "an order with other units kept its place");
}
} // namespace

int main() {
    try {
        extreme_at_open();
        name_order();
        for (auto side : {Side::Sell, Side::Buy})
            for (double offset : {2., 7.}) trail_at_call(side, offset);
        repeat_zero_start();
        zero_start_claim();
        repeat_stop(60, 8);
        repeat_stop(58, 6);
        group_lifetime();
        no_units();
        spent_before_division();
        trails_after_spent_exit();
        for (auto side : {Side::Buy, Side::Sell})
            for (auto kind : {Price::Stop, Price::Limit})
                for (Steps units : {2, 3}) called_again(side, kind, units);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
