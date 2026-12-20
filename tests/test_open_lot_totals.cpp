// SPDX-License-Identifier: Apache-2.0
#include "native_terms_fixture.hpp"
#include <orders/call.hpp>

namespace {
using namespace r4_terms;
namespace om = pineforge::order_machine;

// The numerator and fees use individually rounded sizes. Only the
// denominator uses the rounded size of the entire position.
void check_account(const om::Account& account, double step, double fx = 1) {
    const auto& state = account.state();
    om::Steps net = 0;
    double cost = 0, fees = 0;
    for (const auto& lot : state.lots) {
        net += lot.steps;
        const double size = om::book_units(std::abs(lot.steps), step);
        cost += size * lot.price;
        fees += lot.entry_fee(size);
    }
    const double units = net ? om::book_units(net, step) : 0.0;
    const double average = net ? cost / std::abs(units) : 0.0;
    CHECK(account.held() == net);
    CHECK(bits(account.signed_units()) == bits(units));
    CHECK(bits(account.average_price()) == bits(average));
    for (double mark : {99.0, 103.0}) {
        const double open = net ? (mark - average) * units * fx + 0.0 : 0.0;
        const double settled = 10000.0 + (state.gain - state.loss);
        CHECK(bits(account.equity(mark)) == bits(settled + (open - fees)));
        CHECK(bits(account.balance(mark).outstanding) == bits(fees));
        const double required = std::abs(units) * mark * fx * (net > 0 ? .25 : .5);
        CHECK(bits(account.required(mark)) == bits(required));
    }
}

void check_book(const om::Machine& desk) {
    om::Steps net = 0;
    std::size_t exits = 0;
    for (const auto& lot : desk.lots()) {
        net += lot.steps;
        exits += lot.exits.size();
    }
    CHECK(desk.held() == net);
    CHECK(desk.exit_count() == exits);
    net = 0;
    std::size_t buys = 0, sells = 0;
    for (const auto& row : desk.book()) {
        net += row.steps;
        buys += row.steps > 0;
        sells += row.steps < 0;
    }
    CHECK(desk.projected() == net);
    CHECK(desk.book().balance().buys == buys);
    CHECK(desk.book().balance().sells == sells);
}

void script_book() {
    const om::Market market{.1, .01};
    om::Terms terms{10000, 1, .25, .5};
    terms.fee = .137;
    om::Account account(market, terms);
    pine::orders::Desk desk(market, [](const std::string&, std::size_t n, std::size_t younger) {
        return n - younger;
    }, &account);
    const auto check = [&] {
        check_book(desk);
        check_account(account, .1);
        CHECK(desk.held() == account.held());
    };
    desk.jump(100);
    desk.start();
    const auto trade = [&](const char* id, double units, double price) {
        desk.order({id, id}, units > 0 ? om::Side::Buy : om::Side::Sell, std::abs(units));
        check_book(desk);
        const auto fills = desk.jump(price);
        REQUIRE(fills.size() == 1 && !fills[0].refused);
        desk.start();
        check();
        CHECK(desk.projected() == account.held());
    };
    trade("a", .3, 99.17);
    trade("b", .6, 101.23);
    trade("c", .7, 98.11);
    desk.exit({"guard", "guard"}, {}, QuantityIntent::all(), {{om::Price::Stop, 50}});
    REQUIRE(desk.exit_count() == 3);
    const auto orders = desk.snapshot();
    const auto money = account.state();
    const auto replay = [&] {
        desk.cancel_all();
        check();
        trade("part", -.1, 99.21);
        trade("several", -.9, 97.42);
        trade("turn", -1.5, 98.13);
        trade("more", -.2, 101.75);
        trade("last", -.3, 102.13);
        trade("flat", 1.4, 97.12);
        REQUIRE(desk.lots().empty());
    };
    replay();
    desk.restore(orders);
    account.restore(money);
    check();
    replay();

    // A restore can change prices, fees and sides without changing row count.
    auto revised = money;
    revised.lots[1].price = 97.19;
    revised.lots[1].fee = order_action::commission_basis(.123, .6);
    revised.lots[2].steps = -9;
    auto mixed = orders;
    mixed.broker.lots[1].opened_at = 97.19;
    mixed.broker.lots[2].steps = -9;
    desk.restore(std::move(mixed));
    account.restore(std::move(revised));
    desk.start();
    check();
    CHECK(desk.projected() == 0 && desk.book().size() == 3);
    account.rate(1.17);
    check_account(account, .1, 1.17);
    desk.restore({});
    account.restore({});
    check_book(desk);
    check_account(account, .1, 1.17);
}

struct RosterHost : Host {
    void reprice() {
        pyramid_entries_.front().price = 97.53;
    }
    void replace_roster() {
        auto previous = pyramid_entries_;
        pyramid_entries_.swap(previous);
        pyramid_entries_.back().price = 103.47;
    }
    void shift_units() {
        pyramid_entries_[0].qty -= .5;
        pyramid_entries_[1].qty += .5;
    }
    void swap_lots() {
        std::swap(pyramid_entries_[0], pyramid_entries_[2]);
    }
    void check_installed(bool imported) const {
        double cost = 0, fees = 0;
        om::Steps tenths = 0;
        for (const auto& lot : lots()) {
            tenths += std::llround(lot.qty * 10);
            cost += lot.qty * (imported ? accounting_price(lot.price) : lot.price);
            fees += lot.entry_fee(lot.qty);
        }
        const double units = om::book_units(tenths, .1);
        const double average = units ? cost / units : 0.0;
        check_totals(units, average, fees);
    }
    void check_totals(double units, double average, double fees) const {
        CHECK(bits(position_qty_) == bits(units));
        CHECK(bits(position_entry_price_) == bits(average));
        CHECK(bits(open_entry_fee_total_) == bits(fees));
        const double signed_qty = position_side_ == PositionSide::SHORT ? -units : units;
        const double open = (103.0 - average) * signed_qty + 0.0;
        CHECK(bits(marked_equity_at(103, 1)) == bits(current_equity() + (open - fees)));
    }
};

void native_book() {
    RosterHost host;
    auto setup = spec("ordered lot totals", .137);
    setup.quantity_grid = .1;
    setup.margin = NativeMarginModel{.25, .5, .25, .5};
    host.calculation = [&host](Host& h) {
        const auto& link = *NativeExecutionConsumer::bound(h).orders_;
        const auto check = [&](bool imported = false) {
            host.check_installed(imported);
            check_account(link.account(), order_action::quantity_unit);
            REQUIRE(link.balances().lots.size() == h.lots().size());
            double cost = 0;
            om::Steps tenths = 0;
            for (const auto& lot : h.lots()) {
                tenths += std::llround(lot.qty * 10);
                cost += lot.qty * lot.price;
            }
            const auto actual = h.physical_position();
            const double units = om::book_units(tenths, .1);
            const double average = h.lots().size() == 1 ? h.lots()[0].price
                : units ? cost / units : 0.0;
            CHECK(bits(actual.signed_units) == bits(link.account().held() < 0 ? -units : units));
            CHECK(bits(actual.average_price) == bits(average));
        };
        scenario = "start flat";
        REQUIRE(h.lots().empty());
        check();
        scenario = "first seed";
        h.seed(.3, 97.31, 901, .131);
        check(true);
        scenario = "second seed";
        h.seed(.6, 103.27, 902, .143);
        check(true);
        const auto trade = [&](double units, const char* id) {
            scenario = id;
            om::storage::SettlementUsage usage;
            apply(h, put(h, tx(units, id)));
            check();
            return usage.stage_bytes;
        };
        // At the run price p, the third lot brings the long to 1.6 units:
        // (.3 * 97.53 + .6 * 103.27 + .7 * p) / 1.6.
        host.reprice();
        const auto addition = trade(.7, "third");
        scenario = "seed cut";
        h.seed(-.1, 101.17, 903);
        check(true);
        trade(-.9, "two cuts");
        trade(-1.5, "turn");
        trade(-.2, "short");
        // 1.6 - .1 - .9 = .6; selling 1.5 opens .9 short. After the
        // replacement and add: (.9 * p + .2 * 103.47 + .3 * p) / 1.4.
        host.replace_roster();
        trade(-.3, "another short");
        scenario = "flatten";
        apply(h, put(h, flat()));
        check();
        REQUIRE(h.lots().empty());
        // Both openings need the same scratch, regardless of how many
        // earlier lots are already on the book.
        const auto from_flat = trade(.4, "carry");
        REQUIRE(from_flat > 0);
        CHECK(addition == from_flat);
    };
    run(host, setup, {99.17});
    completed(host);
    ++setup.identity.run_number;
    run(host, setup, {102.13});
    completed(host);
    CHECK(host.calculations == 2);
}

void revised_book(void (RosterHost::*edit)(), double average, double fees) {
    RosterHost host;
    host.calculation = [&](Host& h) {
        h.seed(1, 1, 901, 2);
        h.seed(1, .1, 902, 1);
        h.seed(1, .1, 903);
        (host.*edit)();
        apply(h, put(h, tx(1)));
        host.check_totals(4, average, fees);
    };
    run(host, spec(), {.5});
    completed(host);
    CHECK(host.calculations == 1);
}

} // namespace

int main() {
    test("script book totals follow every lot revision", script_book);
    test("native lot totals follow imports, fills and a fresh run", native_book);
    test("add after shifting half a unit between lots", [] {
        // Four units: .5 at 1, 1.5 and 1 at .1, then 1 at .5.
        // The first two one-unit fee bases now pay .5 * 2 and 1.5 * 1.
        revised_book(&RosterHost::shift_units, (.5 * 1 + 1.5 * .1 + .1 + .5) / 4, 2.5);
    });
    test("add after swapping the first and third lots", [] {
        // Rule 17: add in lot order. (.1 + .1) + 1 rounds to 1.2,
        // (1 + .1) + .1 to 1.2000000000000002. Adding .5 and dividing
        // by four preserves that bit. The charges are now 0 + 1 + 2 + 0.
        revised_book(&RosterHost::swap_lots, (.1 + .1 + 1 + .5) / 4, 3);
    });
    return failures == 0 ? 0 : 1;
}
