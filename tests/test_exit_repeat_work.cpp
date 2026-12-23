// SPDX-License-Identifier: Apache-2.0
// Nearly every script sends its exits again on every bar. A call that says
// what already stands makes no exit anew. A call with other prices does, and
// writes over the old ones: neither takes room in the order pool.
#include <orders/call.hpp>

#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

struct Counted : pine::orders::Desk {
    using Desk::Desk;
    // Every exit that is made anew moves it on.
    using Desk::book_revision;
    // An empty request answers where the next row goes: all bytes so far.
    std::uint64_t bytes() const { return order_pool()->allocate(0); }
};

// Without a lot the exit waits for an order that never fills.
bool costs_nothing(int lots, int bars, bool moving) {
    Counted desk({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    desk.start_calculation(100);
    if (!lots) desk.order({"L", "L"}, Side::Buy, 10, {Price::Limit, 50});
    for (int i = 0; i < lots; ++i) desk.order({"L" + std::to_string(i), "L"}, Side::Buy, 10);
    if (desk.jump(100).size() != static_cast<std::size_t>(lots))
        throw std::runtime_error("NOT COMPARED: the lots did not open");
    const auto bar = [&](int i) {
        const double away = moving ? 20 + i % 2 : 20;
        desk.start_calculation(100);
        desk.exit({"X", "X", pine::orders::Exit, 1}, {"L"}, QuantityIntent::all(),
                  {{Price::Limit, 100 + away, false, 0, 1}, {Price::Stop, 100 - away, false, 0, 2}});
        for (double price : {101., 99., 100.})
            if (!desk.point(price).empty()) throw std::runtime_error("NOT COMPARED: an exit traded");
    };
    // The first bar makes the exits. The second leaves the tables at their size.
    bar(0);
    bar(1);
    if (desk.exit_count() != static_cast<std::size_t>(lots))
        throw std::runtime_error("NOT COMPARED: a lot has no exit");
    const auto bytes = desk.bytes(), revision = desk.book_revision();
    for (int i = 0; i < bars; ++i) bar(i);
    const auto used = desk.bytes() - bytes, made = desk.book_revision() - revision;
    if (!used && (moving ? made >= static_cast<std::uint64_t>(bars) : !made)) return true;
    std::cerr << "FAIL " << lots << " lots, " << bars << (moving ? " bars with other" : " bars with the same")
              << " prices: the book changed " << made << " times, bytes taken " << used << '\n';
    return false;
}
} // namespace

int main() {
    try {
        bool good = true;
        for (int lots : {0, 1, 10, 100})
            for (int bars : {1000, 4000}) {
                good &= costs_nothing(lots, bars, false);
                // Every exit is made anew here, so as many with each number of lots.
                good &= costs_nothing(lots, lots ? bars / lots : bars, true);
            }
        return good ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
