#include <orders/call.hpp>

#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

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
    Machine m({1, 1});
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

auto expect_limits(Machine& m, Side side, ExpectedFill first, ExpectedFill second, double at = level) {
    auto fills = m.point(at);
    require(fills.size() == 2, "expected two fills at the shared price");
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
        // expectation corrected: L first -> M first, because an order called again with
        // other units goes to the back in its own calculation, too (recorded on TradingView).
        expect_limits(m, side, {"M", 1}, {"L", 5});
    }
}

void first_waiting_ticket_behind(std::size_t others) {
    auto m = started();
    const auto compare = [&] {
        for (const auto* name : {"L", "peer", "other", "missing"}) {
            Ticket first = 0;
            for (const auto& order : m.orders()) {
                if (order.margin || order.terms.key != name) continue;
                first = order.place;
                break;
            }
            require(m.waiting_place(name) == first, "name lookup disagrees with queue");
        }
    };
    // Place by ticket to allow several orders under the same name.
    const Group group{Group::Cancel, "pair"};
    const Call grouped{"L", "L", 0, 0, From::NextPoint, group};
    const Price bid{Price::Limit, level};
    const auto append = [&](const Call& call, Price price) {
        m.place(m.quote(call.terms(), Side::Buy, 1, price));
        compare();
    };
    for (std::size_t i = 0; i < others; ++i) {
        const auto name = std::to_string(i);
        append({name, name}, {Price::Limit, level - 10});
    }
    append(leader, bid);
    append({"other", "other"}, bid);
    append(leader, {});
    append(grouped, bid);
    append({"peer", "peer", 0, 0, From::NextPoint, group}, bid);
    auto saved = m.state();
    const auto second = m.orders()[others + 2].place;
    const auto third = m.orders()[others + 3].place;
    m.order(leader, Side::Buy, 0, bid); // without units a call takes the first under its name away
    compare();
    require(m.waiting_place("L") == second, "removal did not expose the next ticket");
    const auto revision = m.order_revision();
    m.order(leader, Side::Buy, 1, bid); // first price for a fresh market order
    compare();
    // Rule 5d: the first price is a new turn, so the order goes behind its namesake.
    require(m.waiting_place("L") == third && m.order_revision() != revision,
            "pricing a market order kept its place");
    auto priced = m.state();
    const auto last = m.orders().back().place;
    // The call finds the grouped order, now the first under its name. Its new
    // price is a new turn too, so the order priced above comes first.
    // expectation corrected: third -> last, because the first price moved it back.
    m.order(leader, Side::Buy, 1, {Price::Limit, level - 1});
    compare();
    require(m.waiting_place("L") == last && m.orders().back().place > last,
            "replacement did not move behind its namesake");
    m.restore(std::move(priced));
    compare();
    require(m.waiting_place("L") == third, "restore lost the first place");
    m.cancel("peer");
    compare();
    require(m.orders().size() == others + 2 && m.waiting_place("L") == last,
            "group cancellation did not expose the priced order");
    const auto after_cancel = m.order_revision();
    m.cancel("missing");
    compare();
    require(m.order_revision() == after_cancel, "empty cancellation invalidated the queue");
    m.restore(std::move(saved));
    compare();
    // The first of them is called again in its own group. Its row goes behind the others.
    m.order(leader, Side::Buy, 1, {Price::Limit, level - 1});
    compare();
    require(m.waiting_place("L") == second, "a move did not expose the next ticket");
}

// The desk asks a few orders for their names one by one, and more of them through a table.
void first_waiting_ticket() {
    first_waiting_ticket_behind(0);
    first_waiting_ticket_behind(8);
}

void first_price(Side opening, Price price, bool at_market) {
    auto m = started();
    const int sign = opening == Side::Buy ? 1 : -1;
    const auto side = opening == Side::Buy ? Side::Sell : Side::Buy;
    m.entry({"B", "B"}, opening, 6, 1);
    require(m.jump(100).size() == 1 && m.held() == sign * 6, "missing six-unit lot");
    m.start();
    // V reserves half of six (three), then asks for all. Only a market Q plays
    // one into the book, leaving five for V even after Q gets a price.
    m.exit({"V", "V"}, {"B"}, QuantityIntent::fraction(1, 2), {{Price::Stop, 100 - sign * 50.0}});
    m.order({"Q", "Q"}, side, 1, at_market ? Price{} : price);
    m.exit({"V", "V"}, {"B"}, QuantityIntent::all(), {{price.kind, price.level}});
    m.order({"Q", "Q"}, side, 3, price);
    require(m.projected() == sign * (at_market ? 5 : 6), "wrong projected book");

    if (at_market) {
        // First price queues Q behind V. V takes five; Q closes one and opens two.
        expect_limits(m, side, {"V", 5}, {"Q", 3}, price.level);
        require(m.held() == -sign * 2, "Q did not reverse the last unit");
    } else {
        // expectation corrected: Q 3, V 3 -> V 6, Q 3, because Q's other size puts it behind V.
        // V closes all six, and Q opens three on the other side.
        expect_limits(m, side, {"V", 6}, {"Q", 3}, price.level);
        require(m.held() == -sign * 3, "resized limit did not open its three units");
    }
}

void first_price_in_calculation() {
    for (auto opening : {Side::Buy, Side::Sell}) {
        const Price limit{Price::Limit, opening == Side::Buy ? 120.0 : 80.0};
        first_price(opening, limit, true);
        first_price(opening, {Price::Stop, opening == Side::Buy ? 80.0 : 120.0}, true);
        first_price(opening, limit, false);
    }
}

// Only the same order called again keeps its turn. A different working tick
// or kind has to queue behind the already posted rival.
void replace_terms() {
    for (const auto side : {Side::Buy, Side::Sell}) {
        const auto direction = side == Side::Buy ? 1 : -1;
        auto m = started();
        m.entry(leader, side, 1, 2, {Price::Limit, level});
        m.entry({"M", "M"}, side, 1, 2, {Price::Limit, level});
        const auto first = m.orders().at(0).place;
        m.entry(leader, side, 1, 2, {Price::Limit, level + direction * 0.3});
        require(m.orders().at(0).place == first, "same tick lost its place");
        m.entry(leader, side, 1, 2, {Price::Limit, level + direction * 1.3});
        require(m.orders().at(1).place > m.orders().at(0).place, "changed tick kept its place");
        expect_limits(m, side, {"M", 1}, {"L", 1});

        auto other = started();
        other.order(leader, side, 1, {Price::Stop, level});
        other.order({"M", "M"}, side, 1, {Price::Limit, level});
        other.entry(leader, side, 1, 2, {Price::Limit, level});
        expect_limits(other, side, {"M", 1}, {"L", 1});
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
        // expectation corrected: L first -> M first, as in same_calculation.
        expect_limits(fresh, side, {"M", 1}, {"L", 5});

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
        {"new units go behind in one calculation, too", same_calculation},
        {"first waiting ticket after queue edits", first_waiting_ticket},
        {"first price queues behind the renewed exit", first_price_in_calculation},
        {"new terms take a new turn", replace_terms},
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
