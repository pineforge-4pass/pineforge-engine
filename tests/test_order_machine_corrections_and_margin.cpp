// Orders and closes called again in one calculation, and a margin call
// beside a turn at the same open. The calls, sides, sizes and the order
// of the fills are the behaviour under test; the prices, money and fees
// are illustrative.
#include <orders/call.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pine::orders::Call;
using pineforge::QuantityIntent;

constexpr std::uint8_t entry_call = 1, plain_call = 2, close_call = 3, exit_call = 4;

void expect(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}

struct Row {
    std::string key; // not compared for a margin call, which has no key
    Side side;
    Steps steps;
    double price;
    bool margin = false;
};

std::string describe(const std::vector<Fill>& fills) {
    std::string text;
    for (const auto& fill : fills) {
        if (!text.empty()) text += "; ";
        text += fill.margin ? std::string("margin call") : fill.terms.key;
        text += fill.side == Side::Buy ? " buys " : " sells ";
        text += std::to_string(fill.steps) + " at " + std::to_string(fill.price);
        if (fill.refused) text += " (refused)";
    }
    return text.empty() ? "no fill" : text;
}

// The fills in their order, each with its side, units and price.
void expect_rows(const std::vector<Fill>& fills, std::initializer_list<Row> rows,
                 const std::string& what) {
    bool same = fills.size() == rows.size();
    auto at = fills.begin();
    for (const auto& row : rows) {
        if (!same) break;
        same = !at->refused && at->margin == row.margin && at->side == row.side
            && at->steps == row.steps && at->price == row.price
            && (row.margin || at->terms.key == row.key);
        ++at;
    }
    expect(same, what + ": got " + describe(fills));
}

// The lots a fill took, in the machine's order.
void expect_cut(const Fill& fill, std::initializer_list<Taken> cuts, const std::string& what) {
    bool same = fill.taken.size() == cuts.size();
    auto at = fill.taken.begin();
    for (const auto& cut : cuts) {
        if (!same) break;
        same = at->lot == cut.lot && at->steps == cut.steps;
        ++at;
    }
    expect(same, what);
}

Machine machine() {
    return Machine({1, 1}, order_words::lot_rank);
}

// A long lot of the named entry, opened at 100 by a plain order.
Ticket add_lot(Machine& m, const std::string& id, Steps units) {
    m.start();
    m.order({id, id, plain_call, 0}, Side::Buy, static_cast<double>(units));
    const auto fills = m.jump(100);
    expect(fills.size() == 1 && fills[0].opened == units, "the lot " + id + " did not open");
    return fills[0].lot;
}

// A close keeps the place of its call in the script's text. The comment
// is the call's text number, so a fill shows which call it carries.
Call close_at(std::size_t place, std::size_t comment) {
    const std::string key = "close_" + std::to_string(place);
    return {key, key, close_call, place, From::NextPoint, {}, comment};
}

Call close_all() {
    return {"close_all", "close_all", close_call, 9};
}

// A plain order called to buy three is called again for two in the same
// calculation. It stays one order, now of two, and the book takes only the
// change, two less three: one sold, so it shows a long of two. A short
// entry of one called after it sells three. At the next open the order
// buys two first; then the entry closes those two and opens a short of one.
void buy_called_again_for_fewer() {
    auto m = machine();
    m.start();
    m.order({"o", "o", plain_call, 0, From::NextPoint, {}, 1}, Side::Buy, 3);
    expect(m.projected() == 3, "the first call did not play its three");
    m.order({"o", "o", plain_call, 1, From::NextPoint, {}, 2}, Side::Buy, 2);
    expect(m.orders().size() == 1 && m.orders()[0].steps == 2, "the second call did not correct the order");
    expect(m.projected() == 2, "the book did not take two less three");
    m.entry({"E", "E", entry_call, 2}, Side::Sell, 1, 1);
    expect(m.projected() == -1, "the entry did not see a long of two");
    const auto fills = m.jump(100);
    expect_rows(fills, {{"o", Side::Buy, 2, 100}, {"E", Side::Sell, 3, 100}},
                "the order buys two, then the entry sells three");
    expect(m.sender(fills[0]).text == 2, "the fill lost the second call's comment");
    expect_cut(fills[1], {{fills[0].lot, 2}}, "the entry did not close the order's two");
    expect(fills[1].opened == 1 && m.held() == -1, "the entry did not open a short of one");
    m.start();
    m.close(close_all(), {}, QuantityIntent::all());
    expect_rows(m.jump(101), {{"close_all", Side::Buy, 1, 101}}, "the short of one closes");
    expect(m.held() == 0, "a unit stayed open");
}

