#include <pineforge/order_money.hpp>

#include "order_words.hpp"

#include <cassert>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;

// The rule is recorded on TradingView; the prices here are our own.
struct Desk {
    Market market{1, 1, 9};
    Account account;
    Machine m;

    Desk(double capital, double long_margin)
        : account(market, {capital, 1, long_margin, 1}), m(market, &account) {
        m.jump(43);
        m.start();
        m.order({"held", "held"}, Side::Sell, 6, {Price::Limit, 43});
        m.jump(43);
        m.start();
        assert(m.held() == -6 && account.equity(43) == capital);
    }
};

void market_cut() {
    // Buying needs no margin, but the five shorts left need 5 * (43 + 9).
    Desk shortfall(258, 0);
    auto& m = shortfall.m;
    const auto refused = m.order({"cut", "cut"}, Side::Buy, 1);
    assert(refused.at(0).what == Outcome::What::Refused);
    assert(refused[0].why == Outcome::Why::Money);
    assert(m.orders().empty() && m.projected() == -6);

    Desk enough(265, 0);
    const auto placed = enough.m.order({"cut", "cut"}, Side::Buy, 1);
    assert(placed.at(0).what == Outcome::What::Placed);
    // At the open equity has fallen to 259, but the call fixed 265 / 5.
    const auto fills = enough.m.jump(44);
    assert(fills.size() == 1 && fills[0].steps == 1 && fills[0].price == 53);
    assert(enough.m.held() == -5);
}

void stop_cut() {
    Desk d(290, 1.25);
    auto& m = d.m;
    m.exit({"guard", "guard"}, {}, pineforge::QuantityIntent::all(), {{Price::Stop, 50}});
    assert(!m.lots().at(0).exits.at(0).asleep);
    // The market call spends the book. Replacing it does not undo that play.
    m.order({"cut", "cut"}, Side::Buy, 6);
    assert(m.projected() == 0 && m.lots()[0].exits[0].asleep);

    // With the book flat the entry buys one. Five shorts remain at 290 / 5.
    const Group group{Group::Cancel, "pair"};
    const auto placed = m.entry({"cut", "cut", 0, 0, From::NextPoint, group},
                                Side::Buy, 1, 1, {Price::Stop, 49});
    assert(placed.at(0).what == Outcome::What::Replaced);
    m.order({"peer", "peer", 0, 0, From::NextPoint, group}, Side::Buy, 2, {Price::Stop, 54});
    assert(m.orders().size() == 2);
    const auto fills = m.jump(50); // 49 + 9 fits at the call, 50 + 9 does not.
    assert(fills.size() == 1 && fills[0].refused && fills[0].price == 59);
    assert(fills[0].steps == 0 && d.account.closed().empty());
    assert(m.held() == -6 && m.projected() == 0 && m.lots()[0].exits[0].asleep);
    assert(m.orders().empty() && m.state().groups.empty());
}

void inside_limit_cut() {
    Desk d(290, 1.25);
    auto& m = d.m;
    const Group pair{Group::Cancel, "pair"};
    m.order({"cut", "cut", 0, 0, From::NextPoint, pair}, Side::Buy, 1, {Price::Limit, 60});
    assert(m.orders().at(0).terms.highest == 58); // quoted at 43
    m.order({"peer", "peer", 0, 0, From::NextPoint, pair}, Side::Buy, 1, {Price::Limit, 40});
    m.jump(62);
    const auto fills = m.point(60, true);
    assert(fills.size() == 1 && fills[0].terms.key == "cut" && !fills[0].refused);
    assert(fills[0].steps == 1 && fills[0].opened == 0 && fills[0].price == 60);
    assert(m.held() == -5);
    assert(m.state().groups.empty() && m.orders().size() == 1 && m.orders().front().margin);
}

void opening() {
    Desk d(312, 0);
    auto& m = d.m;
    m.order({"more", "more"}, Side::Sell, 1);
    assert(m.orders().at(0).terms.highest == 312 - 6 * 43);
    const auto fills = m.jump(43);
    assert(fills.size() == 1 && fills[0].opened == 1 && fills[0].price == 34);
    assert(m.held() == -7);
}

// An order says when the account is asked for its money. A unit costs 100 here, and there is
// money for ten. What comes in or goes out between the call and the fill counts for an order
// that is asked at its fill. One that is asked at both has to fit twice.
void asked_when_the_order_says() {
    using At = Funding::At;
    // No order is larger for it: Funding stands behind a bool, in front of a field of four bytes.
    static_assert(sizeof(bool) + sizeof(Funding) <= alignof(std::optional<std::uint32_t>));
    struct Row {
        At at;
        Steps units;
        double booked; // between the call and the fill
        bool placed, trades;
    };
    const Row rows[] = {
        {At::Call, 11, 0, false, false},   {At::Fill, 11, 0, true, false},    {At::Both, 11, 0, false, false},
        {At::Call, 11, 100, false, false}, {At::Fill, 11, 100, true, true},   {At::Both, 11, 100, false, false},
        {At::Call, 10, -100, true, true},  {At::Fill, 10, -100, true, false}, {At::Both, 10, -100, true, false},
    };
    for (const auto side : {Side::Buy, Side::Sell}) {
        for (const auto& row : rows) {
            const Market market{1, 1};
            Terms terms;
            terms.capital = 1000;
            terms.maintenance_long = terms.maintenance_short = 0; // no margin call
            Account account(market, terms);
            pineforge::order_machine::Machine m(market, &account);
            m.jump(100);
            m.start();
            Instruction order{"order", "order"};
            order.funding.at = row.at;
            const auto sent = m.place(m.quote(order, side, row.units, {}));
            assert(sent.at(0).what == (row.placed ? Outcome::What::Placed : Outcome::What::Refused));
            assert(sent[0].why == (row.placed ? Outcome::Why::None : Outcome::Why::Money));
            account.book_result(row.booked);
            const auto fills = m.jump(100);
            assert(fills.size() == std::size_t(row.placed));
            assert(fills.empty() || !fills[0].refused == row.trades);
            const Steps held = row.trades ? row.units : 0;
            assert(m.held() == (side == Side::Buy ? held : -held) && m.orders().empty());
        }
    }
}
} // namespace

int main() {
    market_cut();
    stop_cut();
    inside_limit_cut();
    opening();
    asked_when_the_order_says();
}
