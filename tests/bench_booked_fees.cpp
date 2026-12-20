// bench: edc68d79 cost, bound 1.05 x v1.16.0
// Time the ordinary release archive. For call counts, as in bench_waiting_orders,
// link src/order_money.cpp compiled with -finstrument-functions before the archive.
// Keep that run out of the timing comparison. v1.16.0 has no order_money.cpp.
#include <pineforge/source/pine_strategy_host.hpp>
#if __has_include(<pineforge/order_money.hpp>)
#include <pineforge/order_money.hpp>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;

constexpr int bars = 4096;
constexpr int depth = 32;
constexpr int fills = 2;
bool counting;

#if __has_include(<pineforge/order_money.hpp>)
// Only the account translation unit is instrumented. As in bench_waiting_orders,
// take the code word of nonvirtual member pointers on the ELF C++ ABI.
template<class Function>
void* address(Function function) {
    void* code;
    static_assert(sizeof function >= sizeof code);
    std::memcpy(&code, &function, sizeof code);
    return code;
}

struct Counter {
    const char* name;
    void* code;
    bool marks = false;
    std::uint64_t calls = 0;
};

using Account = order_machine::Account;
using Ask = order_machine::Allowed (Account::*)(const order_machine::Asked&, order_machine::Steps);
Counter counters[] = {
    {"book_units", address(&order_machine::book_units)},
    {"step_units", address(&order_action::step_units)},
    {"entry_value_add", address(&order_machine::EntryValue::add)},
    {"entry_fee", address(&Account::Lot::entry_fee)},
    {"commission_share", address(&order_action::commission_share)},
    {"rounded_money", address(&order_action::rounded_money)},
    {"fill_commission", address(&order_action::fill_commission), true},
    {"asked", address(static_cast<Ask>(&Account::asked))},
    {"equity", address(&Account::equity), true},
    {"balance", address(&Account::balance), true},
    {"look_with_balance", address(&Account::look_with_balance), true},
    {"liquidation_price", address(&Account::liquidation_price)},
};

// Use the existing instrumented build, outside the timed run. First prove
// the hook sees the work at a fill, then change only price and rate.
bool check_mark_work() {
    const auto calls = [](const char* name) {
        for (const auto& c : counters)
            if (std::strcmp(c.name, name) == 0) return c.calls;
        return std::uint64_t{0};
    };
    for (auto& c : counters) c.calls = 0;
    Account account({1, 0.25}, {10000, 1, 0.5, 0.5, order_machine::Terms::PerOrder, 0.125});
    counting = true;
    account.booked({1, 3, 100, true, 0, 3, {}}, 0);
    account.booked({2, 2, 101, true, 1, 2, {}}, 0);
    counting = false;
    for (const auto* name : {"entry_fee", "entry_value_add", "step_units"}) {
        if (!calls(name)) {
            std::cerr << "NOT COMPARED: expected positive " << name << " calls on fills, got 0\n";
            return false;
        }
    }
    for (auto& c : counters) c.calls = 0;
    counting = true;
    for (double price : {99.0, 102.0}) {
        account.rate(price / 100);
        (void)account.equity(price);
        (void)account.balance(price);
        // Cover all five steps so the separate order ceiling needs no
        // quantity conversion of its own.
        (void)account.look_with_balance(price, 5);
        (void)account.liquidation_price();
    }
    counting = false;
    for (const auto* name : {"equity", "balance", "look_with_balance", "liquidation_price"}) {
        if (calls(name) != 2) {
            std::cerr << "NOT COMPARED: expected 2 " << name << " calls, got " << calls(name) << '\n';
            return false;
        }
    }
    const bool idle = !calls("entry_fee") && !calls("entry_value_add") && !calls("step_units");
    std::cout << (idle ? "" : "FAIL ") << "mark work: entry_fee=" << calls("entry_fee")
              << " entry_value_add=" << calls("entry_value_add")
              << " step_units=" << calls("step_units") << '\n';
    return idle;
}
#endif

