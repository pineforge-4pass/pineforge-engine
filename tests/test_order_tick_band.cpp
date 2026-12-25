#include <orders/call.hpp>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pineforge::QuantityIntent;

void expect(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}

struct Grid {
    double scale, move;

    double unit() const { return 1.0 / scale; }
    Market market() const {
        return {1, move / scale, 0, 0, unit()};
    }
};

void direct(Side side) {
    const Grid charts[] = {
        {100, 1}, {1000, 1}, {100, 25}, {100000, 1}, {1, 1}, {1, 5}};
    for (const auto& grid : charts) {
        const auto market = grid.market();
        const double tick = market.tick;
        const double band = 0.01 / grid.scale;
        const double distance = band / grid.scale;
        constexpr double k = 1000;
        for (auto kind : {Price::Limit, Price::Stop, Price::Trail}) {
            const double d = Price{kind}.reached_above(side) ? 1 : -1;
            const auto placed = [&](double price) {
                return on_tick({kind, price}, side, tick, market.unit).level;
            };
            // The sum can round outwards. Compare the difference from the
            // known tick in price steps to find the last price still on it.
            const double edge = k * tick + d * distance;
            // expectation corrected: edge * grid.scale -> edge / grid.unit(), because rule 12a divides by 1 / pricescale.
            const double past = d * (edge / grid.unit() - k * grid.move);
            const double last = past <= band ? edge : std::nextafter(edge, k * tick);
            const double next = std::nextafter(last, (k + d) * tick);
            const auto chart = std::to_string(grid.scale) + "/" + std::to_string(grid.move);
            // Prices made up; the rule is recorded.
            expect(placed(last) == k * tick, chart + ": last price inside left its tick");
            expect(placed(next) == (k + d) * tick, chart + ": first price outside stayed");
            // At scale 1 the distance from zero equals the band exactly.
            expect(placed(d * distance) == 0, chart + ": the edge at zero left its tick");
        }
    }
}

// Synthetic levels straddling rule 1's edge at 100. At scale one the
// sum rounds outwards; at scale 100 it is the last double still inside.
template<int Scale, int Move>
void tick_only(Side side) {
    constexpr double tick = double(Move) / Scale;
    const auto declared = fill_run_grid(tick, 1, Scale, Move);
    const auto inferred = fill_run_grid(tick, 1);
    for (auto kind : {Price::Limit, Price::Stop, Price::Trail}) {
        const double d = Price{kind}.reached_above(side) ? 1 : -1;
        const double last = Scale == 1 ? std::nextafter(100 + d * 0.01, 100.0)
                                       : 100 + d * 0.000001;
        const double next = std::nextafter(last, 100 + d);
        for (auto steps : {declared.prices, inferred.prices, PriceSteps{}}) {
            expect(on_tick({kind, last}, side, tick, steps).level == 100,
                   "last price inside left its tick");
            expect(on_tick({kind, next}, side, tick, steps).level == 100 + d * tick,
                   "first price outside stayed");
        }
    }
}

// A finer price step narrows the allowance even with the same tick.
void price_step(Side side) {
    const double d = side == Side::Buy ? 1 : -1;
    const auto stop = [&](Market grid, double expected, bool fills) {
        Machine m(grid);
        m.jump(100 - d);
        m.start();
        m.order({"S", "S", 2}, side, 1, {Price::Stop, 100 + d * 0.0001});
        expect(m.orders().size() == 1, "NOT COMPARED: expected one stop, got " +
                                      std::to_string(m.orders().size()));
        const double placed = m.orders().front().price.level;
        expect(placed == expected, "expected stop at " + std::to_string(expected) +
                                   ", got " + std::to_string(placed));
        expect(m.point(100).size() == (fills ? 1u : 0u), "wrong fill count at the touch");
    };
    Market grid = Grid{4, 1}.market();
    auto cents = grid;
    cents.unit = 0.01;
    stop(cents, 100 + d * grid.tick, false);
    stop(grid, 100, true);
}