// A plain order called to sell three is called again for two in the same
// calculation. The book takes the change, two less three, as one more unit
// sold, whatever the order's side: it shows a short of four. A long entry of
// one called after it buys five. At the next open the entry buys first and
// opens a long of five; then the order sells two of them.
void sell_called_again_for_fewer() {
    auto m = machine();
    m.start();
    m.order({"o", "o", plain_call, 0, From::NextPoint, {}, 1}, Side::Sell, 3);
    expect(m.projected() == -3, "the first call did not play its three");
    m.order({"o", "o", plain_call, 1, From::NextPoint, {}, 2}, Side::Sell, 2);
    expect(m.orders().size() == 1 && m.orders()[0].steps == 2, "the second call did not correct the order");
    expect(m.projected() == -4, "the book did not take two less three as one more sold");
    m.entry({"E", "E", entry_call, 2}, Side::Buy, 1, 1);
    expect(m.projected() == 1, "the entry did not see a short of four");
    const auto fills = m.jump(100);
    expect_rows(fills, {{"E", Side::Buy, 5, 100}, {"o", Side::Sell, 2, 100}},
                "the entry buys five, then the order sells two");
    expect(fills[0].opened == 5, "the entry did not open a long of five");
    expect_cut(fills[1], {{fills[0].lot, 2}}, "the order did not sell two of the entry's lot");
    expect(m.sender(fills[1]).text == 2, "the fill lost the second call's comment");
    expect(m.held() == 3, "three units did not stay open");
    m.start();
    m.close(close_all(), {}, QuantityIntent::all());
    expect_rows(m.jump(101), {{"close_all", Side::Sell, 3, 101}}, "the long of three closes");
    expect(m.held() == 0, "a unit stayed open");
}

// Close rule ANY. A close of two units of A, then a new entry A of one in
// the same calculation. At the next open the entry buys first. The close
// then sells two from the old lot and the new lot's one.
void close_takes_a_lot_opened_after_it() {
    auto m = machine();
    const auto first = add_lot(m, "A", 3);
    m.start();
    m.close(close_at(0, 1), {"A"}, QuantityIntent::units(2), true);
    m.entry({"A", "A", entry_call, 1}, Side::Buy, 1, 2);
    const auto fills = m.jump(100);
    expect_rows(fills, {{"A", Side::Buy, 1, 100}, {"close_0", Side::Sell, 2, 100},
                        {"close_0", Side::Sell, 1, 100}},
                "the entry buys, then the close sells two and one");
    expect_cut(fills[1], {{first, 2}}, "the close took the wrong part of the old lot");
    expect_cut(fills[2], {{fills[0].lot, 1}}, "the close did not take the new lot");
    m.start();
    m.close(close_all(), {}, QuantityIntent::all(), true);
    const auto last = m.jump(101);
    expect_rows(last, {{"close_all", Side::Sell, 1, 101}}, "the old lot's last unit closes");
    expect_cut(last[0], {{first, 1}}, "the last close took the wrong lot");
    expect(m.held() == 0, "a unit stayed open");
}

// Close rule FIFO. close("A") and close("B", 2) from two places in the
// script's text are two orders. Both trade at the next open. A later
// close of A finds nothing.
void closes_from_two_places() {
    auto m = machine();
    const auto a = add_lot(m, "A", 1);
    const auto b = add_lot(m, "B", 2);
    m.start();
    m.close(close_at(0, 1), {"A"}, QuantityIntent::all());
    m.close(close_at(1, 2), {"B"}, QuantityIntent::units(2));
    const auto fills = m.jump(100);
    expect_rows(fills, {{"close_0", Side::Sell, 1, 100}, {"close_1", Side::Sell, 2, 100}},
                "each place closes its own lot");
    expect_cut(fills[0], {{a, 1}}, "the first close did not take A");
    expect_cut(fills[1], {{b, 2}}, "the second close did not take B");
    m.start();
    m.close(close_at(2, 3), {"A"}, QuantityIntent::all());
    expect(m.orders().empty(), "the check close of A found an A");
    expect_rows(m.jump(101), {}, "the check close of A traded");
    expect(m.held() == 0, "a unit stayed open");
}

// Close rule FIFO. One close call runs twice in a calculation: for all of
// A, then for two units of B. It stays one order of two units, which takes
// A's lot first, then the oldest other lot. The second call's comment
// rides on the fill. A later close of A finds nothing; B's last unit is
// left for the close of every lot.
void close_called_twice_keeps_its_first_lots() {
    auto m = machine();
    const auto a = add_lot(m, "A", 1);
    const auto b = add_lot(m, "B", 2);
    m.start();
    m.close(close_at(0, 1), {"A"}, QuantityIntent::all());
    m.close(close_at(0, 2), {"B"}, QuantityIntent::units(2));
    expect(m.orders().size() == 1 && m.orders()[0].steps == 2, "the second call did not correct the close");
    const auto fills = m.jump(100);
    expect_rows(fills, {{"close_0", Side::Sell, 2, 100}}, "one close of two units trades");
    expect_cut(fills[0], {{a, 1}, {b, 1}}, "the close did not take A first, then B");
    expect(m.sender(fills[0]).text == 2, "the fill lost the second call's comment");
    m.start();
    m.close(close_at(2, 3), {"A"}, QuantityIntent::all());
    expect(m.orders().empty(), "the check close of A found an A");
    expect_rows(m.jump(101), {}, "the check close of A traded");
    m.start();
    m.close(close_all(), {}, QuantityIntent::all());
    const auto last = m.jump(102);
    expect_rows(last, {{"close_all", Side::Sell, 1, 102}}, "B's last unit closes");
    expect_cut(last[0], {{b, 1}}, "the last close took the wrong lot");
}

