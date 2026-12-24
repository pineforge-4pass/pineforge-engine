// SPDX-License-Identifier: Apache-2.0
// An exit call that says what already stands asks each lot whether its exit is
// still as the call made it. While the book stays as it is, the answer does too:
// a script that repeats its exits on every bar asks once, not once a bar.
#include <orders/call.hpp>
#include <pineforge/order_action.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using pineforge::order_action::TradeWork;

struct Script : pine::orders::Desk {
    using Desk::Desk;
    using Desk::book_revision;
};

void leave(Script& script, const std::string& key, double away) {
    script.exit({key, key, pine::orders::Exit, 1}, {"L"}, QuantityIntent::units(5),
                {{Price::Limit, 100 + away, false, 0, 1}, {Price::Stop, 100 - away, false, 0, 2}});
}

// Half of each lot is to leave at the near prices, the rest at the far ones.
void bar(Script& script) {
    script.start_calculation(100);
    leave(script, "near", 20);
    leave(script, "far", 30);
    for (double price : {101., 99., 100.})
        if (!script.point(price).empty()) throw std::runtime_error("NOT COMPARED: an exit traded");
}

bool asks_once(Script& script, const TradeWork& work, int lots, int bars, const char* what) {
    const auto revision = script.book_revision(), before = work.rechecked;
    for (int i = 0; i < bars; ++i) bar(script);
    if (script.book_revision() != revision) throw std::runtime_error("NOT COMPARED: the book has changed");
    const auto asked = work.rechecked - before;
    constexpr std::uint64_t expected = 2; // each of the two calls, on the first of these bars
    std::printf("%s %d lots, %d bars %s: %llu calls asked every lot, expected %llu\n",
                asked == expected ? "PASS" : "FAIL", lots, bars, what, static_cast<unsigned long long>(asked),
                static_cast<unsigned long long>(expected));
    return asked == expected;
}

// Without a lot the exits wait for an order that never fills.
bool check(int lots, int bars) {
    TradeWork work;
    Script script({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    TradeWork::active = &work;
    script.start_calculation(100);
    if (!lots) script.order({"L", "L"}, Side::Buy, 10, {Price::Limit, 50});
    for (int i = 0; i < lots; ++i) script.order({"L" + std::to_string(i), "L"}, Side::Buy, 10);
    if (script.jump(100).size() != static_cast<std::size_t>(lots))
        throw std::runtime_error("NOT COMPARED: the lots did not open");
    bar(script); // makes the exits
    bool good = asks_once(script, work, lots, bars, "after the exits were made");
    // The exits stay as they are, but now that has to be asked again.
    script.order({"M", "M"}, Side::Buy, 1, {Price::Limit, 50});
    good &= asks_once(script, work, lots, bars, "after another order came");
    TradeWork::active = nullptr;
    return good;
}
} // namespace

int main() {
    try {
        bool good = true;
        for (int lots : {0, 1, 10, 100})
            for (int bars : {1000, 4000}) good &= check(lots, bars);
        return good ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
