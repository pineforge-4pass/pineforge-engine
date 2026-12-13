#include <pineforge/order_run.hpp>

#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge::order_machine;
constexpr double tick = 0.01;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Walk : Host {
    Machine machine{{1, tick}, [](const auto&, const auto&) { return std::size_t{0}; }};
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
        require(fills.size() == 1 && fills.front().call.key == "trail"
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

void opening_tick() {
    Walk w(Side::Buy, 80.41);
    w.to_high(80.635);
    w.run.close(80.61);
    w.run.open(80.705);
    w.expect_trail(8071 * tick, 8068 * tick);
    w.run.move(80.675);
    w.expect_exit(8068 * tick);
    w.run.move(80.75);
    w.run.close(80.74);
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(); } rows[] = {
        {"raw high", raw_high}, {"raw low", raw_low},
        {"high on tick", high_on_tick}, {"opening tick", opening_tick},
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