// The two sides have the same spacing in price steps around these ticks.
// Take the adjacent double in steps before converting back to a price.
void orders(Side side, Grid grid, double k, double last_above) {
    const auto market = grid.market();
    const double centre = k * grid.move;
    const double d = side == Side::Buy ? 1 : -1;
    for (bool outside : {false, true}) {
        const auto price = [&](double direction) {
            const double last = centre + direction * (last_above - centre);
            return (outside ? std::nextafter(last, centre + direction) : last) * grid.unit();
        };
        const double stop = price(d), limit = price(-d);
        const double move = outside ? d : 0;
        const double stop_tick = (k + move) * market.tick;
        const double limit_tick = (k - move) * market.tick;
        Machine m(market);
        m.start();
        m.order({"H", "H", 2}, side, 1);
        m.jump(k * market.tick);
        m.start();
        m.order({"S", "S", 2}, side, 1, {Price::Stop, stop});
        m.order({"L", "L", 2}, side, 1, {Price::Limit, limit});
        m.exit({"X", "X", 4}, {}, QuantityIntent::all(),
               {{Price::Limit, stop}, {Price::Stop, limit}});
        const auto& work = m.lots().at(0).exits.at(0).work;
        // Prices made up; the rule is recorded.
        expect(m.orders().at(0).price.level == stop_tick, "order stop on wrong tick");
        expect(m.orders().at(1).price.level == limit_tick, "order limit on wrong tick");
        expect(work.at(0).level == stop_tick, "exit limit on wrong tick");
        expect(work.at(1).level == limit_tick, "exit stop on wrong tick");
    }
}

void whole_ticks(Side side) {
    orders(side, {1, 1}, 100, std::nextafter(100 + 0.01, 100.0));
}

void stop_limit(Side side) {
    const double d = side == Side::Buy ? 1 : -1;
    const auto beyond = [](double direction) {
        const double last = std::nextafter(100 + direction * 0.01, 100.0);
        return std::nextafter(last, 100 + direction);
    };
    Machine m(Grid{1, 1}.market());
    m.start();
    m.order({"B", "B", 2}, side, 1, {Price::StopLimit, beyond(d), beyond(-d)});
    const auto& price = m.orders().at(0).price;
    // Prices made up; the rule is recorded.
    expect(price.level == 100 + d && price.limit == 100 - d, "stop-limit lost a tick");
}

void five_steps(Side side) {
    orders(side, {1, 5}, 200, 1000 + 0.01);
}

void quarter_ticks(Side side) {
    orders(side, {100, 25}, 200, std::nextafter(5000 + 0.01 / 100, 5000.0));
}

// Below zero a level counts toward zero, and one tick farther from zero if a
// rising price reaches it. The rule and the allowance are recorded on
// TradingView; the ticks here are our own.
void below_zero(Side side) {
    const struct { double ticks, rising, falling; } rows[] = {
        {-0.4, -1, 0},          {-18.00005, -18, -18}, {-18.00015, -19, -18},
        {-18.4, -19, -18},      {-18.6, -19, -18},     {-18.99985, -19, -18},
        {-18.99995, -19, -19},  {-19, -19, -19},
    };
    const auto market = Grid{100, 1}.market();
    // Neither the trail nor the exit's limit has been reached at the call.
    const double call = side == Side::Buy ? -0.25 : 0.05;
    for (const auto& row : rows) {
        const double price = row.ticks * market.tick;
        const double up = row.rising * market.tick, down = row.falling * market.tick;
        const double ahead = side == Side::Buy ? up : down;
        const double behind = side == Side::Buy ? down : up;
        const auto name = " at " + std::to_string(row.ticks) + " ticks";
        Machine m(market);
        m.start();
        m.order({"H", "H", 2}, side, 1);
        m.jump(call);
        m.start();
        m.order({"S", "S", 2}, side, 1, {Price::Stop, price});
        m.order({"L", "L", 2}, side, 1, {Price::Limit, price});
        m.order({"B", "B", 2}, side, 1, {Price::StopLimit, price, price});
        m.exit({"X", "X", 4}, {}, QuantityIntent::all(),
               {{Price::Limit, price}, {Price::Stop, price}, {Price::Trail, price}});
        expect(m.orders().at(0).price.level == ahead, "order stop on wrong tick" + name);
        expect(m.orders().at(1).price.level == behind, "order limit on wrong tick" + name);
        expect(m.orders().at(2).price.level == ahead && m.orders().at(2).price.limit == behind,
               "stop-limit on wrong ticks" + name);
        const auto& exit = m.lots().at(0).exits.at(0);
        expect(exit.work.at(0).level == ahead, "exit limit on wrong tick" + name);
        expect(exit.work.at(1).level == behind, "exit stop on wrong tick" + name);
        expect(exit.trail.start == ahead, "trail start on wrong tick" + name);
    }
}

