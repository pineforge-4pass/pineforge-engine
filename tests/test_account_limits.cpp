// Target: the limits that a run sets beside its account, asked alone.
//
// Red before the class existed: what a run counts for its limits stood in its
// driver and the two caps in its order link, so this file did not compile. The row
// about a percent was red while a script's limits were measured by a class of their own,
// and the rows about a band, a range, the end of a day, the moments of a loss and the
// units left to a call before the class could name them.
#include <orders/risk.hpp>
#include <pineforge/order_money.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <optional>
#include <utility>

namespace {
using namespace pineforge::order_machine;
using Kind = Limits::Kind;
using Refusal = Deal;

int failures = 0;
#define CHECK(condition) do {                                                    \
    if (!(condition)) {                                                          \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                              \
    }                                                                            \
} while (0)

// Only longs, at most 3 units in steps of 0.5, which is 6 steps, in at most two lots.
void an_opening_meets_the_first_limit_in_its_way() {
    Limits::Terms terms;
    terms.drawdown = Limits::Loss{100};
    terms.sells = false;
    terms.units = 3;
    terms.lots = 2;
    Limits limits(terms);
    const auto answer = [&](Side side, Steps opening, Steps held, std::size_t lots) {
        return limits.refuses(side, opening, held, lots, 0.5);
    };
    CHECK(!answer(Side::Buy, 3, 3, 1));                  // 3 + 3 = 6 steps
    CHECK(answer(Side::Buy, 4, 3, 1) == Refusal::Units); // 4 + 3 = 7
    CHECK(answer(Side::Buy, 1, 3, 2) == Refusal::Lots);  // a third lot
    CHECK(answer(Side::Buy, 4, 3, 2) == Refusal::Units); // both, and the units come first
    CHECK(answer(Side::Sell, 1, 0, 0) == Refusal::Direction);
    CHECK(!answer(Side::Sell, 0, 3, 2)); // it opens nothing
    // From 1000 down to 900 is the whole drawdown, and what opens nothing trades on.
    CHECK(!limits.look(1000));
    CHECK(limits.look(900).has_value());
    CHECK(answer(Side::Sell, 1, 0, 0) == Refusal::Stopped);
    CHECK(!answer(Side::Sell, 0, 3, 2));
}

// A run is open to every opening while each limit alone would let every one through. A loss
// that is allowed is in nobody's way before it is reached.
void a_run_is_open_until_a_limit_can_be_in_the_way() {
    Limits::Terms terms;
    terms.drawdown = Limits::Loss{100};
    Limits limits(terms);
    CHECK(limits.open());
    CHECK(!limits.look(1000));
    CHECK(limits.open());
    CHECK(limits.look(900).has_value());
    CHECK(!limits.open());
    const auto open_with = [](auto declare) {
        Limits::Terms one;
        declare(one);
        return Limits(one).open();
    };
    CHECK(!open_with([](Limits::Terms& one) { one.buys = false; }));
    CHECK(!open_with([](Limits::Terms& one) { one.sells = false; }));
    CHECK(!open_with([](Limits::Terms& one) { one.units = 3; }));
    CHECK(!open_with([](Limits::Terms& one) { one.lots = 2; }));
}

// A drawdown of 100 for the run, and two fills a day.
void the_first_limit_reached_names_the_stop() {
    Limits::Terms terms;
    terms.drawdown = Limits::Loss{100};
    terms.day_fills = 2;
    Limits limits(terms);
    const auto reaches = [&](double equity, Kind kind, double observed) {
        const auto found = limits.look(equity);
        return found && found->kind == kind && found->observed == observed
            && limits.stopped() == kind;
    };
    limits.start_day(1, 0);
    limits.filled(1000);
    limits.filled(1000);
    CHECK(reaches(950, Kind::DayFills, 2)); // the drawdown is 1000 - 950 = 50
    CHECK(!limits.look(940));               // the day has its stop
    limits.start_day(2, 0);
    CHECK(!limits.stopped());
    limits.filled(1000);
    limits.filled(1000);
    CHECK(reaches(900, Kind::Drawdown, 100)); // both at once
    limits.start_day(3, 0);
    CHECK(limits.stopped() == Kind::Drawdown); // it holds for the rest of the run
    CHECK(!limits.look(800));
}

