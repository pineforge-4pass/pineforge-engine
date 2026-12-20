#include <pineforge/order_run.hpp>

#include <iostream>
#include <vector>

namespace {
using namespace pineforge::order_machine;

struct Tape final : Host {
    Machine book{{1, 0.25}, [](const auto&, auto, auto) { return std::size_t{0}; }};
    std::vector<double> prices, prints;

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override { prices.push_back(fill.price); }
    void leaving(pineforge::NativePathPhase) override { prints.push_back(book.state().here); }
};
} // namespace

int main() {
    Tape tape;
    auto& book = tape.book;
    Run run(book, {}, tape);
    book.jump(10);
    book.start();
    book.place(book.quote({"bid", "bid"}, Side::Buy, 1, {Price::Limit, 9.5}));
    book.place(book.quote({"ask", "ask"}, Side::Sell, 1, {Price::Limit, 10.5}));
    // The fresh bid takes the jump. The return touches the ask on a half tick.
    run.prices({10, 10, 10}, {10.0625, 10.375, 9.26});
    if (tape.prints != std::vector<double>{9.26, 10.375, 10.0625}
        || tape.prices != std::vector<double>{9.25, 10.5}) {
        std::cerr << "FAIL: prints";
        for (double p : tape.prints) std::cerr << ' ' << p;
        std::cerr << " expected 9.26 10.375 10.0625; fills";
        for (double p : tape.prices) std::cerr << ' ' << p;
        std::cerr << " expected 9.25 10.5\n";
        return 1;
    }
}