// derived from rule 12a: compare the distance from the last tick passed,
// in price steps, before converting the result to a tick index.
double rule_index(double price, double scale, double move, bool rising) {
    const double y = price / (1.0 / scale);
    const double last = rising ? std::floor(y / move) : std::ceil(y / move);
    const double past = rising ? y - last * move : last * move - y;
    return past <= 0.01 / scale ? last : last + (rising ? 1 : -1);
}

void single_count(Side side) {
    const bool rising = Price{Price::Limit}.reached_above(side);
    const struct { double price, tick, scale, move; } rows[] = {
        {0.23955506, 1e-8, 1e8, 1},
        {17179869184.08, 0.02, 100, 2},
        {0x1p34 + 5.0 / 64, 0.02, 100, 2},
    };
    for (const auto& row : rows) {
        const PriceSteps steps{1.0 / row.scale, row.move, row.scale};
        const double expected = rule_index(row.price, row.scale, row.move, rising);
        expect(steps.grid(row.tick).level_index(row.price, rising) == expected,
               "wrong single count at " + std::to_string(row.price));
    }
}

// derived from rule 12a: the two spellings can straddle either directional
// allowance. At this scale the product is never below the quotient for k > 0.
void exit_product(Side side) {
    constexpr double tick = 1e-8, scale = 1e8, allowance = 0.01 / scale;
    const auto grid = PriceSteps{1.0 / scale, 1, scale}.grid(tick);
    const bool rising = Price{Price::Limit}.reached_above(side);
    bool upper = false, lower = false;
    for (int k = 6200000; k < 6300000 && !(upper && lower); ++k) {
        const double price = k * tick;
        const double divided = (k / scale) / (1.0 / scale);
        const double multiplied = price / tick;
        const bool above = !upper && multiplied - k > allowance && divided - k <= allowance;
        const bool below = !lower && k - divided > allowance && k - multiplied <= allowance;
        if (!above && !below) continue;
        upper |= above;
        lower |= below;
        const double first = rule_index(price, scale, 1, rising);
        const double second = rule_index(first * tick, scale, 1, rising);
        expect(grid.exit_level(price, rising) == second * tick,
               "wrong second count at k = " + std::to_string(k));
    }
    expect(upper && lower, "missing spelling split at a directional allowance");
}

