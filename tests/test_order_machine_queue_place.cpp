#include <orders/call.hpp>

#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pine::orders::Call;
using pineforge::QuantityIntent;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

constexpr double trigger = 102;
constexpr double level = 108;
const Group pair{Group::Reduce, "pair"};
const Call rest{"rest", "rest", 0, 0, From::NextPoint, pair};

Machine started() {
    Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    m.start();
    return m;
}

Machine pending_lot() {
    auto m = started();
    m.order({"lot", "lot"}, Side::Buy, 37);
    return m;
}

void reserve_a(Machine& m, double units) {
    m.exit({"A", "A", 0, 0, From::NextPoint, pair}, {"lot"},
           QuantityIntent::units(units), {{Price::Stop, 1}});
}

void post_pair(Machine& m) {
    m.start();
    reserve_a(m, 23);
    m.exit(rest, {"lot"}, QuantityIntent::all(), {{Price::Limit, level}});
}

void post_rival(Machine& m) {
    m.start();
    reserve_a(m, 11);
    // M competes at the same price but spends only the other lot.
    m.exit({"M", "M", 0, 0, From::NextPoint, {Group::Reduce, "solo"}}, {"add"},
           QuantityIntent::units(3), {{Price::Limit, level}});
}

Machine with_group_fill() {
    auto m = pending_lot();
    require(m.jump(100).size() == 1 && m.held() == 37, "missing opening");
    post_pair(m);
    m.order({"add", "add", 0, 0, From::NextPoint, pair}, Side::Buy, 13,
            {Price::Stop, trigger});
    const auto fills = m.point(trigger);
    require(fills.size() == 1 && fills[0].terms.key == "add" && m.held() == 50,
            "missing group fill");
    post_rival(m);
    return m;
}

struct ExpectedFill {
    const char* key;
    Steps steps;
};

auto expect_limits(Machine& m, Side side, ExpectedFill first, ExpectedFill second) {
    auto fills = m.point(level);
    require(fills.size() == 2, "expected two fills at the shared limit");
    require(fills[0].side == side && fills[0].terms.key == first.key
            && fills[0].steps == first.steps, "wrong first fill");
    require(fills[1].side == side && fills[1].terms.key == second.key
            && fills[1].steps == second.steps, "wrong second fill");
    return fills;
}

void expect_sales(Machine& m, ExpectedFill first, ExpectedFill second, Steps left) {
    expect_limits(m, Side::Sell, first, second);
    require(m.held() == left, "wrong units left");
}

const Call leader{"L", "L", 0, 0, From::NextPoint, {}, 1};

Machine two_limits(Side side, double first_price = level) {
    auto m = started();
    m.order(leader, side, 3, {Price::Limit, first_price});
    m.order({"M", "M"}, side, 1, {Price::Limit, level});
    return m;
}

void next_bar(Machine& m, Side side) {
    require(m.jump(side == Side::Buy ? level + 2 : level - 2).empty(),
            "a limit filled before the next call");
    m.start();
}

void repeat_order() {
    for (auto side : {Side::Buy, Side::Sell}) {
        auto m = two_limits(side);
        next_bar(m, side);
        m.order(leader, side, 3, {Price::Limit, level});
        expect_limits(m, side, {"L", 3}, {"M", 1});
    }
}

void change_comment() {
    for (auto side : {Side::Buy, Side::Sell}) {
        auto m = two_limits(side);
        next_bar(m, side);
        auto revised = leader;
        revised.text = 2;
        m.order(revised, side, 3, {Price::Limit, level});
        const auto fills = expect_limits(m, side, {"L", 3}, {"M", 1});
        require(m.sender(fills[0]).text == revised.text, "fill lost the new comment");
    }
}

void change_units() {
    for (auto side : {Side::Buy, Side::Sell}) {
        auto m = two_limits(side);
        next_bar(m, side);
        m.order(leader, side, 5, {Price::Limit, level});
        expect_limits(m, side, {"M", 1}, {"L", 5});
    }
}

void change_price() {
    for (auto side : {Side::Buy, Side::Sell}) {
        auto m = two_limits(side, side == Side::Buy ? level - 1 : level + 1);
        next_bar(m, side);
        m.order(leader, side, 3, {Price::Limit, level});
        expect_limits(m, side, {"M", 1}, {"L", 3});
    }
}

void restore_terms() {
    for (auto side : {Side::Buy, Side::Sell}) {
        auto m = two_limits(side);
        next_bar(m, side);
        m.order(leader, side, 5, {Price::Limit, side == Side::Buy ? level - 1 : level + 1});
        next_bar(m, side);
        m.order(leader, side, 3, {Price::Limit, level});
        expect_limits(m, side, {"M", 1}, {"L", 3});
    }
}

void same_calculation() {
    for (auto side : {Side::Buy, Side::Sell}) {
        auto m = two_limits(side);
        m.order(leader, side, 5, {Price::Limit, level});
        expect_limits(m, side, {"L", 5}, {"M", 1});
    }
}

void resize_stop() {
    const Price stop{Price::Stop, level};
    for (auto side : {Side::Buy, Side::Sell}) {
        auto fresh = started();
        fresh.order(leader, side, 3, stop);
        // M must also be a stop so only queue place breaks the tie.
        fresh.order({"M", "M"}, side, 1, stop);
        auto rested = fresh;

        fresh.order(leader, side, 5, stop);
        expect_limits(fresh, side, {"L", 5}, {"M", 1});

        require(rested.jump(side == Side::Buy ? 106 : 110).empty(),
                "a stop filled before the next call");
        rested.start();
        rested.order(leader, side, 5, stop);
        expect_limits(rested, side, {"M", 1}, {"L", 5});
    }
}

// In a TradingView reading, only A is called again.
void look() {
    auto m = with_group_fill();
    reserve_a(m, 23);
    expect_sales(m, {"rest", 26}, {"M", 3}, 21);
}

// In a TradingView reading, rest is called for its recorded size.
void direct_call() {
    auto m = with_group_fill();
    m.exit(rest, {"lot"}, QuantityIntent::units(14), {{Price::Limit, level}});
    expect_sales(m, {"rest", 26}, {"M", 3}, 21);
}

// In a TradingView reading, both lots open before the exits.
void no_group_fill() {
    auto m = pending_lot();
    m.order({"add", "add"}, Side::Buy, 13);
    require(m.jump(100).size() == 2 && m.held() == 50, "missing opening lots");
    post_pair(m);
    require(m.point(trigger).empty(), "unexpected fill between reservations");
    post_rival(m);
    reserve_a(m, 23);
    expect_sales(m, {"M", 3}, {"rest", 14}, 33);
}

// In a TradingView reading, nothing is called after M.
void hold() {
    auto m = with_group_fill();
    expect_sales(m, {"rest", 26}, {"M", 3}, 21);
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(); } rows[] = {
        {"look", look},
        {"direct call", direct_call},
        {"no group fill", no_group_fill},
        {"hold", hold},
        {"repeat keeps place", repeat_order},
        {"comment changes on fill, place stays", change_comment},
        {"new units go behind", change_units},
        {"new price goes behind", change_price},
        {"restored terms stay behind", restore_terms},
        {"one calculation keeps first call order", same_calculation},
        {"resize a stop before and after it rests", resize_stop},
    };
    int status = 0;
    for (const auto& row : rows) {
        try {
            row.run();
        } catch (const std::exception& e) {
            std::cerr << row.name << ": " << e.what() << '\n';
            status = 1;
        }
    }
    return status;
}
