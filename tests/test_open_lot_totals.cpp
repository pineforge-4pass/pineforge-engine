// SPDX-License-Identifier: Apache-2.0
#include "native_terms_fixture.hpp"
#include <orders/call.hpp>

namespace {
using namespace r4_terms;
namespace om = pineforge::order_machine;

// The numerator and fees use individually rounded sizes. Only the
// denominator uses the rounded size of the entire position.
// expectation corrected: price * size / size -> its own price
// for the single lot of a run that does not ask for ten digits, because that is its average
// (docs/pages/native-engine.md, "How the account reckons"), as in 1.16.0.
// `paid` is what the losses hold of the open lots' fees. Without it each lot carries its own.
void check_account(const om::Account& account, const order_action::SizeStep& step, double fx = 1,
                   std::optional<double> paid = {}) {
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
    const bool own = step.arithmetic() == order_action::Arithmetic::Plain && state.lots.size() == 1;
    const double average = own ? state.lots[0].price : net ? cost / std::abs(units) : 0.0;
    CHECK(account.held() == net);
    CHECK(bits(account.signed_units()) == bits(units));
    CHECK(bits(account.average_price()) == bits(average));
    for (double mark : {99.0, 103.0}) {
        const double open = net ? (mark - average) * units * fx + 0.0 : 0.0;
        double equity = 10000.0 + (state.gain - (state.loss + paid.value_or(0)));
        if (paid) {
            // expectation corrected: the lots' fees off the open result -> off the settled money
            // as one running sum, because the losses hold them (docs/order-machine.md, Equity).
            equity += open;
        } else {
            for (const auto& lot : state.lots) {
                const double size = om::book_units(std::abs(lot.steps), step);
                const double won = (mark - lot.price) * (lot.steps < 0 ? -size : size) * fx;
                equity += won - lot.entry_fee(size);
            }
        }
        CHECK(bits(account.equity(mark)) == bits(equity));
        CHECK(bits(account.balance(mark).outstanding) == bits(paid ? 0.0 : fees));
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
    om::Steps held = 0; // without the openings that are only called
    std::size_t buys = 0, sells = 0, lots = 0;
    for (const auto& row : desk.book()) {
        net += row.steps;
        buys += row.steps > 0;
        sells += row.steps < 0;
        if (!row.lot) continue;
        held += row.steps;
        ++lots;
    }
    CHECK(desk.projected() == net);
    CHECK(desk.book().balance().buys == buys);
    CHECK(desk.book().balance().sells == sells);
    CHECK(desk.book().balance().held() == held);
    CHECK(desk.book().balance().holds() == (lots != 0));
}

void script_book() {
    const om::Market market{.1, .01};
    om::Terms terms{10000, 1, .25, .5};
    terms.fee = .137;
    om::Account account(market, terms);
    pine::orders::Desk desk(market, &account);
    // What the open lots have paid, followed from fill to fill: each cut takes its own
    // share out, then an opening adds its fee.
    double paid = 0;
    om::Ticket newest = 0;
    const auto fee_of = [](const om::Account::Lot& lot) {
        return lot.entry_fee(om::book_units(std::abs(lot.steps), .1));
    };
    const auto follow = [&] {
        for (const auto& cut : account.closed()) paid -= cut.entry_fee;
        const auto& lots = account.state().lots;
        if (lots.empty() || lots.back().number == newest) return;
        newest = lots.back().number;
        paid += fee_of(lots.back());
    };
    const auto check = [&] {
        check_book(desk);
        check_account(account, .1, 1, paid);
        CHECK(desk.held() == account.held());
    };
    desk.jump(100);
    desk.start();
    const auto trade = [&](const char* id, double units, double price) {
        desk.order({id, id}, units > 0 ? om::Side::Buy : om::Side::Sell, std::abs(units));
        check_book(desk);
        const auto fills = desk.jump(price);
        REQUIRE(fills.size() == 1 && !fills[0].refused);
        follow();
        desk.start();
        check();
        CHECK(desk.projected() == account.held());
    };
    trade("a", .3, 99.17);
    trade("b", .6, 101.23);
    trade("c", .7, 98.11);
    desk.exit({"guard", "guard"}, {}, QuantityIntent::all(), {{om::Price::Stop, 50}});
    REQUIRE(desk.exit_count() == 3);
    const auto orders = desk.state();
    const auto money = account.state();
    const double paid_before = paid;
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
    paid = paid_before;
    newest = money.lots.back().number;
    check();
    replay();

    // A restore can change prices, fees and sides without changing row count.
    // Without the running sum the account starts from what its lots have paid.
    auto revised = money;
    revised.lots[1].price = 97.19;
    revised.lots[1].fee = order_action::commission_basis(.123, .6);
    revised.lots[2].steps = -9;
    revised.fees.reset();
    auto mixed = orders;
    mixed.lots[1].opened_at = 97.19;
    mixed.lots[2].steps = -9;
    desk.restore(std::move(mixed));
    account.restore(std::move(revised));
    paid = 0;
    for (const auto& lot : account.state().lots) paid += fee_of(lot);
    desk.start();
    check();
    CHECK(desk.projected() == 0 && desk.book().size() == 3);
    account.rate(1.17);
    check_account(account, .1, 1.17, paid);
    desk.restore({});
    account.restore({});
    check_book(desk);
    check_account(account, .1, 1.17, 0.0);
}

struct RosterHost : Host {
    using BacktestEngine::marked_equity_at;
    // These six change the engine's list of lots, or its sum of their fees, by hand.
    void reprice(double price) {
        pyramid_entries_.front().price = price;
    }
    void overcharge() {
        pyramid_entries_.front().entry_commission_paid = 1000;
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
    void misstate_fees() {
        open_entry_fee_total_ = 1000;
    }
    void check_totals(double units, double average, double fees) const {
        CHECK(bits(position_qty_) == bits(units));
        CHECK(bits(position_entry_price_) == bits(average));
        CHECK(bits(open_entry_fee_total_) == bits(fees));
    }
};

// Asked about each fill, it lets it pass. What was worked out for the question settles the fill.
struct AskedHost : RosterHost {
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView&) const override {
        return NativePrecommitVerdict::Proceed;
    }
};

template<class Roster>
void native_book() {
    Roster host;
    auto setup = spec("ordered lot totals", .137);
    setup.quantity_grid = .1;
    setup.margin = NativeMarginModel{.25, .5, .25, .5};
    host.calculation = [&host](Host& h) {
        const auto& link = *NativeExecutionConsumer::bound(h).orders_;
        const auto check = [&] {
            const auto& account = link.account();
            // expectation corrected: the equity of a run with orders of its own: the
            // position at its average price -> each lot at its own, from the oldest on,
            // because native_marked_equity() is "the realized balance plus every open
            // lot's own fee-net term" (native_host.hpp), as in 1.16.0. The engine
            // hands out this number and adds none beside it.
            // expectation corrected, here and below: a count times 1e-8 -> the double next
            // to its decimal, because that is how a size reads in a run that does not ask for
            // ten digits (docs/pages/native-engine.md, "How the account reckons").
            check_account(account, {order_action::quantity_unit, order_action::Arithmetic::Plain});
            CHECK(bits(host.marked_equity_at(103, 1)) == bits(link.equity(103)));
            REQUIRE(link.balances().lots.size() == h.lots().size());
            // expectation corrected, here and in revised_book: the sums over the engine's list,
            // with what was changed there by hand -> those of the account, because "a lot that a
            // program changes by hand in the engine's list moves none of these three"
            // (docs/native-settlement.md).
            const double average = account.average_price();
            host.check_totals(std::abs(account.signed_units()), average, account.balance(103).outstanding);
            const auto actual = h.physical_position();
            CHECK(bits(actual.signed_units) == bits(account.signed_units()));
            CHECK(bits(actual.average_price) == bits(h.lots().size() == 1 ? h.lots()[0].price : average));
        };
        scenario = "start flat";
        REQUIRE(h.lots().empty());
        check();
        scenario = "first seed";
        h.seed(.3, 97.31, 901, .131);
        check();
        scenario = "second seed";
        h.seed(.6, 103.27, 902, .143);
        check();
        const auto trade = [&](double units, const char* id) {
            scenario = id;
            om::storage::SettlementUsage usage;
            apply(h, put(h, tx(units, id)));
            check();
            return usage.stage_bytes;
        };
        // The third lot brings the long to 1.6 units. The first one is booked at 97.31,
        // whatever its price in the list.
        host.reprice(97.53);
        const auto addition = trade(.7, "third");
        const double price = h.lots().back().price;
        CHECK(bits(h.physical_position().average_price)
              == bits((.3 * 97.31 + .6 * 103.27 + .7 * price) / 1.6));
        host.reprice(97.31);
        scenario = "seed cut";
        h.seed(-.1, 101.17, 903);
        check();
        trade(-.9, "two cuts");
        trade(-1.5, "turn");
        trade(-.2, "short");
        // 1.6 - .1 - .9 = .6; selling 1.5 opens .9 short. In the new list the lot of .2
        // has another price than the one that it was sold at.
        host.replace_roster();
        trade(-.3, "another short");
        CHECK(bits(h.physical_position().average_price)
              == bits((.9 * price + .2 * price + .3 * price) / 1.4));
        scenario = "flatten";
        apply(h, put(h, flat()));
        check();
        REQUIRE(h.lots().empty());
        // An opening cuts no lot. So it needs no room for any, whether or not earlier lots
        // are on the book: at most the one empty number behind the list of its cuts.
        CHECK(trade(.4, "carry") <= sizeof(double));
        CHECK(addition <= sizeof(double));
    };
    run(host, setup, {99.17});
    completed(host);
    ++setup.identity.run_number;
    run(host, setup, {102.13});
    completed(host);
    CHECK(host.calculations == 2);
}

// Three lots of one unit are booked at 1, .1 and .1, for a fee of 2, of 1 and none. The list,
// or the sum of the fees, is changed by hand, and one more unit is bought at .5 without a fee.
// The sums go on from the booked lots, in their order: (1 + .1) + .1 is 1.2000000000000002, and
// that bit stays behind the addition of .5 and the division by four. The fees are 2 + 1.
void revised_book(void (RosterHost::*edit)()) {
    RosterHost host;
    host.calculation = [&](Host& h) {
        h.seed(1, 1, 901, 2);
        h.seed(1, .1, 902, 1);
        h.seed(1, .1, 903);
        (host.*edit)();
        apply(h, put(h, tx(1)));
        host.check_totals(4, (1 + .1 + .1 + .5) / 4, 3);
    };
    run(host, spec(), {.5});
    completed(host);
    CHECK(host.calculations == 1);
}

// Three units are bought at 100 for a fee of 3. At 103 the account holds 10000 - 3 + 3 * 3,
// also where the engine's sum of the fees has been changed by hand: the position's "average
// price and its open fees are the account's as well" (docs/native-settlement.md).
void equity_in_ten_digits() {
    RosterHost host;
    auto setup = spec("equity in ten digits", 3);
    setup.ten_digit_money = true;
    host.calculation = [&host](Host& h) {
        apply(h, put(h, tx(3)));
        CHECK(h.native_marked_equity(103) == 10006);
        host.misstate_fees();
        CHECK(h.native_marked_equity(103) == 10006);
    };
    run(host, setup, {100});
    completed(host);
    CHECK(host.calculations == 1);
}

// Three units are bought for a fee of 3 and held at the same price. A report that counts a fee
// when it is paid has a net profit of -3, also where the lot in the list has got another fee by
// hand: "a lot that a program changes by hand in the engine's list moves none of these three"
// (docs/native-settlement.md), and the open fees are one of them.
void fees_of_a_report() {
    RosterHost host;
    auto setup = spec("fees of a report", 3);
    setup.report_policy = NativeReportPolicy::KernelRecorded;
    setup.report_entry_fee_when_paid = true;
    host.calculation = [&host](Host& h) {
        apply(h, put(h, tx(3)));
        host.overcharge();
    };
    run(host, setup, {100});
    completed(host);
    ReportC report{};
    host.fill_report(&report);
    CHECK(report.net_profit == -3);
    BacktestEngine::free_report(&report);
}

} // namespace

int main() {
    test("script book totals follow every lot revision", script_book);
    test("native lot totals follow imports, fills and a fresh run", native_book<RosterHost>);
    test("the same with a host that is asked about each fill", native_book<AskedHost>);
    // expectation corrected: (.5 + .15 + .1 + .5) / 4 and fees of 2.5, those of the changed
    // list, -> those of the lots as booked.
    test("add after shifting half a unit between lots", [] { revised_book(&RosterHost::shift_units); });
    // expectation corrected: (.1 + .1 + 1 + .5) / 4 -> (1 + .1 + .1 + .5) / 4, for the same reason.
    test("add after swapping the first and third lots", [] { revised_book(&RosterHost::swap_lots); });
    test("add after putting the sum of the fees wrong", [] { revised_book(&RosterHost::misstate_fees); });
    test("the equity of a program in ten digits is its account's", equity_in_ten_digits);
    test("the open fees of a report are its account's", fees_of_a_report);
    return failures == 0 ? 0 : 1;
}
