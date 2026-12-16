#include <orders/call.hpp>

#include <cmath>
#include <cstddef>
#include <exception>
#include <initializer_list>
#include <iostream>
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
            // derived from the declared-tick rule: multiply by the price scale before subtracting.
            const double past = d * (edge * grid.scale - k * grid.move);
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

std::size_t rank_lot(const std::string&, std::size_t, std::size_t) { return 0; }

// A finer price step narrows the allowance even with the same tick.
void price_step(Side side) {
    const double d = side == Side::Buy ? 1 : -1;
    const auto stop = [&](Market grid, double expected, bool fills) {
        Machine m(grid, rank_lot);
        m.jump(100 - d);
        m.start();
        m.order({"S", "S", 2}, side, 1, {Price::Stop, 100 + d * 0.0001});
        expect(m.orders().size() == 1, "NOT COMPARED: expected one stop, got " +
                                      std::to_string(m.orders().size()));
        const double placed = m.orders().front().price.level;
        expect(placed == expected, "expected stop at " + std::to_string(expected) +
                                   ", got " + std::to_string(placed));
        expect(m.extreme(100).size() == (fills ? 1u : 0u), "wrong fill count at the touch");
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
        Machine m(market, rank_lot);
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
    Machine m(Grid{1, 1}.market(), rank_lot);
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
} // namespace

int main() {
    const struct { const char* name; void (*run)(Side); } rows[] = {
        {"direct", direct}, {"price step", price_step},
        {"tick 0.25", tick_only<100, 25>}, {"tick 5", tick_only<1, 5>},
        {"tick 100", tick_only<1, 100>},
        {"whole ticks", whole_ticks}, {"stop-limit", stop_limit},
        {"five steps", five_steps}, {"quarter ticks", quarter_ticks}};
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
