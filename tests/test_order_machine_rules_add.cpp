#include <pineforge/order_run.hpp>

#include <cmath>
#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::size_t in_order(const std::string&, std::size_t, std::size_t) { return 0; }

struct Walk : Host {
    Machine machine{{1, 1}, in_order};
    Run run{machine, {}, *this};

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill&) override {}
};

// The rule is recorded on TradingView; the cases here are our own.
void extreme_at_open() {
    const auto best = [](double open, bool from_below) {
        Walk walk;
        auto& m = walk.machine;
        m.start();
        m.order({"oak", "oak"}, Side::Buy, 1);
        walk.run.open(open);
        if (from_below) walk.run.move(43);
        m.start();
        m.exit({"guard", "guard"}, {"oak"}, QuantityIntent::all(),
               {{Price::Trail, 47, false, 3}});
        walk.run.move(open);
        require(m.state().here == open, "lost the chart price at the high");
        return m.lots().at(0).exits.at(0).trail.best;
    };
    require(best(46.75, true) == 47, "the start tick was replaced by a lower high");
    require(best(47.25, false) == 47.25, "the opening price hid the high");
    const double beyond = std::nextafter(47.0, 48.0);
    require(best(beyond, true) == beyond, "lost the last bit beyond the start");
}
} // namespace

int main() {
    try {
        extreme_at_open();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
