#include <orders/call.hpp>
#include <pineforge/order_run.hpp>

#include <cmath>
#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
constexpr double tick = 0.01;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Walk : Host {
    Machine machine{{1, tick}, [](const auto&, auto, auto) { return std::size_t{0}; }};
    Run run{machine, {}, *this};
    std::vector<Fill> fills;

    Walk(Side side, double entry) {
        machine.start();
        machine.entry({"lot", "lot"}, side, 1, 1);
        const auto opened = machine.jump(entry);
        require(opened.size() == 1 && opened.front().opened == 1
                && opened.front().price == machine.mark(entry), "expected one opening lot");
        machine.start();
        machine.exit({"trail", "trail"}, {"lot"}, pineforge::QuantityIntent::all(),
                     {{Price::Trail, 0.20, true, 0.03}});
    }

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override { fills.push_back(fill); }

    void to_high(double high) {
        run.open(80.415);
        run.move(80.35);
        run.move(high);
    }

    void expect_trail(double best, double stop) const {
        require(fills.empty(), "trail filled too early");
        const auto& exit = machine.lots().at(0).exits.at(0);
        require(exit.trail.best == best, "wrong best price");
        require(exit.work.at(0).level == stop, "wrong stop tick");
    }

    void expect_exit(double price) const {
        require(fills.size() == 1 && fills.front().terms.key == "trail"
                && fills.front().price == price && machine.held() == 0,
                "expected one trail fill at the exit price");
    }
};

void raw_high() {
    Walk w(Side::Buy, 80.41);
    w.to_high(80.635);
    w.run.close(80.61);
    w.expect_trail(80.635, 8060 * tick);
    w.run.open(80.58);
    w.expect_exit(8058 * tick);
}

void raw_low() {
    Walk w(Side::Sell, 80.59);
    w.run.open(80.585);
    w.run.move(80.65);
    w.run.move(80.3649);
    w.run.close(80.39);
    w.expect_trail(80.3649, 8040 * tick);
    w.run.open(80.42);
    w.expect_exit(8042 * tick);
}

void high_on_tick() {
    Walk w(Side::Buy, 80.41);
    w.to_high(80.64);
    w.expect_trail(80.64, 8061 * tick);
    w.run.close(80.61);
    w.expect_exit(8061 * tick);
}

void fractional_scale() {
    constexpr double unit = 1.0 / 3;
    Machine m({1, unit, 0, 0, 0.01 / 9, unit},
              [](const auto&, auto, auto) { return std::size_t{0}; });
    m.start();
    m.entry({"lot", "lot"}, Side::Buy, 1, 1);
    m.jump(1);
    m.start();
    m.exit({"trail", "trail"}, {"lot"}, pineforge::QuantityIntent::all(),
           {{Price::Trail, 4 * unit, false, unit}});
    // Derived from rule 12b and rule 12d (machine play); no TradingView reading
    constexpr double chart = 5.0 / 3;
    m.jump(chart);
    const auto best = [&] {
        const auto& lots = m.lots();
        const auto exits = lots.empty() ? 0 : lots.front().exits.size();
        if (lots.size() != 1 || exits != 1) {
            std::cerr << "NOT COMPARED: expected one lot with one exit, got "
                      << lots.size() << " lots and " << exits << " exits on the first lot\n";
            throw std::runtime_error("missing working trail");
        }
        return lots.front().exits.front().trail.best;
    };
    require(best() == 5 * unit, "a chart tick was not saved as ticks times tick size");
    const double higher = std::nextafter(chart, 2.0);
    m.jump(higher);
    require(best() == higher, "a price between ticks lost its last bit");
}

// Derived from the recorded rule (trails see the chart's own price at the open); the old value had no TradingView reading.
void raw_open() {
    Walk w(Side::Buy, 80.41);
    w.to_high(80.635);
    w.run.close(80.61);
    w.run.open(80.705);
    w.expect_trail(80.705, 8067 * tick);
    w.run.move(80.675);
    w.expect_trail(80.705, 8067 * tick);
    w.run.move(80.75);
    w.run.close(80.74);
    w.expect_trail(80.75, 8072 * tick);
}

void high_just_short() {
    Walk w(Side::Buy, 80.41);
    w.run.open(80.45);
    w.run.move(80.40);
    w.run.move(80.606);
    w.expect_trail(8061 * tick, 8058 * tick);
    w.run.close(80.575);
    w.expect_exit(8058 * tick);
}

void low_just_short() {
    Walk w(Side::Sell, 80.59);
    w.run.open(80.55);
    w.run.move(80.60);
    w.run.move(80.394);
    w.expect_trail(8039 * tick, 8042 * tick);
    w.run.close(80.425);
    w.expect_exit(8042 * tick);
}

void open_below_tick() {
    Walk w(Side::Buy, 80.41);
    w.to_high(80.70);
    w.run.close(80.69);
    w.expect_trail(80.70, 8067 * tick);
    w.run.open(80.7451);
    w.expect_trail(80.7451, 8071 * tick);
    w.run.move(80.7451);
    w.run.move(80.715);
    w.run.close(80.735);
    w.expect_trail(80.7451, 8071 * tick);
}

// A fraction is part of the best even with no offset. A sell stop
// still goes down to the next tick, not up to the nearest one.
void zero_offset() {
    Walk w(Side::Buy, 80.41);
    w.machine.exit({"trail", "trail"}, {"lot"}, pineforge::QuantityIntent::all(),
                   {{Price::Trail, 80.61, false, 0}});
    w.run.open(80.627);
    w.expect_trail(80.627, 8062 * tick);
    w.run.move(80.62);
    w.expect_exit(8062 * tick);
}

// The exit's own look cannot spend the last bit. After a close is
// cancelled, the joint look can restore the units at the same stop.
void joint_look() {
    struct Closing : Walk {
        using Walk::Walk;
        void calculate(double, bool) override {
            machine.exit({"trail", "trail"}, {"lot"}, pineforge::QuantityIntent::all(),
                         {{Price::Trail, 12.30, false, 0}});
            machine.close({"cut", "cut"}, {}, pineforge::QuantityIntent::all());
            machine.cancel("cut");
        }
    };
    Closing w(Side::Sell, 12.40);
    w.run.open(12.40);
    w.run.close(12.28);
    w.expect_trail(1228 * tick, 1228 * tick);
    require(w.machine.lots().at(0).exits.at(0).work.at(0).steps == 1,
            "joint look missed the last bit");
    w.run.open(12.31);
    w.expect_exit(1231 * tick);
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(); } rows[] = {
        {"raw high", raw_high}, {"raw low", raw_low},
        {"high on tick", high_on_tick}, {"fractional scale", fractional_scale},
        {"raw open", raw_open},
        {"high just short", high_just_short}, {"low just short", low_just_short},
        {"open below tick", open_below_tick}, {"zero offset", zero_offset},
        {"joint look", joint_look},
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