// A percent is reached unless less than its share is gone. The percent is divided by 100
// first, and that is rounded: 1000 * (7 / 100) is 70, but 100 * (7 / 100) is the number
// just above 7 and 100 * (57 / 100) the one just below 57.
void a_percent_is_reached_unless_less_is_gone() {
    const auto part = [](double percent) {
        Limits::Loss most;
        most.percent = percent;
        return most;
    };
    CHECK(part(7).reached(1000, 930) == 70.0);
    CHECK(!part(7).reached(1000, std::nextafter(930.0, 1000.0)));
    CHECK(!part(7).reached(100, 93));
    CHECK(part(7).reached(100, std::nextafter(93.0, 0.0)) == std::nextafter(7.0, 8.0));
    CHECK(part(57).reached(100, std::nextafter(43.0, 100.0)) == std::nextafter(57.0, 0.0));
    // From an equity of 0 the share is 0, and a loss of 0 is not less. Nor is a loss that is
    // no number.
    CHECK(part(7).reached(0, 0) == 0.0);
    CHECK(part(7).reached(1000, std::numeric_limits<double>::quiet_NaN()) == 70.0);
    // The sum of 50 counts from every equity, or only from one above zero.
    Limits::Loss sum{50};
    CHECK(sum.reached(0, -50) == 50.0);
    sum.sum_above = 0;
    CHECK(sum.reached(1000, 950) == 50.0);
    CHECK(!sum.reached(0, -50));
}

// The run may lose 100 from its highest equity, and a day 50. Behind the stop for the run the
// day is not measured any more. Where a stop leaves the calls a number of units, an order that
// waits can still open a lot, and each limit is asked until it is reached itself.
void a_stop_that_binds_calls_leaves_the_other_limits() {
    Limits::Terms terms;
    terms.drawdown = Limits::Loss{100};
    terms.day_loss = Limits::Loss{50};
    for (const bool binds : {false, true}) {
        if (binds) terms.left_to_calls = 0;
        Limits limits(terms);
        limits.start_day(1, 0);
        CHECK(!limits.look(1000));
        CHECK(limits.look(900).has_value()); // 1000 - 900 = 100 for the run
        limits.start_day(2, 0);
        CHECK(!limits.look(900));
        CHECK(limits.look(850).has_value() == binds); // 900 - 850 = 50 for the day
        CHECK(limits.stopped(Kind::Drawdown) && limits.stopped(Kind::DayLoss) == binds);
    }
}

// The same two limits at moments of their own. The first look of the run gives the highest
// equity, and later only a close raises it. The day begins with the account's first price in it.
void a_loss_is_asked_at_its_own_moments() {
    Limits::Terms terms;
    terms.drawdown = Limits::Loss{100};
    terms.day_loss = Limits::Loss{50};
    terms.drawdown_at = Limits::Moment::Close;
    terms.day_loss_at = Limits::Moment::Price;
    Limits limits(terms);
    CHECK(!limits.asks_prices()); // no day has begun
    limits.start_day(1, 0);
    CHECK(limits.asks_prices());
    CHECK(!limits.look(1000));
    CHECK(limits.state().peak == 1000.0 && !limits.state().day_open);
    limits.at_price(1010, false);
    CHECK(limits.state().day_open == 1010.0);
    CHECK(!limits.look(1300) && limits.state().peak == 1000.0);
    limits.closed(1050);
    CHECK(limits.state().peak == 1050.0);
    limits.at_price(961, true); // 1010 - 961 = 49, and a look asks neither of them
    CHECK(limits.due().empty() && !limits.look(900));
    limits.at_price(960, false); // the price of the last look
    CHECK(limits.due().empty());
    limits.between_lots(960); // 1010 - 960 = 50
    limits.closed(950);       // 1050 - 950 = 100
    CHECK(limits.stopped(Kind::DayLoss) && limits.stopped(Kind::Drawdown));
    // The next look tells what was reached, in its order.
    const auto first = limits.look(950), second = limits.look(950);
    CHECK(first && first->kind == Kind::DayLoss && first->observed == 50);
    CHECK(second && second->kind == Kind::Drawdown && second->observed == 100);
    CHECK(!limits.look(950));
}