// Close rule ANY. One exit id is called for A (one unit) and then for B
// (two units) at the same limit. Each lot keeps its own exit. Both fill
// when the limit is reached, A's first.
void one_exit_id_on_two_lots() {
    auto m = machine();
    const auto a = add_lot(m, "A", 1);
    const auto b = add_lot(m, "B", 2);
    m.start();
    m.exit({"x", "x", exit_call, 1}, {"A"}, QuantityIntent::units(1), {{Price::Limit, 110, false, 0, 1}});
    m.exit({"x", "x", exit_call, 2}, {"B"}, QuantityIntent::units(2), {{Price::Limit, 110, false, 0, 2}});
    expect_rows(m.jump(105), {}, "the limit filled before it was reached");
    const auto fills = m.point(110);
    expect_rows(fills, {{"x", Side::Sell, 1, 110}, {"x", Side::Sell, 2, 110}},
                "both exits fill at the limit, A's first");
    expect_cut(fills[0], {{a, 1}}, "the first exit did not take A");
    expect_cut(fills[1], {{b, 2}}, "the second exit did not take B");
    expect(m.sender(fills[0]).text == 1 && m.sender(fills[1]).text == 2,
           "a fill carries the other call's comment");
    expect(m.held() == 0, "a unit stayed open");
}

// A short S of sixteen fills at an open. Its entry fee leaves the account
// short of margin there, so the look calls for four. The calculation
// after that fill calls a long entry L of one. It is sized against the
// open short of sixteen and buys seventeen. Everything left is closed at
// the next bar's open.
struct Turn final : Host {
    Market market{1, 1};
    Account account;
    Machine machine{market, order_words::lot_rank, &account};
    Run run{machine, When{true, false, false}, *this};
    bool oldest_first;
    int bar = 0;
    std::vector<Fill> fills;

    // 808 carries sixteen short at 100 and half margin. The fee of four a
    // unit leaves 744 against 800, which calls for four units.
    explicit Turn(bool fifo)
        : account(market, {808, 1, 0, 0.5, Terms::PerUnit, 4, fifo}), oldest_first(fifo) {}

    bool passed(double) override { return false; }
    void filled(const Fill& fill) override { fills.push_back(fill); }
    void calculate(double, bool closing) override {
        const Steps held = machine.held();
        if (bar == 0 && closing && !held)
            machine.entry({"S", "S", entry_call, 1}, Side::Sell, 16, 1);
        else if (bar == 1 && !closing && held == -16)
            machine.entry({"L", "L", entry_call, 2}, Side::Buy, 1, 1);
        else if (bar == 1 && closing && held)
            machine.close(close_all(), {}, QuantityIntent::all(), !oldest_first);
    }

    std::vector<Fill> take() {
        return std::exchange(fills, {});
    }

    // Returns the fills of the open where S fills, and those of the next open.
    std::pair<std::vector<Fill>, std::vector<Fill>> walk() {
        run.open(100);
        run.close(100);
        expect_rows(take(), {}, "something traded on the first bar");
        bar = 1;
        run.open(100);
        run.close(100);
        auto first = take();
        bar = 2;
        run.open(90);
        return {std::move(first), take()};
    }
};

// Close rule FIFO. The margin call is one order, made at the look before
// L was called, so it buys its four first. Then L buys seventeen: twelve
// close the rest of S and five open a long.
void margin_call_before_the_turn() {
    Turn t(true);
    const auto [open, next] = t.walk();
    expect_rows(open, {{"S", Side::Sell, 16, 100}, {"", Side::Buy, 4, 100, true},
                       {"L", Side::Buy, 17, 100}},
                "S, then the margin call, then L");
    const auto s = open[0].lot;
    expect_cut(open[1], {{s, 4}}, "the margin call did not take four of S");
    expect_cut(open[2], {{s, 12}}, "L did not close the rest of S");
    expect(open[2].opened == 5, "L did not open a long of five");
    expect_rows(next, {{"close_all", Side::Sell, 5, 90}}, "the long of five closes");
    expect(t.machine.held() == 0, "a unit stayed open");
}
} // namespace

int main() {
    const struct {
        const char* name;
        void (*run)();
    } cases[] = {
        {"buy called again for fewer", buy_called_again_for_fewer},
        {"sell called again for fewer", sell_called_again_for_fewer},
        {"close takes a lot opened after it", close_takes_a_lot_opened_after_it},
        {"closes from two places", closes_from_two_places},
        {"close called twice keeps its first lots", close_called_twice_keeps_its_first_lots},
        {"one exit id on two lots", one_exit_id_on_two_lots},
        {"margin call before the turn", margin_call_before_the_turn},
    };
    bool good = true;
    for (const auto& test : cases) {
        try {
            test.run();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << test.name << ": " << error.what() << '\n';
            good = false;
        }
    }
    return good ? 0 : 1;
}
