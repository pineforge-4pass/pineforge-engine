#include <pineforge/order_machine.hpp>

#include <iostream>
#include <optional>

using namespace pineforge::order_machine;

namespace {

int failures = 0;

// One unit is sent far above (below) and has its turn at an opening at this price.
void pays(const char* what, const Market& market, Side side, Price price, double opening, double expected) {
    const auto grid = market.tick == 0 ? std::optional{PriceSteps{0.25}} : std::nullopt;
    Machine book(market, nullptr, nullptr, grid);
    book.jump(side == Side::Buy ? 110 : 90);
    book.place(book.quote({"order", "order"}, side, 1, price));
    book.start();
    const auto fills = book.jump(opening);
    const double paid = fills.size() == 1 ? fills[0].price : 0;
    if (paid == expected) return;
    ++failures;
    std::cerr << "FAIL: " << what << (side == Side::Buy ? ", a purchase" : ", a sale") << " at " << opening
              << " pays " << paid << ", expected " << expected << '\n';
}

// Two ticks of 1 against the order. "Limits have no slippage. A run can give them some, ...:
// such a limit slips like a stop, but none is booked beyond its level" (docs/order-machine.md).
// The limit stands at 100. A purchase that opens at 97 then pays 97 + 2 = 99, at 98 it pays
// 98 + 2 = 100, and from 99 on its level holds it at 100. A sale is the mirror: 103 - 2 = 101.
// A market order and a stop pay 97 + 2 = 99 (103 - 2 = 101) in both runs.
void as_far_as_its_level() {
    struct Row {
        double opening, without, with; // from 100 for a purchase, the mirror for a sale
    };
    for (const int way : {1, -1}) {
        const auto side = way > 0 ? Side::Buy : Side::Sell;
        const auto at = [&](double offset) { return 100 + way * offset; };
        for (const bool slips : {false, true}) {
            Market market{1, 1, 2};
            market.limits_slip = slips;
            for (const Row& row : {Row{-3, -3, -1}, Row{-2, -2, 0}, Row{-1, -1, 0}, Row{0, 0, 0}})
                pays(slips ? "a limit with slippage" : "a limit without slippage", market, side,
                     {Price::Limit, 100}, at(row.opening), at(slips ? row.with : row.without));
            pays("a market order", market, side, {}, at(-3), at(-1));
            pays("a stop", market, side, {Price::Stop, at(-4)}, at(-3), at(-1));
        }
    }
}

// Fills on a tick of 0.25 in a machine whose levels have no tick. The nearest tick of 100.20 is
// 100.25, that of 100.05 is 100.00. "`Directional` rounds toward the region the order needs: a
// buy limit down, a sell limit up, a stop and a market fill to the adverse side"
// (docs/pages/native-engine.md): there the limit at 102 buys from 100.00, and the one at 98
// sells from 100.25. Two ticks of slippage are 0.50 more for a purchase and 0.50 less for a sale.
void on_the_tick_first() {
    struct Row {
        bool nearest;
        Side side;
        double opening, market, limit;
    };
    const Row rows[] = {{true, Side::Buy, 100.20, 100.75, 100.75},
                        {false, Side::Buy, 100.20, 100.75, 100.50},
                        {true, Side::Sell, 100.05, 99.50, 99.50},
                        {false, Side::Sell, 100.05, 99.50, 99.75}};
    for (const Row& row : rows) {
        Market market{1, 0, 0.50};
        market.limits_slip = true;
        market.fills = {0.25, row.nearest};
        pays("a market order on the grid", market, row.side, {}, row.opening, row.market);
        pays("a limit on the grid", market, row.side, {Price::Limit, row.side == Side::Buy ? 102. : 98.},
             row.opening, row.limit);
    }
}

// "The price of a fill with slippage on a price grid: the price of its tick plus the slippage, or in ten
// digits a whole count of ticks times the tick" (docs/pages/native-engine.md, "How the account reckons").
// The opening at 79.8 is 399 ticks of 0.2, and with one more they are 400, or 80. Added up, the two prices
// come to a last digit more.
void slippage_in_ticks() {
    using pineforge::order_action::Arithmetic;
    const double tick = 0.2, sum = 399 * tick + tick;
    for (const auto how : {Arithmetic::TenDigits, Arithmetic::Plain}) {
        Market market{{1, how}, 0, tick};
        market.fills = {tick, true};
        pays("a market order with slippage", market, Side::Buy, {}, 79.8, how == Arithmetic::Plain ? sum : 80);
    }
    if (sum != 80) return;
    ++failures;
    std::cerr << "FAIL: the two prices are the same here\n";
}

struct Book : Machine {
    using Machine::Machine;
    using Machine::place_price;
};

// The first price at which an order counts as reached, and one just before it. The market alone
// says how a level counts: as written, on the nearest tick, or on the tick that the order asks
// for. The tick is 0.25, and the run asks for one tick past a limit. What
// docs/pages/native-engine.md says about it:
// "A resting level works at the tick its order needs: up for a buy stop or a sell limit, down for
// a sell stop or a buy limit, and a trail starts like a limit." So the stop at 100.30 works at
// 100.50, the limit at 99.90 at 99.75, and the trail of a sale starts from 101.10 at 101.25.
// "The distance that a limit needs is counted in ticks from the level's tick." That is 99.50.
// "A trail's best price takes its nearest tick with `HalfUp` and the next one on its favourable
// side with `Directional`." 102.10 is 102.00 there, or 102.25. The stop lies 0.50 behind it.
// "With `order_rules.trail_meets_at_best` the best price is the price itself, and only the stop
// goes to a tick." 0.50 behind 102.10 is 101.60, and as a sale's stop that is 101.50 in both.
// "A print counts at its nearest tick with `HalfUp`, and with `Directional` at the next one up or
// down, as its order needs." 100.375 lies halfway and is 100.50, and so is all beyond 100.25.
void where_a_level_counts() {
    struct Edge {
        double before, from;
    };
    struct Row {
        const char* way;
        TickGrid levels;
        Edge stop, limit, start, trail, trail_as_it_is;
    };
    const Row rows[] = {
        {"as written", {}, {100.29, 100.30}, {99.66, 99.65}, {101.09, 101.10}, {101.61, 101.60}, {101.61, 101.60}},
        {"on the nearest tick", {0.25, true},
         {100.37, 100.375}, {99.625, 99.62}, {101.12, 101.125}, {101.625, 101.62}, {101.625, 101.62}},
        {"on the tick that it asks for", {0.25, false},
         {100.25, 100.26}, {99.75, 99.74}, {101.00, 101.01}, {102.00, 101.99}, {101.75, 101.74}}};
    for (const Row& row : rows) {
        Market market{1, 0, 0, 0.25};
        market.levels = row.levels;
        const auto counts = [&](const char* what, const Edge& edge, auto&& reached) {
            const bool early = reached(edge.before), due = reached(edge.from);
            if (!early && due) return;
            ++failures;
            std::cerr << "FAIL: " << what << ' ' << row.way << (early ? " counts at " : " does not count at ")
                      << (early ? edge.before : edge.from) << '\n';
        };
        const auto play = [&](Price price, auto&& watch) {
            Book book(market, nullptr, nullptr, PriceSteps{0.25});
            book.jump(100);
            book.place(book.quote({"order", "order"}, Side::Buy, 1, price));
            book.start();
            watch(book, [&](double print) { return book.point(print).size() == 1; });
        };
        play({Price::Stop, 100.30}, [&](Book&, auto&& trades) { counts("a stop", row.stop, trades); });
        play({Price::Limit, 99.90}, [&](Book&, auto&& trades) { counts("a limit", row.limit, trades); });
        for (const bool as_it_is : {false, true}) {
            market.trail_meets_at_best = as_it_is;
            play({}, [&](Book& book, auto&& trades) {
                book.jump(100);
                book.start();
                book.place_price({"trail", "trail"}, Side::Sell, {Price::Trail, 101.10, 0.50}, 0, Scope{}, true);
                counts("a trail's start", row.start, [&](double print) {
                    book.point(print);
                    return !book.orders().empty() && book.orders().front().armed;
                });
                book.point(102.10);
                if (as_it_is) counts("the stop behind a best price that is no tick", row.trail_as_it_is, trades);
                else counts("a trail's stop", row.trail, trades);
            });
        }
    }
}

} // namespace

int main() {
    as_far_as_its_level();
    on_the_tick_first();
    slippage_in_ticks();
    where_a_level_counts();
    return failures != 0;
}
