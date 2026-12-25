// Target: at every price that the band of a margin call holds, a look finds the money there,
// and two whole units more.
//
// Red before the band existed: the account answered for one price at a time, so this file
// did not compile. Red before the two units: the band went on to where nothing was to spare.
#include <pineforge/order_money.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {
using namespace pineforge::order_machine;

int failures = 0;
#define CHECK(condition) do {                                                    \
    if (!(condition)) {                                                          \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                              \
    }                                                                            \
} while (0)

// Whole units at 100, sold when they are below zero. One share for opening and holding.
struct Held {
    Account account;

    Held(double capital, double share, Steps units, double tick = 0, double unit = 0)
        : account({1, tick, 0, 0, unit}, {capital, 1, share, share}) {
        account.booked({1, units, 100, true, 0, std::abs(units), {}}, 0);
    }

    bool short_at(double price) { return account.look(price, 0).sent; }
    PriceBand band(double here) const { return account.call_band(here); }
};

// 20 units with 1840 and nine tenths to cover: at 80 there are 1840 - 400 = 1440, and
// 1440 are needed. A little above, the need is rounded up past the equity. At 81 there
// are 1460 and 1458 needed.
void rounding_stays_outside() {
    Held bought(1840, .9, 20);
    CHECK(!bought.short_at(80));
    CHECK(bought.short_at(80.00000003)); // 1440.0000006 there, 1440.00000054 -> 1440.000001 needed
    const auto band = bought.band(100);
    CHECK(!band.holds(80.00000003));
    CHECK(!band.holds(81));
    // expectation corrected: 80.00001 -> 81.00001, because two whole units of money are
    // still to spare at an end of the band (order_money.hpp, call_band).
    CHECK(band.holds(81.00001));
    CHECK(band.holds(1e9)); // a rise never takes the money of a bought position
}

// 20 units sold with 1300 and half to cover: at 110 there are 1300 - 200 = 1100, and
// 1100 are needed. At 109.94 there are 1101.2 and 1099.4 needed, at 109.93 there are
// 1101.4 and 1099.3.
void a_sold_position_ends_above() {
    Held sold(1300, .5, -20);
    CHECK(!sold.short_at(110));
    CHECK(sold.short_at(110.0001));
    const auto band = sold.band(100);
    // expectation corrected: 109.9999 -> 109.93, for the same reason.
    CHECK(band.holds(109.93));
    CHECK(!band.holds(109.94));
    CHECK(!band.holds(110));
    CHECK(band.holds(.01));
}

// 20 units with 1197 and half to cover end at 80.3. A look puts 80.4 on the tick 80, where
// 797 are there and 800 needed. 80.9 is seen at 81: 817 there, 810 needed. Two are to spare
// from 80.5 on: 807 there, 805 needed. A price half a tick above that is seen there at worst.
void a_look_sees_the_tick() {
    Held bought(1197, .5, 20, 1);
    CHECK(bought.short_at(80.4));
    CHECK(!bought.short_at(80.9));
    const auto band = bought.band(100);
    CHECK(!band.holds(80.4));
    // expectation corrected: 80.9 -> 81.1, for the same reason.
    CHECK(band.holds(81.1));
}

// Two price units of 0.5 make this tick. 20 units sold with 1299: at 110 there are 1099 and
// 1100 needed. 109.25 goes to the unit 109.5 and from there to the tick 110.
void a_look_sees_the_unit_first() {
    Held sold(1299, .5, -20, 1, .5);
    CHECK(sold.short_at(109.25));
    const auto band = sold.band(100);
    CHECK(!band.holds(109.25));
    CHECK(band.holds(109.1));
}

// With the whole worth to cover, need and equity rise together. 10 units with 1100 keep
// 100 to spare at every price. With 1000 nothing is spare, and rounding alone decides.
void the_whole_worth() {
    Held spare(1100, 1, 10);
    CHECK(spare.band(100).holds(1));
    CHECK(spare.band(100).holds(1e9));
    Held bare(1000, 1, 10);
    CHECK(!bare.short_at(100));
    CHECK(bare.short_at(100.00000006)); // 1000.0000006 there, 1000.000001 needed
    CHECK(!bare.band(100).holds(100));
    CHECK(!bare.band(100).holds(100.00000006));
}