bool print_counts() {
    std::cout << "order_money calls_per_bar";
#if __has_include(<pineforge/order_money.hpp>)
    // One mark per equity, balance and look, plus one per single-lot booking.
    std::uint64_t marks = 0;
    for (const auto& c : counters)
        if (c.marks) marks += c.calls;
    if (!marks) {
        std::cout << " uninstrumented\nNOT COMPARED: mark work needs instrumented calls, got 0\n";
        return true;
    }
    for (const auto& c : counters) std::cout << ' ' << c.name << '=' << double(c.calls) / bars;
    std::cout << " weighted_mark=" << double(marks) / bars << '\n';
    return check_mark_work();
#else
    std::cout << " book_units=0 step_units=0 entry_value_add=0 entry_fee=0 commission_share=0"
                 " rounded_money=0 fill_commission=0 asked=0 equity=0 balance=0"
                 " look_with_balance=0 liquidation_price=0 weighted_mark=0\n";
    return true;
#endif
}

// Two buys at each of 16 opens, then two FIFO sells at each of 16 opens.
// One extra bar delivers the last orders. Each side of a trade costs 0.125.
struct Host final : source::PineStrategyHost {
    Host() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000'000;
        config.pyramiding = depth;
        config.commission_value = 0.125;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }

    void on_source_bar(const Bar&) override {
        const int phase = seen % depth;
        const int expected = fills * std::min(phase, depth - phase);
        valid &= live_position_size() == expected;
        if (seen++ == bars) return;
        const bool buy = phase < depth / 2;
        strategy_order(buy ? "a" : "x", buy, 1);
        strategy_order(buy ? "b" : "y", buy, 1);
    }
    int seen = 0;
    bool valid = true;
};
} // namespace

#if __has_include(<pineforge/order_money.hpp>)
extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_enter(void* function, void*) {
    if (counting)
        for (auto& c : counters)
            if (function == c.code) ++c.calls;
}

extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_exit(void*, void*) {}
#endif

int main(int argc, char** argv) {
    char* end = nullptr;
    const double reference = argc == 2 ? std::strtod(argv[1], &end) : 0;
    if (argc > 2 || (argc == 2 && (*end || !std::isfinite(reference) || reference <= 0))) {
        std::cerr << "usage: bench_booked_fees [v1.16.0-ns-per-bar]\n";
        return 2;
    }
    std::vector<Bar> input(bars + 1);
    for (int i = 0; i <= bars; ++i)
        input[i] = {100, 102, 99, 101, 1, 86'400'000LL + i * 60'000LL};

    Host host;
    counting = true;
    const auto start = std::chrono::steady_clock::now();
    host.run(input.data(), bars + 1, "1", "1");
    const auto elapsed = std::chrono::steady_clock::now() - start;
    counting = false;
    const double ns = std::chrono::duration<double, std::nano>(elapsed).count() / bars;
    double fees = 0;
    for (int i = 0; i < host.trade_count(); ++i) fees += host.get_trade(i).commission;
    if (!host.valid || !host.last_error().empty() || host.seen != bars + 1 ||
        host.trade_count() != bars || fees != bars * 0.25) {
        std::cerr << "NOT COMPARED bars=" << host.seen << " trades=" << host.trade_count()
                  << " fees=" << fees << " error=" << host.last_error() << '\n';
        return 1;
    }
    std::cout << std::setprecision(12) << "bench: edc68d79 cost, bound 1.05 x v1.16.0\n";
    if (!print_counts()) return 1;
    std::cout << "BOOKED_FEES bars=" << bars << " fills=" << fills * bars
              << " trades=" << host.trade_count() << " fees=" << fees << " ns_per_bar=" << ns;
    if (reference) std::cout << " ratio=" << ns / reference;
    std::cout << '\n';
    return reference && ns > 1.05 * reference ? 1 : 0;
}
