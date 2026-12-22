// SPDX-License-Identifier: Apache-2.0
// Nearly every script sends its exits again on every bar. A call that says
// what already stands makes no exit and takes no room in the order pool.
#include <orders/call.hpp>

#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

struct Counted : pine::orders::Desk {
    using Desk::Desk;
    // An empty request answers where the next row goes: all bytes so far.
    std::uint64_t bytes() const { return order_pool()->allocate(0); }
    // Each exit that is made has its prices in new rows.
    std::vector<std::uint64_t> rows() const {
        std::vector<std::uint64_t> places;
        for (const auto& lot : lots())
            for (const auto& x : lot.exits) places.push_back(x.work.range().offset);
        return places;
    }
};

// Without a lot the exit waits for an order that never fills.
bool costs_nothing(int lots, int bars) {
    Counted desk({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    desk.start_calculation(100);
    if (!lots) desk.order({"L", "L"}, Side::Buy, 10, {Price::Limit, 50});
    for (int i = 0; i < lots; ++i) desk.order({"L" + std::to_string(i), "L"}, Side::Buy, 10);
    if (desk.jump(100).size() != static_cast<std::size_t>(lots))
        throw std::runtime_error("NOT COMPARED: the lots did not open");
    const auto bar = [&] {
        desk.start_calculation(100);
        desk.exit({"X", "X", pine::orders::Exit, 1}, {"L"}, QuantityIntent::all(),
                  {{Price::Limit, 120, false, 0, 1}, {Price::Stop, 80, false, 0, 2}});
        for (double price : {101., 99., 100.})
            if (!desk.point(price).empty()) throw std::runtime_error("NOT COMPARED: an exit traded");
    };
    // The first bar makes the exits. The second leaves the tables at their size.
    bar();
    bar();
    const auto bytes = desk.bytes();
    std::uint64_t made = 0;
    auto rows = desk.rows();
    if (rows.size() != static_cast<std::size_t>(lots))
        throw std::runtime_error("NOT COMPARED: a lot has no exit");
    for (int i = 0; i < bars; ++i) {
        bar();
        auto now = desk.rows();
        for (std::size_t j = 0; j < now.size(); ++j) made += now.at(j) != rows.at(j);
        rows = std::move(now);
    }
    const auto used = desk.bytes() - bytes;
    if (!made && !used) return true;
    std::cerr << "FAIL " << lots << " lots, " << bars << " bars: exits made again " << made
              << ", bytes taken " << used << ", expected 0 and 0\n";
    return false;
}
} // namespace

int main() {
    try {
        bool good = true;
        for (int lots : {0, 1, 10, 100})
            for (int bars : {1000, 4000}) good &= costs_nothing(lots, bars);
        return good ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