// The limits that a round reaches share one close, and it has the name of the last one.
void the_last_limit_reached_signs_the_close() {
    using Reason = pine::orders::Risk::Reason;
    pineforge::NativeOrderRules rules;
    rules.drawdown_behind_closes = rules.day_loss_at_each_price = rules.risk_limits_stop_calls = true;
    pine::orders::RiskLimits limits;
    limits.drawdown.amounts[0] = 100;
    limits.loss_per_day.amounts[0] = 50;
    limits.fills_per_day = 1;
    pine::orders::Risk script(1000, rules);
    script.declare(limits);
    script.next_day(1000);
    script.at_price(1000, false);
    script.closed(900);
    CHECK(script.pending_balance() == Reason::Drawdown);
    script.filled(900);
    CHECK(script.pending_balance() == Reason::FillsPerDay && !script.stopped(Kind::DayFills));
    script.at_price(900, true);
    CHECK(script.pending_balance() == Reason::LossPerDay);
    CHECK(script.stopped(Kind::Drawdown) && script.stopped(Kind::DayLoss));
}

using pineforge::order_action::Arithmetic;

// An account of 1000 that holds so many units from one price, below zero for a short.
struct Holding {
    Account account;
    Holding(Steps steps, double price, double tick, Arithmetic how = Arithmetic::TenDigits)
        : account(market(tick, how), terms(how)) {
        Account::State state;
        if (steps) state.lots.push_back({1, steps, price, {}});
        account.restore(std::move(state));
    }
    static Market market(double tick, Arithmetic how) {
        Market market;
        market.step = {1.0, how};
        market.tick = tick;
        return market;
    }
    static Terms terms(Arithmetic how) {
        Terms terms;
        terms.capital = 1000;
        terms.arithmetic = how;
        return terms;
    }
};

// The first losing day stops the run. Five units are held from 100, and closed trades have lost
// so much.
void a_day_ends_with_its_open_lots_or_without() {
    const auto lost = [](bool with_open_lots, double closed, double last) {
        Limits::Terms terms;
        terms.loss_days = 1;
        terms.days_end_with_open_lots = with_open_lots;
        Limits limits(terms);
        Holding book(0, 0, 0);
        Account& account = book.account;
        limits.start_day(1, limits.day_end(account, 0));
        Account::State state;
        state.loss = closed;
        state.lots.push_back({1, 5, 100, {}});
        account.restore(std::move(state));
        limits.start_day(2, limits.day_end(account, last));
        return limits.look(1000).has_value();
    };
    CHECK(lost(true, 0, 99) && !lost(false, 0, 99));   // 5 * (99 - 100) = -5
    CHECK(!lost(true, 5, 104) && lost(false, 5, 104)); // 5 * (104 - 100) - 5 = 15
}

// Ten units from 100 in ticks of 0.25. Half of a drawdown of 100 goes each way: 50 are
// 5 points, and an edge comes in by a tick. The band ends a hair inside 95.25 and 104.75.
void a_band_leaves_half_a_drawdown_each_way() {
    Limits::Terms terms;
    terms.drawdown = Limits::Loss{100};
    for (const Steps steps : {10, -10}) {
        const Holding held(steps, 100, 0.25);
        Limits limits(terms);
        CHECK(!limits.band(held.account, 100).holds(100)); // the first look counts its equity
        CHECK(!limits.look(held.account.equity(100)));
        const PriceBand band = limits.band(held.account, 100);
        CHECK(band.holds(95.5) && band.holds(104.5));
        CHECK(!band.holds(95.25) && !band.holds(104.75));
    }
    // A day that may lose 50 is measured from its first equity, so only the way down ends.
    terms = {};
    terms.day_loss = Limits::Loss{50};
    terms.day_fills = 1;
    const Holding held(10, 100, 0.25);
    Limits limits(terms);
    limits.start_day(1, 0);
    CHECK(!limits.look(held.account.equity(100)));
    const PriceBand band = limits.band(held.account, 100);
    CHECK(band.holds(95.5) && band.holds(1000));
    CHECK(!band.holds(95.25));
    // The day's one fill is counted. The next look has a stop to book, and behind it the
    // day has nothing left to reach.
    limits.filled(held.account.equity(100));
    CHECK(!limits.band(held.account, 100).holds(100));
    CHECK(limits.look(held.account.equity(100)).has_value());
    CHECK(limits.band(held.account, 100).holds(1));
}

