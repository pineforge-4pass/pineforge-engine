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

Machine pending_lot() {
    Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    m.start();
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

struct Sale {
    const char* key;
    Steps steps;
};

void expect_sales(Machine& m, Sale first, Sale second, Steps left) {
    const auto fills = m.point(level);
    require(fills.size() == 2, "expected two fills at the shared limit");
    require(fills[0].side == Side::Sell && fills[0].terms.key == first.key
            && fills[0].steps == first.steps, "wrong first sale");
    require(fills[1].side == Side::Sell && fills[1].terms.key == second.key
            && fills[1].steps == second.steps, "wrong second sale");
    require(m.held() == left, "wrong units left");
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