// rule 12a (6), points 3 and 4, and the 64-bit wrap. A start keeps the first count.
// At 2^59 ticks the product is 25 * 2^59, or -7 * 2^59 after wrapping.
// At 2^62 in price the second product passes the other end by 192.
// A level far below zero is held at -2^63. One a rising price would reach goes
// one lower and wraps to 2^63 - 1. Their second products pass the ends too.
void counted_levels(Side side) {
    const PriceSteps steps{0.01, 25, 100, true};
    const auto grid = steps.grid(0.25);
    const bool rising = Price{Price::Limit}.reached_above(side);
    const double d = rising ? 1 : -1;
    const struct { double price, first_ticks, exit_price; } rows[] = {
        {d * 0x1p50, d * 0x1p52, d * 0x1p50},
        {d * 0x1p57, -d * (7 * 0x1p59 / 25), -d * 40352252661239648.0},
        {0x1p62, -d * (0x1p63 / 25), d * 92233720368547760.0},
        {-0x1p1000, d * (0x1p63 / 25), -d * 92233720368547760.0},
    };
    for (const auto& row : rows) {
        expect(grid.level_index(row.price, rising) == row.first_ticks, "wrong first count");
        expect(on_tick({Price::Trail, row.price}, side, grid.tick, steps).level ==
               row.first_ticks * grid.tick, "trail start counted twice");
        expect(grid.exit_level(row.price, rising) == row.exit_price, "wrong second count");
    }
}

// A tick of 0.01 is one price step, a tick of 10 is ten. Counts wrap, as in a script's run.
PriceSteps steps_of(double tick) {
    auto steps = fill_run_grid(tick, 1, tick < 1 ? 100 : 1, tick < 1 ? 1 : 10).prices;
    steps.wraps = true;
    return steps;
}

// The largest count is 2^63 - 1, and its double is 2^63. A level past either
// end is held there, and one a rising price would reach goes one tick on and
// wraps. The level exactly there is on its tick and stays.
void end_of_count(Side side) {
    const bool rising = Price{Price::Limit}.reached_above(side);
    // 2^63 ticks as a price. The doubles beside it lie 16 and 16384 away.
    constexpr double cents = 92233720368547760.0, tens = 92233720368547758080.0;
    const struct { double tick, price, rising, falling; } rows[] = {
        {0.01, -1e18, cents, -cents},
        {0.01, -cents - 16, cents, -cents},
        {0.01, -cents, -cents, -cents},
        {0.01, -cents + 16, -cents + 16, -cents + 16},
        {0.01, cents - 16, cents - 16, cents - 16},
        {0.01, cents, cents, cents},
        {0.01, cents + 16, -cents, cents},
        {0.01, 1e18, -cents, cents},
        // 10 * (2^63 - 1) wraps to -10, and 10 * -2^63 to 0. The double inside
        // is 2^63 - 2048 ticks, and ten times that wraps to -20480.
        {10, -1e300, -10, 0},
        {10, -tens - 16384, -10, 0},
        {10, -tens, 0, 0},
        {10, -tens + 16384, 20480, 20480},
        {10, tens - 16384, -20480, -20480},
        {10, tens, -10, -10},
        {10, tens + 16384, 0, -10},
        {10, 1e300, 0, -10},
    };
    for (const auto& row : rows) {
        const auto grid = steps_of(row.tick).grid(row.tick);
        const double level = rising ? row.rising : row.falling;
        const auto name = " in row " + std::to_string(&row - rows);
        expect(grid.directional(row.price, rising) == level, "wrong level counted once" + name);
        expect(grid.exit_level(row.price, rising) == level, "wrong level counted twice" + name);
    }
}

// A trail's stop is its best price and the distance. In price steps, 9.2e18
// ticks of 0.01 and 5e17 ticks of 10 are inside 2^63. Beyond, it doesn't wrap.
void far_trail_stop(Side side) {
    const double d = side == Side::Buy ? 1 : -1;
    constexpr double best = 3000;
    const struct { double tick, ticks; } rows[] = {
        {0.01, 9.2e18}, {0.01, 9.3e18}, {0.01, 0x1p1000},
        {10, 5e17}, {10, 1e18}, {10, 9.3e18}, {10, 0x1p1000}};
    for (const auto& row : rows) {
        const double offset = row.ticks * row.tick;
        expect(trail_stop(best, offset, side, row.tick, steps_of(row.tick)) == best + d * offset,
               "wrong far stop in row " + std::to_string(&row - rows));
    }
}