// While nothing is held no price loses anything, so no look can find a limit that this one has not
// found: a sum or a percent, and also in an account that adds each lot by itself.
void a_band_without_a_position_has_no_edge() {
    for (const auto how : {Arithmetic::TenDigits, Arithmetic::Plain})
        for (const auto& most : {Limits::Loss{100}, Limits::Loss{{}, 5}}) {
            Limits::Terms terms;
            terms.drawdown = terms.day_loss = most;
            const Holding flat(0, 0, 0.25, how);
            Limits limits(terms);
            limits.start_day(1, 0);
            CHECK(!limits.look(flat.account.equity(100)));
            const PriceBand band = limits.band(flat.account, 100);
            CHECK(band.holds(1) && band.holds(1e9));
        }
}

bool same(const Limits::State& a, const Limits::State& b) {
    return a.day == b.day && a.fills == b.fills && a.peak == b.peak && a.day_open == b.day_open
        && a.losses.count() == b.losses.count()
        && a.losses.previous_close() == b.losses.previous_close() && a.stops == b.stops;
}

// Two sets of the same limits beside one account. One looks at every price, the other
// only outside its band. They have to stop at the same looks and to count the same, also
// where the price goes to the last number inside one edge and then inside the other.
void a_band_spares_only_looks_that_find_nothing() {
    std::uint64_t seed = 1;
    const auto below = [&](int count) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return static_cast<int>(seed % static_cast<std::uint64_t>(count));
    };
    const auto one_of = [&](std::initializer_list<double> values) {
        return values.begin()[below(static_cast<int>(values.size()))];
    };
    const auto loss = [&] {
        Limits::Loss most;
        if (below(3)) most.sum = 5 + below(60);
        if (!most.sum || !below(4)) most.percent = one_of({0.5, 2, 7, 150});
        if (!below(3)) most.sum_above = 0;
        return most;
    };
    int spared = 0, reached = 0, missed = 0;
    for (int run = 0; run < 800; ++run) {
        const auto how = run < 400 ? Arithmetic::TenDigits : Arithmetic::Plain;
        Limits::Terms terms;
        if (below(3)) terms.drawdown = loss();
        if (below(3)) terms.day_loss = loss();
        if (!below(3)) terms.loss_days = 1 + below(3);
        if (!below(3)) terms.day_fills = 2 + below(6);
        Holding book(0, 0, below(2) ? 0.25 : 0, how);
        Account& account = book.account;
        Limits every(terms), outside(terms);
        const PriceBand none{0, 0};
        PriceBand band = none;
        double price = 100;
        for (int step = 0; step < 100; ++step) {
            const int turn = step ? below(12) : 0;
            if (turn == 0) { // a day begins
                const double booked = account.state().gain - account.state().loss;
                every.start_day(step, booked);
                outside.start_day(step, booked);
                band = none;
            } else if (turn == 1) { // a fill leaves up to two lots and a result
                Account::State next;
                next.gain = account.state().gain + below(30);
                next.loss = account.state().loss + below(30);
                if (const Steps steps = below(21) - 10) {
                    next.lots.push_back({1, steps, price, {}});
                    if (below(2)) next.lots.push_back({2, steps, price + below(9) - 4, {}});
                }
                account.restore(std::move(next));
                every.filled(account.equity(price));
                outside.filled(account.equity(price));
                band = none;
            } else if (turn == 2) {
                account.rate(one_of({0.5, 1, 1.25}));
                band = none;
            } else if (turn < 6 && band.below > 0) {
                price = std::nextafter(band.below, band.above);
            } else if (turn < 9 && band.above > 0 && std::isfinite(band.above)) {
                price = std::nextafter(band.above, band.below);
            } else {
                price = std::max(1.0, price + (below(81) - 40) / 16.0);
            }
            const double equity = account.equity(price);
            const auto found = every.look(equity);
            if (band.holds(price)) {
                outside.passed(equity);
                spared += band.below > 0;
            } else {
                outside.look(equity);
                band = outside.band(account, price);
            }
            reached += found.has_value();
            missed += !same(every.state(), outside.state());
        }
    }
    CHECK(missed == 0);
    CHECK(spared > 200); // inside an edge below, not on a flat book
    CHECK(reached > 100);
}