void nothing_to_ask() {
    constexpr double all = std::numeric_limits<double>::infinity();
    const auto every = [](const PriceBand& band) { return band.below == -all && band.above == all; };
    CHECK(every(Account({1, 0}, {1000, 1, .5, .5}).call_band(100)));
    CHECK(every(Held(1000, 0, 20).band(100)));
}

// At 70 there are 1840 - 600 = 1240, and 1260 are needed.
void short_here() {
    const auto band = Held(1840, .9, 20).band(70);
    CHECK(band.below == 70 && band.above == 70 && !band.holds(70));
}

// The account keeps its last answer. An account that gets the same book anew has none, and
// says the same behind a price, a fill, a result, a new rate and at a price outside.
// 20 units with 1200 and half to cover have 100 to spare at 90 and 150 at 95. Three more from
// 95 leave 7.5 there, and a result of 40 makes it 47.5. At a rate of .8 it is 286 there, and
// at 60 there are 516 where 552 are needed.
void the_kept_answer() {
    Held held(1200, .5, 20);
    double rate = 1;
    const auto as_anew = [&](double here, bool enough) {
        Account fresh({1, 0}, {1200, 1, .5, .5});
        fresh.rate(rate);
        fresh.restore(held.account.state());
        const auto first = held.band(here), again = held.band(here), anew = fresh.call_band(here);
        return first.below == anew.below && first.above == anew.above && again.below == anew.below
            && again.above == anew.above && anew.holds(here) == enough;
    };
    CHECK(as_anew(100, true) && as_anew(90, true));
    held.account.look(95, 0);
    CHECK(as_anew(95, true));
    held.account.booked({2, 3, 95, true, 0, 3, {}}, 0);
    CHECK(as_anew(95, true));
    held.account.book_result(40);
    CHECK(as_anew(95, true));
    rate = .8;
    held.account.rate(rate);
    CHECK(as_anew(95, true) && as_anew(60, false) && as_anew(95, true));
}

// Seven units of either side in an account of another money, with a fee of 3 for the order.
struct Seven {
    Account account;

    Seven(double capital, double share, Steps units, double tick, double price)
        : account({1, tick}, {capital, 5, share, share, Terms::PerOrder, 3}) {
        account.rate(.8);
        account.booked({1, units, price, true, 0, 7, {}}, 0);
    }
};

// The capital is the share to cover, the fee, and a little more. From each edge inwards
// the prices go in steps as fine as the ten digits of the need. None may find a shortage in
// an account that has two whole units less than the one that gave the band.
void two_units_to_spare_between_the_edges() {
    long asked = 0;
    for (const double share : {.1, .5, .9, .99, .999999, 1., 1.5})
        for (const Steps units : {Steps{7}, Steps{-7}})
            for (const double tick : {0., .01, .25})
                for (const double price : {3.25, 97.25, 4321.75})
                    for (const double more : {1e-8, 1e-5, .01, .3}) {
                        const double capital = 7 * price * 5 * .8 * share * (1 + more) + 3;
                        const auto band = Seven(capital, share, units, tick, price).account.call_band(price);
                        Seven poorer(capital - 2, share, units, tick, price);
                        for (const double edge : {band.below, band.above}) {
                            const double inwards = edge == band.below ? 1 : -1;
                            for (int i = 1; i <= 200; ++i) {
                                const double at = edge + inwards * i * 1.7e-10 * std::abs(edge);
                                if (!band.holds(at)) continue;
                                ++asked;
                                if (!poorer.account.look(at, 0).sent) continue;
                                std::fprintf(stderr, "FAIL share %g units %d tick %g price %g more %g: "
                                             "short at %.17g, held between %.17g and %.17g\n", share,
                                             int(units), tick, price, more, at, band.below, band.above);
                                ++failures;
                                break;
                            }
                        }
                    }
    CHECK(asked > 100000);
}
} // namespace

int main() {
    rounding_stays_outside();
    a_sold_position_ends_above();
    a_look_sees_the_tick();
    a_look_sees_the_unit_first();
    the_whole_worth();
    nothing_to_ask();
    short_here();
    the_kept_answer();
    two_units_to_spare_between_the_edges();
    if (!failures) std::puts("account call band: PASS");
    return failures ? 1 : 0;
}