// derived from rule 12a (6), point 3: a host that gives only a tick has one step per tick.
void tick_only_product(Side side) {
    constexpr double tick = 0.1 + 0.2;
    constexpr double price = 1000 * tick;
    const auto grid = fill_run_grid(tick, 1).prices.grid(tick);
    // The inferred scale puts both y and k at 30000000000000004096.
    for (auto kind : {Price::Limit, Price::Stop}) {
        const bool rising = Price{kind}.reached_above(side);
        expect(grid.directional(price, rising) == price, "tick-only first count left tick 1000");
        expect(grid.exit_level(price, rising) == price, "tick-only second count left tick 1000");
    }
}

// Such a host's prices count on the power of ten of the tick's decimal places. Up to 44 of them
// that is the double next to it, on every machine. The tick of 2^-30 has 25: 9.313225746154785e-10.
void inferred_scale(Side) {
    const auto scale = [](double tick) { return fill_run_grid(tick, 1).prices.scale; };
    for (int places = 1; places <= 44; ++places) {
        const auto count = std::to_string(places);
        expect(scale(std::stod("1e-" + count)) == std::stod("1e" + count),
               "wrong scale of a tick of " + count + " places");
    }
    expect(scale(0x1p-30) == 1e25, "wrong scale of a tick of 2^-30");
}

// A run that declares no grid. What a program sends stays what it is, to the last bit, also the
// second price of a stop-limit. The count on a grid says the same where there is none.
void no_grid(Side side) {
    struct Open : Machine {
        explicit Open(bool wraps) : Desk(Market{1}, nullptr, nullptr, PriceSteps{0, 0, 0, wraps}) {}
        using Desk::closing_price;
    };
    const auto same = [](double a, double b) { return !std::memcmp(&a, &b, sizeof a); };
    const double odd[] = {0.0, -0.0, 0.1 + 0.2, -17.3, 1e-320, 1e300, 0x1p63, std::nextafter(100.0, 0.0),
                          std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()};
    for (const bool wraps : {false, true}) {
        Open machine(wraps);
        machine.start_calculation(100);
        for (auto kind : {Price::Stop, Price::Limit, Price::StopLimit, Price::Trail})
            for (const double level : odd)
                for (const double limit : odd) {
                    const Price sent{kind, level, limit};
                    const auto stays = [&](const Price& price, const char* where) {
                        expect(price.kind == kind && same(price.level, level) && same(price.limit, limit),
                               std::string("without a grid a price moved ") + where);
                    };
                    stays(on_tick(sent, side, 0, PriceSteps{0, 0, 0, wraps}), "in the count");
                    stays(machine.closing_price(sent, side), "in a close");
                    if (kind == Price::Trail || !std::isfinite(level) || !std::isfinite(limit)) continue;
                    stays(machine.quote({"one", "one"}, side, 1, sent).order.price, "in an order");
                }
    }
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(Side); } rows[] = {
        {"direct", direct}, {"price step", price_step},
        {"tick 0.25", tick_only<100, 25>}, {"tick 5", tick_only<1, 5>},
        {"tick 100", tick_only<1, 100>},
        {"whole ticks", whole_ticks}, {"stop-limit", stop_limit},
        {"five steps", five_steps}, {"quarter ticks", quarter_ticks},
        {"below zero", below_zero},
        {"single count", single_count}, {"exit product", exit_product},
        {"counted levels", counted_levels}, {"end of the count", end_of_count},
        {"far trail stop", far_trail_stop}, {"tick-only product", tick_only_product},
        {"inferred scale", inferred_scale}, {"no grid", no_grid}};
    bool good = true;
    for (const auto& row : rows) {
        for (auto side : {Side::Buy, Side::Sell}) {
            try {
                row.run(side);
            } catch (const std::exception& error) {
                std::cout << "FAIL " << row.name << (side == Side::Buy ? " buy: " : " sell: ")
                          << error.what() << '\n';
                good = false;
            }
        }
    }
    return good ? 0 : 1;
}