// Up to five lots bought on tenths in an account that adds each of them by itself. The
// drawdown is what lies between the equities at two prices, to the last bit. Where the
// range of the equity spares a look, the look at the equity itself would find nothing.
void a_range_spares_only_looks_that_find_nothing() {
    constexpr auto plain = pineforge::order_action::Arithmetic::Plain;
    Terms terms;
    terms.capital = 1000;
    terms.arithmetic = plain;
    int spared = 0, reached = 0, missed = 0;
    for (int lots = 1; lots <= 5; ++lots) {
        Account::State state;
        for (int i = 0; i < lots; ++i)
            state.lots.push_back({static_cast<Ticket>(i + 1), 1 + i, (7 + 3 * i) / 10.0, {}});
        Account account({{1, plain}, 0}, terms);
        account.restore(std::move(state));
        for (int from = 1; from <= 30; ++from) {
            const double top = account.equity(from / 10.0), lost = top - account.equity(0.3);
            for (const double sum : {std::nextafter(lost, 0.0), lost, std::nextafter(lost, 1000.0)}) {
                if (!(sum > 0)) continue;
                Limits::Terms most;
                most.drawdown = Limits::Loss{sum};
                Limits limits(most);
                CHECK(!limits.look(top));
                for (int tenth = from; tenth >= 0; --tenth) {
                    const double equity = account.equity(tenth / 10.0);
                    const auto range = account.equity_range(tenth / 10.0);
                    missed += !(range.least <= equity && equity <= range.most);
                    Limits asked = limits;
                    const bool found = asked.look(equity).has_value();
                    reached += found;
                    if (!limits.idle(range.least, range.most)) continue;
                    ++spared;
                    missed += found || !same(asked.state(), limits.state());
                }
            }
        }
    }
    CHECK(missed == 0);
    CHECK(spared > 1000 && reached > 500);
}

// Behind a break in its hours the same day can be asked for again.
void a_day_lasts_until_the_moment_it_was_given() {
    constexpr auto always = std::numeric_limits<std::int64_t>::min();
    Limits limits(Limits::Terms{});
    CHECK(limits.until() == always);
    limits.start_day(1, 0, 500);
    CHECK(limits.until() == 500);
    limits.start_day(1, 0, 900);
    CHECK(limits.until() == 900);
    // Counts that are put back can belong to any day.
    limits.restore(limits.state());
    CHECK(limits.until() == always);
}

// One fill a day, or one losing day, and what the limit leaves to a call: no number, none or
// three. The count binds the calls of the run at once. The account's margin call has all its
// units until a look has found the limit.
void a_reached_limit_says_what_a_call_still_has() {
    constexpr Steps all = std::numeric_limits<Steps>::max();
    const auto left = [](const Limits& limits, Steps to_the_run, Steps to_the_account) {
        return limits.left_to_call(false) == to_the_run && limits.left_to_call(true) == to_the_account;
    };
    for (const auto number : {std::optional<Steps>{}, std::optional<Steps>{0}, std::optional<Steps>{3}}) {
        const Steps some = number.value_or(all);
        Limits::Terms terms;
        terms.left_to_calls = number;
        terms.day_fills = 1;
        Limits fills(terms);
        fills.start_day(1, 1000);
        CHECK(left(fills, all, all));
        fills.filled(1000);
        CHECK(left(fills, some, all));
        CHECK(fills.look(1000).has_value());
        CHECK(left(fills, some, some));
        // The stop is in the way of a fill only where it leaves the calls no number.
        CHECK(fills.refuses(Side::Buy, 1, 0, 0, 0.5) == (number ? Refusal::None : Refusal::Stopped));
        fills.start_day(2, 1000);
        CHECK(left(fills, all, all));

        terms.day_fills.reset();
        terms.loss_days = 1;
        Limits days(terms);
        days.start_day(1, 1000);
        CHECK(left(days, all, all));
        days.start_day(2, 999);
        CHECK(left(days, some, all));
        CHECK(days.look(999).has_value());
        days.start_day(3, 1001);
        CHECK(left(days, some, some)); // for the rest of the run
    }
}

// A script states its rules on every bar. Two accounts have the same ones, and one of them hears
// them again around every step. They stay the same, also behind a limit that has been reached and
// a day that has begun in between. Another rule counts from its call on.
void rules_stated_again_change_nothing() {
    using pine::orders::Risk;
    for (const bool stops_calls : {false, true}) {
        pineforge::NativeOrderRules rules;
        rules.risk_limits_stop_calls = stops_calls;
        rules.day_loss_at_each_price = rules.drawdown_behind_closes = rules.loss_days_count_open = true;
        pine::orders::RiskLimits limits;
        limits.drawdown.amounts[0] = 100;
        limits.loss_per_day.amounts[1] = 1.5;
        limits.fills_per_day = 2;
        limits.losing_days = 2;
        Risk once(1000, rules), often(1000, rules);
        once.declare(limits);
        const auto both = [&](auto step) {
            often.declare(limits);
            step(once);
            step(often);
            often.declare(limits);
            CHECK(same(once.state(), often.state()));
            CHECK(once.refuses() == often.refuses());
            CHECK(once.pending_balance() == often.pending_balance());
        };
        // Each day has its two fills and loses 20 of what it began with, more than 1.5 percent.
        // The second one is the second lost day and stops the run. The third stands 100 below the
        // highest, which counts only where a stop binds the calls alone and the others are asked on.
        both([](Risk& risk) { risk.next_day(1000); });
        for (const double begin : {1000.0, 970.0, 900.0}) {
            const bool asked = stops_calls || !once.losing_days_reached();
            both([&](Risk& risk) { risk.at_price(begin, false); });
            both([&](Risk& risk) { risk.filled(begin); });
            both([&](Risk& risk) { risk.closed(begin - 10); });
            both([&](Risk& risk) { risk.filled(begin - 10); });
            CHECK((once.pending_balance() == Risk::Reason::FillsPerDay) == stops_calls);
            both([&](Risk& risk) { risk.at_price(begin - 20, true); });
            CHECK((once.pending_balance() == Risk::Reason::LossPerDay) == asked);
            CHECK(once.stopped(Kind::DayLoss) == asked);
            both([&](Risk& risk) { risk.passed(begin - 20, true); });
            CHECK(once.fills_reached());
            both([&](Risk& risk) { risk.next_day(begin - 20); });
        }
        CHECK(once.losing_days_reached() && once.stopped(Kind::Drawdown) == stops_calls);

        // The first rules count also where they bound nothing.
        Risk other(1000, rules);
        other.declare({});
        CHECK(other.terms().left_to_calls.has_value() == stops_calls);
        other.next_day(1000);
        other.filled(1000);
        CHECK(!other.refuses());
        limits = {};
        limits.fills_per_day = 1;
        other.declare(limits);
        CHECK(other.terms().day_fills == std::uint64_t{1} && other.refuses() == stops_calls);
    }
}
} // namespace

int main() {
    an_opening_meets_the_first_limit_in_its_way();
    a_run_is_open_until_a_limit_can_be_in_the_way();
    the_first_limit_reached_names_the_stop();
    a_percent_is_reached_unless_less_is_gone();
    a_stop_that_binds_calls_leaves_the_other_limits();
    a_loss_is_asked_at_its_own_moments();
    the_last_limit_reached_signs_the_close();
    a_day_ends_with_its_open_lots_or_without();
    a_band_leaves_half_a_drawdown_each_way();
    a_band_without_a_position_has_no_edge();
    a_band_spares_only_looks_that_find_nothing();
    a_range_spares_only_looks_that_find_nothing();
    a_day_lasts_until_the_moment_it_was_given();
    a_reached_limit_says_what_a_call_still_has();
    rules_stated_again_change_nothing();
    if (!failures) std::puts("account limits: PASS");
    return failures ? 1 : 0;
}
